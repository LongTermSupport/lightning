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

Another local change adds `EventCache::clear_room`: it empties one room's
events and reloads its caches without dropping the cache or its subscribers,
the per-room equivalent of `clear_all_rooms`. `forget_room` removes the caches,
which cannot be recreated afterwards.

MSC4354 sticky events are not patched here. matrix-sdk 0.20 provides the seam
behind the `unstable-msc4354` feature, enabled through matrix-sdk-ui:
`Room::sticky_events()`, `StickyEvents`, `Room::send_raw(..).with_sticky_duration`
and `Client::supports_sticky_events()`. See `docs/matrixrtc-sdk-adapter.md`.
