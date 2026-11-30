//! Room identity-warning subscriptions.
//!
//! One SDK subscription per visible room, owned by the integrated room-view
//! registry and cancelled with the last visible view. The stream controls
//! warning membership only: `Pinned`, `Verified` and membership removal drop a
//! warning and are never reported as trust facts.

use std::{
    collections::{BTreeMap, VecDeque},
    sync::{
        atomic::{AtomicU64, Ordering},
        Arc, Mutex,
    },
};

use futures_util::{FutureExt, Stream, StreamExt};
use matrix_sdk_base::crypto::{IdentityState, IdentityStatusChange};
use serde_json::{json, Value};

use crate::EventQueueRef;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WarningKind {
    PinViolation,
    VerificationViolation,
}

impl WarningKind {
    fn as_str(self) -> &'static str {
        match self {
            Self::PinViolation => "pin_violation",
            Self::VerificationViolation => "verification_violation",
        }
    }

    fn from_state(state: &IdentityState) -> Option<Self> {
        match state {
            IdentityState::PinViolation => Some(Self::PinViolation),
            IdentityState::VerificationViolation => Some(Self::VerificationViolation),
            IdentityState::Pinned | IdentityState::Verified => None,
        }
    }
}

struct Subscription {
    generation: u64,
    epoch: u64,
    revision: u64,
    warnings: BTreeMap<String, WarningKind>,
    abort: Option<tokio::task::AbortHandle>,
}

#[derive(Default)]
struct Inner {
    rooms: BTreeMap<String, Subscription>,
}

/// Tracks one subscription per room the timeline registry reports as visible.
pub struct Registry {
    epoch: AtomicU64,
    next_generation: AtomicU64,
    inner: Mutex<Inner>,
}

impl Registry {
    pub fn new() -> Self {
        Self {
            epoch: AtomicU64::new(1),
            next_generation: AtomicU64::new(0),
            inner: Mutex::new(Inner::default()),
        }
    }

    /// Reconciles subscriptions with the authoritative visible-room list.
    /// Returns only rooms that need a new task, so repeated idempotent opens
    /// never count as new ownership. Retired rooms are aborted and their
    /// queued events removed under the same lock as `publish_*`.
    pub fn sync_visible(
        &self,
        events: &EventQueueRef,
        visible: &[String],
    ) -> Vec<(String, u64)> {
        let Ok(mut inner) = self.inner.lock() else {
            return Vec::new();
        };
        let epoch = self.epoch.load(Ordering::SeqCst);
        let mut retired = Vec::new();
        inner.rooms.retain(|room, sub| {
            let keep = visible.iter().any(|id| id == room) && sub.epoch == epoch;
            if !keep {
                if let Some(abort) = sub.abort.take() {
                    abort.abort();
                }
                retired.push(room.clone());
            }
            keep
        });
        if !retired.is_empty() {
            purge_identity_events(events, Some(&retired));
        }
        let mut starts = Vec::new();
        for room in visible {
            if inner.rooms.contains_key(room) {
                continue;
            }
            let generation = self.next_generation.fetch_add(1, Ordering::SeqCst) + 1;
            inner.rooms.insert(
                room.clone(),
                Subscription {
                    generation,
                    epoch,
                    revision: 0,
                    warnings: BTreeMap::new(),
                    abort: None,
                },
            );
            starts.push((room.clone(), generation));
        }
        starts
    }

    pub fn attach(
        &self,
        room_id: &str,
        generation: u64,
        abort: tokio::task::AbortHandle,
    ) {
        if let Ok(mut inner) = self.inner.lock() {
            if let Some(sub) = inner.rooms.get_mut(room_id) {
                if sub.generation == generation {
                    sub.abort = Some(abort);
                    return;
                }
            }
        }
        abort.abort();
    }

    /// Account change or shutdown: retire every subscription and queued event.
    pub fn clear(&self, events: &EventQueueRef) {
        self.epoch.fetch_add(1, Ordering::SeqCst);
        let Ok(mut inner) = self.inner.lock() else { return };
        for (_, sub) in std::mem::take(&mut inner.rooms) {
            if let Some(abort) = sub.abort {
                abort.abort();
            }
        }
        purge_identity_events(events, None);
    }

    pub fn live_handlers(&self) -> usize {
        self.inner.lock().map(|inner| inner.rooms.len()).unwrap_or(0)
    }

