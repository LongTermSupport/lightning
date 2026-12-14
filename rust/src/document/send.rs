//! Durable publish path for document roots and edit batches.
//!
//! The SDK send queue owns persistence and retry. This module packs the
//! engine's immutable changes, keeps edits gated on a server-assigned root
//! event id, and translates queue updates into observable send states.

#![allow(dead_code)]

use std::{
    collections::BTreeMap,
    sync::Arc,
    time::{Duration, Instant},
};

use base64::Engine as _;
use matrix_sdk::{
    ruma::{events::AnyMessageLikeEventContent, serde::Raw, EventId},
    send_queue::RoomSendQueueUpdate,
};
use serde_json::{json, Value};

use crate::{
    opoutcome::Family,
    productevents::{plan, RoomFacts, SendMode},
    rooms::{classify_send_error, joined_room, require_client},
    RustClient,
};

/// Flush after this much time without another local edit.
pub(crate) const IDLE_FLUSH: Duration = Duration::from_millis(300);
/// Flush at least this long after the first buffered edit.
pub(crate) const MAX_FLUSH: Duration = Duration::from_secs(2);
pub(crate) const MAX_BATCH_CHANGES: usize = 8;
pub(crate) const MAX_BATCH_BYTES: usize = 32 * 1024;
pub(crate) const MAX_ENVELOPE_BYTES: usize = 60 * 1024;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum SendRefusal {
    NoRoot,
    InvalidRoot,
    EmptyBatch,
    TooManyChanges,
    ChangeTooLarge,
    EnvelopeTooLarge,
    Malformed,
    NotJoined,
    Forbidden,
}

impl SendRefusal {
    pub(crate) const fn label(self) -> &'static str {
        match self {
            Self::NoRoot => "no_root",
            Self::InvalidRoot => "invalid_root",
            Self::EmptyBatch => "empty_batch",
            Self::TooManyChanges => "too_many_changes",
            Self::ChangeTooLarge => "change_too_large",
            Self::EnvelopeTooLarge => "envelope_too_large",
            Self::Malformed => "malformed",
            Self::NotJoined => "not_joined",
            Self::Forbidden => "forbidden",
        }
    }
}

/// A root known to be a real Matrix event id, never a provisional local name.
#[derive(Clone, Debug, PartialEq, Eq)]
pub(crate) struct ServerRoot(String);

impl ServerRoot {
    pub(crate) fn parse(value: &str) -> Result<Self, SendRefusal> {
        EventId::parse(value)
            .map_err(|_| SendRefusal::InvalidRoot)
            .map(|_| Self(value.to_owned()))
    }

