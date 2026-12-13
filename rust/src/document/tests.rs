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

use crate::document::engine::{
    DocumentEngine, EngineState, IngestOutcome, LimitKind, Limits, RejectReason,
};
use crate::document::versions::{SaveOutcome, VersionRegistry, VersionRefusal};
use crate::document_events::derive_actor;
use crate::document_send::{
    decode_changes, encoded_change_content, pack_changes, ServerRoot,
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

struct Lcg(u64);

impl Lcg {
    fn next(&mut self) -> u64 {
        let mut value = self.0;
        value ^= value << 13;
        value ^= value >> 7;
        value ^= value << 17;
        self.0 = value;
        value
    }

    fn pick(&mut self, limit: u64) -> u64 {
        if limit == 0 {
            0
        } else {
            self.next() % limit
        }
    }
}

fn shuffled<T: Clone>(items: &[T], seed: u64) -> Vec<T> {
    let mut order: Vec<T> = items.to_vec();
    let mut lcg = Lcg(seed);
    for index in (1..order.len()).rev() {
        order.swap(index, lcg.pick((index + 1) as u64) as usize);
    }
    order
}

fn fresh_nonce(counter: u64) -> String {
    format!("{counter:032x}")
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
fn document_restart_engine_replay_pending_bytes_with_fresh_actor_converges() {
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
fn document_restart_engine_replay_many_batches_survive_once_with_same_hashes() {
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

fn open_with(
    init: &[u8],
    creator: &ActorId,
    local: &ActorId,
    limits: Limits,
) -> DocumentEngine {
    DocumentEngine::open_with_limits(init, creator, local.clone(), limits).expect("open")
}

fn chain_changes(count: usize, piece: &str, limits: Limits) -> (Vec<u8>, Vec<Vec<u8>>) {
    let creator = actor("aa");
    let init = init_bytes(&creator);
    let author = derived(ALICE, OLD_NONCE);
    let mut writer = open_with(&init, &creator, &author, limits);
    let changes = (0..count).map(|_| splice(&mut writer, piece)).collect();
    (init, changes)
}

#[test]
fn document_default_limits_match_the_reviewed_budgets() {
    let limits = Limits::default();
    assert_eq!(limits.max_rendered_utf8, 64 * 1024);
    assert_eq!(limits.max_change_bytes, 4 * 1024 * 1024);
    assert_eq!(limits.max_changes, 20_000);
    assert_eq!(limits.max_actors, 512);
    assert_eq!(limits.max_heads, 256);
    assert_eq!(limits.max_unresolved_changes, 256);
    assert_eq!(limits.max_unresolved_bytes, 1024 * 1024);
}

#[test]
fn document_rendered_text_at_cap_accepted_over_cap_rejected_unchanged() {
    let creator = actor("aa");
    let init = init_bytes(&creator);
    let author = derived(ALICE, OLD_NONCE);
    let big = Limits {
        max_rendered_utf8: 1024 * 1024,
        ..Limits::default()
    };
    let mut writer = open_with(&init, &creator, &author, big);
    let at_cap = splice(&mut writer, &"a".repeat(64 * 1024));
    let over_cap = splice(&mut writer, "a");

    let mut reader = DocumentEngine::open(&init, &creator, derived(BOB, BOB_NONCE))
        .expect("reader with default limits");
    let started = StdInstant::now();
    assert!(matches!(
        reader.ingest(&at_cap, &author),
        IngestOutcome::Applied { .. }
    ));
    let elapsed = started.elapsed();
    eprintln!("pjdoc17 rendered-at-cap ingest: {elapsed:?}");
    assert!(elapsed < StdDuration::from_secs(10), "64 KiB ingest took {elapsed:?}");
    assert_eq!(reader.current_text().expect("text").len(), 64 * 1024);
    let heads_before = reader.heads().expect("heads");

    assert_eq!(
        reader.ingest(&over_cap, &author),
        IngestOutcome::Rejected(RejectReason::LimitExceeded(LimitKind::RenderedText))
    );
    assert_eq!(reader.current_text().expect("text").len(), 64 * 1024);
    assert_eq!(reader.heads().expect("heads"), heads_before);

    let end = reader.current_text().expect("text").encode_utf16().count();
    assert_eq!(
        reader.splice_utf16(end, 0, "a"),
        Err(RejectReason::LimitExceeded(LimitKind::RenderedText))
    );
    assert_eq!(reader.current_text().expect("text").len(), 64 * 1024);
}

#[test]
fn document_actors_at_cap_accepted_next_actor_rejected_unchanged() {
    let creator = actor("aa");
    let init = init_bytes(&creator);
    let mut changes: Vec<(ActorId, Vec<u8>)> = Vec::new();
    for index in 0..=512usize {
        let author = derived(&format!("@user{index}:localhost"), OLD_NONCE);
        let mut writer = open_with(
            &init,
            &creator,
            &author,
            Limits {
                max_actors: 4096,
                ..Limits::default()
            },
        );
        for (prev_actor, prev_change) in &changes {
            assert!(matches!(
                writer.ingest(prev_change, prev_actor),
                IngestOutcome::Applied { .. }
            ));
        }
        changes.push((author.clone(), splice(&mut writer, "x")));
    }

    // The init actor occupies the first of the 512 actor slots, so 511 new
    // actors fit under the default cap and the next one is refused.
    let mut reader =
        DocumentEngine::open(&init, &creator, derived(BOB, BOB_NONCE)).expect("reader");
    let started = StdInstant::now();
    for (author, change) in &changes[..511] {
        assert!(
            matches!(reader.ingest(change, author), IngestOutcome::Applied { .. }),
            "actor change at or under the cap was refused"
        );
    }
    let elapsed = started.elapsed();
    eprintln!("pjdoc17 actors-at-cap ingest: {elapsed:?}");
    assert!(elapsed < StdDuration::from_secs(10), "511 actor ingests took {elapsed:?}");
    assert_eq!(reader.current_text().expect("text").len(), 511);

    let (extra_author, extra_change) = &changes[511];
    assert_eq!(
        reader.ingest(extra_change, extra_author),
        IngestOutcome::Rejected(RejectReason::LimitExceeded(LimitKind::Actors))
    );
    assert_eq!(reader.current_text().expect("text").len(), 511);
    assert_eq!(reader.heads().expect("heads").len(), 1);
}

#[test]
fn document_heads_at_cap_accepted_next_head_rejected_unchanged() {
    let creator = actor("aa");
    let init = init_bytes(&creator);
    let mut changes: Vec<(ActorId, Vec<u8>)> = Vec::new();
    for index in 0..=256usize {
        let author = derived(&format!("@head{index}:localhost"), OLD_NONCE);
        let mut writer =
            DocumentEngine::open(&init, &creator, author.clone()).expect("per-head writer");
        changes.push((author.clone(), splice(&mut writer, "x")));
    }

    let mut reader =
        DocumentEngine::open(&init, &creator, derived(BOB, BOB_NONCE)).expect("reader");
    for (author, change) in &changes[..256] {
        assert!(matches!(
            reader.ingest(change, author),
            IngestOutcome::Applied { .. }
        ));
    }
    assert_eq!(reader.heads().expect("heads").len(), 256);
    assert_eq!(reader.current_text().expect("text").len(), 256);

    let (extra_author, extra_change) = &changes[256];
    assert_eq!(
        reader.ingest(extra_change, extra_author),
        IngestOutcome::Rejected(RejectReason::LimitExceeded(LimitKind::Heads))
    );
    assert_eq!(reader.heads().expect("heads").len(), 256);
    assert_eq!(reader.current_text().expect("text").len(), 256);
}

#[test]
fn document_pending_at_cap_accepted_next_unresolved_rejected_then_drains() {
    let (init, changes) = chain_changes(258, "x", Limits::default());
    let creator = actor("aa");
    let author = derived(ALICE, OLD_NONCE);
    let mut reader =
        DocumentEngine::open(&init, &creator, derived(BOB, BOB_NONCE)).expect("reader");

    for change in &changes[1..=256] {
        assert!(matches!(
            reader.ingest(change, &author),
            IngestOutcome::Unresolved { .. }
        ));
    }
    assert_eq!(reader.pending_changes(), 256);

    assert_eq!(
        reader.ingest(&changes[257], &author),
        IngestOutcome::Rejected(RejectReason::LimitExceeded(
            LimitKind::UnresolvedChanges
        ))
    );
    assert_eq!(reader.pending_changes(), 256);
    assert_eq!(reader.current_text().expect("text"), "");

    assert!(matches!(
        reader.ingest(&changes[0], &author),
        IngestOutcome::Applied { .. }
    ));
    assert_eq!(reader.pending_changes(), 0);
    assert_eq!(reader.current_text().expect("text").len(), 257);
    assert!(matches!(
        reader.ingest(&changes[257], &author),
        IngestOutcome::Applied { .. }
    ));
    assert_eq!(reader.current_text().expect("text").len(), 258);
}

#[test]
fn document_pending_bytes_rejected_before_the_count_cap() {
    let big = Limits {
        max_rendered_utf8: 4 * 1024 * 1024,
        ..Limits::default()
    };
    let (init, changes) = chain_changes(140, &"a".repeat(8192), big);
    let creator = actor("aa");
    let author = derived(ALICE, OLD_NONCE);
    let mut reader =
        DocumentEngine::open(&init, &creator, derived(BOB, BOB_NONCE)).expect("reader");

    let started = StdInstant::now();
    let mut accepted_bytes = 0usize;
    let mut rejected = None;
    for change in &changes[1..] {
        match reader.ingest(change, &author) {
            IngestOutcome::Unresolved { .. } => accepted_bytes += change.len(),
            IngestOutcome::Rejected(reason) => {
                rejected = Some((reason, change.len()));
                break;
            }
            other => panic!("unexpected outcome for a pending change: {other:?}"),
        }
    }
    let elapsed = started.elapsed();
    eprintln!("pjdoc17 pending-bytes: {elapsed:?}, accepted {accepted_bytes} bytes");
    assert!(elapsed < StdDuration::from_secs(20), "pending ingest took {elapsed:?}");
    let (reason, rejected_len) = rejected.expect("the byte cap must refuse a change");
    assert_eq!(
        reason,
        RejectReason::LimitExceeded(LimitKind::UnresolvedBytes)
    );
    assert!(accepted_bytes <= 1024 * 1024);
    assert!(accepted_bytes + rejected_len > 1024 * 1024);
    assert!(
        reader.pending_changes() < 256,
        "the byte cap must fire before the count cap"
    );
    assert!(reader.pending_changes() * 8192 <= accepted_bytes);
}

#[test]
fn document_change_count_at_reduced_cap_accepted_next_rejected_unchanged() {
    let (init, changes) = chain_changes(34, "x", Limits::default());
    let creator = actor("aa");
    let author = derived(ALICE, OLD_NONCE);
    let mut reader = open_with(
        &init,
        &creator,
        &derived(BOB, BOB_NONCE),
        // The init change is the first applied change, so a cap of 33 admits
        // 32 ingested changes and refuses the next.
        Limits {
            max_changes: 33,
            ..Limits::default()
        },
    );
    for change in &changes[..32] {
        assert!(matches!(
            reader.ingest(change, &author),
            IngestOutcome::Applied { .. }
        ));
    }
    assert_eq!(
        reader.ingest(&changes[32], &author),
        IngestOutcome::Rejected(RejectReason::LimitExceeded(LimitKind::Changes))
    );
    assert_eq!(reader.current_text().expect("text").len(), 32);
}

#[test]
fn document_total_change_bytes_at_cap_accepted_next_change_rejected_unchanged() {
    let (init, changes) = chain_changes(10, &"a".repeat(64), Limits::default());
    let cap: usize = init.len() + changes[..6].iter().map(Vec::len).sum::<usize>();
    let creator = actor("aa");
    let author = derived(ALICE, OLD_NONCE);
    let mut reader = open_with(
        &init,
        &creator,
        &derived(BOB, BOB_NONCE),
        Limits {
            max_change_bytes: cap,
            max_rendered_utf8: 1024 * 1024,
            ..Limits::default()
        },
    );
    for change in &changes[..6] {
        assert!(matches!(
            reader.ingest(change, &author),
            IngestOutcome::Applied { .. }
        ));
    }
    let heads_before = reader.heads().expect("heads");
    assert_eq!(
        reader.ingest(&changes[6], &author),
        IngestOutcome::Rejected(RejectReason::LimitExceeded(LimitKind::ChangeBytes))
    );
    assert_eq!(reader.heads().expect("heads"), heads_before);
    assert_eq!(reader.current_text().expect("text").len(), 64 * 6);

    let mut fresh = open_with(
        &init,
        &creator,
        &derived(BOB, BOB_NONCE),
        Limits {
            max_change_bytes: init.len(),
            ..Limits::default()
        },
    );
    assert_eq!(
        fresh.ingest(&changes[0], &author),
        IngestOutcome::Rejected(RejectReason::LimitExceeded(LimitKind::ChangeBytes))
    );
}

#[test]
fn document_hostile_garbage_changes_are_rejected_without_state_change() {
    let creator = actor("aa");
    let init = init_bytes(&creator);
    let author = derived(ALICE, OLD_NONCE);
    let mut writer = DocumentEngine::open(&init, &creator, author.clone()).expect("writer");
    let good = splice(&mut writer, &"x".repeat(1000));
    let truncated = good[..good.len() / 2].to_vec();

    let mut reader =
        DocumentEngine::open(&init, &creator, derived(BOB, BOB_NONCE)).expect("reader");
    for hostile in [vec![0xffu8; 4096], vec![0u8; 4096], truncated] {
        let started = StdInstant::now();
        assert_eq!(
            reader.ingest(&hostile, &author),
            IngestOutcome::Rejected(RejectReason::Malformed)
        );
        assert!(
            started.elapsed() < StdDuration::from_secs(5),
            "hostile input took too long to refuse"
        );
        assert_eq!(reader.current_text().expect("text"), "");
        assert_eq!(reader.pending_changes(), 0);
    }
    assert!(matches!(
        DocumentEngine::open(&[0xffu8; 128], &creator, author.clone()),
        Err(RejectReason::Malformed)
    ));
    assert!(matches!(
        reader.ingest(&good, &author),
        IngestOutcome::Applied { .. }
    ));
    assert_eq!(reader.current_text().expect("text").len(), 1000);
}

#[test]
fn document_dependency_heavy_change_waits_for_every_head() {
    let creator = actor("aa");
    let init = init_bytes(&creator);
    let mut genesis: Vec<(ActorId, Vec<u8>)> = Vec::new();
    for index in 0..256usize {
        let author = derived(&format!("@dep{index}:localhost"), OLD_NONCE);
        let mut writer =
            DocumentEngine::open(&init, &creator, author.clone()).expect("dep writer");
        genesis.push((author.clone(), splice(&mut writer, "x")));
    }
    let finisher = derived(ALICE, OLD_NONCE);
    let mut assembled = DocumentEngine::open(&init, &creator, finisher.clone()).expect("assemble");
    for (author, change) in &genesis {
        assert!(matches!(
            assembled.ingest(change, author),
            IngestOutcome::Applied { .. }
        ));
    }
    let heavy = splice(&mut assembled, "tail");

    let mut reader =
        DocumentEngine::open(&init, &creator, derived(BOB, BOB_NONCE)).expect("reader");
    match reader.ingest(&heavy, &finisher) {
        IngestOutcome::Unresolved { missing } => assert_eq!(missing.len(), 256),
        other => panic!("expected 256 missing deps, got {other:?}"),
    }
    for (author, change) in &genesis {
        assert!(matches!(
            reader.ingest(change, author),
            IngestOutcome::Applied { .. }
        ));
    }
    assert_eq!(reader.pending_changes(), 0);
    assert_eq!(reader.current_text().expect("text").len(), 256 + 4);
    assert_eq!(reader.heads().expect("heads").len(), 1);
}

mod crash {
    use super::*;
    use matrix_sdk::{
        cross_process_lock::CrossProcessLockConfig,
        ruma::{
            api::client::sync::sync_events::msc4186 as v5, event_id,
            events::AnyMessageLikeEventContent,
            room_id, serde::Raw, EventId, RoomId,
        },
        send_queue::{LocalEcho, LocalEchoContent, RoomSendQueueUpdate},
        test_utils::{client::MockClientBuilder, mocks::MatrixMockServer},
        Client, Room, RoomState,
    };
    use matrix_sdk_base::RequestedRequiredStates;
    use tokio::sync::broadcast::Receiver;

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
        client.event_cache().expect("event cache");
        server.sync_joined_room(&client, rid).await;
        let mut response = v5::Response::new("1".to_owned());
        let mut room_entry = v5::response::Room::default();
        room_entry.timeline = vec![Raw::from_json_string(
            serde_json::json!({
                "type": "m.room.message",
                "event_id": "$seeded15",
                "sender": "@alice:localhost",
                "origin_server_ts": 1_700_000_000_000u64,
                "content": { "msgtype": "m.text", "body": "seeded timeline event" },
            })
            .to_string(),
        )
        .unwrap()];
        response.rooms.insert(rid.to_owned(), room_entry);
        client
            .process_sliding_sync_test_helper(&response, &RequestedRequiredStates::default())
            .await
            .unwrap();
        let room = client.get_room(rid).expect("the seeded room");
        assert_eq!(room.state(), RoomState::Joined);
        let (cache, _handles) = crate::sdk_room_cache(&room).await.expect("event cache");
        let seeded_id = EventId::parse("$seeded15").expect("seeded event id");
        let deadline = StdInstant::now() + StdDuration::from_secs(20);
        loop {
            if cache.find_event(&seeded_id).await.unwrap().is_some() {
                break;
            }
            assert!(
                StdInstant::now() < deadline,
                "the seeded event never reached the event cache"
            );
            tokio::time::sleep(StdDuration::from_millis(10)).await;
        }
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

    async fn wait_sent(updates: &mut Receiver<RoomSendQueueUpdate>, txn: &str) -> String {
        let deadline = tokio::time::Instant::now() + StdDuration::from_secs(20);
        loop {
            let update = tokio::time::timeout_at(deadline, updates.recv())
                .await
                .expect("the queued document change was never acknowledged")
                .expect("the queue update channel closed");
            if let RoomSendQueueUpdate::SentEvent { transaction_id, event_id } = update {
                if transaction_id.as_str() == txn {
                    return event_id.to_string();
                }
            }
        }
    }

    async fn fetch_cached_changes(room: &Room, event_id_str: &str) -> Vec<Vec<u8>> {
        let (cache, _handles) = crate::sdk_room_cache(room).await.expect("event cache");
        let id = EventId::parse(event_id_str).expect("event id");
        let deadline = StdInstant::now() + StdDuration::from_secs(20);
        let event = loop {
            match cache.find_event(&id).await {
                Ok(Some(event)) => break event,
                _ => {}
            }
            assert!(
                StdInstant::now() < deadline,
                "sent event {event_id_str} is missing from the event cache"
            );
            tokio::time::sleep(StdDuration::from_millis(10)).await;
        };
        assert!(event.event_id().is_some_and(|eid| eid.as_str() == event_id_str));
        let value: Value =
            serde_json::from_str(event.raw().json().get()).expect("cached event json");
        let strings: Vec<String> = value["content"]["changes"]
            .as_array()
            .expect("cached changes")
            .iter()
            .map(|entry| entry.as_str().expect("base64").to_owned())
            .collect();
        decode_changes(&strings).expect("decode cached changes")
    }

    fn integrated_changes() -> (Vec<u8>, ActorId, ActorId, Vec<Vec<u8>>, (Vec<String>, String)) {
        let creator = actor("aa");
        let init = init_bytes(&creator);
        let alice = derived(ALICE, OLD_NONCE);
        let mut writer = DocumentEngine::open(&init, &creator, alice.clone()).expect("open");
        let base = splice(&mut writer, "shared base");
        let one = splice(&mut writer, " + offline one");
        let two = splice(&mut writer, " + offline two");
        let heads = heads_text(&writer);
        (init, creator, alice, vec![base, one, two], heads)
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
        client.event_cache().expect("event cache");
        let (_init, _creator, _alice, change) = crash_document();
        let encoded = base64::engine::general_purpose::STANDARD.encode(&change);
        match mode {
            "buffered" => {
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
                let sent_id = wait_sent(&mut updates, &txn).await;
                let cached = fetch_cached_changes(&room, &sent_id).await;
                assert_eq!(cached, vec![change.clone()]);
                std::fs::write(&marker, format!("{txn} {sent_id} {encoded}")).expect("marker");
            }
            "cache_pending" => {
                let (_init, _creator, _alice, changes, _heads) = integrated_changes();
                let encoded_changes: Vec<String> = changes
                    .iter()
                    .map(|change| base64::engine::general_purpose::STANDARD.encode(change))
                    .collect();
                let (_echoes, mut updates) =
                    room.send_queue().subscribe().await.expect("queue subscription");
                let base_txn = queue_document(&room, &changes[0]).await;
                client.send_queue().set_enabled(true).await;
                let base_id = wait_sent(&mut updates, &base_txn).await;
                let cached = fetch_cached_changes(&room, &base_id).await;
                assert_eq!(cached, vec![changes[0].clone()]);
                client.send_queue().set_enabled(false).await;
                let txn1 = queue_document(&room, &changes[1]).await;
                let txn2 = queue_document(&room, &changes[2]).await;
                std::fs::write(
                    &marker,
                    format!(
                        "{base_txn} {base_id} {} {txn1} {} {txn2} {}",
                        encoded_changes[0], encoded_changes[1], encoded_changes[2]
                    ),
                )
                .expect("marker");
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
            .with_delay(StdDuration::from_secs(30))
            .ok(event_id!("$inflightdoc15"))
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

        let room = client.get_room(&rid).expect("the seeded room after restart");
        let fetched = fetch_cached_changes(&room, "$sentdoc15").await;
        assert_eq!(fetched, vec![expected.clone()]);
        assert_eq!(sha256_hex(&fetched[0]), sha256_hex(&expected));

        let (init, creator, alice, _change) = crash_document();
        let mut engine = reconstruct(&init, &creator, &fetched[0], &alice);
        assert_eq!(engine.current_text().expect("text"), MARKER_TEXT);
        assert_eq!(engine.ingest(&fetched[0], &alice), IngestOutcome::Duplicate);
        assert_marker_confined(&fixture);
        drop(client);
    }

    #[tokio::test(flavor = "multi_thread")]
    async fn document_restart_crash_cache_plus_pending_reopen_with_fresh_actor() {
        if let Some(mode) = child_mode() {
            return run_child(&mode).await;
        }
        let server = MatrixMockServer::new().await;
        server.mock_room_send().ok(event_id!("$base15")).mount().await;
        let fixture = Fixture::new("cache-pending");
        let rid = room_id!("!doc15-cachepending:localhost");
        seed(&server, &server.uri(), &fixture.store, rid).await;
        let marker = fixture.marker();
        let mut child = spawn(
            "cache_pending",
            "document_restart_crash_cache_plus_pending_reopen_with_fresh_actor",
            &server.uri(),
            &fixture.store,
            rid,
            &marker,
            &fixture.root,
        );
        let marker = await_marker(&marker, &fixture.root).await;
        let fields: Vec<&str> = marker.split_whitespace().collect();
        assert_eq!(fields.len(), 7, "marker fields: {fields:?}");
        let base_txn = fields[0].to_owned();
        let base_id = fields[1].to_owned();
        assert_eq!(base_id, "$base15");
        let txn1 = fields[3].to_owned();
        let txn2 = fields[5].to_owned();
        child.kill();

        let paths = send_paths(&server).await;
        assert_eq!(paths.len(), 1, "only the base change may reach the server");
        assert!(send_path_has_transaction(&paths[0], &base_txn));

        let (init, creator, alice_old, expected, pre_restart) = integrated_changes();
        for (index, field) in [(0, fields[2]), (1, fields[4]), (2, fields[6])] {
            let decoded = base64::engine::general_purpose::STANDARD
                .decode(field)
                .expect("marker change bytes");
            assert_eq!(decoded, expected[index]);
            assert_eq!(sha256_hex(&decoded), sha256_hex(&expected[index]));
        }

        let client = restarted(&server.uri(), &fixture.store).await;
        let room = client.get_room(&rid).expect("the seeded room after restart");
        let base_fetched = fetch_cached_changes(&room, &base_id).await;
        assert_eq!(base_fetched, vec![expected[0].clone()]);
        assert_eq!(sha256_hex(&base_fetched[0]), sha256_hex(&expected[0]));

        let echoes = echoes_for(&client, rid).await;
        assert_eq!(echoes.len(), 2, "exactly the two pending batches may remain queued");
        assert!(echoes.iter().all(|echo| echo.transaction_id.as_str() != base_txn.as_str()));
        let pending1 = queued_change(&echoes, &txn1);
        let pending2 = queued_change(&echoes, &txn2);
        assert_eq!(pending1, expected[1]);
        assert_eq!(pending2, expected[2]);
        assert_eq!(sha256_hex(&pending1), sha256_hex(&expected[1]));
        assert_eq!(sha256_hex(&pending2), sha256_hex(&expected[2]));

        let alice_new = derived(ALICE, NEW_NONCE);
        let mut reopened =
            DocumentEngine::open(&init, &creator, alice_new.clone()).expect("reopen");
        assert!(matches!(
            reopened.ingest(&base_fetched[0], &alice_old),
            IngestOutcome::Applied { .. }
        ));
        assert_eq!(reopened.current_text().expect("cache text"), "shared base");
        for pending in [&pending1, &pending2] {
            assert!(matches!(
                reopened.ingest(pending, &alice_old),
                IngestOutcome::Applied { .. }
            ));
        }
        assert_eq!(reopened.pending_changes(), 0);
        assert_eq!(heads_text(&reopened), pre_restart);
        for pending in [&pending1, &pending2] {
            assert_eq!(reopened.ingest(pending, &alice_old), IngestOutcome::Duplicate);
        }
        assert_eq!(heads_text(&reopened), pre_restart);

        let fresh_edit = splice(&mut reopened, " reopened");
        let after_fresh = heads_text(&reopened);
        assert_eq!(after_fresh.1, "shared base + offline one + offline two reopened");

        let bob_actor = derived(BOB, BOB_NONCE);
        let mut bob = DocumentEngine::open(&init, &creator, bob_actor).expect("bob open");
        assert!(matches!(
            bob.ingest(&fresh_edit, &alice_old),
            IngestOutcome::Rejected(_)
        ));
        assert!(matches!(
            bob.ingest(&base_fetched[0], &alice_old),
            IngestOutcome::Applied { .. }
        ));
        assert!(matches!(
            bob.ingest(&fresh_edit, &alice_new),
            IngestOutcome::Unresolved { .. }
        ));
        assert_eq!(bob.pending_changes(), 1);
        for pending in [&pending1, &pending2] {
            assert!(matches!(
                bob.ingest(pending, &alice_old),
                IngestOutcome::Applied { .. }
            ));
        }
        assert_eq!(bob.pending_changes(), 0);
        assert_eq!(heads_text(&bob), after_fresh);
        assert_marker_confined(&fixture);
        drop(client);
    }
}

#[test]
fn document_three_replicas_randomized_order_duplicates_and_restart_converge() {
    let creator = actor("aa");
    let init = init_bytes(&creator);
    let authors = vec![
        derived(ALICE, OLD_NONCE),
        derived(BOB, BOB_NONCE),
        derived("@carol:localhost", &fresh_nonce(0x_c0ffee)),
    ];
    let mut author_engines: Vec<DocumentEngine> = authors
        .iter()
        .map(|author| DocumentEngine::open(&init, &creator, author.clone()).expect("author"))
        .collect();
    let pieces = ["a", "B", " ", "xy", "-7"];
    let mut lcg = Lcg(0x9e37_79b9_7f4a_7c15);
    let mut pool: Vec<(ActorId, Vec<u8>)> = Vec::new();
    for _ in 0..36 {
        let author_index = lcg.pick(3) as usize;
        let length = author_engines[author_index]
            .current_text()
            .expect("author text")
            .encode_utf16()
            .count();
        let position = lcg.pick((length + 1) as u64) as usize;
        let piece = pieces[lcg.pick(pieces.len() as u64) as usize];
        let change = author_engines[author_index]
            .splice_utf16(position, 0, piece)
            .expect("author splice")
            .expect("author change");
        pool.push((authors[author_index].clone(), change.bytes));
        if lcg.pick(2) == 0 {
            let (source_actor, source_bytes) =
                pool[lcg.pick(pool.len() as u64) as usize].clone();
            let target = lcg.pick(3) as usize;
            let _ = author_engines[target].ingest(&source_bytes, &source_actor);
        }
    }

    let mut reference = DocumentEngine::open(
        &init,
        &creator,
        derived(ALICE, &fresh_nonce(0x_feed)),
    )
    .expect("reference");
    for (author, change) in &pool {
        assert!(
            matches!(reference.ingest(change, author), IngestOutcome::Applied { .. }),
            "a change was refused in generation order"
        );
    }
    assert_eq!(reference.pending_changes(), 0);
    let expected = heads_text(&reference);

    for replica in 0..3u64 {
        let order = shuffled(&pool, 0x5eed_0001 + replica);
        let split = order.len() / 2;
        let mut phase_one = DocumentEngine::open(
            &init,
            &creator,
            derived(ALICE, &fresh_nonce(0xa000 + replica)),
        )
        .expect("pre-restart replica");
        for (author, change) in &order[..split] {
            let outcome = phase_one.ingest(change, author);
            assert!(
                matches!(
                    outcome,
                    IngestOutcome::Applied { .. }
                        | IngestOutcome::Unresolved { .. }
                        | IngestOutcome::Duplicate
                ),
                "a valid change was refused before restart: {outcome:?}"
            );
        }
        let phase_one_heads = phase_one.heads().expect("phase one heads");
        let phase_one_text = phase_one.current_text().expect("phase one text");
        let phase_one_local = phase_one.local_actor().clone();
        drop(phase_one);

        let mut reopened = DocumentEngine::open(
            &init,
            &creator,
            derived(ALICE, &fresh_nonce(0xb000 + replica)),
        )
        .expect("reopened replica");
        assert_ne!(reopened.local_actor(), &phase_one_local);
        for (author, change) in &order {
            let outcome = reopened.ingest(change, author);
            assert!(
                matches!(
                    outcome,
                    IngestOutcome::Applied { .. }
                        | IngestOutcome::Unresolved { .. }
                        | IngestOutcome::Duplicate
                ),
                "a valid change was refused after restart: {outcome:?}"
            );
        }
        assert_eq!(reopened.pending_changes(), 0);
        assert_eq!(heads_text(&reopened), expected);
        assert_eq!(
            reopened.text_at(&phase_one_heads).expect("phase one version"),
            phase_one_text
        );
        for (author, change) in &order {
            assert_eq!(reopened.ingest(change, author), IngestOutcome::Duplicate);
        }
        assert_eq!(heads_text(&reopened), expected);
    }
}

#[test]
fn document_conflicting_pair_both_orders_conflict_and_late_echoes_cannot_win() {
    let creator = actor("aa");
    let init = init_bytes(&creator);
    let bob = derived(BOB, BOB_NONCE);
    let mut left = DocumentEngine::open(&init, &creator, bob.clone()).expect("left");
    let a_change = left.splice_utf16(0, 0, "left").expect("splice").expect("change");
    let child_change = left
        .splice_utf16(4, 0, "!")
        .expect("child splice")
        .expect("child change");
    let mut right = DocumentEngine::open(&init, &creator, bob.clone()).expect("right");
    let b_change = right.splice_utf16(0, 0, "right").expect("splice").expect("change");
    assert_ne!(a_change.hash, b_change.hash);
    let mut sorted_hashes = [a_change.hash, b_change.hash];
    sorted_hashes.sort_unstable();

    let mut tombstones = Vec::new();
    for first_is_a in [true, false] {
        let (first, second) = if first_is_a {
            (&a_change.bytes, &b_change.bytes)
        } else {
            (&b_change.bytes, &a_change.bytes)
        };
        let mut reader = DocumentEngine::open(
            &init,
            &creator,
            derived(ALICE, &fresh_nonce(if first_is_a { 0x1111 } else { 0x2222 })),
        )
        .expect("reader");
        if !first_is_a {
            match reader.ingest(&child_change.bytes, &bob) {
                IngestOutcome::Unresolved { missing } => assert_eq!(missing, vec![a_change.hash]),
                other => panic!("expected the dependent child to wait, got {other:?}"),
            }
            assert_eq!(reader.pending_changes(), 1);
        }
        assert!(matches!(
            reader.ingest(first, &bob),
            IngestOutcome::Applied { .. }
        ));
        if first_is_a {
            assert!(matches!(
                reader.ingest(&child_change.bytes, &bob),
                IngestOutcome::Applied { .. }
            ));
        }
        assert_eq!(reader.pending_changes(), if first_is_a { 0 } else { 1 });
        let heads_before = reader.heads().expect("heads before conflict");
        let text_before = reader.current_text().expect("text before conflict");
        let mut versions = VersionRegistry::default();
        assert_eq!(
            versions.save(
                "$version:localhost",
                "Before conflict",
                BOB,
                Some(1_700_000_000_000),
                &heads_before,
                &|_| Ok(())
            ),
            Ok(SaveOutcome::Saved)
        );
        assert_eq!(
            versions.resolve_text("$version:localhost", &mut |heads| {
                reader.text_at(heads).map_err(|_| VersionRefusal::Unavailable)
            }),
            Ok(text_before.clone())
        );

        assert_eq!(
            reader.ingest(second, &derived(ALICE, OLD_NONCE)),
            IngestOutcome::Rejected(RejectReason::ActorMismatch)
        );
        assert_eq!(reader.state(), EngineState::Open);
        assert_eq!(reader.current_text().expect("text"), text_before);
        assert_eq!(reader.heads().expect("heads"), heads_before);

        assert_eq!(reader.ingest(second, &bob), IngestOutcome::Conflicted);
        assert_eq!(reader.state(), EngineState::Conflicted);
        let tombstone = reader.conflict().expect("tombstone").clone();
        assert_eq!(tombstone.actor, bob);
        assert_eq!(tombstone.sequence, 1);
        assert_eq!(tombstone.hashes, sorted_hashes);
        tombstones.push(tombstone.clone());
        assert_eq!(reader.pending_changes(), 0);
        assert_eq!(reader.current_text(), Err(RejectReason::Conflicted));
        assert_eq!(reader.heads(), Err(RejectReason::Conflicted));
        assert_eq!(reader.text_at(&heads_before), Err(RejectReason::Conflicted));
        assert!(versions
            .resolve_text("$version:localhost", &mut |heads| {
                reader.text_at(heads).map_err(|_| VersionRefusal::Unavailable)
            })
            .is_err());
        assert_eq!(reader.splice_utf16(0, 0, "late"), Err(RejectReason::Conflicted));
        assert!(matches!(reader.cursor_at(0), Err(RejectReason::Conflicted)));
        assert!(reader.changes().is_empty());

        for bytes in [&a_change.bytes, &b_change.bytes, &child_change.bytes] {
            assert_eq!(reader.ingest(bytes, &bob), IngestOutcome::Conflicted);
        }
        assert_eq!(reader.conflict(), Some(&tombstone));
        assert_eq!(reader.pending_changes(), 0);

        let mut rebuilt = DocumentEngine::open(
            &init,
            &creator,
            derived(ALICE, &fresh_nonce(if first_is_a { 0x3333 } else { 0x4444 })),
        )
        .expect("rebuilt");
        assert!(matches!(
            rebuilt.ingest(second, &bob),
            IngestOutcome::Applied { .. }
        ));
        assert_eq!(rebuilt.ingest(first, &bob), IngestOutcome::Conflicted);
        assert_eq!(rebuilt.conflict(), Some(&tombstone));
        assert_eq!(rebuilt.current_text(), Err(RejectReason::Conflicted));
    }
    assert_eq!(tombstones[0], tombstones[1]);
}

#[test]
fn document_spoofed_dependency_never_unblocks_or_parks_a_change() {
    let creator = actor("aa");
    let init = init_bytes(&creator);
    let alice = derived(ALICE, OLD_NONCE);
    let mut writer = DocumentEngine::open(&init, &creator, alice.clone()).expect("writer");
    let base = splice(&mut writer, "base");
    let next = splice(&mut writer, "+next");

    let mut reader =
        DocumentEngine::open(&init, &creator, derived(BOB, BOB_NONCE)).expect("reader");
    assert_eq!(
        reader.ingest(&next, &derived("@mallory:localhost", BOB_NONCE)),
        IngestOutcome::Rejected(RejectReason::ActorMismatch)
    );
    assert_eq!(reader.pending_changes(), 0);
    assert!(matches!(
        reader.ingest(&next, &alice),
        IngestOutcome::Unresolved { .. }
    ));
    assert_eq!(reader.pending_changes(), 1);
    assert_eq!(
        reader.ingest(&base, &derived(BOB, BOB_NONCE)),
        IngestOutcome::Rejected(RejectReason::ActorMismatch)
    );
    assert_eq!(reader.pending_changes(), 1);
    assert_eq!(reader.current_text().expect("text"), "");
    assert_eq!(
        reader.ingest(&[0xff_u8; 64], &alice),
        IngestOutcome::Rejected(RejectReason::Malformed)
    );
    assert_eq!(reader.pending_changes(), 1);
    assert!(matches!(
        reader.ingest(&base, &alice),
        IngestOutcome::Applied { .. }
    ));
    assert_eq!(reader.pending_changes(), 0);
    assert_eq!(reader.current_text().expect("text"), "base+next");
}

#[test]
fn document_batch_is_atomic_reverses_causal_order_and_conflicts_atomically() {
    let creator = actor("aa");
    let init = init_bytes(&creator);
    let alice = derived(ALICE, OLD_NONCE);
    let bob = derived(BOB, BOB_NONCE);
    let mut writer = DocumentEngine::open(&init, &creator, alice.clone()).expect("writer");
    let base = splice(&mut writer, "base");
    let next = splice(&mut writer, "+next");
    let init_heads = DocumentEngine::open(&init, &creator, bob.clone())
        .expect("heads")
        .heads()
        .expect("init heads");

    let mut reader = DocumentEngine::open(&init, &creator, bob.clone()).expect("reader");
    assert_eq!(
        reader.ingest_batch([base.as_slice(), &[0xff_u8; 16][..]], &alice),
        IngestOutcome::Rejected(RejectReason::Malformed)
    );
    assert_eq!(reader.current_text().expect("text"), "");
    assert_eq!(reader.heads().expect("heads"), init_heads);
    assert_eq!(reader.pending_changes(), 0);

    assert!(matches!(
        reader.ingest_batch([next.as_slice(), base.as_slice()], &alice),
        IngestOutcome::Applied { .. }
    ));
    assert_eq!(reader.current_text().expect("text"), "base+next");
    assert_eq!(reader.pending_changes(), 0);
    assert_eq!(
        reader.ingest_batch([base.as_slice(), next.as_slice()], &alice),
        IngestOutcome::Duplicate
    );

    let mut left = DocumentEngine::open(&init, &creator, bob.clone()).expect("left");
    let competing_a = left.splice_utf16(0, 0, "a").expect("splice").expect("change");
    let mut right = DocumentEngine::open(&init, &creator, bob.clone()).expect("right");
    let competing_b = right.splice_utf16(0, 0, "b").expect("splice").expect("change");
    let mut conflicted =
        DocumentEngine::open(&init, &creator, derived(ALICE, NEW_NONCE)).expect("conflicted");
    assert_eq!(
        conflicted.ingest_batch([competing_a.bytes.as_slice(), competing_b.bytes.as_slice()], &bob),
        IngestOutcome::Conflicted
    );
    assert_eq!(conflicted.state(), EngineState::Conflicted);
    assert_eq!(conflicted.current_text(), Err(RejectReason::Conflicted));
    let tombstone = conflicted.conflict().expect("tombstone");
    assert_eq!(tombstone.actor, bob);
    assert_eq!(tombstone.sequence, 1);
    let mut hashes = [competing_a.hash, competing_b.hash];
    hashes.sort_unstable();
    assert_eq!(tombstone.hashes, hashes);
}
