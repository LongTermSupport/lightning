# Account store ownership

An account's SDK data lives in `<app data>/<slug>/matrix-rust-sdk-store/`
(`src/storage/AppDataPaths.cpp`, `kRustStoreName`). Account removal
(`removeAccountRustState`) closes the SDK stores and deletes that directory, so
every row below marked *yes* under **Account removal** goes with the account.
"Only copy" asks whether the data can exist nowhere else: a *yes* means losing
it loses user data, not a re-download.

| Directory / database | Creator | Key owner | Cleanup route(s) | Only copy | Account removal | Source anchor |
|---|---|---|---|---|---|---|
| `matrix-sdk-state.sqlite3` (+`-wal`, `-shm`), including `send_queue_events` and `dependent_send_queue_events` | matrix-sdk-sqlite through `mediastore::open_account_stores` | none (no store cipher) | SDK close only; no periodic delete | yes: unsent request content and queue metadata, but no attachment bytes | yes | `rust/src/mediastore.rs:open_account_stores` |
| `matrix-sdk-crypto.sqlite3` (+`-wal`, `-shm`) | matrix-sdk-sqlite through `mediastore::open_account_stores` | none (SDK's own at-rest format) | SDK close only; no periodic delete | yes: Olm account and Megolm sessions cannot be fetched again | yes | `rust/src/mediastore.rs:open_account_stores` |
| `cache/` and `cache/CACHEDIR.TAG` | `cachelayout::create_cache_dir` | none | A tag-aware backup or cleaner may delete the whole tree; `cachelayout` removes it only when a failed migration left it empty | mixed: yes only through the media store it contains | yes | `rust/src/cachelayout.rs:create_cache_dir` |
| `cache/matrix-sdk-event-cache.sqlite3` (+`-wal`, `-shm`, `-journal`) | matrix-sdk-sqlite, placed by `cachelayout` | none | `cachelayout::migrate_event_cache` drops damaged or stale copies; the SDK event-cache clear; account removal | no: refetched from the homeserver (encrypted rooms need the crypto store) | yes | `rust/src/cachelayout.rs:migrate_event_cache` |
| `cache/lightning-media-store/`: `matrix-sdk-media.sqlite3` (+`-wal`, `-shm`) and `lightning-key-id` | `mediastore::ensure_marked` and matrix-sdk-sqlite | the C++ `mediaStoreKey` secret (32 bytes, per account), handed over by `mx_rust_set_media_store_key` | SDK `clean()` under the retention policy (pinned rows survive); preserved in place when the key is missing, unreadable or belongs to another key; account removal. Never a directory delete by `cachelayout` or `mediastore::prepare` | mixed: yes for an attachment the send queue has not uploaded, no for received media | yes | `rust/src/mediastore.rs:prepare`, `src/matrix/MediaStoreKey.cpp:resolve` |
| `cache/lightning-media-files/` | `mediafiles::write` | none (plaintext; never from an encrypted room) | `mediafiles::trim` on every open (60 days unused, 1 GiB total); `rooms::clear_kept_media` through `mediafiles::clear`; account removal | no: refetched from the homeserver | yes | `rust/src/mediafiles.rs:write` |
| Legacy plaintext `matrix-sdk-media.sqlite3` (+`-wal`, `-shm`) in the store directory | the old SDK media store | none | `mediastore::legacy_state`: kept and used while it holds a pinned row, whatever its `last_access`; removed only when it is a readable idle store with no pinned row; damaged files and lone sidecars are preserved; account removal | mixed: yes while it holds a pin for an unuploaded attachment | yes | `rust/src/mediastore.rs:legacy_state`, `rust/src/mediastore.rs:plan` |
| `lightning-search.sqlite3` (+`-wal`, `-shm`) | `localsearch` | none | rebuilt from the local timeline; account removal | no: derived from events the client already has | yes | `rust/src/localsearch.rs:INDEX_FILE` |
| `lightning-index-all.json` | `indexall` | none | progress file, rewritten; account removal | no | yes | `rust/src/indexall.rs:PROGRESS_FILE` |
| `lightning-homeserver-url`, `lightning-store-layout` | `lib.rs`, `cachelayout::write_atomically` | none | overwritten as needed; account removal | no | yes | `rust/src/lib.rs:resolved_homeserver_path`, `rust/src/cachelayout.rs:write_atomically` |

## Temporary preparation and scratch files

| Directory / file | Creator | Key owner | Cleanup route(s) | Only copy | Account removal | Source anchor |
|---|---|---|---|---|---|---|
| `lightning-stripped-*/`, holding stripped image copies under the queued entry's original filename | `ImageSendPrep::nextSub` and `ImageSendPrep::run`, through `ScratchFile` | none | `ImageSendPrep::finished`/`discard`, the destructor's `releaseAll`, `portable::cleanStaleTempDirs` at the next start, the OS temp cleaner | mixed: the only copy of the stripped rendition, never of the user's original; a removal before dispatch loses that queued send | no: session scratch, not account-scoped | `src/media/ImageSendPrep.cpp:nextSub` |
| `lightning-animated-*/` (also holds playable files) and the `lightning-*` scratch directories under `mediaScratchRoot()`: crop, voice, SVG raster/send, sticker republish | `MediaBridge`, `PlayableFileWriter`, `ImageCropper`, `VoiceRecorder`, `SvgRasterJob`, `StickerPackManager` | none | per-owner release, `portable::cleanStaleTempDirs` at the next start, the OS temp cleaner | no: decrypted previews and conversions of media that is fetched again | no | `src/storage/PortableMode.cpp:mediaScratchRoot` |
| Unprefixed `QTemporaryDir` in the system temp directory, holding `.gif` preview files | `GifPreviewCache::store` | none | deleted with the cache/process; not covered by `cleanStaleTempDirs` | no | no | `src/gif/GifPreviewCache.cpp:store` |

`ScratchFile` (`src/storage/ScratchFile.h`) is a writer for these scratch
directories, not a storage location: it renames a complete file over the target
and leaves nothing when cancelled.

## Recorded exposure

- A fresh install places `lightning-media-store/` beneath `cache/`, whose
  `CACHEDIR.TAG` body says everything there is fetched again when needed. For
  a pinned unsent attachment that is false. The placement fixture
  `cachelayout::tests::rel_s01::media_store_currently_lives_under_disposable_cache`
  records it; REL-S03 inverts it.
- The ordinary SDK clean (`matrix-sdk-sqlite` `media_store.rs`, `clean_inner`)
  deletes only rows with `ignore_policy IS FALSE`, so the zero-size policy in
  `rooms::clear_kept_media` preserves pinned rows. The fixture
  `mediastore::tests::rel_s01::queued_attachment_pin_survives_sdk_clean` records
  that, and that an unpinned row is evicted.
- A tag-aware cleaner that deletes `cache/` as a tree, or a user deleting that
  directory, can remove the only copy of a pinned attachment. No such loss was
  reproduced; the two fixtures above assert placement and SDK-clean behaviour,
  not a deletion by an external tool.

## Media-store preservation decisions

`mediastore::plan(legacy, have_key, disk)` decides the session from the legacy
plaintext state, whether a key was handed over, and the keyed store's marker.
No decision deletes a pinned row or a keyed store; account removal is the only
destructive path.

| Legacy plaintext | Key this session | Keyed store on disk | Decision | Session media | Plaintext store |
|---|---|---|---|---|---|
| pending / unknown / **abandoned** (pinned, any age) | any | any | `migration_pending` | legacy store, so the upload can finish | preserved |
| damaged, or only sidecars | none (locked, unreadable or no credentials) | any | `unreadable_preserved` | memory | preserved |
| absent | none | any | `temporarily_unavailable` | memory | absent |
| idle (no pinned row) | none | any | `temporarily_unavailable` | memory | removed |
| absent / idle / damaged / sidecars | present | nothing or this key | `ready` | keyed store | idle removed; damaged/sidecars preserved |
| absent / idle / damaged / sidecars | present | marked for another key | `key_mismatch_preserved` | memory | idle removed; damaged/sidecars preserved |
| absent / idle / damaged / sidecars | present | unmarked, or unreadable | `unreadable_preserved` | memory | idle removed; damaged/sidecars preserved |

A keyed store whose marker matches but which the SDK cannot open is kept
unchanged and reported as `unreadable_preserved`; the session uses memory.
The same applies to a readable key-ID marker that is not 32 hex digits (empty,
truncated or malformed): it is not proof of another key, so the store is
preserved and reported unreadable. Only a well-formed different id is
`key_mismatch_preserved`. Opening an `Unknown` legacy path that the SDK cannot
open likewise keeps the bytes and falls back to memory. A readable pinned store
still opens as `migration_pending` so its upload can finish.

The state strings `ready` (`encrypted_admits`/`encrypted`), `migration_pending`,
`temporarily_unavailable`, `key_mismatch_preserved` and `unreadable_preserved`
are returned by `mx_rust_media_store_state` and carry no path or key material.
A preserved store stays in place for the key it belongs to: restoring that key
makes it readable again. Until then media is kept in memory, not re-keyed.
