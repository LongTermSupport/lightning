//! Opens stores at their 0.18 on-disk versions with the 0.20 SDK. The state
//! and crypto stores migrate forward with their rows intact; the event cache
//! is deliberately emptied by upstream migrations because it is only a cache.

use std::fs;
use std::path::{Path, PathBuf};

use matrix_sdk::{SqliteCryptoStore, SqliteEventCacheStore, SqliteStateStore};
use matrix_sdk_base::crypto::store::CryptoStore;
use matrix_sdk_base::store::StateStore;
use rusqlite::params;

fn store_dir(tag: &str) -> PathBuf {
    let dir = std::env::temp_dir()
        .join(format!("lightning-sdk-migration-{tag}-{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    dir
}

fn db(dir: &Path, name: &str) -> PathBuf {
    dir.join(name)
}

fn stored_version(path: &Path) -> u8 {
    let connection = rusqlite::Connection::open(path).unwrap();
    let version: Vec<u8> = connection
        .query_row("SELECT value FROM kv WHERE key = 'version'", [], |row| row.get(0))
        .unwrap();
    version[0]
}

#[tokio::test]
async fn an_0_18_state_store_keeps_its_custom_values() {
    let dir = store_dir("state");
    let path = db(&dir, "matrix-sdk-state.sqlite3");
    {
        let connection = rusqlite::Connection::open(&path).unwrap();
        connection
            .execute_batch(
                "CREATE TABLE kv (key TEXT PRIMARY KEY NOT NULL, value BLOB NOT NULL);
                 CREATE TABLE kv_blob (key BLOB PRIMARY KEY NOT NULL, value BLOB NOT NULL);
                 INSERT INTO kv (key, value) VALUES ('version', x'0d');",
            )
            .unwrap();
        connection
            .execute(
                "INSERT INTO kv_blob (key, value) VALUES (?1, ?2)",
                params![b"custom:sentinel".as_slice(), b"keep".as_slice()],
            )
            .unwrap();
    }

    let store = SqliteStateStore::open(&dir, None).await.expect("state store opens");
    assert_eq!(
        store.get_custom_value(b"sentinel").await.unwrap(),
        Some(b"keep".to_vec()),
        "a state value written by 0.18 was lost",
    );
    store.close().await.unwrap();
    drop(store);

    assert_eq!(stored_version(&path), 15, "the state schema did not reach 0.20");
    let connection = rusqlite::Connection::open(&path).unwrap();
    let kept: Vec<u8> = connection
        .query_row(
            "SELECT value FROM kv_blob WHERE key = ?1",
            params![b"custom:sentinel".as_slice()],
            |row| row.get(0),
        )
        .unwrap();
    assert_eq!(kept.as_slice(), b"keep");
    drop(connection);
    let _ = fs::remove_dir_all(&dir);
}

#[tokio::test]
async fn an_0_18_crypto_store_keeps_its_pending_key_requests() {
    let dir = store_dir("crypto");
    let path = db(&dir, "matrix-sdk-crypto.sqlite3");
    {
        let connection = rusqlite::Connection::open(&path).unwrap();
        connection
            .execute_batch(
                "CREATE TABLE kv (key TEXT PRIMARY KEY NOT NULL, value BLOB NOT NULL);
                 INSERT INTO kv (key, value) VALUES ('version', x'0f');
                 CREATE TABLE secrets (secret_name BLOB NOT NULL, secret BLOB NOT NULL);
                 CREATE TABLE key_requests (
                     request_id BLOB PRIMARY KEY NOT NULL,
                     sent_out BOOLEAN NOT NULL,
                     data BLOB NOT NULL
                 );
",
            )
            .unwrap();
        connection
            .execute(
                "INSERT INTO key_requests (request_id, sent_out, data)
                 VALUES (?1, 0, ?2)",
                params![b"request".as_slice(), b"payload".as_slice()],
            )
            .unwrap();
    }

    let store = SqliteCryptoStore::open(&dir, None).await.expect("crypto store opens");
    store.close().await.unwrap();
    drop(store);

    assert_eq!(stored_version(&path), 19, "the crypto schema did not reach 0.20");
    let connection = rusqlite::Connection::open(&path).unwrap();
    let requests: u32 = connection
        .query_row(
            "SELECT count(*) FROM key_requests WHERE request_id = ?1",
            params![b"request".as_slice()],
            |row| row.get(0),
        )
        .unwrap();
    assert_eq!(requests, 1, "a 0.18 key request was lost");
    let has_info = connection
        .prepare("PRAGMA table_info(key_requests)")
        .unwrap()
        .query_map([], |row| row.get::<_, String>(1))
        .unwrap()
        .any(|name| matches!(name, Ok(name) if name == "info"));
    assert!(has_info, "the gossip request migration did not run");
    drop(connection);
    let _ = fs::remove_dir_all(&dir);
}

#[tokio::test]
async fn an_0_18_event_cache_store_opens_after_the_upstream_reset() {
    let dir = store_dir("event-cache");
    let path = db(&dir, "matrix-sdk-event-cache.sqlite3");
    {
        let connection = rusqlite::Connection::open(&path).unwrap();
        connection
            .execute_batch(
                "CREATE TABLE kv (key TEXT PRIMARY KEY NOT NULL, value BLOB NOT NULL);
                 CREATE TABLE linked_chunks (
                     linked_chunk_id BLOB NOT NULL, id INTEGER NOT NULL,
                     previous INTEGER, next INTEGER,
                     type TEXT CHECK(type IN ('E', 'G')) NOT NULL,
                     PRIMARY KEY (linked_chunk_id, id)
                 ) WITHOUT ROWID;
                 CREATE TABLE event_chunks (
                     linked_chunk_id BLOB NOT NULL, chunk_id INTEGER NOT NULL,
                     event_id BLOB NOT NULL, position INTEGER NOT NULL,
                     PRIMARY KEY (linked_chunk_id, chunk_id, position),
                     FOREIGN KEY (linked_chunk_id, chunk_id)
                         REFERENCES linked_chunks(linked_chunk_id, id) ON DELETE CASCADE
                 ) WITHOUT ROWID;
                 CREATE INDEX event_chunks_event_id_idx ON event_chunks (event_id);
                 CREATE TABLE gap_chunks (
                     linked_chunk_id BLOB NOT NULL, chunk_id INTEGER NOT NULL,
                     prev_token BLOB NOT NULL,
                     PRIMARY KEY (linked_chunk_id, chunk_id),
                     FOREIGN KEY (linked_chunk_id, chunk_id)
                         REFERENCES linked_chunks(linked_chunk_id, id) ON DELETE CASCADE
                 ) WITHOUT ROWID;
                 CREATE TABLE events (
                     room_id BLOB NOT NULL, event_id BLOB NOT NULL,
                     event_type BLOB NOT NULL, session_id BLOB,
                     content BLOB NOT NULL, relates_to BLOB, rel_type BLOB,
                     PRIMARY KEY (event_id)
                 ) WITHOUT ROWID;
                 CREATE INDEX relates_to_idx ON events (room_id, relates_to);
                 CREATE INDEX relates_to_rel_type_idx
                     ON events (room_id, relates_to, rel_type);
                 CREATE INDEX event_type_index
                     ON events (room_id, event_type, session_id);
                 CREATE TABLE lease_locks (
                     key TEXT PRIMARY KEY NOT NULL,
                     holder TEXT NOT NULL,
                     expiration REAL NOT NULL
                 );
                 INSERT INTO events
                     (room_id, event_id, event_type, content)
                     VALUES (x'726f6f6d', x'6576656e74', x'6d2e726f6f6d2e6d657373616765', x'7b7d');
                 INSERT INTO lease_locks VALUES ('sentinel', 'holder', 0);
                 INSERT INTO kv (key, value) VALUES ('version', x'0e');",
            )
            .unwrap();
    }

    let store = SqliteEventCacheStore::open(&dir, None)
        .await
        .expect("event cache store opens");
    store.close().await.unwrap();
    drop(store);

    assert_eq!(stored_version(&path), 20, "the event cache schema did not reach 0.20");
    let connection = rusqlite::Connection::open(&path).unwrap();
    let events: u32 = connection
        .query_row("SELECT count(*) FROM events", [], |row| row.get(0))
        .unwrap();
    assert_eq!(events, 0, "0.20's event cache reset did not run");
    let locks: u32 = connection
        .query_row("SELECT count(*) FROM lease_locks", [], |row| row.get(0))
        .unwrap();
    assert_eq!(locks, 1, "a cache-only migration dropped an unrelated lock row");
    drop(connection);
    let _ = fs::remove_dir_all(&dir);
}
