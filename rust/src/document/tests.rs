//! Restart-recovery proofs for document edits: the SDK send queue is the
//! only durable owner, buffered RAM edits are never reported saved, and a
//! reopened editor uses a fresh actor for edits it authors itself.

use std::{
    collections::BTreeMap,
    path::{Path, PathBuf},
    process::{Child, Command, Stdio},
    str::FromStr,
    time::{Duration as StdDuration, Instant as StdInstant},
};

use automerge::{transaction::Transactable, ActorId, AutoCommit, ObjType, ROOT};
use base64::Engine as _;
use serde_json::Value;
use sha2::{Digest, Sha256};

use crate::document::engine::{DocumentEngine, IngestOutcome};
use crate::document_events::derive_actor;
use crate::document_send::{
    decode_changes, encoded_change_content, pack_changes, DocumentSend, QueueOutcome,
    SendState, ServerRoot,
};

const ROOM: &str = "!docs:localhost";
const ROOT_ID: &str = "$root:localhost";
const DOC_UUID: &str = "0123456789abcdef0123456789abcdef";
const ALICE: &str = "@alice:localhost";
const BOB: &str = "@bob:localhost";
const OLD_NONCE: &str = "33333333333333333333333333333333";
const NEW_NONCE: &str = "44444444444444444444444444444444";
const BOB_NONCE: &str = "22222222222222222222222222222222";
const MARKER_TEXT: &str = "pjdoc15-synthetic-marker-7c29";

fn actor(hex: &str) -> ActorId {
    ActorId::from_str(hex).expect("hex actor")
}

fn sha256_hex(bytes: &[u8]) -> String {
    Sha256::digest(bytes).iter().map(|byte| format!("{byte:02x}")).collect()
}

fn init_bytes(creator: &ActorId) -> Vec<u8> {
    let mut document = AutoCommit::new().with_actor(creator.clone());
    document.put_object(ROOT, "text", ObjType::Text).unwrap();
    let hash = document.commit().expect("init change");
    document.get_change_by_hash(&hash).expect("init bytes").raw_bytes().to_vec()
}

fn derived(sender: &str, nonce: &str) -> ActorId {
    derive_actor(ROOM, DOC_UUID, sender, nonce).expect("derived actor")
}

fn splice(engine: &mut DocumentEngine, text: &str) -> Vec<u8> {
    let index = engine.current_text().expect("text").encode_utf16().count();
    engine
        .splice_utf16(index, 0, text)
        .expect("splice")
        .expect("a change")
        .bytes
}

fn heads_text(engine: &DocumentEngine) -> (Vec<String>, String) {
    (
        engine.heads().expect("heads").iter().map(ToString::to_string).collect(),
        engine.current_text().expect("text"),
    )
}

