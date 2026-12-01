# Outbox and transfers

## SDK send queue capabilities

The matrix-sdk 0.18 send queue is the only owner of queued Matrix sends and
their transaction ids. Lightning adds no second queue and no message-body
journal (`rust/patched/matrix-sdk-0.18.0-lightning/src/send_queue/`).

**Persistence owner.** `RoomSendQueue::send()` writes the request to the
client's SDK state store (`save_send_queue_request`) before it returns a
`SendHandle`. Attachment bytes live in the SDK media store. "Enqueue
acknowledged" therefore means *stored locally under a transaction id*; it is
not remote acceptance. A send is accepted only when the queue emits
`SentEvent { transaction_id, event_id }`.

**Snapshot and updates.** `SendQueue::subscribe()` is a client-wide broadcast
of `SendQueueUpdate { room_id, update }`. `RoomSendQueue::subscribe()` returns
`(Vec<LocalEcho>, Receiver<RoomSendQueueUpdate>)`: a snapshot followed by
per-room updates (`NewLocalEvent`, `ReplacedLocalEvent`,
`CancelledLocalEvent`, `SendError`, `RetryEvent`, `SentEvent`). Take the
subscription before reading the snapshot, or an update can fall between them.
`SendQueue::local_echoes()` returns `Result<BTreeMap<RoomId, Vec<LocalEcho>>>`.
It also instantiates a send queue for every room with unsent requests
(`for_room`), and a room queue spawned while the queue is enabled starts
sending: a global snapshot is not side-effect free.

**Empty is not healthy.** `local_echoes()` (and the startup respawn) swallow a
storage error while loading room ids and substitute an empty list:

```rust
self.client.state_store().load_rooms_with_unsent_requests().await.unwrap_or_else(
    |err| {
        warn!("error when loading rooms with unsent requests: {err}");
        Vec::new()
    },
);
```

So an empty result can mean an empty queue or an unreadable store. A projection
needs its own storage-health result and must keep the last known state while
reporting unavailable storage.

**Transaction id lifetime.** A transaction id is generated once at enqueue,
persists across recoverable retries, `unwedge()` and process restarts, and is
removed only when the request is sent or cancelled. It is public on
`LocalEcho.transaction_id`; `SendHandle` keeps its own copy private in 0.18, so
there is no public accessor and none may be invented by parsing `Debug`
output. A handle is obtained from the echo:
`LocalEchoContent::Event { send_handle, .. }`.

**Failure representation.** A transient failure (`5xx`, `429`, network) emits
`SendError { is_recoverable: true }`; the request stays in the store and the
room's queue disables itself until re-enabled. A terminal failure (`4xx` and
other permanent errors) persists a `QueueWedgeError` on the request, surfaced
as `LocalEchoContent::Event { send_error: Some(..) }`; the queue skips it.
`SendHandle::unwedge()` clears the wedge and wakes the queue, but the room
queue must also be re-enabled or the wake is lost.

**Abort and un-wedge.** `SendHandle::abort()` on a still-unsent request removes
it from the store and returns `true`. On a request already in flight,
`cancel_event` does not remove it: it stores a dependent `RedactEvent` and
returns `true`, so the redaction is sent after the event if the send succeeds.
Lightning's `cancel_unsent` deletes that dependent request and reports
`TooLate(event_id)` instead of redacting. If the in-flight send turns out to
have failed, `cancel_unsent` retries `abort()` and reports `Aborted` or
`TooLate(None)`; a lagged or closed update channel reports `TooLate(None)`,
which is an unknown outcome. After `SentEvent` the request is gone and
`abort()` returns `false`. Aborting a sent event must never silently become a
redaction.

**Send routes.** Reaching the queue today:

- timeline text and replies (`Timeline::send` / `send_reply`);
- timeline and thread attachments, explicitly with `.use_send_queue()`;
- the bounded acked text path (`mx_rust_send_text_acked` →
  `sendrecovery::enqueue_watched` / `settle_acked`).

Not reaching the queue: `mx_rust_room_send_message` (`Room::send`) and
`mx_rust_room_send_attachment_bytes` (`Room::send_attachment`) send directly;
redactions use `Room::redact`.

**Retry paths that need an open timeline.** `TimelineRegistry::retry_send` and
`cancel_send` call `timeline_for(&room_id)` and locate the handle from the open
timeline's items; `TimelineModel::retrySend`/`cancelSend` invoke them with a row
transaction id. An account-wide outbox cannot use these for a room that is not
open; it must resolve the handle from `local_echoes()` within the same account
and lifecycle.

