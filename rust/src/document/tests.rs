use std::{
    str::FromStr,
    time::{Duration as StdDuration, Instant as StdInstant},
};

use automerge::{transaction::Transactable, ActorId, AutoCommit, ObjType, ROOT};

use crate::document::engine::{
    DocumentEngine, EngineState, IngestOutcome, LimitKind, Limits, RejectReason,
};
use crate::document::versions::{SaveOutcome, VersionRegistry, VersionRefusal};
use crate::document_events::derive_actor;

const ROOM: &str = "!docs:localhost";
const DOC_UUID: &str = "0123456789abcdef0123456789abcdef";
const ALICE: &str = "@alice:localhost";
const BOB: &str = "@bob:localhost";
const OLD_NONCE: &str = "33333333333333333333333333333333";
const NEW_NONCE: &str = "44444444444444444444444444444444";
const BOB_NONCE: &str = "22222222222222222222222222222222";

fn actor(hex: &str) -> ActorId {
    ActorId::from_str(hex).expect("hex actor")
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

#[test]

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
