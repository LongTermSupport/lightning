# MatrixRTC sticky-event SDK adapter

Decision record for PJ-RTC-04. It fixes the SDK seam that PJ-RTC-11 must use
before any stable MatrixRTC membership is sent or trusted. No SDK source is
patched by this record.

## Decision

Lightning is pinned to matrix-sdk 0.20.0 (fu167), which carries the
supported MSC4354 seam behind `unstable-msc4354` (enabled on matrix-sdk-ui;
chain in the pinned graph below). 0.18 had no such seam and was not
downported; the "Why 0.18 has no seam" section below is the rejected-state
evidence.

* Receive: use `Room::sticky_events()` / `StickyEvents` from matrix-sdk
  0.20.0 (see "Supported seam"). Do not add a sticky path of our own.
* Send: use `Room::send_raw(..).with_sticky_duration(..)` after checking
  `Client::supports_sticky_events()`.
* Until PJ-RTC-11 wires the adapter, Lightning publishes and reads only the
  legacy `org.matrix.msc3401.call.member` state event. It must not advertise
  stable membership, must not emit `m.rtc.member`, and must not attempt to
  decrypt or key-share from sticky membership.
* The parser in `rust/src/rtc.rs` and the store in `rust/src/sticky.rs`
  stay as tested input validation; they are fed by no production path yet.

This is a dependency decision, not a new product decision: MSC4354/MSC4480 and
the SDK entry points below are the reviewed protocol.

## Pinned graph (rust/Cargo.lock at this branch)

| Crate | Version | Source / checksum |
|---|---|---|
| matrix-client-rust | 0.10.7 | workspace |
| matrix-sdk | 0.20.0 | path `rust/patched/matrix-sdk-0.20.0-lightning` |
| matrix-sdk-base | 0.20.0 | registry `a267449937fe6d4bf51c9d99140d38bd112b0c92436f1d918c67996a5715c69e` |
| matrix-sdk-common | 0.20.0 | registry `e63a6bd9d8e582bd0e7e4805de56293e095bde4de832b1252eb93e05ee93eb52` |
| matrix-sdk-ui | 0.20.0 | registry `2de4c2f1f9c2c72714ef6cb1667bf516bf297e3ddda0db97a13d96ce17785907` |
| matrix-sdk-crypto | 0.20.0 | path `rust/patched/matrix-sdk-crypto-0.20.0-lightning` |
| ruma | 0.18.0 | registry `7b23460f628d871a98817fb3464137a0ca4fe3ca0eb4c208af763e8197ceb46b` |
| ruma-client-api | 0.26.0 | registry `2b5683c0721fbb60a312a3800750a5fcd771989ae114a1c7db9057d5aa5520b0` |
| ruma-events | 0.36.0 | registry `1d67250468a5e7395ec8f24ab0f7e582ac1c7405272a6c0bbdc387f7172684e9` |
| ruma-common | 0.21.0 | registry `74abf470717970204715ca459e6262bfa2914661742a1b76666d393c302a67b7` |

The vendored matrix-sdk is crates.io 0.20.0 plus the local changes in
`rust/patched/README.md` (pagination gap fix, back-pagination count); it
carries MSC4354 unpatched behind `unstable-msc4354`, which `rust/Cargo.toml`
enables on matrix-sdk-ui (`=0.20.0` pin).

