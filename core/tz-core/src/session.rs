//! SQLCipher storage for the linked device. The SDK owns the session schema.
// SPDX-License-Identifier: GPL-3.0-or-later

use std::fs::{self, File, OpenOptions};
use std::io::{self, Read};
use std::path::Path;
use std::sync::Arc;

use anyhow::{Context, Result, ensure};
use diesel::prelude::*;
use rusqlite::{Connection, OpenFlags};
use whatsapp_rust::store::{SqliteDatabase, SqliteDatabaseConfig, SqliteStore, Synchronous};

use crate::store::{StoreKey, open_keyed};

const SQLITE_HEADER: &[u8; 16] = b"SQLite format 3\0";

pub(crate) fn lock(account_dir: &Path) -> Result<Arc<File>> {
    let path = account_dir.with_extension("session.lock");
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)?;
    }
    let file = OpenOptions::new().read(true).write(true).create(true).truncate(false).open(path)?;
    file.try_lock().context("the account session is already open or could not be locked")?;
    Ok(Arc::new(file))
}

pub(crate) async fn open(account: u32, path: std::path::PathBuf, guard: Arc<File>) -> Result<SqliteStore> {
    let (path, key, guard) = tokio::task::spawn_blocking(move || {
        let state = inspect(&path)?;
        let key = crate::keystore::session_key(account, &path, matches!(state, State::New | State::Legacy))?;
        prepare(&path, state, &key)?;
        Ok::<_, anyhow::Error>((path, key, guard))
    }).await??;
    open_pool(&path, key, guard, SqliteDatabaseConfig::default()).await
}

async fn open_pool(
    path: &Path,
    key: StoreKey,
    guard: Arc<File>,
    mut config: SqliteDatabaseConfig,
) -> Result<SqliteStore> {
    #[derive(QueryableByName)]
    struct CipherVersion {
        #[diesel(sql_type = diesel::sql_types::Text)]
        cipher_version: String,
    }

    config.synchronous = Synchronous::Full;
    let config = config.with_connection_init(move |conn| {
        // The pool holds the account lock until all SDK handles are gone.
        let _guard = &guard;
        let version = diesel::sql_query("PRAGMA cipher_version").get_result::<CipherVersion>(conn)?;
        if version.cipher_version.is_empty() {
            return Err(io::Error::other("SQLCipher is unavailable").into());
        }
        let sql = zeroize::Zeroizing::new(format!("PRAGMA key = \"{}\"", key.cipher_literal().as_str()));
        diesel::sql_query(sql.as_str()).execute(conn)
            .map_err(|_| io::Error::other("SQLCipher key initialization failed"))?;
        // The SDK sets busy_timeout only after this hook, so without it the
        // probe below fails at once whenever another pooled connection is
        // writing (a new connection is opened every so often).
        diesel::sql_query("PRAGMA busy_timeout = 30000").execute(conn)?;
        diesel::sql_query("SELECT count(*) FROM sqlite_master").execute(conn).map_err(|e| {
            // Only "not a database" means the key is wrong; anything else
            // (busy, I/O) is reported as it is. The text holds no key material.
            let text = e.to_string();
            if text.contains("not a database") {
                io::Error::other("session database key rejected")
            } else {
                io::Error::other(format!("session database not readable: {text}"))
            }
        })?;
        diesel::sql_query("PRAGMA temp_store = MEMORY").execute(conn)?;
        diesel::sql_query("PRAGMA secure_delete = ON").execute(conn)?;
        Ok(())
    });
    let path = path.to_str().context("non-UTF-8 session database path")?;
    let database = SqliteDatabase::open(path, config).await
        .map_err(|_| anyhow::anyhow!("could not initialize the encrypted protocol session database"))?;
    Ok(database.store(1))
}

#[derive(Clone, Copy)]
enum State {
    New,
    Legacy,
    Keyed,
}

fn inspect(path: &Path) -> Result<State> {
    let mut file = match File::open(path) {
        Ok(file) => file,
        Err(e) if e.kind() == io::ErrorKind::NotFound => {
            for extension in ["db-wal", "db-shm", "db-journal", "db.encrypted"] {
                ensure!(!path.with_extension(extension).try_exists()?, "session database is missing but recovery files are present");
            }
            return Ok(State::New);
        }
        Err(e) => return Err(e).context("open session database header"),
    };
    let mut header = [0; 16];
    match file.read_exact(&mut header) {
        Ok(()) if &header == SQLITE_HEADER => Ok(State::Legacy),
        Ok(()) => Ok(State::Keyed),
        // A crash can leave an empty file after SQLCipher opened it. This
        // branch requires its existing credential before SQLite can open it.
        Err(e) if e.kind() == io::ErrorKind::UnexpectedEof && file.metadata()?.len() == 0 => {
            for extension in ["db-wal", "db-journal", "db.encrypted"] {
                ensure!(!path.with_extension(extension).try_exists()?, "empty session database has recovery files");
            }
            Ok(State::Keyed)
        }
        Err(e) => Err(e).context("read session database header"),
    }
}

