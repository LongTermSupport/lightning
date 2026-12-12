`matrix-sdk-0.20.0-lightning/` is the crates.io `matrix-sdk` 0.20.0 package with
local changes, not upstream. First ("known page after its gap"): in
`event_cache/caches/room/pagination.rs` a back-paginated page is dropped, and
its gap resolved, when every event in it is already stored after the gap being
filled, whoever sent them. Upstream keeps such a page when all of it is our
own and moves the events to the gap, which misorders the room when an older
gap is filled after a newer one already covered it. Events stored before the
gap, as the send queue's are, keep upstream's behaviour. Second:
`RoomEventCache::network_back_pagination_count()` exposes a per-cache count of
`/messages` requests so the host's opt-in pagination trace can tell a network
page that inserted nothing from a local start.

The 0.18 package also carried upstream commit 83e14bf13 ("The EventCache
receives RoomUpdates from the sync flow"); 0.19 and later include it, so it is
no longer patched. Remove the pagination change and the `[patch.crates-io]`
entry in `rust/Cargo.toml` when a matrix-sdk release includes it.

`matrix-sdk-crypto-0.20.0-lightning/` is the crates.io `matrix-sdk-crypto`
0.20.0 package with one local change, ported from the 0.18 patch: when a
MatrixRTC call media key is refused because its sender device does not meet
the trust requirement, the crypto layer reports the authenticated room,
sender and device to a receipt hook the app registers, without exposing the
key. Upstream drops the event before any handler can see its type or room.
`rust/src/rtc.rs` turns a receipt for the live call registration into that
call's media-block warning and never installs a refused key. No cryptography
changes. Remove it and its `[patch.crates-io]` entry when a matrix-sdk-crypto
release includes the hook.

`matrix-sdk-sqlite-0.20.0-lightning/` is the crates.io `matrix-sdk-sqlite`
0.20.0 package with local changes, ported from the 0.18 patch (see its
`PROVENANCE.md`): `SqliteStoreConfig::connection_key` and the internal
`ConnectionKey` type — `connection::Manager::create` applies the SQLCipher
key with `PRAGMA key` before the connection's first schema query and verifies
that the linked SQLite is SQLCipher; `close_connections`/`reopen_connections`
retain the key because every store keeps its `ConnectionKey` — plus
`migration::copy_plain_database_to_encrypted`, a schema-agnostic
plaintext-to-SQLCipher copy using SQLCipher's `sqlcipher_export`, with
explicit `page_size`, `auto_vacuum`, `user_version` and `application_id`
handling and post-copy keyed verification. The SDK value cipher (`Secret`,
`SqliteStoreConfig::key`/`passphrase`) and the SQLCipher connection key are
separate layers; the patch does not change the former.

Another local change adds `EventCache::clear_room`: it empties one room's
events and reloads its caches without dropping the cache or its subscribers,
the per-room equivalent of `clear_all_rooms`. `forget_room` removes the caches,
which cannot be recreated afterwards.

MSC4354 sticky events are not patched here. matrix-sdk 0.20 provides the seam
behind the `unstable-msc4354` feature, enabled through matrix-sdk-ui:
`Room::sticky_events()`, `StickyEvents`, `Room::send_raw(..).with_sticky_duration`
and `Client::supports_sticky_events()`. See `docs/matrixrtc-sdk-adapter.md`.
