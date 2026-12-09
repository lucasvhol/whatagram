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

const SERVICE: &str = "Whatagram";
// Where keys lived when the app was called Telezap: read once, copied to
// SERVICE, then removed (see `migrate_legacy_key`).
const LEGACY_SERVICE: &str = "Telezap";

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
    let folder = key_folder(database);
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

/// A key saved under the Telezap name: copied to the Whatagram name, read
/// back, and only then removed from the old one. `Ok(None)` if there is
/// none; if copying fails the old key is left as it was and used.
fn migrate_legacy_key(
    store: &Arc<dyn CredentialStoreApi>,
    entry: &keyring_core::Entry,
    name: &str,
) -> Result<Option<Zeroizing<Vec<u8>>>> {
    let legacy = store.build(LEGACY_SERVICE, name, None).map_err(|e| anyhow!("{e}"))?;
    let secret = match legacy.get_secret() {
        Ok(secret) => Zeroizing::new(secret),
        Err(keyring_core::Error::NoEntry) => return Ok(None),
        Err(e) => return Err(anyhow!("{e}")).context("read the key saved under the old name"),
    };
    ensure!(secret.len() == 32, "the key saved under the old name is invalid");
    let copied = entry.set_secret(&secret).map_err(|e| anyhow!("{e}")).and_then(|()| {
        let saved = Zeroizing::new(entry.get_secret().map_err(|e| anyhow!("{e}"))?);
        ensure!(saved.as_slice() == secret.as_slice(), "the credential store did not keep the copied key");
        Ok(())
    });
    match copied {
        Ok(()) => {
            if let Err(e) = legacy.delete_credential() {
                log::warn!("a database key was copied to its new name; the old one stays: {e}");
            } else {
                log::info!("moved a database key to the Whatagram name");
            }
        }
        Err(e) => log::warn!("could not move a database key to its new name, using the old one: {e:#}"),
    }
    Ok(Some(secret))
}

fn database_key(scope: &str, account: &str, path: &Path, may_create: bool) -> Result<StoreKey> {
    let store = platform_store()?;
    let name = credential_name(scope, account, path);
    let entry = store.build(SERVICE, &name, None).map_err(|e| anyhow!("{e}"))?;
    let found = match entry.get_secret() {
        Err(keyring_core::Error::NoEntry) => match migrate_legacy_key(&store, &entry, &name)? {
            Some(secret) => Ok(secret.to_vec()),
            None => Err(keyring_core::Error::NoEntry),
        },
        other => other,
    };
    match found {
        Ok(secret) => {
            let secret = Zeroizing::new(secret);
            ensure!(secret.len() == 32, "the {scope} key in the credential store is invalid");
            let mut key = [0u8; 32];
            key.copy_from_slice(&secret);
            record_folder(&entry, path);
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
            record_folder(&entry, path);
            Ok(StoreKey::from_bytes(*key))
        }
        Err(e) => Err(anyhow!("{e}")).context("read archive key (is the credential store locked?)"),
    }
}

/// The folder a database key belongs to, canonical (as hashed in its name).
fn key_folder(database: &Path) -> std::path::PathBuf {
    let folder = database.parent().unwrap_or(database);
    let canonical = std::fs::canonicalize(folder).or_else(|_| {
        // Removal renames the account directory before deleting its credentials.
        let parent = folder.parent().ok_or(std::io::ErrorKind::NotFound)?;
        let name = folder.file_name().ok_or(std::io::ErrorKind::NotFound)?;
        Ok::<_, std::io::Error>(std::fs::canonicalize(parent)?.join(name))
    });
    canonical.unwrap_or_else(|_| folder.to_path_buf())
}

/// Credential comment naming the key's folder, so keys whose folder was
/// deleted can be found later (`prune_keys`). Best effort; keys made before
/// this get it on their next use.
const FOLDER_PREFIX: &str = "folder=";

fn record_folder(entry: &keyring_core::Entry, database: &Path) {
    let comment = format!("{FOLDER_PREFIX}{}", key_folder(database).display());
    let current = entry.get_attributes().ok().and_then(|mut a| a.remove("comment"));
    if current.as_deref() != Some(comment.as_str()) {
        let attributes = std::collections::HashMap::from([("comment", comment.as_str())]);
        if let Err(e) = entry.update_attributes(&attributes) {
            log::warn!("could not label a database key with its folder: {e}");
        }
    }
}

