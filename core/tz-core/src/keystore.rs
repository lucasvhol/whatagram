//! Per-account database keys live in the OS credential store, outside the
//! account data directory.
//!
//! Approach follows ZapFast's `archive/encryption.rs` (MIT): random 32-byte
//! key, read back after writing before any data depends on it, and a missing
//! key for an existing archive is an error, never a silent new archive.
// SPDX-License-Identifier: GPL-3.0-or-later

use std::path::Path;
use std::sync::Arc;

use anyhow::{Context, Result, anyhow, ensure};
use keyring_core::api::CredentialStoreApi;
use zeroize::Zeroizing;

use crate::store::StoreKey;

const SERVICE: &str = "Telezap";

fn platform_store() -> Result<Arc<dyn CredentialStoreApi>> {
    #[cfg(windows)]
    let store = windows_native_keyring_store::Store::new();
    #[cfg(not(windows))]
    compile_error!("keystore: only Windows is wired up so far");
    Ok(store.map_err(|e| anyhow!("{e}")).context("open the OS credential store")?
        as Arc<dyn CredentialStoreApi>)
}

/// Credential name for an account's archive: the account id plus a hash of
/// the archive's folder, so separate data folders never share a key.
fn credential_name(scope: &str, account: &str, database: &Path) -> String {
    let folder = database.parent().unwrap_or(database);
    let canonical = std::fs::canonicalize(folder).or_else(|_| {
        // Removal renames the account directory before deleting its credentials.
        let parent = folder.parent().ok_or(std::io::ErrorKind::NotFound)?;
        let name = folder.file_name().ok_or(std::io::ErrorKind::NotFound)?;
        Ok::<_, std::io::Error>(std::fs::canonicalize(parent)?.join(name))
    });
    let folder = canonical.unwrap_or_else(|_| folder.to_path_buf());
    let mut h: u64 = 0xcbf29ce484222325;
    for b in folder.to_string_lossy().to_lowercase().bytes() {
        h ^= b as u64;
        h = h.wrapping_mul(0x100000001b3);
    }
    format!("{scope}-{account}-{h:016x}")
}

/// Loads the key for the archive at `archive`, creating one if neither the key
/// nor the archive exists yet. `account` names the credential (one per account).
pub fn archive_key(account: &str, archive: &Path) -> Result<StoreKey> {
    if let Some(folder) = archive.parent() {
        std::fs::create_dir_all(folder)?;
    }
    database_key("archive", account, archive, !archive.try_exists()?)
}

pub(crate) fn session_key(account: u32, path: &Path, may_create: bool) -> Result<StoreKey> {
    database_key("session", &account.to_string(), path, may_create)
}

fn database_key(scope: &str, account: &str, path: &Path, may_create: bool) -> Result<StoreKey> {
    let store = platform_store()?;
    let entry = store
        .build(SERVICE, &credential_name(scope, account, path), None)
        .map_err(|e| anyhow!("{e}"))?;
    match entry.get_secret() {
        Ok(secret) => {
            let secret = Zeroizing::new(secret);
            ensure!(secret.len() == 32, "the {scope} key in the credential store is invalid");
            let mut key = [0u8; 32];
            key.copy_from_slice(&secret);
            Ok(StoreKey::from_bytes(key))
        }
        Err(keyring_core::Error::NoEntry) => {
            ensure!(
                may_create,
                "the {scope} database exists but its key is missing from the credential store"
            );
            let mut key = Zeroizing::new([0u8; 32]);
            getrandom::fill(key.as_mut()).map_err(|e| anyhow!("random key: {e}"))?;
            entry.set_secret(key.as_ref()).map_err(|e| anyhow!("{e}")).with_context(|| format!("save {scope} key"))?;
            let saved = Zeroizing::new(entry.get_secret().map_err(|e| anyhow!("{e}"))?);
            ensure!(saved.as_slice() == key.as_ref(), "the credential store did not retain the archive key");
            Ok(StoreKey::from_bytes(*key))
        }
        Err(e) => Err(anyhow!("{e}")).context("read archive key (is the credential store locked?)"),
    }
}

/// Removes the key (used when an account is unlinked and its data deleted).
pub fn delete_archive_key(account: &str, archive: &Path) -> Result<()> {
    delete_database_key("archive", account, archive)
}

pub(crate) fn delete_session_key(account: u32, path: &Path) -> Result<()> {
    delete_database_key("session", &account.to_string(), path)
}

fn delete_database_key(scope: &str, account: &str, path: &Path) -> Result<()> {
    let store = platform_store()?;
    let entry = store
        .build(SERVICE, &credential_name(scope, account, path), None)
        .map_err(|e| anyhow!("{e}"))?;
    match entry.delete_credential() {
        Ok(()) | Err(keyring_core::Error::NoEntry) => Ok(()),
        Err(e) => Err(anyhow!("{e}")),
    }
}