Reference implementation: matrix-rust-sdk commit
`2997e7c7ba05d1d154c957fb5a6ef2ce5b17fce3` (2026-09-09, "feat(sticky events):
add MSC4354 sticky events over the MSC4480 sliding sync extension"), first
released in `matrix-sdk-0.20.0` (tag object `12c29ad1b5d9aec29fc2987f9311d20881c4e7b2`,
tag commit `bc1c5da3fbd63c4e9eaa8679bb60c36a8ec58c3b`, 2026-11-25). At that tag:

* matrix-sdk / matrix-sdk-base / matrix-sdk-ui / matrix-sdk-common /
  matrix-sdk-crypto are 0.20.0.
* ruma 0.18.0, ruma-client-api 0.26.0, ruma-events 0.36.0, ruma-common 0.21.0.
* Feature chain: `matrix-sdk-ui/unstable-msc4354` ->
  `matrix-sdk/unstable-msc4354` -> `matrix-sdk-base/unstable-msc4354` ->
  `ruma/unstable-msc4480`.

## Why 0.18 has no seam

`matrix-sdk` 0.18.0:

* `sliding_sync/builder.rs` exposes only `to_device`, `e2ee`, `account_data`,
  `typing`, `receipts` and `thread_subscriptions`; `with_all_extensions` sets
  those and nothing else.
* `sliding_sync/mod.rs` clones the typed `http::request::Extensions` into each
  request and reads only the known fields of `http::response::Extensions`.
* `sliding_sync/client.rs` calls `Client::send(request)` with the ruma v5
  request/response type; there is no raw-body hook.

ruma-client-api 0.24.0:

* `sync_events::v5::request::Extensions` has known fields plus a **private**
  `#[serde(flatten)] other`; a crate outside ruma cannot add or observe the
  MSC4480 extension.
* `sync_events::v5::response::Extensions` has known fields only. Serde drops
  `org.matrix.msc4354.sticky_events` without an error, so the extension never
  reaches `matrix_sdk_base`.
* `message::send_message_event::v3::Request` has no `sticky_duration_ms` query
  field; `delayed_events::delayed_message_event::unstable::Request` has no
  equivalent body field either.

matrix-sdk-base 0.18.0:

* `process_sliding_sync` walks `response.rooms` and the known extension
  fields; it has no sticky module, no pending-decryption lane, no per-room
  sticky map and no room-key retry hook for such events.

matrix-sdk-ui 0.18.0:

* `RoomListService::new_with` constructs its own `SlidingSync` and enables a
  fixed extension set. There is no `unstable-msc4354` feature and no way for
  the application to add an extension to that instance.

What 0.18 does provide, and what the receiver would reuse: the single
`SyncService` sliding-sync loop, and the normal SDK decryption call
`Room::decrypt_event(&Raw<OriginalSyncRoomEncryptedEvent>, _) -> TimelineEvent`.
`TimelineEvent::encryption_info()` yields `EncryptionInfo { sender,
sender_device, verification_state, ... }`. That is the device authority; event
content claims are not.

## Supported seam (matrix-sdk 0.20.0)

### Receive

| Symbol | Use |
|---|---|
| `matrix_sdk::sliding_sync::SlidingSyncBuilder::with_sticky_events_extension` | enables `org.matrix.msc4354.sticky_events`; `with_all_extensions` enables it by default when the feature is on |
| `matrix_sdk_ui::room_list_service::RoomListService` (feature `unstable-msc4354`) | enables the extension on the room-list sliding sync |
| `matrix_sdk::Room::sticky_events() -> StickyEvents` | per-room, memory-only map |
| `StickyEvents::{live, unexpired, subscribe}` | snapshot and live updates; pending decryption is internal to the SDK |
| `StickyEventsUpdate { added, updated, removed }` | one batch per sync response or expiry pass |
| `StickyEvent::{key, event_id, kind, raw, encryption_info, expires_at}` | event identity, decrypted kind and device metadata |
| `StickyKey { sender, event_type, sticky_key }` / `RemovalReason::{Expired, Replaced, RoomLeft}` | map identity and removal cause |

The map is keyed by `(room_id, sender, type, content.sticky_key)`, ordered by
`origin_server_ts + sticky.duration_ms` then event ID, expires entries against
`unsigned.msc4354_sticky_duration_ttl_ms`, keeps encrypted events that cannot
be decrypted yet, and retries them from the room-key stream. It is not
persisted: a restart or a new sliding-sync position re-delivers every live
event.

### Send

| Symbol | Use |
|---|---|
| `matrix_sdk::Client::supports_sticky_events()` | `/versions` feature `org.matrix.msc4354` |
| `Room::send_raw(..).with_sticky_duration(Duration)` | encrypts through the normal room-encryption path, then sends `sticky_duration_ms` |
| `Room::send(..).with_sticky_duration(Duration)` | same for typed content |
| `ruma_client_api::message::send_message_event::v3::Request::sticky_duration_ms` | wire field `org.matrix.msc4354.sticky_duration_ms`, clamped by ruma to 1 hour |

The duration is a query/body parameter only. The server treats an unknown
parameter as a normal event; the client must check `supports_sticky_events`
before choosing the stable lane.

## Adapter contract (PJ-RTC-11 and dependents)

1. **One sync loop.** Use the existing `SyncService`/`RoomListService`; never
   open a second sliding sync, never issue a raw `/sync`, and never write the
   SDK state or event-cache databases.
2. **Account and generation scope.** For every `StickyEventsUpdate`, capture
   the account generation and room before awaiting. Drop the update if the
   account, generation, call lane or room left changed; call
   `StickyStore::retire`/`retire_room` on logout and room leave.
3. **Device authentication.** For encrypted events, `StickyEvent::raw()` is
   the decrypted form and `encryption_info()` is `Some` only after SDK
   decryption. Accept `sender_device` only when `info.sender` equals the
   envelope sender; otherwise pass `authenticated = None` and mark the member
   ineligible for media-key distribution. Never trust `content.device_id`,
   `member.user_id` or `content.user_id`.
4. **TTL.** Feed the store the server-relative remaining lifetime, not a local
   absolute deadline. If the adapter translates 0.20's
   `StickyEvent::expires_at`, compute `remaining_ms = expires_at - now` at
   handoff, clamp to `0..=3_600_000`, and keep the receipt monotonic instant
   so a late decryption cannot extend the entry. Missing or non-positive TTL
   is not joined.
5. **Late decryption.** Rely on the 0.20 pending lane (fed by the SDK's
   room-key stream) or the existing
   `StickyStore::remember_candidate`/`resolve_candidate` pair when the bridge
   feeds the store itself. Do not implement Megolm or Olm; do not request room
   keys with a custom event. The SDK's room-key stream is the only retry
   source.
6. **Redaction, leave and expiry.** A `removed` entry with `RoomLeft` retires
   the room; an explicit redaction (available through the room event stream)
   calls `StickyStore::redact`; `Expired` is already the store's own deadline
   and must not be extended. A replaced tombstone removes the key and blocks
   older arrivals.
7. **No plaintext or key exposure.** No content, key material or ciphertext is
   logged or persisted. The store is memory-only. The bridge emits account,
   room, sender, authenticated device, event ID and remaining TTL only.

## Fixtures and acceptance probe

These are the request/response shapes from the ruma-client-api 0.26.0 types
used by matrix-sdk 0.20.0, and the assertions the later isolated fixture must
run on that dependency. The 0.20.0 pin has landed (fu167); the fixture
itself is still PJ-RTC-11's to run, so nothing here is an executed result.

The sliding sync position and poll timeout are query parameters, not body
fields (`#[ruma_api(query)]` on `Request::pos` and `Request::timeout`; the
timeout is encoded in milliseconds). A resumed request is therefore:

```http
POST /_matrix/client/unstable/org.matrix.simplified_msc3575/sync?pos=s1&timeout=30000
```

with the body (`Request::{conn_id,txn_id,lists,room_subscriptions,extensions}`;
`set_presence` is omitted at its default):

```json
{
  "conn_id": "room-list",
  "lists": {
    "room-list": {
      "ranges": [[0, 19]],
      "timeline_limit": 1
    }
  },
  "extensions": {
    "org.matrix.msc4354.sticky_events": {
      "enabled": true
    }
  }
}
```

`request::StickyEvents` in 0.26.0 has only `enabled`, `limit`, `lists` and
`rooms`; it has no continuation token, and `response::StickyEvents` has no
`next_batch`. Omitting `lists` and `rooms` enables the extension for all lists,
which is what `RoomListService` does. The position token (`Request::pos` and
`Response::pos`) is the only resume point.

Response extension with one encrypted membership:

```json
{
  "pos": "s2",
  "extensions": {
    "org.matrix.msc4354.sticky_events": {
      "rooms": {
        "!call:example.test": {
          "events": [
            {
              "type": "m.room.encrypted",
              "event_id": "$sticky-member",
              "sender": "@alice:example.test",
              "origin_server_ts": 1757920344000,
              "msc4354_sticky": { "duration_ms": 600000 },
              "unsigned": { "msc4354_sticky_duration_ttl_ms": 540000 },
              "content": {
                "algorithm": "m.megolm.v1.aes-sha2",
                "ciphertext": "<Megolm ciphertext>",
                "device_id": "ALICE1",
                "sender_key": "<Curve25519 identity key>",
                "session_id": "<Megolm session id>"
              }
            }
          ]
        }
      }
    }
  }
}
```

The later isolated fixture must prove typed serialization and deserialization
through these exact 0.26.0 types, normal SDK decryption/encryption (no custom
crypto), and position/reconnect behavior: an initial request with `pos: None`
receives the live set, a resumed request carries the previous `Response::pos`,
and a session restart without `pos` receives the still-live set again without
creating duplicates.

Decrypted content that the SDK must yield (the event type is carried inside the
ciphertext; the envelope above is `m.room.encrypted`):

```json
{
  "type": "m.rtc.member",
  "content": {
    "sticky_key": "ALICE1",
    "slot_id": "m.call#room",
    "member": { "id": "ALICE1", "membership": "join" },
    "application": { "type": "m.call", "intent": "m.audio" }
  }
}
```

The probe must assert, from the same response through the real sync/decrypt
path:

1. The event reaches the adapter with `event_id = "$sticky-member"`,
   `sender = "@alice:example.test"`, `sender_device = "ALICE1"` and
   `remaining_ms = 540000` at receipt (not `origin_server_ts + duration`).
2. A response whose `EncryptionInfo.sender` differs from the envelope sender,
   or whose `sender_device` is absent, yields `authenticated = None` and
   `eligible_for_key_distribution() == false`.
3. A redacted event, a `leave` event, a room leave and expiry each remove the
   member; a duplicate delivered through both timeline and extension never
   creates two members.
4. An event without a key is pending and does not enter the visible map; after
   the room key is delivered it resolves with the TTL measured from the
   original receipt, not from decryption.
5. A response without the extension leaves the existing map unchanged and
   still processes rooms normally.
6. After account retirement, an update carrying the retired generation
   returns no member (`StickyIngest::Retired`).

Existing anchors that already cover input validation and retirement:
`rust/src/sticky.rs::account_switch_rejects_the_previous_generation`,
`tombstone_capacity_overflow_is_incomplete`, `candidate_capacity_overflow_is_incomplete`,
`ordering_is_intended_expiry_then_event_id`, and
`rust/src/rtc.rs::key_eligibility_requires_known_encryption_metadata`.

## Rejected alternatives

**Downport the upstream sticky module into matrix-sdk 0.18.** The upstream
commit adds ~1,800 lines in `matrix-sdk-base/src/sticky`, ~220 lines in
`matrix-sdk-base/src/sliding_sync.rs`, ~170 lines in the MSC4186 extension
processor, the room accessor and task, plus the ruma wire types and the
matrix-sdk/matrix-sdk-ui feature plumbing. Lightning vendors only the
matrix-sdk facade; matrix-sdk-base, matrix-sdk-ui, ruma-client-api and
ruma-events are registry crates. The downport would therefore add path patches
for at least `matrix-sdk-base`, `ruma-client-api` and `ruma-events`, and copy
the base response processor and pending redecryptor into the tree, then be
discarded at the 0.20 upgrade. That is not the narrow vendor patch the calls
spec asks for, and it moves crypto-adjacent response handling into an
unreviewed copy.

**Raw wire shim inside `matrix-sdk/src/sliding_sync`.** A wrapper request could
re-serialize the v5 body to add the extension and a wrapper response could
parse the same body as raw JSON, then call `Room::decrypt_event`. It stays on
the single sync loop and is technically possible inside PJ-RTC-11's file
ownership. It is rejected because it duplicates the base response processor,
does not cover send, is not the supported upstream API, and would need its
own retry/lifetime review. Reconsider only if the 0.20 upgrade is rejected for
a non-technical reason, as a separately reviewed fallback.

**Second `/sync` client, custom decryption, or direct SDK database writes.**
Prohibited by the execution contract and the calls spec; no evidence is
needed beyond that.

## Packaging consequences

The 0.20 upgrade landed on fu167: `rust/Cargo.lock` and `cargo-sources.json`
moved with it, and `rust/patched/README.md` records that MSC4354/MSC4480 is
provided by 0.20 behind `unstable-msc4354`, not patched into the vendor.

For the approved 0.20 upgrade (done on fu167):

* Move matrix-sdk, matrix-sdk-base, matrix-sdk-common, matrix-sdk-crypto and
  matrix-sdk-ui to 0.20.0, and ruma/ruma-* to the 0.20.0 lock versions.
* Regenerate `cargo-sources.json` with `scripts/update-cargo-sources.sh`;
  `packaging-ci/tests/test-cargo-sources-lock.py` fails until it matches the
  new lock.
* Enable `unstable-msc4354` in `matrix-sdk-ui` (its chain reaches
  `ruma/unstable-msc4480`); do not enable it on a crate the app does not link.
* Dropped `rust/patched/matrix-sdk-0.18.0-lightning` for
  `rust/patched/matrix-sdk-0.20.0-lightning`; `rust/patched/README.md`,
  `rust/Cargo.toml`'s `[patch.crates-io]` entry and the version-specific
  reasons in `packaging-ci/advisories/triage.toml` were updated with it.
* Re-run the Flathub offline build path; a new registry version must appear in
  the regenerated `cargo-sources.json`, while path crates do not.

For a rejected 0.18 downport the lock would gain path entries for
`matrix-sdk-base` and the ruma crates, which are currently registry crates in
`cargo-sources.json`; the vendor list, advisory triage and offline build would
all need a separate reviewed change.

## Follow-ups

* The SDK 0.18 -> 0.20 upgrade landed on fu167; its full test/packaging
  evidence is that card's landing run.
* PJ-RTC-11 implements the receive adapter against the approved 0.20 symbols
  above, not against 0.18. It must not claim stable support while the adapter
  is absent.
* PJ-RTC-09/stable writer and any trusted-device handoff remain blocked until
  PJ-RTC-11 wires the receive adapter and the bridge proves device
  authentication; the 0.20.0 send/receive symbols above are available.
* Legacy MatrixRTC and legacy 1:1 calls continue unchanged.