    pub(crate) fn as_str(&self) -> &str {
        &self.0
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum SendState {
    Saving,
    SavedLocally,
    Shared,
    Failed,
    Blocked,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum QueueOutcome {
    Retry,
    Sent,
    Failed,
    Cancelled,
}

/// Changes are queued exactly as the engine produced them; only the wire form
/// is base64, so a round trip must reproduce the same bytes.
pub(crate) fn encoded_change_content(
    root: &ServerRoot,
    doc_uuid: &str,
    actor_nonce: &str,
    changes: &[Vec<u8>],
) -> Result<Value, SendRefusal> {
    validate_batch(changes)?;
    let encoded: Vec<String> = changes
        .iter()
        .map(|change| base64::engine::general_purpose::STANDARD.encode(change))
        .collect();
    let content = json!({
        "v": 1,
        "doc_uuid": doc_uuid,
        "actor_nonce": actor_nonce,
        "changes": encoded,
        "m.relates_to": { "rel_type": "m.reference", "event_id": root.as_str() },
    });
    if serde_json::to_vec(&content)
        .map_err(|_| SendRefusal::Malformed)?
        .len()
        > MAX_ENVELOPE_BYTES
    {
        return Err(SendRefusal::EnvelopeTooLarge);
    }
    Ok(content)
}

pub(crate) fn decode_changes(changes: &[String]) -> Result<Vec<Vec<u8>>, SendRefusal> {
    if changes.is_empty() {
        return Err(SendRefusal::EmptyBatch);
    }
    let mut decoded = Vec::with_capacity(changes.len());
    let mut total = 0usize;
    for change in changes {
        let bytes = base64::engine::general_purpose::STANDARD
            .decode(change)
            .map_err(|_| SendRefusal::Malformed)?;
        if bytes.is_empty() {
            return Err(SendRefusal::Malformed);
        }
        total = total.saturating_add(bytes.len());
        decoded.push(bytes);
    }
    if decoded.len() > MAX_BATCH_CHANGES {
        return Err(SendRefusal::TooManyChanges);
    }
    if total > MAX_BATCH_BYTES {
        return Err(SendRefusal::ChangeTooLarge);
    }
    Ok(decoded)
}

/// Splits a local paste into the 1-8 change, 32 KiB event batches the wire
/// contract allows. The flattened result preserves byte order and identity.
pub(crate) fn pack_changes(changes: &[Vec<u8>]) -> Result<Vec<Vec<Vec<u8>>>, SendRefusal> {
    if changes.is_empty() {
        return Err(SendRefusal::EmptyBatch);
    }
    let mut batches = Vec::new();
    let mut current = Vec::new();
    let mut bytes = 0usize;
    for change in changes {
        if change.is_empty() {
            return Err(SendRefusal::Malformed);
        }
        if change.len() > MAX_BATCH_BYTES {
            return Err(SendRefusal::ChangeTooLarge);
        }
        if !current.is_empty()
            && (current.len() == MAX_BATCH_CHANGES || bytes + change.len() > MAX_BATCH_BYTES)
        {
            batches.push(std::mem::take(&mut current));
            bytes = 0;
        }
        bytes += change.len();
        current.push(change.clone());
    }
    if !current.is_empty() {
        batches.push(current);
    }
    Ok(batches)
}

/// Membership/power facts read immediately before queue admission; the server stays authoritative for queued work.
pub(crate) fn admission_gate(joined: bool, can_send: bool) -> Result<(), SendRefusal> {
    if !joined {
        return Err(SendRefusal::NotJoined);
    }
    if !can_send {
        return Err(SendRefusal::Forbidden);
    }
    Ok(())
}

fn validate_batch(changes: &[Vec<u8>]) -> Result<(), SendRefusal> {
    if changes.is_empty() {
        return Err(SendRefusal::EmptyBatch);
    }
    if changes.len() > MAX_BATCH_CHANGES {
        return Err(SendRefusal::TooManyChanges);
    }
    let mut total = 0usize;
    for change in changes {
        if change.is_empty() {
            return Err(SendRefusal::Malformed);
        }
        total = total.saturating_add(change.len());
    }
    if total > MAX_BATCH_BYTES {
        return Err(SendRefusal::ChangeTooLarge);
    }
    Ok(())
}

#[derive(Debug, Default)]
pub(crate) struct EditBatcher {
    changes: Vec<Vec<u8>>,
    first_at: Option<Instant>,
    last_at: Option<Instant>,
}

impl EditBatcher {
    pub(crate) fn push(&mut self, change: Vec<u8>, now: Instant) -> Result<(), SendRefusal> {
        if change.is_empty() {
            return Err(SendRefusal::Malformed);
        }
        if change.len() > MAX_BATCH_BYTES {
            return Err(SendRefusal::ChangeTooLarge);
        }
        if self.changes.is_empty() {
            self.first_at = Some(now);
        }
        self.last_at = Some(now);
        self.changes.push(change);
        Ok(())
    }

    pub(crate) fn is_empty(&self) -> bool {
        self.changes.is_empty()
    }

    pub(crate) fn len(&self) -> usize {
        self.changes.len()
    }

    pub(crate) fn flush_due(&self, now: Instant) -> bool {
        if self.changes.is_empty() {
            return false;
        }
        let last = self.last_at.unwrap_or(now);
        let first = self.first_at.unwrap_or(now);
        now.saturating_duration_since(last) >= IDLE_FLUSH
            || now.saturating_duration_since(first) >= MAX_FLUSH
            || self.changes.len() >= MAX_BATCH_CHANGES
            || self.changes.iter().map(Vec::len).sum::<usize>() >= MAX_BATCH_BYTES
    }

    pub(crate) fn take(&mut self) -> Result<Vec<Vec<u8>>, SendRefusal> {
        if self.changes.is_empty() {
            return Err(SendRefusal::EmptyBatch);
        }
        self.first_at = None;
        self.last_at = None;
        Ok(std::mem::take(&mut self.changes))
    }
}

/// One editor session's sends. A failed queue write stays unsaved in memory;
/// a failed server send keeps the existing SDK job and never re-admits it.
#[derive(Debug, Default)]
pub(crate) struct DocumentSend {
    root: Option<ServerRoot>,
    batcher: EditBatcher,
    pending: BTreeMap<String, SendState>,
    unsaved: Vec<Vec<u8>>,
    blocked: bool,
}

impl DocumentSend {
    pub(crate) fn set_root(&mut self, root: ServerRoot) {
        self.root = Some(root);
    }

    pub(crate) fn root(&self) -> Option<&ServerRoot> {
        self.root.as_ref()
    }

    pub(crate) fn queue_change(
        &mut self,
        change: Vec<u8>,
        now: Instant,
    ) -> Result<(), SendRefusal> {
        if self.blocked {
            return Err(SendRefusal::Forbidden);
        }
        if self.root.is_none() {
            return Err(SendRefusal::NoRoot);
        }
        self.batcher.push(change, now)
    }

    pub(crate) fn take_ready(&mut self, now: Instant) -> Result<Option<Vec<Vec<u8>>>, SendRefusal> {
        if self.blocked {
            return Err(SendRefusal::Forbidden);
        }
        if !self.batcher.flush_due(now) {
            return Ok(None);
        }
        if self.root.is_none() {
            return Err(SendRefusal::NoRoot);
        }
        self.batcher.take().map(Some)
    }

    /// Lost permission: buffered work stays put, admitted entries keep their states.
    pub(crate) fn set_blocked(&mut self, blocked: bool) {
        self.blocked = blocked;
    }

    pub(crate) fn is_blocked(&self) -> bool {
        self.blocked
    }

    pub(crate) fn buffered_count(&self) -> usize {
        self.batcher.len()
    }

    pub(crate) fn admit(&mut self, transaction_id: String) -> SendState {
        self.pending.insert(transaction_id, SendState::SavedLocally);
        SendState::SavedLocally
    }

    pub(crate) fn write_failed(&mut self, changes: Vec<Vec<u8>>) -> SendState {
        self.unsaved.extend(changes);
        SendState::Failed
    }

    /// Returns the new state, or `None` for a duplicate sent callback.
    pub(crate) fn update(
        &mut self,
        transaction_id: &str,
        outcome: QueueOutcome,
    ) -> Option<SendState> {
        let state = match outcome {
            QueueOutcome::Retry => SendState::Saving,
            QueueOutcome::Sent => SendState::Shared,
            QueueOutcome::Failed | QueueOutcome::Cancelled => SendState::Failed,
        };
        match self.pending.get(transaction_id).copied() {
            Some(SendState::Shared) if outcome == QueueOutcome::Sent => None,
            Some(_) => {
                self.pending.insert(transaction_id.to_owned(), state);
                Some(state)
            }
            None => None,
        }
    }

    pub(crate) fn status(&self) -> Option<SendState> {
        if self.blocked && (!self.batcher.is_empty() || !self.unsaved.is_empty()) {
            return Some(SendState::Blocked);
        }
        if !self.unsaved.is_empty() {
            return Some(SendState::Failed);
        }
        let mut failed = false;
        let mut saving = false;
        let mut saved = false;
        let mut shared = false;
        for state in self.pending.values() {
            match state {
                SendState::Failed => failed = true,
                SendState::Saving => saving = true,
                SendState::SavedLocally => saved = true,
                SendState::Shared => shared = true,
                SendState::Blocked => saving = true,
            }
        }
        if failed {
            Some(SendState::Failed)
        } else if saving {
            Some(SendState::Saving)
        } else if saved {
            Some(SendState::SavedLocally)
        } else if shared {
            Some(SendState::Shared)
        } else {
            None
        }
    }

    pub(crate) fn pending_count(&self) -> usize {
        self.pending.len()
    }

    pub(crate) fn unsaved_count(&self) -> usize {
        self.unsaved.len()
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum LaggedOutcome<'a> {
    Queued,
    Gone,
    Wedged(&'a str),
}

// Reconciles a lagged receiver from the queue's echo snapshot: a present
// queued echo resumes on the fresh receiver, a wedged echo is terminal, and
// a missing echo must not wait for a sent update that may have been dropped.
fn wedge_category(error: &matrix_sdk::QueueWedgeError) -> &'static str {
    // Only the variant name is exposed; its payload can carry ids or server text.
    let debug = format!("{error:?}");
    let variant: String = debug
        .chars()
        .take_while(|c| c.is_ascii_alphanumeric() || *c == '_')
        .collect();
    match variant.as_str() {
        "InvalidMimeType" => "unsupported_media",
        "MissingMediaContent" => "media_unavailable",
        "InsecureDevices" | "IdentityViolations" => "unverified_devices",
        "CrossVerificationRequired" => "verification_required",
        "GenericApiError" => "server_refused",
        _ => "action_needed",
    }
}

fn lagged_outcome<'a>(
    echoes: impl IntoIterator<Item = (impl AsRef<str>, Option<&'a str>)>,
    transaction_id: &str,
) -> LaggedOutcome<'a> {
    for (id, category) in echoes {
        if id.as_ref() == transaction_id {
            return category.map_or(LaggedOutcome::Queued, LaggedOutcome::Wedged);
        }
    }
    LaggedOutcome::Gone
}

fn send_result(
    op_id: u64,
    room_id: &str,
    ok: bool,
    shared: bool,
    stage: &str,
    event_id: &str,
    category: &str,
    terminal: bool,
    transaction_id: Option<&str>,
) -> Value {
    let mut value = json!({
        "type": "product_event_result",
        "op_id": op_id,
        "room_id": room_id,
        "ok": ok,
        "shared": shared,
        "stage": stage,
        "event_id": event_id,
        "category": category,
        "terminal": terminal,
    });
    if let Some(transaction_id) = transaction_id {
        value["transaction_id"] = json!(transaction_id);
    }
    value
}

/// Queues one validated document event through the SDK durable queue and keeps
/// the operation open until admission, server acknowledgment or failure.
pub(crate) fn send_durable(
    bridge: &RustClient,
    event_type: String,
    room_id: String,
    content: Value,
    op_id: u64,
) -> Result<(), String> {
    let client = require_client(bridge)?;
    let room = joined_room(&client, &room_id)?;
    let timelines = Arc::clone(&bridge.timelines);
    let lifecycle = timelines.lifecycle();
    let events = Arc::clone(&bridge.events);
    let accepted = bridge.spawn_correlated_action(Family::Rooms, op_id, async move {
        let plan = match plan(
            &event_type,
            &room_id,
            RoomFacts {
                joined: room.state() == matrix_sdk::RoomState::Joined,
            },
            &content,
            None,
        ) {
            Ok(plan) => plan,
            Err(refusal) => {
                return send_result(
                    op_id,
                    &room_id,
                    false,
                    false,
                    "refused",
                    "",
                    refusal.label(),
                    true,
                    None,
                );
            }
        };
        if plan.mode != SendMode::DurableQueue {
            return send_result(
                op_id,
                &room_id,
                false,
                false,
                "refused",
                "",
                "wrong_send_mode",
                true,
                None,
            );
        }
        let encrypted = match room.latest_encryption_state().await {
            Ok(state) => state.is_encrypted(),
            Err(_) => {
                return send_result(
                    op_id,
                    &room_id,
                    false,
                    false,
                    "refused",
                    "",
                    "encryption_unknown",
                    true,
                    None,
                );
            }
        };
        if !timelines.lifecycle_current(lifecycle) {
            return Value::Null;
        }
        let can_send = room.power_levels().await.is_ok_and(|levels| {
            levels.user_can_send_message(
                room.own_user_id(),
                matrix_sdk::ruma::events::MessageLikeEventType::from(event_type.as_str()),
            )
        });
        if let Err(refusal) = admission_gate(
            room.state() == matrix_sdk::RoomState::Joined,
            can_send,
        ) {
            return send_result(
                op_id,
                &room_id,
                false,
                false,
                "refused",
                "",
                refusal.label(),
                true,
                None,
            );
        }
        // Subscribe before the write so the immediate local echo cannot race
        // the first status update.
        let (_echoes, mut updates) = match room.send_queue().subscribe().await {
            Ok(subscription) => subscription,
            Err(_) => {
                return send_result(
                    op_id,
                    &room_id,
                    false,
                    false,
                    "failed",
                    "",
                    "queue_unavailable",
                    true,
                    None,
                );
            }
        };
        let raw: Raw<AnyMessageLikeEventContent> = Raw::from_json(
            serde_json::value::to_raw_value(&content).expect("validated product content is JSON"),
        );
        let handle = match room
            .send_queue()
            .send_raw(raw, plan.kind.event_type().to_owned())
            .await
        {
            Ok(handle) => handle,
            Err(_) => {
                return send_result(
                    op_id, &room_id, false, false, "failed", "", "rejected", true, None,
                );
            }
        };
        let transaction_id = handle.transaction_id().clone();
        let transaction = transaction_id.to_string();
        crate::enqueue(
            &events,
            send_result(
                op_id,
                &room_id,
                true,
                false,
                "queued",
                "",
                "",
                false,
                Some(&transaction),
            ),
        );
        loop {
            let update = match updates.recv().await {
                Ok(update) => update,
                Err(tokio::sync::broadcast::error::RecvError::Lagged(_)) => {
                    let Ok((echoes, fresh)) = room.send_queue().subscribe().await else {
                        return send_result(
                            op_id,
                            &room_id,
                            false,
                            false,
                            "failed",
                            "",
                            "queue_unavailable",
                            true,
                            Some(&transaction),
                        );
                    };
                    updates = fresh;
                    if !timelines.lifecycle_current(lifecycle) {
                        return Value::Null;
                    }
                    let snapshot: Vec<(String, Option<&'static str>)> = echoes
                        .iter()
                        .map(|echo| {
                            let category = match &echo.content {
                                matrix_sdk::send_queue::LocalEchoContent::Event {
                                    send_error: Some(error),
                                    ..
                                } => Some(wedge_category(error)),
                                _ => None,
                            };
                            (echo.transaction_id.as_str().to_owned(), category)
                        })
                        .collect();
                    match lagged_outcome(snapshot, &transaction) {
                        LaggedOutcome::Queued => continue,
                        LaggedOutcome::Wedged(category) => {
                            return send_result(
                                op_id,
                                &room_id,
                                false,
                                false,
                                "failed",
                                "",
                                category,
                                true,
                                Some(&transaction),
                            );
                        }
                        LaggedOutcome::Gone => {
                            return send_result(
                                op_id,
                                &room_id,
                                false,
                                false,
                                "indeterminate",
                                "",
                                "lagged",
                                true,
                                Some(&transaction),
                            );
                        }
                    }
                }
                Err(tokio::sync::broadcast::error::RecvError::Closed) => {
                    return send_result(
                        op_id,
                        &room_id,
                        false,
                        false,
                        "failed",
                        "",
                        "queue_closed",
                        true,
                        Some(&transaction),
                    );
                }
            };
            if !timelines.lifecycle_current(lifecycle) {
                return Value::Null;
            }
            match update {
                RoomSendQueueUpdate::SentEvent {
                    transaction_id,
                    event_id,
                } if transaction_id.as_str() == transaction.as_str() => {
                    return send_result(
                        op_id,
                        &room_id,
                        true,
                        true,
                        "sent",
                        event_id.as_str(),
                        "",
                        true,
                        Some(&transaction),
                    );
                }
                RoomSendQueueUpdate::SendError {
                    transaction_id,
                    error,
                    is_recoverable,
                } if transaction_id.as_str() == transaction.as_str() => {
                    if is_recoverable {
                        crate::enqueue(
                            &events,
                            send_result(
                                op_id,
                                &room_id,
                                true,
                                false,
                                "retry",
                                "",
                                "",
                                false,
                                Some(&transaction),
                            ),
                        );
                        continue;
                    }
                    return send_result(
                        op_id,
                        &room_id,
                        false,
                        false,
                        "failed",
                        "",
                        classify_send_error(&error),
                        true,
                        Some(&transaction),
                    );
                }
                RoomSendQueueUpdate::RetryEvent { transaction_id }
                    if transaction_id.as_str() == transaction.as_str() =>
                {
                    crate::enqueue(
                        &events,
                        send_result(
                            op_id,
                            &room_id,
                            true,
                            false,
                            "saving",
                            "",
                            "",
                            false,
                            Some(&transaction),
                        ),
                    );
                }
                RoomSendQueueUpdate::CancelledLocalEvent { transaction_id }
                    if transaction_id.as_str() == transaction.as_str() =>
                {
                    return send_result(
                        op_id,
                        &room_id,
                        false,
                        false,
                        "failed",
                        "",
                        "cancelled",
                        true,
                        Some(&transaction),
                    );
                }
                _ => {}
            }
        }
    });
    if !accepted {
        return Err("Rust SDK operation already in flight.".to_owned());
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use std::str::FromStr;

    use automerge::{transaction::Transactable, ActorId, AutoCommit, ObjType, ROOT};

    use super::*;
    use crate::document::engine::DocumentEngine;
    use crate::document::worker::in_memory;

    const DOC_UUID: &str = "0123456789abcdef0123456789abcdef";
    const ACTOR_NONCE: &str = "fedcba9876543210fedcba9876543210";

    #[test]
    fn lagged_snapshot_after_flooding_reconciles_one_send() {
        let mut echoes: Vec<(String, Option<&str>)> = (0..40)
            .map(|index| (format!("other-{index}"), None))
            .collect();
        echoes.push(("txn-ours".to_owned(), None));
        assert_eq!(
            lagged_outcome(echoes.clone(), "txn-ours"),
            LaggedOutcome::Queued
        );

        let mut wedged = echoes.clone();
        wedged.last_mut().expect("ours").1 = Some("network");
        assert_eq!(
            lagged_outcome(wedged, "txn-ours"),
            LaggedOutcome::Wedged("network")
        );
        assert_eq!(lagged_outcome(echoes, "txn-missing"), LaggedOutcome::Gone);
    }

    #[test]
    fn production_encoding_refuses_oversized_and_malformed_batches() {
        let root = ServerRoot::parse("$root:example.org").unwrap();
        let many = vec![vec![1u8]; MAX_BATCH_CHANGES + 1];
        assert_eq!(
            encoded_change_content(&root, DOC_UUID, ACTOR_NONCE, &many),
            Err(SendRefusal::TooManyChanges)
        );
        let oversized = vec![vec![0u8; MAX_BATCH_BYTES + 1]];
        assert_eq!(
            encoded_change_content(&root, DOC_UUID, ACTOR_NONCE, &oversized),
            Err(SendRefusal::ChangeTooLarge)
        );
        assert_eq!(
            decode_changes(&["not base64!".to_owned()]),
            Err(SendRefusal::Malformed)
        );
    }

    fn actor(hex: &str) -> ActorId {
        ActorId::from_str(hex).expect("hex actor")
    }

    fn init_bytes(creator: &ActorId) -> Vec<u8> {
        let mut document = AutoCommit::new().with_actor(creator.clone());
        document.put_object(ROOT, "text", ObjType::Text).unwrap();
        let hash = document.commit().expect("init change");
        document
            .get_change_by_hash(&hash)
            .expect("init bytes")
            .raw_bytes()
            .to_vec()
    }

    #[test]
    fn root_gate_refuses_changes_before_a_server_event_id() {
        let now = Instant::now();
        let mut send = DocumentSend::default();
        assert_eq!(
            send.queue_change(b"change".to_vec(), now),
            Err(SendRefusal::NoRoot)
        );
        assert_eq!(
            ServerRoot::parse("provisional-root"),
            Err(SendRefusal::InvalidRoot)
        );
        let root = ServerRoot::parse("$root:example.org").expect("server root");
        send.set_root(root);
        assert_eq!(
            send.root().map(ServerRoot::as_str),
            Some("$root:example.org")
        );
        assert_eq!(send.queue_change(b"change".to_vec(), now), Ok(()));
    }

    #[test]
    fn idle_flush_is_300ms_and_maximum_is_2s() {
        let start = Instant::now();
        let mut batcher = EditBatcher::default();
        batcher.push(vec![1], start).unwrap();
        assert!(!batcher.flush_due(start + Duration::from_millis(299)));
        assert!(batcher.flush_due(start + Duration::from_millis(300)));

        let mut batcher = EditBatcher::default();
        for at in [0u64, 800, 1_750] {
            batcher
                .push(vec![at as u8], start + Duration::from_millis(at))
                .unwrap();
        }
        assert!(!batcher.flush_due(start + Duration::from_millis(1_999)));
        assert!(batcher.flush_due(start + Duration::from_secs(2)));
    }

    #[test]
    fn packing_splits_on_eight_changes_or_32kib() {
        let changes: Vec<Vec<u8>> = (0..20).map(|n| vec![n as u8; 4 * 1024]).collect();
        let batches = pack_changes(&changes).expect("pack");
        assert!(batches.iter().all(|batch| {
            batch.len() <= MAX_BATCH_CHANGES
                && batch.iter().map(Vec::len).sum::<usize>() <= MAX_BATCH_BYTES
        }));
        let flat: Vec<Vec<u8>> = batches.into_iter().flatten().collect();
        assert_eq!(flat, changes);
    }

    #[test]
    fn encoded_batch_is_exactly_the_engine_change_bytes() {
        let changes = vec![vec![0, 1, 2, 3], b"automerge".to_vec()];
        let root = ServerRoot::parse("$root:example.org").unwrap();
        let content =
            encoded_change_content(&root, DOC_UUID, ACTOR_NONCE, &changes).expect("encode");
        let decoded: Vec<Vec<u8>> = content["changes"]
            .as_array()
            .expect("changes")
            .iter()
            .map(|value| {
                base64::engine::general_purpose::STANDARD
                    .decode(value.as_str().expect("base64"))
                    .expect("decode")
            })
            .collect();
        assert_eq!(decoded, changes);
        assert_eq!(content["m.relates_to"]["event_id"], "$root:example.org");
        assert!(serde_json::to_vec(&content).unwrap().len() <= MAX_ENVELOPE_BYTES);
    }

    #[test]
    fn large_unicode_paste_crosses_events_without_losing_text() {
        let creator = actor("0a");
        let author = actor("ab");
        let init = init_bytes(&creator);
        let mut writer = in_memory(1);
        writer
            .open_init(&init, &creator, &author)
            .expect("open init");

        let block = "Hello \u{1f600} \u{5d0}\u{5d1}\u{5d2} e\u{301} plain text ".repeat(4);
        let mut expected = String::new();
        let mut changes = Vec::new();
        for _ in 0..300 {
            let change = writer
                .splice_utf16(expected.encode_utf16().count(), 0, &block)
                .expect("splice")
                .expect("change");
            expected.push_str(&block);
            changes.push(change);
        }
        assert!(changes.len() > MAX_BATCH_CHANGES);

        let root = ServerRoot::parse("$root:example.org").unwrap();
        let mut batches = pack_changes(&changes).expect("pack");
        assert!(batches.len() > 1);
        for batch in &batches {
            let content =
                encoded_change_content(&root, DOC_UUID, ACTOR_NONCE, batch).expect("encode");
            assert!(serde_json::to_vec(&content).unwrap().len() <= MAX_ENVELOPE_BYTES);
            let decoded = decode_changes(
                &content["changes"]
                    .as_array()
                    .unwrap()
                    .iter()
                    .map(|value| value.as_str().unwrap().to_owned())
                    .collect::<Vec<_>>(),
            )
            .expect("decode");
            assert_eq!(&decoded, batch);
        }

        let mut reader = DocumentEngine::open(&init, &creator, actor("bc")).expect("reader");
        for batch in batches.drain(..) {
            for change in batch {
                assert!(matches!(
                    reader.ingest(&change, &author),
                    crate::document::engine::IngestOutcome::Applied { .. }
                ));
            }
        }
        assert_eq!(reader.current_text().expect("text"), expected);
    }

    #[test]
    fn queue_write_failure_leaves_edits_unsaved() {
        let now = Instant::now();
        let mut send = DocumentSend::default();
        send.set_root(ServerRoot::parse("$root:example.org").unwrap());
        send.queue_change(b"one".to_vec(), now).unwrap();
        let changes = send
            .take_ready(now + Duration::from_secs(2))
            .unwrap()
            .unwrap();
        assert_eq!(send.write_failed(changes), SendState::Failed);
        assert_eq!(send.unsaved_count(), 1);
        assert_eq!(send.status(), Some(SendState::Failed));
    }

    #[test]
    fn duplicate_sent_callback_does_not_requeue_or_change_state() {
        let mut send = DocumentSend::default();
        assert_eq!(send.admit("txn-1".to_owned()), SendState::SavedLocally);
        assert_eq!(
            send.update("txn-1", QueueOutcome::Sent),
            Some(SendState::Shared)
        );
        assert_eq!(send.update("txn-1", QueueOutcome::Sent), None);
        assert_eq!(send.pending_count(), 1);
        assert_eq!(send.status(), Some(SendState::Shared));
    }

    #[test]
    fn failed_server_send_keeps_one_existing_job() {
        let mut send = DocumentSend::default();
        send.admit("txn-1".to_owned());
        assert_eq!(
            send.update("txn-1", QueueOutcome::Failed),
            Some(SendState::Failed)
        );
        assert_eq!(send.pending_count(), 1);
        assert_eq!(
            send.update("txn-1", QueueOutcome::Retry),
            Some(SendState::Saving)
        );
        assert_eq!(send.pending_count(), 1);
    }

    #[test]
    fn admission_gate_refuses_unjoined_and_power_loss_before_queueing() {
        assert_eq!(admission_gate(true, true), Ok(()));
        assert_eq!(
            admission_gate(false, true),
            Err(SendRefusal::NotJoined)
        );
        assert_eq!(
            admission_gate(true, false),
            Err(SendRefusal::Forbidden)
        );
        assert_eq!(SendRefusal::NotJoined.label(), "not_joined");
        assert_eq!(SendRefusal::Forbidden.label(), "forbidden");
    }

    #[test]
    fn blocked_send_preserves_buffered_and_admitted_work() {
        let now = Instant::now();
        let mut send = DocumentSend::default();
        send.set_root(ServerRoot::parse("$root:example.org").unwrap());
        send.queue_change(b"one".to_vec(), now).unwrap();
        let admitted = send
            .take_ready(now + Duration::from_secs(2))
            .unwrap()
            .unwrap();
        assert_eq!(admitted, vec![b"one".to_vec()]);
        assert_eq!(send.admit("txn-1".to_owned()), SendState::SavedLocally);
        send.queue_change(b"two".to_vec(), now).unwrap();

        send.set_blocked(true);
        assert!(send.is_blocked());
        assert_eq!(
            send.queue_change(b"three".to_vec(), now),
            Err(SendRefusal::Forbidden)
        );
        assert_eq!(
            send.take_ready(now + Duration::from_secs(4)),
            Err(SendRefusal::Forbidden)
        );
        assert_eq!(send.buffered_count(), 1);
        assert_eq!(send.pending_count(), 1);
        assert_eq!(send.status(), Some(SendState::Blocked));

        assert_eq!(
            send.update("txn-1", QueueOutcome::Sent),
            Some(SendState::Shared)
        );
        assert_eq!(send.pending_count(), 1);
        assert_eq!(send.status(), Some(SendState::Blocked));

        send.set_blocked(false);
        assert!(!send.is_blocked());
        let preserved = send
            .take_ready(now + Duration::from_secs(4))
            .unwrap()
            .unwrap();
        assert_eq!(preserved, vec![b"two".to_vec()]);
        assert_eq!(send.buffered_count(), 0);
        assert_eq!(send.status(), Some(SendState::Shared));
    }

    #[test]
    fn durable_root_emits_queued_then_one_sent_terminal() {
        use matrix_sdk::ruma::{api::client::sync::sync_events::msc4186 as v5, event_id, room_id};
        use matrix_sdk::test_utils::mocks::MatrixMockServer;
        use matrix_sdk_base::RequestedRequiredStates;
        use std::time::{Duration, Instant};

        fn raw<T>(value: Value) -> Raw<T> {
            Raw::from_json_string(value.to_string()).unwrap()
        }

        let room = room_id!("!product:localhost");
        let rt = tokio::runtime::Runtime::new().expect("runtime");
        let (server, client) = rt.block_on(async {
            let server = MatrixMockServer::new().await;
            server.mock_room_state_encryption().plain().mount().await;
            server
                .mock_room_send()
                .ok(event_id!("$root:localhost"))
                .mount()
                .await;
            let client = server.client_builder().build().await;
            let me = client.user_id().unwrap().to_string();
            let mut pl_users = serde_json::Map::new();
            pl_users.insert(me.clone(), json!(100));
            let mut response = v5::Response::new("pos-1".to_owned());
            let mut entry = v5::response::Room::default();
            entry.required_state = vec![
                raw(json!({
                    "type": "m.room.create", "state_key": "", "sender": me,
                    "event_id": "$create", "origin_server_ts": 1_700_000_000_000u64,
                    "content": { "creator": me, "room_version": "10" },
                })),
                raw(json!({
                    "type": "m.room.member", "state_key": &me, "sender": me,
                    "event_id": "$me", "origin_server_ts": 1_700_000_000_000u64,
                    "content": { "membership": "join" },
                })),
                raw(json!({
                    "type": "m.room.power_levels", "state_key": "", "sender": me,
                    "event_id": "$pl", "origin_server_ts": 1_700_000_000_000u64,
                    "content": {
                        "users": pl_users, "users_default": 0,
                        "events": {}, "events_default": 0, "state_default": 50,
                        "ban": 50, "kick": 50, "redact": 50, "invite": 50,
                        "notifications": { "room": 50 },
                    },
                })),
            ];
            response.rooms.insert(room.to_owned(), entry);
            client
                .process_sliding_sync_test_helper(&response, &RequestedRequiredStates::default())
                .await
                .expect("sync processed");
            (server, client)
        });
        let dir =
            std::env::temp_dir().join(format!("lightning-document-send-{}", std::process::id()));
        let bridge = crate::RustClient::new(dir).expect("bridge");
        *bridge.client.lock().unwrap() = Some(client);
        let content =
            crate::product_document_content(DOC_UUID, "Meeting notes", ACTOR_NONCE, "AAAA");
        crate::send_typed_product_event(
            &bridge,
            "org.lightning.document",
            room.to_string(),
            content,
            None,
            4242,
        )
        .expect("admitted");

        let started = Instant::now();
        let results = loop {
            let mut found = Vec::new();
            for queue in [&bridge.events, &bridge.command_events] {
                let guard = queue.lock().unwrap();
                for raw in guard.iter() {
                    if let Ok(value) = serde_json::from_str::<Value>(raw) {
                        if value["type"] == json!("product_event_result")
                            && value["op_id"] == json!(4242)
                        {
                            found.push(value);
                        }
                    }
                }
            }
            if found.iter().any(|value| value["terminal"] == json!(true)) {
                break found;
            }
            assert!(
                started.elapsed() < Duration::from_secs(30),
                "no terminal document result: {found:?}"
            );
            std::thread::sleep(Duration::from_millis(20));
        };

        let queued: Vec<_> = results
            .iter()
            .filter(|value| value["stage"] == json!("queued"))
            .collect();
        let terminal: Vec<_> = results
            .iter()
            .filter(|value| value["terminal"] == json!(true))
            .collect();
        assert_eq!(queued.len(), 1, "{results:?}");
        assert_eq!(queued[0]["shared"], json!(false));
        assert_eq!(queued[0]["terminal"], json!(false));
        assert_eq!(terminal.len(), 1, "{results:?}");
        assert_eq!(terminal[0]["stage"], json!("sent"));
        assert_eq!(terminal[0]["shared"], json!(true));
        assert_eq!(terminal[0]["event_id"], json!("$root:localhost"));
        drop(bridge);
        drop(server);
        drop(rt);
    }

    #[test]
    fn send_durable_refuses_denied_power_async_and_unjoined_at_dispatch_without_queueing() {
        use matrix_sdk::{
            ruma::{api::client::sync::sync_events::msc4186 as v5, serde::Raw, RoomId},
            test_utils::mocks::MatrixMockServer,
        };
        use matrix_sdk_base::RequestedRequiredStates;

        let dir = std::env::temp_dir().join(format!("lightning-doc-send-{}", std::process::id()));
        let bridge = crate::RustClient::new(dir).expect("bridge");
        let room_id = RoomId::parse("!docs:localhost").unwrap();
        let (_server, client) = bridge.runtime.block_on(async {
            let server = MatrixMockServer::new().await;
            server.mock_room_state_encryption().plain().mount().await;
            let client = server.client_builder().build().await;
            let own = client.user_id().expect("mock user").to_string();
            let mut response = v5::Response::new("deny-pos".to_owned());
            let mut entry = v5::response::Room::default();
            entry.required_state = vec![
                Raw::from_json_string(json!({
                    "type": "m.room.create", "state_key": "",
                    "event_id": "$create:localhost", "sender": own.clone(),
                    "origin_server_ts": 1, "content": { "room_version": "11" },
                }).to_string()).unwrap(),
                Raw::from_json_string(json!({
                    "type": "m.room.member", "state_key": own.clone(),
                    "event_id": "$join:localhost", "sender": own.clone(),
                    "origin_server_ts": 2, "content": { "membership": "join" },
                }).to_string()).unwrap(),
                Raw::from_json_string(json!({
                    "type": "m.room.power_levels", "state_key": "",
                    "event_id": "$levels:localhost", "sender": own.clone(),
                    "origin_server_ts": 3,
                    "content": {
                        "users": { own.clone(): 0 }, "users_default": 0,
                        "events": { "org.lightning.document.change": 50 },
                        "events_default": 0, "state_default": 50,
                        "ban": 50, "kick": 50, "redact": 50, "invite": 0,
                        "notifications": { "room": 50 },
                    },
                }).to_string()).unwrap(),
            ];
            response.rooms.insert(room_id.clone(), entry);
            client
                .process_sliding_sync_test_helper(&response, &RequestedRequiredStates::default())
                .await
                .unwrap();
            (server, client)
        });
        *bridge.client.lock().unwrap() = Some(client.clone());

        let content = encoded_change_content(
            &ServerRoot::parse("$root:example.org").unwrap(),
            DOC_UUID,
            ACTOR_NONCE,
            &[vec![1, 2, 3]],
        )
        .unwrap();
        send_durable(
            &bridge,
            "org.lightning.document.change".to_owned(),
            room_id.as_str().to_owned(),
            content.clone(),
            41,
        )
        .expect("dispatch accepted");
        let deadline = Instant::now() + Duration::from_secs(10);
        let result = loop {
            let found = bridge
                .events
                .lock()
                .unwrap()
                .iter()
                .chain(bridge.command_events.lock().unwrap().iter())
                .filter_map(|text| serde_json::from_str::<Value>(text).ok())
                .find(|value| value["type"] == "product_event_result" && value["op_id"] == 41);
            if let Some(value) = found {
                break value;
            }
            assert!(Instant::now() < deadline, "no refused result arrived");
            std::thread::sleep(Duration::from_millis(25));
        };
        assert_eq!(result["ok"], false);
        assert_eq!(result["stage"], "refused");
        assert_eq!(result["category"], "forbidden");
        assert_eq!(result["terminal"], true);

        let echoes = bridge
            .runtime
            .block_on(async { client.send_queue().local_echoes().await.expect("echoes") });
        assert!(
            echoes
                .iter()
                .all(|(room, list)| room.as_str() != room_id.as_str() || list.is_empty()),
            "a refused send left a queue entry"
        );

        let error = send_durable(
            &bridge,
            "org.lightning.document.change".to_owned(),
            "!elsewhere:localhost".to_owned(),
            content,
            42,
        )
        .expect_err("unjoined dispatch must be refused");
        assert!(error.contains("not-joined"), "{error}");
        std::thread::sleep(Duration::from_millis(100));
        let leaked = bridge
            .events
            .lock()
            .unwrap()
            .iter()
            .chain(bridge.command_events.lock().unwrap().iter())
            .any(|text| {
            serde_json::from_str::<Value>(text)
                .is_ok_and(|value| value["type"] == "product_event_result" && value["op_id"] == 42)
        });
        assert!(!leaked, "unjoined dispatch produced a result event");
        let echoes = bridge
            .runtime
            .block_on(async { client.send_queue().local_echoes().await.expect("echoes") });
        assert!(
            echoes
                .iter()
                .all(|(room, list)| room.as_str() != "!elsewhere:localhost" || list.is_empty()),
            "unjoined dispatch left a queue entry"
        );
    }
}