#[test]
fn document_restart_reopens_cache_plus_pending_queue_with_fresh_actor_converges() {
    let creator = actor("aa");
    let init = init_bytes(&creator);
    let alice_old = derived(ALICE, OLD_NONCE);
    let alice_new = derived(ALICE, NEW_NONCE);
    assert_ne!(alice_old, alice_new);

    let mut writer = DocumentEngine::open(&init, &creator, alice_old.clone()).expect("open");
    let base = splice(&mut writer, "shared base");
    let offline = splice(&mut writer, " + offline edit");
    let pre_restart = heads_text(&writer);

    let root = ServerRoot::parse(ROOT_ID).expect("server root");
    let queued_content =
        encoded_change_content(&root, DOC_UUID, OLD_NONCE, &[offline.clone()]).expect("encode");
    let queued_bytes = serde_json::to_vec(&queued_content).expect("serialized queue payload");
    let queue: BTreeMap<String, Vec<u8>> =
        BTreeMap::from([("txn-offline-1".to_owned(), queued_bytes.clone())]);
    assert_eq!(queue.len(), 1);
    drop(writer);

    let mut reopened =
        DocumentEngine::open(&init, &creator, alice_new.clone()).expect("reopen");
    assert_eq!(reopened.local_actor(), &alice_new);
    assert!(matches!(
        reopened.ingest(&base, &derived(ALICE, OLD_NONCE)),
        IngestOutcome::Applied { .. }
    ));
    assert_eq!(reopened.current_text().expect("cache text"), "shared base");

    let stored: Value = serde_json::from_slice(&queue["txn-offline-1"]).expect("queue payload");
    let stored_changes: Vec<String> = stored["changes"]
        .as_array()
        .expect("changes")
        .iter()
        .map(|value| value.as_str().expect("base64").to_owned())
        .collect();
    let payload = decode_changes(&stored_changes).expect("decode queued payload");
    assert_eq!(payload, vec![offline.clone()]);
    assert_eq!(sha256_hex(&payload[0]), sha256_hex(&offline));
    for change in &payload {
        assert!(matches!(
            reopened.ingest(change, &alice_old),
            IngestOutcome::Applied { .. }
        ));
    }
    assert_eq!(reopened.pending_changes(), 0);
    assert_eq!(heads_text(&reopened), pre_restart);

    assert_eq!(reopened.ingest(&offline, &alice_old), IngestOutcome::Duplicate);
    assert_eq!(heads_text(&reopened), pre_restart);

    let fresh_edit = splice(&mut reopened, " reopened");
    let after_fresh = heads_text(&reopened);
    assert_eq!(after_fresh.1, "shared base + offline edit reopened");

    let bob_actor = derived(BOB, BOB_NONCE);
    let mut bob = DocumentEngine::open(&init, &creator, bob_actor.clone()).expect("bob open");
    assert!(matches!(
        bob.ingest(&fresh_edit, &alice_old),
        IngestOutcome::Rejected(_)
    ));
    assert!(matches!(
        bob.ingest(&base, &derived(ALICE, OLD_NONCE)),
        IngestOutcome::Applied { .. }
    ));
    assert!(matches!(
        bob.ingest(&fresh_edit, &alice_new),
        IngestOutcome::Unresolved { .. }
    ));
    assert_eq!(bob.pending_changes(), 1);
    assert!(matches!(
        bob.ingest(&offline, &derived(ALICE, OLD_NONCE)),
        IngestOutcome::Applied { .. }
    ));
    assert_eq!(bob.pending_changes(), 0);
    assert_eq!(heads_text(&bob), after_fresh);
}

#[test]
fn document_restart_buffered_only_edit_is_never_marked_saved() {
    let mut send = DocumentSend::default();
    send.set_root(ServerRoot::parse(ROOT_ID).expect("root"));
    let now = StdInstant::now();
    send.queue_change(b"buffered".to_vec(), now).expect("buffer");
    assert_eq!(send.buffered_count(), 1);
    assert_eq!(send.status(), None);
    assert_eq!(send.pending_count(), 0);

    let taken = send
        .take_ready(now + StdDuration::from_secs(2))
        .expect("flush")
        .expect("batch");
    assert_eq!(send.write_failed(taken), SendState::Failed);
    assert_eq!(send.unsaved_count(), 1);
    assert_eq!(send.status(), Some(SendState::Failed));
    assert_ne!(send.status(), Some(SendState::SavedLocally));
    assert_ne!(send.status(), Some(SendState::Shared));
    drop(send);

    let restarted = DocumentSend::default();
    assert_eq!(restarted.pending_count(), 0);
    assert_eq!(restarted.unsaved_count(), 0);
    assert_eq!(restarted.status(), None);
}