/// What a key's recorded folder says about it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum KeyState {
    /// Its folder exists.
    InUse,
    /// Its folder is gone from a drive that is present: safe to delete.
    Orphaned,
    /// Its drive is not present (an unplugged disk, a network share).
    Unavailable,
    /// Made before keys recorded their folder.
    Unlabelled,
}

fn key_state(comment: Option<&str>) -> KeyState {
    let Some(folder) = comment.and_then(|c| c.strip_prefix(FOLDER_PREFIX)) else {
        return KeyState::Unlabelled;
    };
    let folder = Path::new(folder);
    if folder.exists() {
        return KeyState::InUse;
    }
    // The prefix and root (`C:\`, `\\?\C:\`, a share): is the drive there?
    let root: std::path::PathBuf = folder
        .components()
        .take_while(|c| matches!(c, std::path::Component::Prefix(_) | std::path::Component::RootDir))
        .collect();
    if root.as_os_str().is_empty() || !root.exists() { KeyState::Unavailable } else { KeyState::Orphaned }
}

#[derive(Debug, Default)]
pub struct KeyReport {
    pub in_use: usize,
    pub orphaned: usize,
    pub unavailable: usize,
    pub unlabelled: usize,
    pub deleted: usize,
}

/// Counts Whatagram's database keys by `KeyState`; with `delete`, removes
/// the orphaned ones (never the others).
pub fn prune_keys(delete: bool) -> Result<KeyReport> {
    let store = platform_store()?;
    let pattern = format!(r"^(archive|session)-[0-9]+-[0-9a-f]{{16}}\.({SERVICE}|{LEGACY_SERVICE})$");
    let spec = std::collections::HashMap::from([("pattern", pattern.as_str())]);
    let entries = store.search(&spec).map_err(|e| anyhow!("{e}")).context("list database keys")?;
    let mut report = KeyReport::default();
    for entry in entries {
        let comment = entry.get_attributes().ok().and_then(|mut a| a.remove("comment"));
        match key_state(comment.as_deref()) {
            KeyState::InUse => report.in_use += 1,
            KeyState::Unavailable => report.unavailable += 1,
            KeyState::Unlabelled => report.unlabelled += 1,
            KeyState::Orphaned => {
                report.orphaned += 1;
                if delete {
                    match entry.delete_credential() {
                        Ok(()) | Err(keyring_core::Error::NoEntry) => report.deleted += 1,
                        Err(e) => log::warn!("could not delete an orphaned key: {e}"),
                    }
                }
            }
        }
    }
    Ok(report)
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
    let name = credential_name(scope, account, path);
    // Under either name: one not yet moved from Telezap's goes too.
    for service in [SERVICE, LEGACY_SERVICE] {
        let entry = store.build(service, &name, None).map_err(|e| anyhow!("{e}"))?;
        match entry.delete_credential() {
            Ok(()) | Err(keyring_core::Error::NoEntry) => {}
            Err(e) => return Err(anyhow!("{e}")),
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_keys_of_deleted_folders_on_present_drives_are_orphaned() {
        let dir = tempfile::tempdir().unwrap();
        let live = dir.path().join("accounts").join("1");
        std::fs::create_dir_all(&live).unwrap();
        let label = |p: &Path| format!("{FOLDER_PREFIX}{}", p.display());
        assert_eq!(key_state(Some(&label(&live))), KeyState::InUse);
        assert_eq!(key_state(Some(&label(&dir.path().join("gone")))), KeyState::Orphaned);
        let canonical = std::fs::canonicalize(dir.path()).unwrap().join("gone");
        assert_eq!(key_state(Some(&label(&canonical))), KeyState::Orphaned, "verbatim (canonical) paths too");
        if let Some(letter) = ('D'..='Z').rev().find(|l| !Path::new(&format!("{l}:\\")).exists()) {
            let unplugged = format!(r"{letter}:\Whatagram\accounts\1");
            assert_eq!(key_state(Some(&label(Path::new(&unplugged)))), KeyState::Unavailable);
        }
        assert_eq!(key_state(None), KeyState::Unlabelled);
        assert_eq!(key_state(Some("written by something else")), KeyState::Unlabelled);
    }
}