    pub fn is_current(&self, room_id: &str, generation: u64) -> bool {
        self.inner.lock().map_or(false, |inner| {
            inner
                .rooms
                .get(room_id)
                .is_some_and(|sub| sub.generation == generation)
        })
    }

    pub fn publish_snapshot(
        &self,
        events: &EventQueueRef,
        room_id: &str,
        generation: u64,
        changes: &[IdentityStatusChange],
    ) -> bool {
        self.publish(events, room_id, generation, changes, true)
    }

    pub fn publish_update(
        &self,
        events: &EventQueueRef,
        room_id: &str,
        generation: u64,
        changes: &[IdentityStatusChange],
    ) -> bool {
        self.publish(events, room_id, generation, changes, false)
    }

    /// Reports a subscription that could not start. Category labels only, so
    /// no SDK error text can reach the UI.
    pub fn publish_failed(
        &self,
        events: &EventQueueRef,
        room_id: &str,
        generation: u64,
        category: &str,
    ) -> bool {
        let Ok(mut inner) = self.inner.lock() else {
            return false;
        };
        let Some(sub) = inner.rooms.get_mut(room_id) else {
            return false;
        };
        if sub.generation != generation || sub.epoch != self.epoch.load(Ordering::SeqCst) {
            return false;
        }
        sub.revision = sub.revision.saturating_add(1);
        let event = json!({
            "type": "identity_warnings",
            "room_id": room_id,
            "view_generation": generation,
            "lifecycle": sub.epoch,
            "revision": sub.revision,
            "state": "failed",
            "complete": false,
            "category": category,
        });
        crate::enqueue(events, event);
        true
    }

    /// Validation, revision update and enqueue stay under the registry lock so
    /// a last-view close cannot interleave between them. Returns false only
    /// for a retired/stale subscription; an unchanged current batch returns
    /// true without emitting, so the stream keeps running.
    fn publish(
        &self,
        events: &EventQueueRef,
        room_id: &str,
        generation: u64,
        changes: &[IdentityStatusChange],
        snapshot: bool,
    ) -> bool {
        let Ok(mut inner) = self.inner.lock() else {
            return false;
        };
        let Some(sub) = inner.rooms.get_mut(room_id) else {
            return false;
        };
        if sub.generation != generation || sub.epoch != self.epoch.load(Ordering::SeqCst) {
            return false;
        }
        let mut added = Vec::new();
        let mut removed = Vec::new();
        for change in changes {
            let user = change.user_id.to_string();
            match WarningKind::from_state(&change.changed_to) {
                Some(kind) => {
                    if sub.warnings.insert(user.clone(), kind) != Some(kind) {
                        added.push(json!({
                            "user_id": user,
                            "kind": kind.as_str(),
                        }));
                    }
                }
                None => {
                    if sub.warnings.remove(&user).is_some() {
                        removed.push(json!(user));
                    }
                }
            }
        }
        if !snapshot && added.is_empty() && removed.is_empty() {
            return true;
        }
        sub.revision = sub.revision.saturating_add(1);
        let warnings: Vec<Value> = sub
            .warnings
            .iter()
            .map(|(user, kind)| json!({ "user_id": user, "kind": kind.as_str() }))
            .collect();
        let event = json!({
            "type": "identity_warnings",
            "room_id": room_id,
            "view_generation": generation,
            "lifecycle": sub.epoch,
            "revision": sub.revision,
            "state": if snapshot { "ready" } else { "update" },
            "complete": snapshot,
            "warnings": warnings,
            "added": added,
            "removed": removed,
        });
        crate::enqueue(events, event);
        true
    }
}

impl Default for Registry {
    fn default() -> Self {
        Self::new()
    }
}

impl Drop for Registry {
    fn drop(&mut self) {
        if let Ok(mut inner) = self.inner.lock() {
            for (_, sub) in std::mem::take(&mut inner.rooms) {
                if let Some(abort) = sub.abort {
                    abort.abort();
                }
            }
        }
    }
}

/// Drops warning events a retired room can no longer deliver.
fn purge_identity_events(events: &EventQueueRef, rooms: Option<&[String]>) {
    let Ok(mut queue) = events.lock() else { return };
    queue.retain(|line| {
        if !line.contains("identity_warnings") {
            return true;
        }
        let Ok(value) = serde_json::from_str::<Value>(line) else {
            return true;
        };
        if value.get("type").and_then(Value::as_str) != Some("identity_warnings") {
            return true;
        }
        let Some(rooms) = rooms else { return false };
        let room = value.get("room_id").and_then(Value::as_str).unwrap_or("");
        !rooms.iter().any(|retired| retired == room)
    });
}