**Startup respawn.** `resume_unsent_requests()` calls
`respawn_tasks_for_rooms_with_unsent_requests()` after login and OAuth restore.
It starts a send task for every stored room with unsent requests, but returns
early when the send queue is globally disabled. Persisted requests are
otherwise only picked up when their room queue is opened for the first time.

**Unknown outcome.** The client can see a failure (timeout or lost response)
after the homeserver already accepted the event. The queue then either keeps
the request (recoverable failure, resent with the same transaction id) or
wedges it (unreadable/permanent error). Neither state proves the event is
absent, so the outbox must expose "outcome unknown" rather than "failed" or
"sent"; only a `SentEvent` or a reconciled event id proves acceptance. The
server deduplicates by transaction id, so resending the same id is safe.

## Outbox projection contract (REL-O02)

`rust/src/outbox.rs` holds a per-`RustClient` read model of the active
account's send queue. It is rebuilt when a session is installed and dropped on
logout/shutdown. Rows are keyed by `(room_id, transaction_id)`; a terminal row
is kept (bounded) so a duplicate terminal event stays one row and a cancel
after the send can answer `too_late`. If the SDK has requests for a room but no
room object, the projection uses its stored requests with actions disabled
and health `partial`. A failed state-store read keeps the previous rows and
sets health to `unavailable`. An active row that leaves the queue without a
terminal update becomes `unknown`.

Only `LocalEchoContent::Event` rows are projected; redactions and reactions are
not outbox messages. The SDK global broadcast carries no `MediaUpload`
progress (that event is per-room only), so `progress` is null and a queued
request stays `queued` until an error or `sent` update arrives.

### FFI

```c
char *mx_rust_outbox_snapshot(void *client, unsigned long long op_id);
char *mx_rust_outbox_retry(void *client, const char *room_id,
                           const char *transaction_id,
                           unsigned long long op_id);
char *mx_rust_outbox_cancel(void *client, const char *room_id,
                            const char *transaction_id,
                            unsigned long long op_id);
```

Each returns `""` when dispatched or `"error: ..."` when there is no active
session. The answer arrives on the existing event poll as one `outbox_update`
object. Snapshot and both actions use the current account only; a
missing/stale `(room, transaction)` is a category, never a new send. Actions
capture the lifecycle at dispatch and are dropped if it changed.
An in-flight cancellation can report `unknown` while publication is unresolved.
Outbox cancellation uses the SDK's unsent-only guard and never schedules a
redaction.

### `outbox_update` schema

```json
{
  "type": "outbox_update",
  "action": "snapshot" | "update" | "retry" | "cancel",
  "op_id": 0,
  "lifecycle": 1,
  "revision": 3,
  "health": "healthy" | "partial" | "unavailable",
  "rows": [
    {
      "room_id": "!room:example.org",
      "transaction_id": "…",
      "thread_root": "$root" | null,
      "kind": "text" | "attachment" | "other",
      "preview": "in-memory text, at most 120 characters; empty for non-text",
      "attachment": {
        "mime": "image/png",
        "size": 4096,
        "filename": "display name only, no directory"
      } | null,
      "state": "queued" | "sending" | "waiting_retry" | "action_needed" |
               "cancelling" | "sent" | "unknown",
      "progress": { "current": 0, "total": 0 } | null,
      "retryable": false,
      "cancelable": true,
      "error_category": "network" | "rate_limited" | "forbidden" | "invalid" |
                        "not_found" | "unrecognized" | "unsupported_media" |
                        "media_unavailable" | "unverified_devices" |
                        "verification_required" | "server_refused" |
                        "action_needed" | null
    }
  ]
}
```

`op_id` echoes the caller's id (0 for unsolicited live updates). `revision`
strictly increases for each emitted state change. `retry` adds
`"category": "retried" | "too_late" | "not_found" | "unknown"`; `cancel` adds
`"category": "removed" | "too_late" | "not_found" | "unknown"`. After a
`removed` cancel the row is gone; after `too_late` it is `sent`; after
`unknown` it is `unknown`.

Privacy: preview comes only from the queue's in-memory event content; it is
truncated, attachments keep a display name with any directory removed, and
nothing here is written to disk or logged. `error_category` is a fixed
category, never server text or identifiers.