fn prepare(path: &Path, state: State, key: &StoreKey) -> Result<()> {
    let stage = path.with_extension("db.encrypted");
    match state {
        State::New => Ok(()),
        State::Legacy => {
            remove_stage(&stage)?;
            export_legacy(path, &stage, key)?;
            replace(&stage, path).context("install encrypted session database")
        }
        State::Keyed => {
            // Verify before cleaning up any migration evidence. Read-write
            // allows SQLite to recover a hot journal without changing the key.
            open_keyed(path, key, OpenFlags::SQLITE_OPEN_READ_WRITE)
                .map_err(|_| anyhow::anyhow!("the encrypted session is corrupt, locked or its key was rejected"))?;
            remove_stage(&stage)
        }
    }
}

fn remove_stage(path: &Path) -> Result<()> {
    for file in [path.to_path_buf(), path.with_extension("encrypted-journal"),
        path.with_extension("encrypted-wal"), path.with_extension("encrypted-shm")] {
        match fs::remove_file(file) {
            Ok(()) => (),
            Err(e) if e.kind() == io::ErrorKind::NotFound => (),
            Err(e) => return Err(e).context("clean up the interrupted session migration"),
        }
    }
    Ok(())
}

fn export_legacy(path: &Path, stage: &Path, key: &StoreKey) -> Result<()> {
    let source = Connection::open_with_flags(path, OpenFlags::SQLITE_OPEN_READ_WRITE)?;
    source.busy_timeout(std::time::Duration::from_secs(2))?;
    source.execute_batch("PRAGMA temp_store = MEMORY; PRAGMA synchronous = FULL;")?;
    let busy: i64 = source.query_row("PRAGMA wal_checkpoint(TRUNCATE)", [], |row| row.get(0))?;
    ensure!(busy == 0, "legacy session has an active WAL writer");
    let mode: String = source.query_row("PRAGMA journal_mode = DELETE", [], |r| r.get(0))?;
    ensure!(mode.eq_ignore_ascii_case("delete"), "legacy session is still in use");
    source.execute_batch("PRAGMA locking_mode = EXCLUSIVE; BEGIN EXCLUSIVE; COMMIT;")?;
    verify(&source)?;
    let version: i64 = source.pragma_query_value(None, "user_version", |r| r.get(0))?;
    let app_id: i64 = source.pragma_query_value(None, "application_id", |r| r.get(0))?;
    // ATTACH inherits the main connection's no-create flags. Reserve an empty
    // file ourselves so only the keyed attachment can initialize it.
    OpenOptions::new().write(true).create_new(true).open(stage)?;
    let stage_path = stage.to_str().context("non-UTF-8 session migration path")?;
    source.execute("ATTACH DATABASE ?1 AS encrypted KEY ?2", (stage_path, key.cipher_literal().as_str()))
        .map_err(|_| anyhow::anyhow!("could not create encrypted session migration file"))?;
    source.execute_batch("PRAGMA encrypted.synchronous = FULL;")?;
    source.query_row("SELECT sqlcipher_export('encrypted')", [], |_| Ok(()))
        .map_err(|_| anyhow::anyhow!("could not export the legacy session to SQLCipher"))?;
    source.pragma_update(Some("encrypted"), "user_version", version)?;
    source.pragma_update(Some("encrypted"), "application_id", app_id)?;
    source.execute_batch("DETACH DATABASE encrypted;")?;

    let target = open_keyed(stage, key, OpenFlags::SQLITE_OPEN_READ_ONLY)?;
    verify(&target)?;
    drop(target);
    // An unkeyed connection must be unable to read the exported schema.
    let unkeyed = Connection::open_with_flags(stage, OpenFlags::SQLITE_OPEN_READ_ONLY)?;
    ensure!(unkeyed.query_row("SELECT count(*) FROM sqlite_master", [], |_| Ok(())).is_err(),
        "migration output permits unkeyed access");
    drop(unkeyed);
    OpenOptions::new().write(true).open(stage)?.sync_all()?;
    Ok(())
}

fn verify(conn: &Connection) -> Result<()> {
    let check: String = conn.query_row("PRAGMA quick_check(1)", [], |r| r.get(0))?;
    ensure!(check == "ok", "session database integrity check failed");
    Ok(())
}