/// Consumes one SDK identity-status stream. The SDK yields nothing for an
/// empty initial snapshot, so the first poll decides between ready-empty and
/// the first batch before any update can arrive.
pub async fn drive<S>(
    registry: Arc<Registry>,
    events: EventQueueRef,
    room_id: String,
    generation: u64,
    stream: S,
) where
    S: Stream<Item = Vec<IdentityStatusChange>>,
{
    futures_util::pin_mut!(stream);
    let first = stream.next().now_or_never();
    let initial: &[IdentityStatusChange] = match &first {
        Some(Some(batch)) => batch.as_slice(),
        _ => &[],
    };
    if !registry.publish_snapshot(&events, &room_id, generation, initial) {
        return;
    }
    if matches!(first, Some(None)) {
        return;
    }
    while let Some(batch) = stream.next().await {
        if !registry.publish_update(&events, &room_id, generation, &batch) {
            break;
        }
    }
}

#[cfg(test)]
mod tests {
    use std::{
        collections::VecDeque,
        sync::{Arc, Mutex},
        task::Poll,
    };

    use futures_util::stream;
    use matrix_sdk::ruma::UserId;
    use matrix_sdk_base::crypto::{IdentityState, IdentityStatusChange};
    use serde_json::Value;

    use super::*;

    fn queue() -> EventQueueRef {
        Arc::new(Mutex::new(VecDeque::new()))
    }

    fn take(events: &EventQueueRef) -> Vec<Value> {
        let mut guard = events.lock().unwrap();
        guard
            .drain(..)
            .map(|line| serde_json::from_str(&line).unwrap())
            .collect()
    }

    fn change(user: &str, state: IdentityState) -> IdentityStatusChange {
        IdentityStatusChange {
            user_id: UserId::parse(user).unwrap().to_owned(),
            changed_to: state,
        }
    }

    fn rooms(ids: &[&str]) -> Vec<String> {
        ids.iter().map(|id| (*id).to_owned()).collect()
    }

    async fn drive_all(
        registry: Arc<Registry>,
        events: EventQueueRef,
        room: &str,
        generation: u64,
        batches: Vec<Vec<IdentityStatusChange>>,
    ) {
        drive(
            registry,
            events,
            room.to_owned(),
            generation,
            stream::iter(batches),
        )
        .await;
    }

    #[tokio::test]
    async fn empty_initial_snapshot_is_ready_not_loading() {
        let registry = Arc::new(Registry::new());
        let events = queue();
        let generation = registry.sync_visible(&events, &rooms(&["!room:example.org"]))[0].1;

        drive_all(registry.clone(), events.clone(), "!room:example.org", generation, vec![]).await;

        let events = take(&events);
        assert_eq!(events.len(), 1, "an empty subscription still completes once");
        assert_eq!(events[0]["state"], "ready");
        assert_eq!(events[0]["complete"], true);
        assert_eq!(events[0]["revision"], 1);
        assert_eq!(events[0]["warnings"], serde_json::json!([]));
        assert_eq!(registry.live_handlers(), 1);
    }

    #[tokio::test]
    async fn nonempty_initial_snapshot_reports_each_warning_kind() {
        let registry = Arc::new(Registry::new());
        let events = queue();
        let generation = registry.sync_visible(&events, &rooms(&["!room:example.org"]))[0].1;

        drive_all(
            registry.clone(),
            events.clone(),
            "!room:example.org",
            generation,
            vec![vec![
                change("@bob:example.org", IdentityState::PinViolation),
                change("@carol:example.org", IdentityState::VerificationViolation),
            ]],
        )
        .await;

        let events = take(&events);
        assert_eq!(events.len(), 1);
        assert_eq!(events[0]["state"], "ready");
        assert_eq!(events[0]["complete"], true);
        assert_eq!(events[0]["warnings"].as_array().unwrap().len(), 2);
        let kinds: Vec<&str> = events[0]["added"]
            .as_array()
            .unwrap()
            .iter()
            .map(|entry| entry["kind"].as_str().unwrap())
            .collect();
        assert!(kinds.contains(&"pin_violation"));
        assert!(kinds.contains(&"verification_violation"));
    }