#[test]
fn document_restart_many_queued_batches_survive_once_with_same_hashes() {
    let creator = actor("aa");
    let init = init_bytes(&creator);
    let alice_old = derived(ALICE, OLD_NONCE);
    let alice_new = derived(ALICE, NEW_NONCE);

    let mut writer = DocumentEngine::open(&init, &creator, alice_old.clone()).expect("open");
    let mut changes = Vec::new();
    for n in 0..16 {
        changes.push(splice(&mut writer, &format!("{n:02};")));
    }
    let pre_restart = heads_text(&writer);
    let batches = pack_changes(&changes).expect("pack");
    assert_eq!(batches.len(), 2);
    assert!(batches.iter().all(|batch| batch.len() == 8));

    let root = ServerRoot::parse(ROOT_ID).expect("root");
    let mut queue: BTreeMap<String, Vec<u8>> = BTreeMap::new();
    let mut hashes: BTreeMap<String, String> = BTreeMap::new();
    for (n, batch) in batches.iter().enumerate() {
        let content =
            encoded_change_content(&root, DOC_UUID, OLD_NONCE, batch).expect("encode batch");
        let bytes = serde_json::to_vec(&content).expect("serialize batch");
        let txn = format!("txn-batch-{n}");
        hashes.insert(txn.clone(), sha256_hex(&bytes));
        queue.insert(txn, bytes);
    }
    assert_eq!(queue.len(), 2);
    drop(writer);

    let mut reopened =
        DocumentEngine::open(&init, &creator, alice_new).expect("reopen with fresh actor");
    for (txn, bytes) in &queue {
        assert_eq!(sha256_hex(bytes), hashes[txn]);
        let value: Value = serde_json::from_slice(bytes).expect("queued payload");
        let strings: Vec<String> = value["changes"]
            .as_array()
            .expect("changes")
            .iter()
            .map(|entry| entry.as_str().expect("base64").to_owned())
            .collect();
        for change in decode_changes(&strings).expect("decode") {
            assert!(matches!(
                reopened.ingest(&change, &alice_old),
                IngestOutcome::Applied { .. }
            ));
        }
    }
    assert_eq!(reopened.pending_changes(), 0);
    assert_eq!(heads_text(&reopened), pre_restart);

    for bytes in queue.values() {
        let value: Value = serde_json::from_slice(bytes).expect("queued payload");
        let strings: Vec<String> = value["changes"]
            .as_array()
            .expect("changes")
            .iter()
            .map(|entry| entry.as_str().expect("base64").to_owned())
            .collect();
        for change in decode_changes(&strings).expect("decode") {
            assert_eq!(reopened.ingest(&change, &alice_old), IngestOutcome::Duplicate);
        }
    }
    assert_eq!(heads_text(&reopened), pre_restart);
}

#[test]
fn document_restart_lost_history_is_incomplete_until_dependency_arrives() {
    let creator = actor("aa");
    let init = init_bytes(&creator);
    let alice = derived(ALICE, OLD_NONCE);
    let bob_actor = derived(BOB, BOB_NONCE);

    let mut writer = DocumentEngine::open(&init, &creator, alice.clone()).expect("open");
    let base = splice(&mut writer, "base");
    let next = splice(&mut writer, "+next");
    let complete = heads_text(&writer);

    let mut reader = DocumentEngine::open(&init, &creator, bob_actor).expect("reader");
    assert!(matches!(reader.ingest(&next, &alice), IngestOutcome::Unresolved { .. }));
    assert_eq!(reader.pending_changes(), 1);
    assert_eq!(reader.current_text().expect("partial text"), "");
    assert_ne!(reader.current_text().expect("partial text"), complete.1);
    assert_ne!(heads_text(&reader).0, complete.0);

    assert!(matches!(reader.ingest(&base, &alice), IngestOutcome::Applied { .. }));
    assert_eq!(reader.pending_changes(), 0);
    assert_eq!(heads_text(&reader), complete);
}