fn replace(from: &Path, to: &Path) -> io::Result<()> {
    use std::os::windows::ffi::OsStrExt;
    use windows_sys::Win32::Storage::FileSystem::{MOVEFILE_REPLACE_EXISTING, MOVEFILE_WRITE_THROUGH, MoveFileExW};

    let from: Vec<u16> = from.as_os_str().encode_wide().chain(Some(0)).collect();
    let to: Vec<u16> = to.as_os_str().encode_wide().chain(Some(0)).collect();
    // Both paths are files in the same directory, so replacement is a rename.
    let result = unsafe { MoveFileExW(from.as_ptr(), to.as_ptr(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) };
    if result == 0 { Err(io::Error::last_os_error()) } else { Ok(()) }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn key(byte: u8) -> StoreKey {
        StoreKey::from_bytes([byte; 32])
    }

    fn assert_encrypted(path: &Path, byte: u8) {
        let mut header = [0; 16];
        File::open(path).unwrap().read_exact(&mut header).unwrap();
        assert_ne!(&header, SQLITE_HEADER);
        let unkeyed = Connection::open_with_flags(path, OpenFlags::SQLITE_OPEN_READ_ONLY).unwrap();
        assert!(unkeyed.query_row("SELECT count(*) FROM sqlite_master", [], |_| Ok(())).is_err());
        assert!(open_keyed(path, &key(byte + 1), OpenFlags::SQLITE_OPEN_READ_ONLY).is_err());
        verify(&open_keyed(path, &key(byte), OpenFlags::SQLITE_OPEN_READ_ONLY).unwrap()).unwrap();
    }

    #[tokio::test]
    async fn sdk_keys_every_pool_connection_and_isolates_accounts() {
        let tmp = tempfile::tempdir().unwrap();
        let a = tmp.path().join("1");
        let b = tmp.path().join("2");
        for (dir, byte) in [(&a, 11), (&b, 12)] {
            fs::create_dir(dir).unwrap();
            let path = dir.join("session.db");
            let guard = lock(dir).unwrap();
            assert!(lock(dir).is_err());
            let mut config = SqliteDatabaseConfig::default().with_read_pool_size(2);
            config.pool_size = 2;
            let store = open_pool(&path, key(byte), guard, config).await.unwrap();
            let database = store.database();
            assert!(!database.device_exists(1).await.unwrap());
            database.provision_device(1).await.unwrap();
            assert!(database.device_exists(1).await.unwrap());
            assert!(lock(dir).is_err());
            assert_encrypted(&path, byte);
        }
        assert!(open_keyed(&a.join("session.db"), &key(12), OpenFlags::SQLITE_OPEN_READ_ONLY).is_err());
    }

    #[tokio::test]
    async fn migrates_pinned_sdk_device_without_reprovisioning() {
        let tmp = tempfile::tempdir().unwrap();
        let account = tmp.path().join("1");
        fs::create_dir(&account).unwrap();
        let path = account.join("session.db");
        {
            let legacy = SqliteStore::open(path.to_str().unwrap()).await.unwrap();
            legacy.database().provision_device(1).await.unwrap();
        }
        let guard = lock(&account).unwrap();
        assert!(matches!(inspect(&path).unwrap(), State::Legacy));
        prepare(&path, State::Legacy, &key(25)).unwrap();
        assert_encrypted(&path, 25);
        let store = open_pool(&path, key(25), guard, SqliteDatabaseConfig::default()).await.unwrap();
        assert!(store.database().device_exists(1).await.unwrap());
    }

    #[test]
    fn interrupted_migration_recovers_committed_legacy_wal_and_rejects_wrong_key() {
        let tmp = tempfile::tempdir().unwrap();
        let initial = tmp.path().join("initial.db");
        let source = Connection::open(&initial).unwrap();
        source.execute_batch("PRAGMA journal_mode = WAL; PRAGMA wal_autocheckpoint = 0;
            PRAGMA user_version = 17; PRAGMA application_id = 41;
            CREATE TABLE state (name TEXT PRIMARY KEY); INSERT INTO state VALUES ('synthetic');").unwrap();
        let path = tmp.path().join("session.db");
        fs::copy(&initial, &path).unwrap();
        fs::copy(initial.with_extension("db-wal"), path.with_extension("db-wal")).unwrap();
        fs::write(path.with_extension("db.encrypted"), b"interrupted ciphertext").unwrap();
        prepare(&path, inspect(&path).unwrap(), &key(31)).unwrap();
        assert_encrypted(&path, 31);
        assert!(!path.with_extension("db-wal").exists());
        let conn = open_keyed(&path, &key(31), OpenFlags::SQLITE_OPEN_READ_ONLY).unwrap();
        assert_eq!(conn.query_row("SELECT name FROM state", [], |r| r.get::<_, String>(0)).unwrap(), "synthetic");
        assert_eq!(conn.pragma_query_value(None, "user_version", |r| r.get::<_, i64>(0)).unwrap(), 17);
        assert_eq!(conn.pragma_query_value(None, "application_id", |r| r.get::<_, i64>(0)).unwrap(), 41);
        drop(conn);
        let before = fs::read(&path).unwrap();
        assert!(prepare(&path, inspect(&path).unwrap(), &key(32)).is_err());
        assert_eq!(before, fs::read(&path).unwrap());
    }

    #[test]
    fn failed_export_or_orphaned_stage_does_not_create_a_new_session() {
        let tmp = tempfile::tempdir().unwrap();
        let path = tmp.path().join("session.db");
        let stage = path.with_extension("db.encrypted");
        fs::write(&stage, b"orphaned migration").unwrap();
        assert!(inspect(&path).is_err());
        let corrupt = [SQLITE_HEADER.as_slice(), &[0; 512]].concat();
        fs::write(&path, &corrupt).unwrap();
        assert!(prepare(&path, inspect(&path).unwrap(), &key(49)).is_err());
        assert_eq!(fs::read(&path).unwrap(), corrupt);
    }
}