    #[tokio::test]
    async fn pending_first_poll_is_ready_empty_then_updates_are_revisioned() {
        let registry = Arc::new(Registry::new());
        let events = queue();
        let generation = registry.sync_visible(&events, &rooms(&["!room:example.org"]))[0].1;
        let mut polls = 0;
        let stream = stream::poll_fn(move |_cx| {
            polls += 1;
            match polls {
                1 => Poll::Pending,
                2 => Poll::Ready(Some(vec![change(
                    "@bob:example.org",
                    IdentityState::PinViolation,
                )])),
                _ => Poll::Ready(None),
            }
        });

        drive(
            registry.clone(),
            events.clone(),
            "!room:example.org".to_owned(),
            generation,
            stream,
        )
        .await;

        let events = take(&events);
        assert_eq!(events.len(), 2);
        assert_eq!(events[0]["state"], "ready");
        assert_eq!(events[0]["complete"], true);
        assert_eq!(events[0]["revision"], 1);
        assert_eq!(events[0]["warnings"], serde_json::json!([]));
        assert_eq!(events[1]["state"], "update");
        assert_eq!(events[1]["complete"], false);
        assert_eq!(events[1]["revision"], 2);
        assert_eq!(events[1]["added"][0]["user_id"], "@bob:example.org");
    }

    #[tokio::test]
    async fn pinned_after_pin_violation_removes_the_warning_without_trust() {
        let registry = Arc::new(Registry::new());
        let events = queue();
        let generation = registry.sync_visible(&events, &rooms(&["!room:example.org"]))[0].1;

        drive_all(
            registry.clone(),
            events.clone(),
            "!room:example.org",
            generation,
            vec![
                vec![change("@bob:example.org", IdentityState::PinViolation)],
                vec![change("@bob:example.org", IdentityState::Pinned)],
            ],
        )
        .await;

        let events = take(&events);
        assert_eq!(events.len(), 2);
        assert_eq!(events[1]["state"], "update");
        assert_eq!(events[1]["removed"], serde_json::json!(["@bob:example.org"]));
        assert_eq!(events[1]["warnings"], serde_json::json!([]));
        let rendered = serde_json::to_string(&events).unwrap();
        assert!(!rendered.contains("verified"));
        assert!(!rendered.contains("trusted"));
    }

    #[tokio::test]
    async fn verified_after_verification_violation_removes_the_warning_without_trust() {
        let registry = Arc::new(Registry::new());
        let events = queue();
        let generation = registry.sync_visible(&events, &rooms(&["!room:example.org"]))[0].1;

        drive_all(
            registry.clone(),
            events.clone(),
            "!room:example.org",
            generation,
            vec![
                vec![change(
                    "@carol:example.org",
                    IdentityState::VerificationViolation,
                )],
                vec![change("@carol:example.org", IdentityState::Verified)],
            ],
        )
        .await;

        let events = take(&events);
        assert_eq!(events.len(), 2);
        assert_eq!(events[1]["removed"], serde_json::json!(["@carol:example.org"]));
        assert_eq!(events[1]["warnings"], serde_json::json!([]));
    }

    #[tokio::test]
    async fn duplicate_opens_are_idempotent_and_the_final_close_retires() {
        let registry = Registry::new();
        let events = queue();
        let first = registry.sync_visible(&events, &rooms(&["!room:example.org"]));
        assert_eq!(first.len(), 1);
        assert!(registry
            .sync_visible(&events, &rooms(&["!room:example.org"]))
            .is_empty());
        assert_eq!(registry.live_handlers(), 1);

        assert!(registry.publish_snapshot(
            &events,
            "!room:example.org",
            first[0].1,
            &[change("@bob:example.org", IdentityState::PinViolation)],
        ));
        assert_eq!(take(&events).len(), 1);

        assert!(registry.sync_visible(&events, &[]).is_empty());
        assert_eq!(registry.live_handlers(), 0);
        assert!(take(&events).is_empty(), "the closed room's event was discarded");
        assert!(!registry.publish_update(
            &events,
            "!room:example.org",
            first[0].1,
            &[change("@bob:example.org", IdentityState::Pinned)],
        ));
    }