#[test]
fn document_restart_queue_boundaries_keep_one_transaction() {
    let mut send = DocumentSend::default();
    assert_eq!(send.admit("txn-1".to_owned()), SendState::SavedLocally);
    assert_eq!(send.status(), Some(SendState::SavedLocally));
    assert_eq!(send.update("txn-1", QueueOutcome::Retry), Some(SendState::Saving));
    assert_eq!(send.pending_count(), 1);
    assert_eq!(send.update("txn-1", QueueOutcome::Sent), Some(SendState::Shared));
    assert_eq!(send.update("txn-1", QueueOutcome::Sent), None);
    assert_eq!(send.pending_count(), 1);
    drop(send);

    let mut rediscovered = DocumentSend::default();
    assert_eq!(rediscovered.admit("txn-1".to_owned()), SendState::SavedLocally);
    assert_eq!(rediscovered.pending_count(), 1);
    assert_eq!(
        rediscovered.update("txn-1", QueueOutcome::Sent),
        Some(SendState::Shared)
    );
    assert_eq!(rediscovered.pending_count(), 1);

    let mut failed = DocumentSend::default();
    failed.admit("txn-2".to_owned());
    assert_eq!(failed.update("txn-2", QueueOutcome::Failed), Some(SendState::Failed));
    assert_eq!(failed.pending_count(), 1);
    assert_eq!(failed.update("txn-2", QueueOutcome::Retry), Some(SendState::Saving));
    failed.admit("txn-3".to_owned());
    assert_eq!(failed.pending_count(), 2);
}

mod crash {
    use super::*;
    use matrix_sdk::{
        cross_process_lock::CrossProcessLockConfig,
        ruma::{event_id, events::AnyMessageLikeEventContent, room_id, serde::Raw, RoomId},
        send_queue::{LocalEcho, LocalEchoContent, RoomSendQueueUpdate},
        test_utils::{client::MockClientBuilder, mocks::MatrixMockServer},
        Client, Room,
    };

    const KEY: [u8; 32] = [0x5C; 32];
    const OWNER: usize = 42_015;
    const ENV_MODE: &str = "LIGHTNING_DOC15_CRASH_CHILD";
    const ENV_SERVER: &str = "LIGHTNING_DOC15_CRASH_SERVER";
    const ENV_STORE: &str = "LIGHTNING_DOC15_CRASH_STORE";
    const ENV_ROOM: &str = "LIGHTNING_DOC15_CRASH_ROOM";
    const ENV_MARKER: &str = "LIGHTNING_DOC15_CRASH_MARKER";

    struct Fixture {
        root: PathBuf,
        store: PathBuf,
    }

    impl Fixture {
        fn new(tag: &str) -> Self {
            let root = std::env::temp_dir()
                .join(format!("lightning-doc15-crash-{tag}-{}", std::process::id()));
            let _ = std::fs::remove_dir_all(&root);
            let store = root.join("sdk-store");
            std::fs::create_dir_all(&store).expect("crash fixture store dir");
            Self { root, store }
        }

        fn marker(&self) -> PathBuf {
            self.root.join("marker")
        }
    }

