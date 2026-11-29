# Outbox and attachment transfers

## Attachment routes and source identity

Contract: the bytes the user reviewed are the bytes handed to the SDK. A
pathname, a length or a last-modified time is not content identity, and hashing
a path before reopening it still leaves the reopen race. A route either owns a
byte copy (a `QByteArray`, or an app-owned rendition file written at review
time) or reopens a user path later.

| Route | What reaches the backend | Identity | FFI |
|---|---|---|---|
| Composer file, main room | `Entry::localPath`; a metadata strip may replace it with a temp copy made at dispatch | reopens the source | `mx_rust_timeline_send_attachment` → `timeline::send_attachment`, `AttachmentSource::File` |
| Composer file, thread | `Entry::localPath` | reopens the source | `mx_rust_thread_send_attachment` → `rooms::send_thread_attachment_path`, `AttachmentSource::File` |
| Composer file, spoiler | path, or in-memory data for an in-memory entry | reopens the source | `mx_rust_send_spoiler_media` → `spoiler::prepare_spoiler` reads the path on the Rust runtime |
| Video, main room and thread | path; the poster bytes were captured before dispatch | reopens the video | timeline/thread video FFI, `AttachmentSource::File` |
| Voice message | path to the recorder's 0600 temp file | reopens the file; the thread route reads it into a `Vec` in Rust | timeline/thread voice FFI |
| Clipboard / pasted image | `Entry::data` (also registered in `StagedImageStore`) | owns bytes; strip transforms the owned buffer | `mx_rust_timeline_send_attachment_bytes` or captioned/thread byte entry, `AttachmentSource::Data` |
| Drag-and-drop or document-portal file | resolved URL becomes `Entry::localPath` | same as a composer file | same as a composer file |
| Folder archive | zip built in memory from the reviewed `folderarchive::Review` snapshot | owns bytes | byte FFI, `AttachmentSource::Data` |
| Edited image (crop, rotate, strokes) | the app-owned edit rendition (`editPreviewPath`/`reviewedPath`) | owns the rendition; the original is never reopened | path FFI, `AttachmentSource::File` on the rendition |
| Inspected photo | prepared copy under the media scratch root (`reviewedPath`) | owns the reviewed copy | path FFI, `AttachmentSource::File` on the copy |
| Metadata strip on an ordinary image | temp copy produced at dispatch from `Entry::localPath` | copies whatever the source holds at dispatch | path FFI, `AttachmentSource::File` |
| Scheduled send | `prepare_scheduled_media` reads the path and uploads while scheduling | reads the source at scheduling, not at the delayed send | `mx_rust_prepare_scheduled_media` → `spoiler::prepare_spoiler` |
| Forward | bytes fetched through `MediaBridge` for that operation | owns bytes | `mx_rust_room_send_attachment_bytes` or the byte entry, `AttachmentSource::Data` |
| GIF | local GIF cache re-read by hash at send and validated | bytes read at dispatch from an app-owned cache, not a reviewed file | byte FFI, `AttachmentSource::Data` |

Ownership: the attachment model owns `Entry::data` and rendition files and
releases them when the entry leaves the tray (removal, room switch, sign-out,
accepted send), together with its `StagedImageStore` token. `ImageSendPrep`
tracks each stripped directory by operation id and removes it after
`attachment_send_result`; `VoiceRecorder` removes its temp file after the same
result or on failure. Rust copies `Data` bytes into a `Vec`; for `File` it
checks that the path is a regular, non-empty file and then lets the SDK open
it. Nothing keeps a snapshot after handoff, and `attachment_send_result`
reports queue acceptance, not remote delivery.

The routes above marked "reopens" can send a replacement written after review.
`AttachmentQueueTest` and `AttachmentOrderTest` reproduce that for a main-room
file, a same-length rewrite, a thread file, a spoiler file, a metadata-stripped
image, a video mutated during poster preparation and a scheduled file, with
`QEXPECT_FAIL`; those markers are removed when the reviewed artifact becomes
the send source. The inspected-photo and edited-image routes already send the
reviewed rendition. Portal revocation is exercised only as an unreadable
source, where dispatch fails explicitly.