    #[tokio::test]
    async fn reload_retires_the_other_open_room_and_keeps_the_target() {
        let registry = Registry::new();
        let events = queue();
        let starts = registry.sync_visible(
            &events,
            &rooms(&["!reload:example.org", "!other:example.org"]),
        );
        let reload_generation = starts[0].1;
        let other_generation = starts[1].1;
        assert!(registry.publish_snapshot(
            &events,
            "!reload:example.org",
            reload_generation,
            &[change("@bob:example.org", IdentityState::PinViolation)],
        ));
        assert!(registry.publish_snapshot(
            &events,
            "!other:example.org",
            other_generation,
            &[change("@carol:example.org", IdentityState::PinViolation)],
        ));

        assert!(registry
            .sync_visible(&events, &rooms(&["!reload:example.org"]))
            .is_empty());
        assert_eq!(registry.live_handlers(), 1);
        assert!(registry.is_current("!reload:example.org", reload_generation));
        assert!(!registry.is_current("!other:example.org", other_generation));
        let queued = take(&events);
        assert_eq!(queued.len(), 1);
        assert_eq!(queued[0]["room_id"], "!reload:example.org");
    }

    #[tokio::test]
    async fn close_then_reopen_discards_old_generation_and_queued_events() {
        let registry = Registry::new();
        let events = queue();
        let old = registry.sync_visible(&events, &rooms(&["!room:example.org"]))[0].1;
        assert!(registry.publish_snapshot(
            &events,
            "!room:example.org",
            old,
            &[change("@bob:example.org", IdentityState::PinViolation)],
        ));

        assert!(registry.sync_visible(&events, &[]).is_empty());
        assert!(take(&events).is_empty());

        let new = registry.sync_visible(&events, &rooms(&["!room:example.org"]))[0].1;
        assert_ne!(old, new);
        assert!(!registry.publish_snapshot(&events, "!room:example.org", old, &[]));
        assert!(registry.publish_snapshot(&events, "!room:example.org", new, &[]));
        assert_eq!(take(&events).len(), 1);
    }

    #[tokio::test]
    async fn account_change_retires_every_generation() {
        let registry = Registry::new();
        let events = queue();
        let old = registry.sync_visible(&events, &rooms(&["!room:example.org"]))[0].1;
        registry.clear(&events);
        let new = registry.sync_visible(&events, &rooms(&["!room:example.org"]))[0].1;

        assert_ne!(old, new);
        assert_eq!(registry.live_handlers(), 1);
        assert!(!registry.publish_snapshot(&events, "!room:example.org", old, &[]));
        assert!(registry.publish_snapshot(&events, "!room:example.org", new, &[]));
    }

    #[tokio::test]
    async fn every_visible_room_has_its_own_single_subscription() {
        let registry = Registry::new();
        let events = queue();
        let starts = registry.sync_visible(&events, &rooms(&["!one:example.org", "!two:example.org"]));
        assert_eq!(starts.len(), 2);
        assert_eq!(registry.live_handlers(), 2);

        registry.sync_visible(&events, &rooms(&["!two:example.org"]));
        assert_eq!(registry.live_handlers(), 1);
        registry.sync_visible(&events, &[]);
        assert_eq!(registry.live_handlers(), 0);
    }

    #[tokio::test]
    async fn harmless_update_keeps_the_stream_and_a_later_violation_arrives() {
        let registry = Arc::new(Registry::new());
        let events = queue();
        let generation = registry.sync_visible(&events, &rooms(&["!room:example.org"]))[0].1;

        drive_all(
            registry.clone(),
            events.clone(),
            "!room:example.org",
            generation,
            vec![
                vec![],
                vec![change("@bob:example.org", IdentityState::Pinned)],
                vec![change("@bob:example.org", IdentityState::PinViolation)],
            ],
        )
        .await;

        let events = take(&events);
        assert_eq!(events.len(), 2);
        assert_eq!(events[0]["state"], "ready");
        assert_eq!(events[0]["warnings"], serde_json::json!([]));
        assert_eq!(events[1]["state"], "update");
        assert_eq!(events[1]["added"][0]["user_id"], "@bob:example.org");
        assert_eq!(events[1]["added"][0]["kind"], "pin_violation");
    }

    #[tokio::test]
    async fn failed_subscription_is_categorized_without_sdk_text() {
        let registry = Registry::new();
        let events = queue();
        let generation = registry.sync_visible(&events, &rooms(&["!room:example.org"]))[0].1;
        assert!(registry.publish_failed(
            &events,
            "!room:example.org",
            generation,
            "subscribe_failed",
        ));
        let events = take(&events);
        assert_eq!(events[0]["state"], "failed");
        assert_eq!(events[0]["category"], "subscribe_failed");
        assert!(events[0].get("message").is_none());
    }
}