    impl Drop for Fixture {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.root);
        }
    }

    struct CrashChild(Child);

    impl Drop for CrashChild {
        fn drop(&mut self) {
            let _ = self.0.kill();
            let _ = self.0.wait();
        }
    }

    impl CrashChild {
        fn kill(&mut self) {
            assert!(
                self.0.try_wait().expect("child status").is_none(),
                "the crash child exited before it could be killed"
            );
            self.0.kill().expect("kill the crash child");
            let status = self.0.wait().expect("reap the crash child");
            assert!(!status.success(), "the killed child exited successfully");
        }
    }

    fn child_mode() -> Option<String> {
        std::env::var(ENV_MODE).ok()
    }

    async fn open(server_url: &str, store: &Path) -> Client {
        crate::mediastore::set_key(OWNER, store, Some(crate::mediastore::KeyBytes(KEY)), true);
        let (config, probe) = crate::mediastore::open_account_stores_with(
            store,
            CrossProcessLockConfig::SingleProcess,
            false,
        )
        .await
        .expect("the crash test store opens");
        drop(probe);
        MockClientBuilder::new(Some(server_url))
            .on_builder(move |builder| builder.store_config(config))
            .build()
            .await
    }

    async fn seed(server: &MatrixMockServer, server_url: &str, store: &Path, rid: &RoomId) {
        let client = open(server_url, store).await;
        server.sync_joined_room(&client, rid).await;
        server.mock_room_state_encryption().plain().mount().await;
        drop(client);
        tokio::time::sleep(StdDuration::from_millis(100)).await;
    }

    async fn restarted(server_url: &str, store: &Path) -> Client {
        let client = open(server_url, store).await;
        client.send_queue().set_enabled(false).await;
        client
    }

    fn spawn(
        mode: &str,
        test_name: &str,
        server_url: &str,
        store: &Path,
        rid: &RoomId,
        marker: &Path,
        log_root: &Path,
    ) -> CrashChild {
        let exact = format!(
            "{}::{test_name}",
            module_path!().split_once("::").expect("crate path").1
        );
        let log = std::fs::File::create(log_root.join("child.log")).expect("child log");
        CrashChild(
            Command::new(std::env::current_exe().expect("test binary"))
                .args(["--exact", exact.as_str(), "--test-threads=1"])
                .env(ENV_MODE, mode)
                .env(ENV_SERVER, server_url)
                .env(ENV_STORE, store)
                .env(ENV_ROOM, rid.as_str())
                .env(ENV_MARKER, marker)
                .stdout(Stdio::from(log.try_clone().expect("child log")))
                .stderr(Stdio::from(log))
                .spawn()
                .expect("the crash child starts"),
        )
    }

    async fn await_marker(marker: &Path, root: &Path) -> String {
        let deadline = StdInstant::now() + StdDuration::from_secs(60);
        loop {
            if let Ok(text) = std::fs::read_to_string(marker) {
                let text = text.trim();
                if !text.is_empty() {
                    return text.to_owned();
                }
            }
            if StdInstant::now() >= deadline {
                let log = std::fs::read_to_string(root.join("child.log")).unwrap_or_default();
                panic!("the crash child never reported readiness; child log: {log}");
            }
            tokio::time::sleep(StdDuration::from_millis(20)).await;
        }
    }

    async fn send_paths(server: &MatrixMockServer) -> Vec<String> {
        server
            .server()
            .received_requests()
            .await
            .unwrap_or_default()
            .into_iter()
            .map(|request| request.url.path().to_owned())
            .filter(|path| path.contains("/send/"))
            .collect()
    }

    fn send_path_has_transaction(path: &str, transaction: &str) -> bool {
        path.rsplit('/').next() == Some(transaction)
    }

    async fn await_send_request(server: &MatrixMockServer) -> Vec<String> {
        let deadline = StdInstant::now() + StdDuration::from_secs(30);
        loop {
            let paths = send_paths(server).await;
            if !paths.is_empty() {
                return paths;
            }
            assert!(StdInstant::now() < deadline, "the child never started its send");
            tokio::time::sleep(StdDuration::from_millis(30)).await;
        }
    }

    fn crash_document() -> (Vec<u8>, ActorId, ActorId, Vec<u8>) {
        let creator = actor("aa");
        let init = init_bytes(&creator);
        let alice = derived(ALICE, OLD_NONCE);
        let mut writer = DocumentEngine::open(&init, &creator, alice.clone()).expect("open");
        let change = splice(&mut writer, MARKER_TEXT);
        (init, creator, alice, change)
    }

    fn reconstruct(init: &[u8], creator: &ActorId, change: &[u8], author: &ActorId) -> DocumentEngine {
        let fresh = derived(ALICE, NEW_NONCE);
        let mut engine = DocumentEngine::open(init, creator, fresh).expect("reopen");
        assert!(matches!(
            engine.ingest(change, author),
            IngestOutcome::Applied { .. }
        ));
        assert_eq!(engine.pending_changes(), 0);
        engine
    }

    async fn queue_document(room: &Room, change: &[u8]) -> String {
        let root = ServerRoot::parse(ROOT_ID).expect("root");
        let content =
            encoded_change_content(&root, DOC_UUID, OLD_NONCE, &[change.to_vec()]).expect("encode");
        let raw: Raw<AnyMessageLikeEventContent> =
            Raw::from_json(serde_json::value::to_raw_value(&content).expect("raw content"));
        room.send_queue()
            .send_raw(raw, "org.lightning.document.change".to_owned())
            .await
            .expect("queue the document change")
            .transaction_id()
            .to_string()
    }

    fn marker_change(marker: &str) -> Vec<u8> {
        let b64 = marker.split_whitespace().last().expect("marker change");
        base64::engine::general_purpose::STANDARD.decode(b64).expect("marker change bytes")
    }

    async fn run_child(mode: &str) {
        let url = std::env::var(ENV_SERVER).expect("server url");
        let store =
            PathBuf::from(std::env::var(ENV_STORE).expect("store path"));
        let rid = RoomId::parse(std::env::var(ENV_ROOM).expect("room id")).expect("room id");
        let marker = PathBuf::from(std::env::var(ENV_MARKER).expect("marker path"));
        let client = open(&url, &store).await;
        client.send_queue().set_enabled(false).await;
        let room = client.get_room(&rid).expect("the seeded room is loaded");
        let (_init, _creator, _alice, change) = crash_document();
        let encoded = base64::engine::general_purpose::STANDARD.encode(&change);
        match mode {
            "buffered" => {
                let mut send = DocumentSend::default();
                send.set_root(ServerRoot::parse(ROOT_ID).expect("root"));
                send.queue_change(change.clone(), StdInstant::now()).expect("buffer");
                assert_eq!(send.buffered_count(), 1);
                assert_eq!(send.status(), None);
                assert_eq!(send.pending_count(), 0);
                std::fs::write(&marker, b"buffered").expect("marker");
            }
            "queued" => {
                let txn = queue_document(&room, &change).await;
                std::fs::write(&marker, format!("{txn} {encoded}")).expect("marker");
            }
            "in_flight" => {
                let txn = queue_document(&room, &change).await;
                std::fs::write(&marker, format!("{txn} {encoded}")).expect("marker");
                tokio::time::sleep(StdDuration::from_millis(300)).await;
                client.send_queue().set_enabled(true).await;
            }
            "sent" => {
                let (_echoes, mut updates) =
                    room.send_queue().subscribe().await.expect("queue subscription");
                let txn = queue_document(&room, &change).await;
                client.send_queue().set_enabled(true).await;
                let deadline = StdInstant::now() + StdDuration::from_secs(20);
                loop {
                    let update = tokio::time::timeout_at(
                        tokio::time::Instant::now() + StdDuration::from_secs(20),
                        updates.recv(),
                    )
                    .await
                    .expect("the queued document change was never acknowledged")
                    .expect("the queue update channel closed");
                    if let RoomSendQueueUpdate::SentEvent { transaction_id, event_id } = update {
                        if transaction_id.as_str() == txn.as_str() {
                            assert!(StdInstant::now() < deadline);
                            std::fs::write(
                                &marker,
                                format!("{txn} {} {encoded}", event_id.as_str()),
                            )
                            .expect("marker");
                            break;
                        }
                    }
                }
            }
            other => panic!("unknown crash child mode {other}"),
        }
        loop {
            tokio::time::sleep(StdDuration::from_secs(60)).await;
        }
    }

    fn scan_for_marker(root: &Path, needle: &[u8]) -> Vec<PathBuf> {
        let mut hits = Vec::new();
        let mut stack = vec![root.to_path_buf()];
        while let Some(dir) = stack.pop() {
            let Ok(entries) = std::fs::read_dir(&dir) else { continue };
            for entry in entries.flatten() {
                let path = entry.path();
                if path.is_dir() {
                    stack.push(path);
                } else if let Ok(bytes) = std::fs::read(&path) {
                    if bytes.windows(needle.len()).any(|window| window == needle) {
                        hits.push(path);
                    }
                }
            }
        }
        hits
    }

    fn assert_marker_confined(fixture: &Fixture) {
        let log = std::fs::read_to_string(fixture.root.join("child.log")).unwrap_or_default();
        assert!(!log.contains(MARKER_TEXT), "the marker text reached the child log");
        let control = fixture.marker();
        let log_path = fixture.root.join("child.log");
        for hit in scan_for_marker(&fixture.root, MARKER_TEXT.as_bytes()) {
            if hit == control || hit == log_path {
                continue;
            }
            assert!(
                hit.starts_with(&fixture.store),
                "marker text escaped the SDK store into {}",
                hit.display()
            );
        }
    }

    fn queued_change(echoes: &[LocalEcho], txn: &str) -> Vec<u8> {
        let echo = echoes
            .iter()
            .find(|echo| echo.transaction_id.as_str() == txn)
            .expect("the queued echo survived the restart");
        let LocalEchoContent::Event { serialized_event, .. } = &echo.content else {
            panic!("the queued echo is not an event");
        };
        let (raw, event_type) = serialized_event.clone().into_raw();
        assert_eq!(event_type, "org.lightning.document.change");
        let value: Value = serde_json::from_str(raw.json().get()).expect("queued content");
        let strings: Vec<String> = value["changes"]
            .as_array()
            .expect("changes")
            .iter()
            .map(|entry| entry.as_str().expect("base64").to_owned())
            .collect();
        let decoded = decode_changes(&strings).expect("decode queued payload");
        assert_eq!(decoded.len(), 1);
        decoded.into_iter().next().expect("one change")
    }

    async fn echoes_for(client: &Client, rid: &RoomId) -> Vec<LocalEcho> {
        let echoes = client.send_queue().local_echoes().await.expect("local echoes");
        echoes
            .into_iter()
            .find(|(room, _)| room.as_str() == rid.as_str())
            .map(|(_, list)| list)
            .unwrap_or_default()
    }

    #[tokio::test(flavor = "multi_thread")]
    async fn document_restart_crash_before_admission_leaves_no_queued_job() {
        if let Some(mode) = child_mode() {
            return run_child(&mode).await;
        }
        let server = MatrixMockServer::new().await;
        let fixture = Fixture::new("buffered");
        let rid = room_id!("!doc15-buffered:localhost");
        seed(&server, &server.uri(), &fixture.store, rid).await;
        let marker = fixture.marker();
        let mut child = spawn(
            "buffered",
            "document_restart_crash_before_admission_leaves_no_queued_job",
            &server.uri(),
            &fixture.store,
            rid,
            &marker,
            &fixture.root,
        );
        assert_eq!(await_marker(&marker, &fixture.root).await, "buffered");
        child.kill();

        let hits = scan_for_marker(&fixture.root, MARKER_TEXT.as_bytes());
        let hits: Vec<PathBuf> = hits
            .into_iter()
            .filter(|hit| hit != &marker && *hit != fixture.root.join("child.log"))
            .collect();
        assert!(hits.is_empty(), "a buffered-only edit was persisted to {hits:?}");
        assert!(send_paths(&server).await.is_empty());

        let client = restarted(&server.uri(), &fixture.store).await;
        assert!(echoes_for(&client, rid).await.is_empty());
        assert!(client
            .state_store()
            .load_rooms_with_unsent_requests()
            .await
            .expect("read the recovered queue")
            .is_empty());
    }

    #[tokio::test(flavor = "multi_thread")]
    async fn document_restart_crash_after_admission_keeps_exact_queued_payload() {
        if let Some(mode) = child_mode() {
            return run_child(&mode).await;
        }
        let server = MatrixMockServer::new().await;
        let fixture = Fixture::new("queued");
        let rid = room_id!("!doc15-queued:localhost");
        seed(&server, &server.uri(), &fixture.store, rid).await;
        let marker = fixture.marker();
        let mut child = spawn(
            "queued",
            "document_restart_crash_after_admission_keeps_exact_queued_payload",
            &server.uri(),
            &fixture.store,
            rid,
            &marker,
            &fixture.root,
        );
        let marker = await_marker(&marker, &fixture.root).await;
        let txn = marker.split_whitespace().next().expect("txn").to_owned();
        let expected = marker_change(&marker);
        child.kill();

        assert!(send_paths(&server).await.is_empty(), "a disabled queue reached the server");
        let client = restarted(&server.uri(), &fixture.store).await;
        let echoes = echoes_for(&client, rid).await;
        assert_eq!(echoes.len(), 1, "the admitted job disappeared or duplicated");
        let recovered = queued_change(&echoes, &txn);
        assert_eq!(recovered, expected);
        assert_eq!(sha256_hex(&recovered), sha256_hex(&expected));

        let (init, creator, alice, _change) = crash_document();
        let engine = reconstruct(&init, &creator, &recovered, &alice);
        assert_eq!(engine.current_text().expect("text"), MARKER_TEXT);
        assert_marker_confined(&fixture);
        drop(client);
    }

    #[tokio::test(flavor = "multi_thread")]
    async fn document_restart_crash_in_flight_keeps_same_transaction() {
        if let Some(mode) = child_mode() {
            return run_child(&mode).await;
        }
        let server = MatrixMockServer::new().await;
        let fixture = Fixture::new("in-flight");
        let rid = room_id!("!doc15-inflight:localhost");
        seed(&server, &server.uri(), &fixture.store, rid).await;
        let delay = server
            .mock_room_send()
            .ok_with_delay(event_id!("$inflightdoc15"), StdDuration::from_secs(30))
            .mount_as_scoped()
            .await;
        let marker = fixture.marker();
        let mut child = spawn(
            "in_flight",
            "document_restart_crash_in_flight_keeps_same_transaction",
            &server.uri(),
            &fixture.store,
            rid,
            &marker,
            &fixture.root,
        );
        let marker = await_marker(&marker, &fixture.root).await;
        let txn = marker.split_whitespace().next().expect("txn").to_owned();
        let expected = marker_change(&marker);
        let paths = await_send_request(&server).await;
        assert!(
            paths.iter().all(|path| send_path_has_transaction(path, &txn)),
            "the in-flight request used another transaction id: {paths:?}"
        );
        child.kill();
        drop(delay);

        let client = restarted(&server.uri(), &fixture.store).await;
        let echoes = echoes_for(&client, rid).await;
        assert_eq!(echoes.len(), 1, "the in-flight job disappeared or duplicated");
        assert_eq!(queued_change(&echoes, &txn), expected);
        assert_eq!(send_paths(&server).await.len(), 1, "reading the queue resent the request");
        assert_marker_confined(&fixture);
        drop(client);
    }

    #[tokio::test(flavor = "multi_thread")]
    async fn document_restart_crash_after_acknowledgement_reopens_from_sent_history() {
        if let Some(mode) = child_mode() {
            return run_child(&mode).await;
        }
        let server = MatrixMockServer::new().await;
        server.mock_room_send().ok(event_id!("$sentdoc15")).mount().await;
        let fixture = Fixture::new("sent");
        let rid = room_id!("!doc15-sent:localhost");
        seed(&server, &server.uri(), &fixture.store, rid).await;
        let marker = fixture.marker();
        let mut child = spawn(
            "sent",
            "document_restart_crash_after_acknowledgement_reopens_from_sent_history",
            &server.uri(),
            &fixture.store,
            rid,
            &marker,
            &fixture.root,
        );
        let marker = await_marker(&marker, &fixture.root).await;
        let mut fields = marker.split_whitespace();
        let txn = fields.next().expect("txn").to_owned();
        assert_eq!(fields.next(), Some("$sentdoc15"));
        let expected = marker_change(&marker);
        child.kill();

        let paths = send_paths(&server).await;
        assert_eq!(paths.len(), 1);
        assert!(send_path_has_transaction(&paths[0], &txn));

        let client = restarted(&server.uri(), &fixture.store).await;
        assert!(echoes_for(&client, rid).await.is_empty(), "the sent job was re-queued");
        assert!(client
            .state_store()
            .load_rooms_with_unsent_requests()
            .await
            .expect("read the recovered queue")
            .is_empty());

        let (init, creator, alice, _change) = crash_document();
        let mut engine = reconstruct(&init, &creator, &expected, &alice);
        assert_eq!(engine.current_text().expect("text"), MARKER_TEXT);
        assert_eq!(engine.ingest(&expected, &alice), IngestOutcome::Duplicate);
        assert_marker_confined(&fixture);
        drop(client);
    }
}
