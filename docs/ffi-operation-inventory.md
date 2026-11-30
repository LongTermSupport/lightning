# FFI operation inventory and outcome contract

Status: inventory/characterization prepared from the current source; no runtime behaviour is claimed.
This document is the inventory required by PJ-FFI-01. It does not change any exported signature; the
authoritative contract remains `rust/include/matrix_rust.h` (""" accepted, \"error: ...\" refused")
plus the poll-event payloads defined by the Rust modules.

## Method

Every `mx_*` declaration was enumerated from `rust/include/matrix_rust.h` and matched to its Rust
definition (`rust/src/lib.rs`, `oauth.rs`, `sso.rs`, `timeline.rs`, `imagesend.rs`, `keyexport.rs`,
`password.rs`, `aboutinfo.rs`, `storelocking.rs`) and its C++ call sites. The machine block below is
parsed by `tests/FfiWrapperContractTest.cpp` (`ffi-wrapper-contract`), which fails when a declaration
has no row, a row names no declaration, an asynchronous row omits a contract field, a synchronous row
has no exclusion reason, or a wrapper discards a string/error result that the ignored-return block
does not name.

Kinds:

| Kind | Meaning |
|---|---|
| `sync` | Returns a value synchronously (JSON/string/handle/number); no operation identity. |
| `accepted` | Returns `""` after accepting; exactly one named result event completes it. |
| `job` | Long-running; progress events plus a terminal result (or cancellation). |
| `sub` | Continuous subscription or stream; opened/closed and generation-scoped. |
| `auth` | Lifecycle/auth flow: login, restore, OAuth/SSO, sync, handle and token custody. |
| `send` | SDK-owned send path correlated by `op_id`, `transaction_id` or the SDK's own queue identity. |
| `control` | Synchronous control/cancel/free with no terminal event by design. |

`correlation` names the key carried by the completion event. Where the legacy signature has no
operation identity (`room_id only`/`none`), section 4.1 of the domain specification requires a new
**additive operation-aware entry point**; the legacy entry point stays as-is. Those rows are the
input for the later migration cards, not a claim that the legacy call is safe.

`start_refusal` records whether the caller can see a synchronous refusal. `IGNORED` marks a wrapper
that consumes the returned string without checking it; the named event is the only completion route,
so a refused start leaves the caller waiting. The ignored-return block below lists every such site
with its replacement contract.

`generation` names the lifecycle/room/flow identity that must be checked before a result enters a Qt
model. `consumer` is the Qt method that receives the result (or emits the outward signal). `test` is
the structural contract case registered by this card; runtime behaviour is owned by the later cards
named in the domain specification.

## Totals

- Exported declarations: **331** (307 string/buffer-returning `char*`/`unsigned char*`, 24 handle/status/void/number returns).
- Kinds: accepted 150, send 68, auth 35, sub 32, sync 26, control 11, job 9.
- Asynchronous rows without a usable correlation key: **62** (recorded per row above).
- Ignored-return call sites in `src/matrix/RustSdkMatrixClient.cpp`: **66**
  (44 legacy-contract, 22 fire-and-forget).
- Every row names `ffi-wrapper-contract` as its structural test; runtime behaviour belongs to
  the dependent cards.

## Machine-readable inventory

Format: `name kind wrapper correlation start_refusal terminal generation consumer test note`.

<!-- ffi-inventory:begin -->
```tsv
mx_rust_backend_name	sync	rustBackendName	none	n/a (synchronous)	n/a (synchronous value)	none	rustBackendName	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_status_string	sync	rustBackendStatus	none	n/a (synchronous)	n/a (synchronous value)	none	rustBackendStatus	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_version	sync	rustBackendVersion	none	n/a (synchronous)	n/a (synchronous value)	none	rustBackendVersion	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_profile_lock_held	auth	main	none	checked (error string)	n/a (synchronous lifecycle)	lifecycle	main	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_create	auth	ensureRustHandleForStorePath	none	checked (error string)	n/a (returns handle)	lifecycle	ensureRustHandleForStorePath	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_destroy	auth	completeOAuthLogin/completeSsoLogin/ensureRustHandleForStorePath/finishSignOut/releaseAuthHandle/releaseProvidersHandle/releaseRevokeHandle/releaseWhoamiHandle/revokeRefusedSignIn	none	checked (error string)	n/a (releases handle)	lifecycle	completeOAuthLogin/completeSsoLogin/ensureRustHandleForStorePath/finishSignOut/releaseAuthHandle/releaseProvidersHandle/releaseRevokeHandle/releaseWhoamiHandle/revokeRefusedSignIn	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_destroy_and_report	sync	retireRustHandleAsync	none	n/a (synchronous)	n/a (synchronous value)	none	retireRustHandleAsync	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_set_session_file	auth	ensureRustHandleForStorePath/setPersistentSessionFile	none	checked (error string)	n/a (synchronous config)	lifecycle	ensureRustHandleForStorePath/setPersistentSessionFile	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_login	auth	login	none	checked (error string)	login_ok, login_failed	lifecycle	login	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_restore_from_file	auth	restoreSessionFromFile	none	checked (error string)	login_ok, login_failed	lifecycle	restoreSessionFromFile	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_restore	auth	completeSsoLogin/restoreSession	none	checked (error string)	login_ok, login_failed	lifecycle	completeSsoLogin/restoreSession	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_logout	auth	logout	none	checked (error string)	logged_out	lifecycle	logout	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_oauth_bootstrap_create	auth	ensureOAuthBootstrapHandle/requestSsoProviders/startAdoptedSessionCheck	none	checked (error string)	n/a (returns handle)	lifecycle	ensureOAuthBootstrapHandle/requestSsoProviders/startAdoptedSessionCheck	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_oauth_discover	auth	discoverAuthMethods	none	checked (error string)	auth_discovery	lifecycle	discoverAuthMethods	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_oauth_begin	auth	startOAuthAttempt	none	checked (error string)	oauth_url, oauth_failed	lifecycle	startOAuthAttempt	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_oauth_finish	auth	startOAuthAttempt	none	checked (error string)	oauth_ok, oauth_failed	lifecycle	startOAuthAttempt	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_oauth_abort	auth	cancelOAuthLogin/startOAuthAttempt	none	IGNORED (fire-and-forget; no terminal)	n/a (local cancel; late callback refused)	lifecycle	cancelOAuthLogin/startOAuthAttempt	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_oauth_restore	auth	completeOAuthLogin/restoreSession	none	checked (error string)	login_ok, login_failed	lifecycle	completeOAuthLogin/restoreSession	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_oauth_logout	auth	logout	none	IGNORED (fire-and-forget; no terminal)	logged_out	lifecycle	logout	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_revoke_refused_sign_in	auth	revokeRefusedSignIn	none	checked (error string)	refused_sign_in_revoked	lifecycle	revokeRefusedSignIn	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_whoami_probe	auth	startAdoptedSessionCheck	none	checked (error string)	whoami_probe	lifecycle	startAdoptedSessionCheck	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_sso_providers	auth	requestSsoProviders	none	IGNORED (fire-and-forget; no terminal)	sso_providers	lifecycle	requestSsoProviders	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_sso_begin	auth	beginSsoLogin	none	checked (error string)	sso_url, sso_failed	lifecycle	beginSsoLogin	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_sso_finish	auth	beginSsoLogin	none	checked (error string)	sso_ok, sso_failed	lifecycle	beginSsoLogin	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_sso_abort	auth	beginSsoLogin/cancelSsoLogin	none	IGNORED (fire-and-forget; no terminal)	n/a (local cancel; late callback refused)	lifecycle	beginSsoLogin/cancelSsoLogin	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_start_sync	auth	startSync	none	checked (error string)	status, room_list_mode, sync_error	lifecycle	startSync	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_stop_sync	auth	stopSync	none	checked (error string)	status	lifecycle	stopSync	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_poll_event	sync	drainAuthEvents/drainProvidersEvents/drainRevokeEvents/drainWhoamiEvents/pollRustEvents	none	n/a (synchronous)	n/a (synchronous value)	none	drainAuthEvents/drainProvidersEvents/drainRevokeEvents/drainWhoamiEvents/pollRustEvents	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_poll_command_event	sync	pollRustEvents	none	n/a (synchronous)	n/a (synchronous value)	none	pollRustEvents	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_send_typing	send	logout/retireRustHandleAsync/sendTyping	room_id only (no op id; additive entry point required)	IGNORED (legacy contract: typing_sent)	typing_sent	lifecycle+room	logout/retireRustHandleAsync/sendTyping	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_send_read_receipt	send	sendReadReceipt	room_id only (no op id; additive entry point required)	checked (error string)	read_marker_advanced	lifecycle+room	sendReadReceipt	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_set_fully_read_marker	send	setFullyReadMarker	room_id only (no op id; additive entry point required)	checked (error string)	room_action_error (action=fully_read)	lifecycle+room	setFullyReadMarker	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_set_receipt_privacy	sub	applyPerHandleSettings/setReadReceiptPrivacy	none	IGNORED (legacy contract: n/a (synchronous config))	n/a (synchronous config)	lifecycle+room	applyPerHandleSettings/setReadReceiptPrivacy	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_set_marked_unread	send	setRoomMarkedUnread	room_id only (no op id; additive entry point required)	checked (error string)	room_action_error (action=mark_unread)	lifecycle+room	setRoomMarkedUnread	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_mark_room_read	send	markRoomRead	room_id only (no op id; additive entry point required)	checked (error string)	read_marker_advanced, room_action_error (action=mark_read)	lifecycle+room	markRoomRead	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_set_room_favourite	accepted	setRoomFavourite	room_id only (no op id; additive entry point required)	checked (error string)	room_tag_confirmed / room_action_error	lifecycle	setRoomFavourite	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_low_priority	accepted	setRoomLowPriority	room_id only (no op id; additive entry point required)	checked (error string)	room_tag_confirmed / room_action_error (low_priority)	lifecycle	setRoomLowPriority	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_archived	accepted	setRoomArchived	room_id only (no op id; additive entry point required)	checked (error string)	room_tag_confirmed / room_action_error (archive)	lifecycle	setRoomArchived	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_room_send_attachment_bytes	send	sendAttachmentBytesToRoom	op_id	checked (error string)	attachment_send_result	lifecycle+room	sendAttachmentBytesToRoom	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_set_room_notification_mode	accepted	setRoomNotificationMode	room_id only (no op id; additive entry point required)	checked (error string)	notification_mode_error, room_notification_mode	lifecycle	setRoomNotificationMode	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_clear_room_notification_mode	accepted	clearRoomNotificationMode	room_id only (no op id; additive entry point required)	checked (error string)	room_notification_mode, notification_mode_error	lifecycle	clearRoomNotificationMode	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_thread_participants	accepted	requestThreadParticipants	room_id only (no op id; additive entry point required)	checked (error string)	thread_participants	lifecycle	requestThreadParticipants	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_remove_message_edits	accepted	removeMessageEdits	room_id only (no op id; additive entry point required)	checked (error string)	message_edits_removed	lifecycle	removeMessageEdits	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_get_room_notification_mode	accepted	requestRoomNotificationMode	room_id only (no op id; additive entry point required)	checked (error string)	room_notification_mode	lifecycle	requestRoomNotificationMode	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_refresh_room_notification_modes	accepted	requestAllRoomNotificationModes	none (bridge-global; additive entry point required)	checked (error string)	room_notification_mode, push_rules_changed	lifecycle	requestAllRoomNotificationModes	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_accept_invite	send	acceptInvite	room_id only (no op id; additive entry point required)	checked (error string)	room_action_result (accept) / room_action_error	lifecycle+room	acceptInvite	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_reject_invite	send	rejectInvite	room_id only (no op id; additive entry point required)	checked (error string)	room_action_result (reject) / room_action_error	lifecycle+room	rejectInvite	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_resync_rooms	accepted	handleRustEvent/requestRoomListReset	none (bridge-global; additive entry point required)	IGNORED (legacy contract: room_list_reset (sliding))	room_list_reset (sliding), room_snapshot (classic)	lifecycle	handleRustEvent/requestRoomListReset	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_send_text	send	sendTextMessage	transaction_id	checked (error string)	send_ok, send_failed	lifecycle+room	sendTextMessage	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_probe_encrypted_send	send	probeEncryptedSend	transaction_id	checked (error string)	encrypted_send_ok, encrypted_send_failed	lifecycle+room	probeEncryptedSend	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_recover_from_backup	accepted	recoverFromBackup	none (bridge-global; additive entry point required)	checked (error string)	key_backup_status	lifecycle	recoverFromBackup	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_acknowledge_interrupted_setup	auth	acknowledgeInterruptedSetup	none	checked (error string)	account_pref_written	lifecycle	acknowledgeInterruptedSetup	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_accept_verification	accepted	acceptVerification	flow_id	checked (error string)	verification_ready / verification_qr_* / verification_done|_cancelled|_failed	lifecycle	acceptVerification	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_confirm_verification	accepted	confirmVerification	flow_id	checked (error string)	verification_done / verification_failed	lifecycle	confirmVerification	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_mismatch_verification	accepted	mismatchVerification	flow_id	checked (error string)	verification_cancelled / verification_failed	lifecycle	mismatchVerification	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_cancel_verification	accepted	cancelVerification	flow_id	n/a (synchronous)	verification_cancelled	none	cancelVerification	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_confirm_qr_verification	accepted	confirmQrVerification	flow_id	checked (error string)	verification_qr_confirmed / verification_failed	lifecycle	confirmQrVerification	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_start_own_verification	accepted	startOwnVerification	none (bridge-global; additive entry point required)	checked (error string)	verification_request_started then verification_*	lifecycle	startOwnVerification	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_query_own_device_status	sync	refreshOwnDeviceStatus	none	IGNORED (synchronous query; no terminal)	n/a (synchronous value)	none	refreshOwnDeviceStatus	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_check_own_identity_key	accepted	checkOwnIdentityKey	none (bridge-global; additive entry point required)	checked (error string)	own_identity_key	lifecycle	checkOwnIdentityKey	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_check_resumed_device_key	accepted	scheduleResumedDeviceCheck	none (bridge-global; additive entry point required)	checked (error string)	resumed_device_key	lifecycle	scheduleResumedDeviceCheck	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_query_crypto_health	accepted	queryCryptoHealth	none (bridge-global; additive entry point required)	IGNORED (legacy contract: crypto_health)	crypto_health	lifecycle	queryCryptoHealth	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_request_missing_secrets	accepted	requestMissingSecrets	none (bridge-global; additive entry point required)	checked (error string)	crypto_bootstrap	lifecycle	requestMissingSecrets	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_import_room_keys	job	importRoomKeys	none (bridge-global; additive entry point required)	checked (error string)	room_key_import_started/_progress/_done/_failed	lifecycle	importRoomKeys	ffi-wrapper-contract	Long-running job with progress events.
mx_rust_room_key_import_active	sync	logout/roomKeyImportActive	none	IGNORED (synchronous query; no terminal)	n/a (synchronous value)	none	logout/roomKeyImportActive	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_export_room_keys	job	exportRoomKeys	op_id	checked (error string)	room_key_export_progress, room_key_export_result	lifecycle	exportRoomKeys	ffi-wrapper-contract	Long-running job with progress events.
mx_rust_timeline_open	sub	openRoomTimeline	room_id	checked (error string)	timeline_closed, timeline_diff, timeline_error, timeline_pagination, timeline_reset, timeline_retry_decryption, timeline_send_failed	lifecycle+room	openRoomTimeline	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_timeline_reload_at_live	sub	reloadRoomTimelineAtLive	room_id	checked (error string)	timeline_reset (trimmed_from)	lifecycle+room	reloadRoomTimelineAtLive	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_timeline_set_threads_in_live	sub	applyPerHandleSettings/setThreadRepliesInLiveTimeline	none	IGNORED (legacy contract: n/a (synchronous config; applies to next timeline))	n/a (synchronous config; applies to next timeline)	lifecycle+room	applyPerHandleSettings/setThreadRepliesInLiveTimeline	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_timeline_set_show_hidden_events	sub	setShowHiddenEvents	none	checked (error string)	n/a (process-wide synchronous config)	lifecycle+room	setShowHiddenEvents	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_set_unthreaded_receipts	sub	applyPerHandleSettings/setUnthreadedReadReceipts	none	IGNORED (legacy contract: n/a (synchronous config))	n/a (synchronous config)	lifecycle+room	applyPerHandleSettings/setUnthreadedReadReceipts	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_timeline_close	sub	closeRoomTimeline	none	IGNORED (legacy contract: timeline_closed)	timeline_closed	lifecycle+room	closeRoomTimeline	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_timeline_paginate_back	sub	loadOlderMessages	room_id	checked (error string)	account_pref, account_pref_failed, account_pref_written, policy_subscriptions	lifecycle+room	loadOlderMessages	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_timeline_send_text	send	sendTextMessage	room_id only (no op id; additive entry point required)	checked (error string)	SDK timeline_diff (local echo update); timeline_send_failed	lifecycle+room	sendTextMessage	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_timeline_send_reply	send	sendReply	room_id only (no op id; additive entry point required)	checked (error string)	SDK timeline_diff; timeline_send_failed	lifecycle+room	sendReply	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_context_open	sub	openEventContext	room_id	checked (error string)	context_reset, context_diff, context_pagination, context_error, context_closed	lifecycle+room	openEventContext	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_context_close	sub	closeEventContext	none	IGNORED (legacy contract: context_closed)	context_closed	lifecycle+room	closeEventContext	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_context_paginate	sub	paginateEventContext	room_id	checked (error string)	context_pagination	lifecycle+room	paginateEventContext	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_thread_open	sub	openThread	room_id	checked (error string)	thread_reset, thread_diff, thread_pagination, thread_error	lifecycle+room	openThread	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_thread_close	sub	closeThread	none	IGNORED (legacy contract: thread_closed)	thread_closed	lifecycle+room	closeThread	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_thread_paginate_back	sub	loadOlderMessages	room_id	checked (error string)	thread_pagination	lifecycle+room	loadOlderMessages	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_thread_send_text	send	sendThreadReplyTo	room_id only (no op id; additive entry point required)	checked (error string)	SDK thread_diff (local echo); thread_send_failed	lifecycle+room	sendThreadReplyTo	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_thread_send_text_acked	send	sendThreadTextAcked	op_id	checked (error string)	acked_send_result	lifecycle+room	sendThreadTextAcked	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_send_text_acked	send	sendRoomTextAcked	op_id	checked (error string)	acked_send_result	lifecycle+room	sendRoomTextAcked	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_list_devices	accepted	requestDeviceList	none (bridge-global; additive entry point required)	IGNORED (legacy contract: device_list)	device_list	lifecycle	requestDeviceList	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_rename_device	accepted	renameDevice	op_id	checked (error string)	device_renamed	lifecycle	renameDevice	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_backup_action	accepted	backupAction	op_id	checked (error string)	backup_action_result	lifecycle	backupAction	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_request_backup_progress	accepted	requestBackupProgress	request_id	IGNORED (legacy contract: backup_progress)	backup_progress	lifecycle	requestBackupProgress	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_cross_signing_action	accepted	crossSigningAction	op_id	checked (error string)	backup_action_result / uia_required / cross_signing_approval	lifecycle	crossSigningAction	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_timeline_retry_decryption	accepted	retryDecryption	room_id only (no op id; additive entry point required)	checked (error string)	timeline_retry_decryption	lifecycle	retryDecryption	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_thread_list_open	sub	openThreadList	room_id	checked (error string)	thread_list_reset, thread_list_error	lifecycle+room	openThreadList	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_thread_list_close	sub	closeThreadList	none	IGNORED (legacy contract: n/a (subscription drop; stale lists rejected by generation))	n/a (subscription drop; stale lists rejected by generation)	lifecycle+room	closeThreadList	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_thread_list_paginate	sub	paginateThreadList	room_id	IGNORED (legacy contract: thread_list_reset)	thread_list_reset, thread_list_error	lifecycle+room	paginateThreadList	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_thread_mark_read	accepted	markThreadRead	op_id	checked (error string)	thread_read_marker_advanced, thread_mark_read_failed	lifecycle	markThreadRead	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_thread_subscription_query	accepted	queryThreadSubscription	room_id only (no op id; additive entry point required)	IGNORED (legacy contract: thread_subscription_state)	thread_subscription_state	lifecycle	queryThreadSubscription	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_thread_set_subscribed	accepted	setThreadSubscribed	room_id only (no op id; additive entry point required)	IGNORED (legacy contract: thread_subscription_result)	thread_subscription_result, thread_subscription_state	lifecycle	setThreadSubscribed	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_timeline_edit	send	editMessage	room_id only (no op id; additive entry point required)	checked (error string)	SDK timeline_diff; timeline_send_failed	lifecycle+room	editMessage	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_timeline_toggle_reaction	send	toggleReaction	room_id only (no op id; additive entry point required)	checked (error string)	SDK timeline_diff; timeline_send_failed	lifecycle+room	toggleReaction	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_timeline_redact	send	redactEventVia	room_id only (no op id; additive entry point required)	checked (error string)	SDK timeline_diff; timeline_send_failed	lifecycle+room	redactEventVia	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_timeline_redact_other	send	redactEventVia	room_id only (no op id; additive entry point required)	checked (error string)	SDK timeline_diff; timeline_send_failed	lifecycle+room	redactEventVia	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_room_user_recent_events	accepted	requestUserRecentEvents	op_id	checked (error string)	user_recent_events	lifecycle	requestUserRecentEvents	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_timeline_retry_send	send	retryFailedSend	transaction_id	checked (error string)	SDK timeline_diff; timeline_send_failed	lifecycle+room	retryFailedSend	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_timeline_cancel_send	send	cancelSend	transaction_id	checked (error string)	SDK timeline_diff; timeline_send_failed (cancel_*)	lifecycle+room	cancelSend	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_timeline_poll_response	send	sendPollResponse	room_id only (no op id; additive entry point required)	checked (error string)	timeline_diff; timeline_send_failed	lifecycle+room	sendPollResponse	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_timeline_poll_end	send	endPoll	room_id only (no op id; additive entry point required)	checked (error string)	timeline_diff; timeline_send_failed	lifecycle+room	endPoll	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_timeline_poll_create	send	createPoll	op_id	checked (error string)	acked_send_result	lifecycle+room	createPoll	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_search_users	accepted	searchUsers	op_id	checked (error string)	user_search_result	lifecycle	searchUsers	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_get_user_profile	accepted	fetchUserProfile	op_id	checked (error string)	user_profile_result	lifecycle	fetchUserProfile	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_mutual_rooms	accepted	fetchMutualRooms	op_id	checked (error string)	mutual_rooms_result	lifecycle	fetchMutualRooms	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_member_join_date	accepted	fetchMemberJoinDate	op_id	checked (error string)	member_join_date_result	lifecycle	fetchMemberJoinDate	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_own_avatar	accepted	setOwnAvatar	op_id	checked (error string)	own_avatar_result	lifecycle	setOwnAvatar	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_clear_own_avatar	accepted	clearOwnAvatar	op_id	checked (error string)	own_avatar_result	lifecycle	clearOwnAvatar	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_display_name	accepted	setOwnDisplayName	op_id	checked (error string)	own_display_name_result	lifecycle	setOwnDisplayName	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_member_display_name	accepted	setRoomDisplayName	op_id	IGNORED (legacy contract: room_profile_result)	room_profile_result	lifecycle	setRoomDisplayName	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_member_avatar	accepted	setRoomMemberAvatar	op_id	IGNORED (legacy contract: room_profile_result)	room_profile_result	lifecycle	setRoomMemberAvatar	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_get_presence	accepted	requestPresence	op_id	checked (error string)	presence_batch	lifecycle	requestPresence	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_presence	sub	publishPresence	none	checked (error string)	presence_publish_failed (success emits nothing)	lifecycle+room	publishPresence	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_fetch_profile_banner	accepted	fetchProfileBanner	op_id	checked (error string)	profile_banner	lifecycle	fetchProfileBanner	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_fetch_name_color	accepted	fetchNameColor	op_id	checked (error string)	name_color	lifecycle	fetchNameColor	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_name_color	accepted	setNameColor	op_id	checked (error string)	name_color_set	lifecycle	setNameColor	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_profile_banner	accepted	setProfileBanner	op_id	checked (error string)	profile_banner_set	lifecycle	setProfileBanner	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_fetch_profile_bio	accepted	fetchProfileBio	op_id	checked (error string)	profile_bio	lifecycle	fetchProfileBio	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_profile_bio	accepted	setProfileBio	op_id	checked (error string)	profile_bio_set	lifecycle	setProfileBio	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_fetch_profile_fields	accepted	fetchProfileFields	op_id	checked (error string)	profile_fields	lifecycle	fetchProfileFields	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_profile_field	accepted	setProfileField	op_id	checked (error string)	profile_field_set	lifecycle	setProfileField	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_fetch_room_banner	accepted	fetchRoomBanner	op_id	checked (error string)	room_banner	lifecycle	fetchRoomBanner	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_banner	accepted	setRoomBanner	op_id	checked (error string)	room_banner_set	lifecycle	setRoomBanner	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_fetch_room_background	accepted	fetchRoomBackground	op_id	checked (error string)	room_background	lifecycle	fetchRoomBackground	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_background	accepted	setRoomBackground	op_id	checked (error string)	room_background_set	lifecycle	setRoomBackground	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_account_pref_read	accepted	readAccountPref	none (bridge-global; additive entry point required)	checked (error string)	account_pref	lifecycle	readAccountPref	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_account_pref_write	accepted	writeAccountPref	none (bridge-global; additive entry point required)	checked (error string)	account_pref_written, account_pref_failed	lifecycle	writeAccountPref	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_invite_policy_support	accepted	requestInvitePolicySupport	none (bridge-global; additive entry point required)	checked (error string)	invite_policy_support	lifecycle	requestInvitePolicySupport	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_personal_backgrounds_read	accepted	readPersonalBackgrounds	op_id	checked (error string)	personal_backgrounds	lifecycle	readPersonalBackgrounds	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_settings_sync_read	accepted	readSyncedSettings	op_id	checked (error string)	settings_sync_read	lifecycle	readSyncedSettings	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_settings_sync_write	accepted	writeSyncedSettings	op_id	checked (error string)	settings_sync_written	lifecycle	writeSyncedSettings	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_personal_background_download	accepted	downloadPersonalBackground	op_id	checked (error string)	personal_background_bytes	lifecycle	downloadPersonalBackground	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_personal_background_write	accepted	writePersonalBackground	op_id	checked (error string)	personal_background_written	lifecycle	writePersonalBackground	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_personal_backgrounds_clear_all	accepted	clearAllPersonalBackgrounds	op_id	checked (error string)	personal_backgrounds_cleared	lifecycle	clearAllPersonalBackgrounds	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_personal_background_take	sync	handleRoomCommandEvent	none	n/a (synchronous)	n/a (synchronous value)	none	handleRoomCommandEvent	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_stickers_fetch_packs	accepted	fetchStickerPacks	op_id	checked (error string)	sticker_packs	lifecycle	fetchStickerPacks	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_stickers_migrate_user_pack	accepted	migrateUserStickerPack	op_id	checked (error string)	sticker_pack_migration	lifecycle	migrateUserStickerPack	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_stickers_upload_to_room_pack	send	uploadStickerToRoomPack	op_id	checked (error string)	sticker_pack_add_result	lifecycle+room	uploadStickerToRoomPack	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_stickers_create_room_pack	send	createStickerRoomPack	op_id	checked (error string)	sticker_pack_edit_result	lifecycle+room	createStickerRoomPack	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_stickers_send	send	sendSticker	room_id only (no op id; additive entry point required)	checked (error string)	timeline_diff; timeline_send_failed	lifecycle+room	sendSticker	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_stickers_add_to_room_pack	send	addStickerToRoomPack	op_id	checked (error string)	sticker_pack_add_result	lifecycle+room	addStickerToRoomPack	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_stickers_set_room_pack_enabled	accepted	setStickerRoomPackEnabled	op_id	checked (error string)	sticker_pack_rooms_set	lifecycle	setStickerRoomPackEnabled	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_stickers_upload_to_user_pack	send	uploadStickerToUserPack	op_id	checked (error string)	sticker_pack_add_result	lifecycle+room	uploadStickerToUserPack	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_set_strict_device_trust	auth	setStrictDeviceTrust	none	checked (error string)	n/a (synchronous config; applies at next client build)	lifecycle	setStrictDeviceTrust	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_set_keep_media	auth	setKeepMediaOnDevice	none	checked (error string)	n/a (synchronous config)	lifecycle	setKeepMediaOnDevice	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_set_media_store_key	auth	applyMediaStoreKey	none	IGNORED (fire-and-forget; no terminal)	n/a (synchronous config)	lifecycle	applyMediaStoreKey	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_set_network_route	auth	applyNetworkRoute/applySignInRoute	none	checked (error string)	n/a (synchronous config)	lifecycle	applyNetworkRoute/applySignInRoute	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_media_store_state	sync	refreshMediaKeepState	none	IGNORED (synchronous query; no terminal)	n/a (synchronous value)	none	refreshMediaKeepState	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_media_cache_clear	accepted	clearStoredMedia	op_id	checked (error string)	media_cache_cleared	lifecycle	clearStoredMedia	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_room_widget_write	accepted	writeRoomWidget	op_id	checked (error string)	room_widget_written	lifecycle	writeRoomWidget	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_policy_fetch_rules	accepted	fetchPolicyRules	op_id	checked (error string)	policy_rules	lifecycle	fetchPolicyRules	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_policy_write_rule	accepted	writePolicyRule	op_id	checked (error string)	policy_rule_written	lifecycle	writePolicyRule	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_policy_subscribe	accepted	setPolicySubscribed	op_id	checked (error string)	policy_subscriptions	lifecycle	setPolicySubscribed	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_policy_subscriptions	accepted	fetchPolicySubscriptions	op_id	checked (error string)	policy_subscriptions	lifecycle	fetchPolicySubscriptions	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_policy_check	accepted	checkPolicyEntity	op_id	IGNORED (legacy contract: policy_check)	policy_check	lifecycle	checkPolicyEntity	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_qr_login_generate	sync	qrLoginGenerate	none	n/a (synchronous)	n/a (sync)	none	qrLoginGenerate	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_qr_login_scan	sync	qrLoginScan	none	n/a (synchronous)	n/a (sync)	none	qrLoginScan	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_qr_login_check_code	accepted	qrLoginSubmitCheckCode	generation	checked (error string)	qr_login_progress	lifecycle	qrLoginSubmitCheckCode	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_qr_login_cancel	control	qrLoginCancel	none	n/a (no terminal)	n/a (control)	none	qrLoginCancel	ffi-wrapper-contract	Synchronous control; no terminal event by design.
mx_rust_stickers_edit_pack	send	editStickerPack	op_id	checked (error string)	sticker_pack_edit_result	lifecycle+room	editStickerPack	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_stickers_add_to_user_pack	send	addStickerToUserPack	op_id	checked (error string)	sticker_pack_add_result	lifecycle+room	addStickerToUserPack	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_get_url_preview	accepted	fetchUrlPreview	op_id	checked (error string)	url_preview_result	lifecycle	fetchUrlPreview	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_gif_get	accepted	gifGet	op_id	checked (error string)	gif_response	lifecycle	gifGet	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_gif_download	accepted	gifDownload	op_id	checked (error string)	gif_download_result	lifecycle	gifDownload	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_get_dm_rooms	sync	existingDirectRooms	none	IGNORED (synchronous query; no terminal)	n/a (synchronous m.direct projection)	none	existingDirectRooms	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_create_dm	accepted	createDirectChat	op_id	checked (error string)	dm_create_result	lifecycle	createDirectChat	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_create_room	accepted	createRoom	op_id	checked (error string)	create_room_result	lifecycle	createRoom	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_invite_users	accepted	inviteUsers	op_id	checked (error string)	invite_result	lifecycle	inviteUsers	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_room_members	accepted	requestRoomMembers	op_id	checked (error string)	room_members	lifecycle	requestRoomMembers	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_room_member_check	accepted	requestRoomMemberCheck	op_id	checked (error string)	room_member_check	lifecycle	requestRoomMemberCheck	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_room_own_permissions	accepted	requestRoomOwnPermissions	op_id	checked (error string)	room_own_permissions	lifecycle	requestRoomOwnPermissions	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_name	accepted	setRoomName	op_id	checked (error string)	room_edit_result	lifecycle	setRoomName	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_topic	accepted	setRoomTopic	op_id	checked (error string)	room_edit_result	lifecycle	setRoomTopic	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_avatar	accepted	setRoomAvatar	op_id	checked (error string)	room_edit_result	lifecycle	setRoomAvatar	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_remove_room_avatar	accepted	removeRoomAvatar	op_id	checked (error string)	room_edit_result	lifecycle	removeRoomAvatar	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_leave_room	send	leaveRoom	op_id	checked (error string)	room_leave_result	lifecycle+room	leaveRoom	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_moderate_user	send	moderateUser	op_id	checked (error string)	room_moderation_result	lifecycle+room	moderateUser	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_moderation_plan	accepted	requestModerationPlan	op_id	checked (error string)	moderation_plan	lifecycle	requestModerationPlan	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_room_closure_plan	accepted	requestRoomClosurePlan	op_id	checked (error string)	room_closure_plan	lifecycle	requestRoomClosurePlan	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_close_room	job	closeRoom	op_id	checked (error string)	room_closure_progress, room_closure_result	lifecycle	closeRoom	ffi-wrapper-contract	Long-running job with progress events.
mx_rust_server_admin_status	accepted	requestServerAdminStatus	op_id	checked (error string)	server_admin_status	lifecycle	requestServerAdminStatus	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_admin_delete_room	job	adminDeleteRoom	op_id	checked (error string)	admin_room_delete_progress, admin_room_delete_result	lifecycle	adminDeleteRoom	ffi-wrapper-contract	Long-running job with progress events.
mx_rust_set_member_power_level	accepted	setMemberPowerLevel	op_id	checked (error string)	room_power_level_result	lifecycle	setMemberPowerLevel	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_power_level_key	accepted	setRoomPowerLevelKey	op_id	checked (error string)	room_power_matrix_result	lifecycle	setRoomPowerLevelKey	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_join_rule	accepted	setRoomJoinRule	op_id	checked (error string)	room_edit_result	lifecycle	setRoomJoinRule	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_history_visibility	accepted	setRoomHistoryVisibility	op_id	checked (error string)	room_edit_result	lifecycle	setRoomHistoryVisibility	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_guest_access	accepted	setRoomGuestAccess	op_id	checked (error string)	room_edit_result	lifecycle	setRoomGuestAccess	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_request_room_directory_visibility	accepted	requestRoomDirectoryVisibility	room_id only (no op id; additive entry point required)	IGNORED (legacy contract: room_directory_visibility)	room_directory_visibility	lifecycle	requestRoomDirectoryVisibility	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_directory_visibility	accepted	setRoomDirectoryVisibility	op_id	checked (error string)	room_edit_result	lifecycle	setRoomDirectoryVisibility	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_alt_aliases	accepted	setRoomAltAliases	op_id	checked (error string)	room_edit_result	lifecycle	setRoomAltAliases	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_request_room_versions	accepted	requestRoomVersions	none (bridge-global; additive entry point required)	IGNORED (legacy contract: room_versions)	room_versions	lifecycle	requestRoomVersions	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_upgrade_room	accepted	upgradeRoom	op_id	checked (error string)	room_upgrade_result	lifecycle	upgradeRoom	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_probe_delayed_events	accepted	probeDelayedEvents	none (bridge-global; additive entry point required)	IGNORED (legacy contract: delayed_events_support)	delayed_events_support	lifecycle	probeDelayedEvents	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_schedule_message	send	scheduleMessage	op_id	checked (error string)	scheduled_send_result	lifecycle+room	scheduleMessage	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_prepare_scheduled_media	send	mediaUpload	op_id	checked (error string)	scheduled_media_prepared	lifecycle+room	mediaUpload	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_schedule_content	send	scheduleContent	op_id	checked (error string)	scheduled_send_result	lifecycle+room	scheduleContent	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_send_room_content	send	sendRoomContent	op_id	checked (error string)	room_send_result	lifecycle+room	sendRoomContent	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_update_scheduled_message	send	updateScheduledMessage	op_id	checked (error string)	scheduled_update_result	lifecycle+room	updateScheduledMessage	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_send_room_message	send	sendRoomMessage	op_id	checked (error string)	room_send_result	lifecycle+room	sendRoomMessage	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_request_activity_seed	accepted	requestActivitySeed	none (bridge-global; additive entry point required)	checked (error string)	activity_seed	lifecycle	requestActivitySeed	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_fetch_unread_events	accepted	flushHighlightGaps	room_id only (no op id; additive entry point required)	IGNORED (legacy contract: unread_fetch_done)	unread_fetch_done	lifecycle	flushHighlightGaps	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_request_activity_seed_page	accepted	requestActivitySeedPage	none (bridge-global; additive entry point required)	checked (error string)	activity_seed_page	lifecycle	requestActivitySeedPage	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_request_edit_history	accepted	requestEditHistory	room_id only (no op id; additive entry point required)	IGNORED (legacy contract: message_edit_history)	message_edit_history	lifecycle	requestEditHistory	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_request_event_source	accepted	requestEventSource	op_id	IGNORED (legacy contract: event_source)	event_source	lifecycle	requestEventSource	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_room_widgets	accepted	roomWidgets	op_id	IGNORED (legacy contract: room_widgets)	room_widgets	lifecycle	roomWidgets	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_room_bridges	accepted	roomBridges	op_id	IGNORED (legacy contract: room_bridges)	room_bridges	lifecycle	roomBridges	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_media_history_page	job	requestMediaHistoryPage	op_id	IGNORED (legacy contract: media_history_page)	media_history_page, media_history_failed	lifecycle	requestMediaHistoryPage	ffi-wrapper-contract	Long-running job with progress events.
mx_rust_room_export_start	job	startRoomExport	op_id	checked (error string)	room_export_page, room_export_failed	lifecycle	startRoomExport	ffi-wrapper-contract	Long-running job with progress events.
mx_rust_room_export_cancel	control	cancelRoomExport	op_id	n/a (no terminal)	n/a (cancel; no terminal)	none	cancelRoomExport	ffi-wrapper-contract	Synchronous control; no terminal event by design.
mx_rust_local_search	accepted	localSearch	op_id	IGNORED (legacy contract: local_search_result)	local_search_result	lifecycle	localSearch	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_search_index_stats	accepted	searchIndexStats	op_id	IGNORED (legacy contract: search_index_stats)	search_index_stats	lifecycle	searchIndexStats	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_search_index_sweep	job	sweepSearchIndex	op_id	checked (error string)	search_index_swept	lifecycle	sweepSearchIndex	ffi-wrapper-contract	Long-running job with progress events.
mx_rust_search_index_deep	job	deepenSearchIndex	op_id	checked (error string)	search_index_deepened	lifecycle	deepenSearchIndex	ffi-wrapper-contract	Long-running job with progress events.
mx_rust_room_search_coverage	accepted	requestRoomSearchCoverage	op_id	checked (error string)	room_search_coverage	lifecycle	requestRoomSearchCoverage	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_cancel_room_search_index	control	cancelRoomSearchIndex	op_id	n/a (no terminal)	n/a (control)	none	cancelRoomSearchIndex	ffi-wrapper-contract	Synchronous control; no terminal event by design.
mx_rust_search_index_forget_event	control	forgetIndexedEvent	none (bridge-global; additive entry point required)	n/a (no terminal)	n/a (fire-and-forget)	lifecycle	forgetIndexedEvent	ffi-wrapper-contract	Synchronous control; no terminal event by design.
mx_rust_search_index_forget_room	control	forgetIndexedRoom	room_id only (no op id; additive entry point required)	n/a (no terminal)	n/a (fire-and-forget index maintenance)	lifecycle	forgetIndexedRoom	ffi-wrapper-contract	Synchronous control; no terminal event by design.
mx_rust_search_index_clear	control	clearSearchIndex	none (bridge-global; additive entry point required)	n/a (no terminal)	n/a (fire-and-forget index maintenance)	lifecycle	clearSearchIndex	ffi-wrapper-contract	Synchronous control; no terminal event by design.
mx_rust_search_index_all_start	job	startIndexAll	op_id	checked (error string)	search_index_all	lifecycle	startIndexAll	ffi-wrapper-contract	Long-running job with progress events.
mx_rust_search_index_all_pause	accepted	pauseIndexAll	op_id	IGNORED (fire-and-forget; no terminal)	search_index_all	none	pauseIndexAll	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_search_index_all_cancel	accepted	cancelIndexAll	op_id	IGNORED (fire-and-forget; no terminal)	search_index_all	none	cancelIndexAll	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_search_index_all_hold	sub	applyPerHandleSettings/setIndexAllHold	none	IGNORED (legacy contract: n/a (synchronous config))	n/a (synchronous config)	lifecycle+room	applyPerHandleSettings/setIndexAllHold	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_search_index_all_status	accepted	requestIndexAllStatus	op_id	IGNORED (legacy contract: search_index_all)	search_index_all	lifecycle	requestIndexAllStatus	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_event_at_timestamp	accepted	eventAtTimestamp	op_id	IGNORED (legacy contract: timestamp_event)	timestamp_event	lifecycle	eventAtTimestamp	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_canonical_alias	accepted	setRoomCanonicalAlias	op_id	checked (error string)	room_edit_result	lifecycle	setRoomCanonicalAlias	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_room_pinned	accepted	requestPinnedMessages	op_id	checked (error string)	room_pinned	lifecycle	requestPinnedMessages	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_room_pinned	accepted	setEventPinned	op_id	checked (error string)	room_pin_result	lifecycle	setEventPinned	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_resolve_room_target	accepted	resolveRoomTarget	op_id	checked (error string)	room_target_resolved	lifecycle	resolveRoomTarget	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_search_public_rooms	accepted	searchPublicRooms	op_id	checked (error string)	public_rooms_result	lifecycle	searchPublicRooms	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_join_room	accepted	joinRoomByIdOrAlias	op_id	checked (error string)	room_join_result	lifecycle	joinRoomByIdOrAlias	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_knock_room	accepted	knockRoom	op_id	checked (error string)	room_knock_result	lifecycle	knockRoom	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_cancel_knock	accepted	cancelKnock	op_id	checked (error string)	knock_cancel_result	lifecycle	cancelKnock	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_user_ignored	send	setUserIgnored	op_id	checked (error string)	ignore_user_result	lifecycle+room	setUserIgnored	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_list_ignored_users	accepted	requestIgnoredUsers	op_id	checked (error string)	ignored_users_list	lifecycle	requestIgnoredUsers	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_push_rules_snapshot	accepted	requestPushRules	op_id	checked (error string)	push_rules_snapshot	lifecycle	requestPushRules	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_push_rules_write	accepted	writePushRule	op_id	checked (error string)	push_rules_write, push_rules_snapshot	lifecycle	writePushRule	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_push_rules_simulate	accepted	simulatePushRule	op_id	checked (error string)	push_rules_simulation	lifecycle	simulatePushRule	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_report_message	send	reportMessage	op_id	checked (error string)	report_message_result	lifecycle+room	reportMessage	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_calls_invite	send	callInvite	op_id	checked (error string)	call_send_result	lifecycle+room	callInvite	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_calls_answer	send	callAnswer	op_id	checked (error string)	call_send_result	lifecycle+room	callAnswer	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_calls_negotiate	send	callNegotiate	op_id	checked (error string)	call_send_result	lifecycle+room	callNegotiate	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_calls_stream_metadata	send	callStreamMetadata	op_id	checked (error string)	call_send_result	lifecycle+room	callStreamMetadata	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_calls_reject	send	callReject	op_id	checked (error string)	call_send_result	lifecycle+room	callReject	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_calls_hangup	send	callHangup	op_id	checked (error string)	call_send_result	lifecycle+room	callHangup	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_calls_select_answer	send	callSelectAnswer	op_id	checked (error string)	call_send_result	lifecycle+room	callSelectAnswer	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_calls_rtc_decline	send	callRtcDecline	op_id	checked (error string)	call_send_result	lifecycle+room	callRtcDecline	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_calls_set_media_capable	sub	applyPerHandleSettings/setCallMediaCapable	none	IGNORED (legacy contract: n/a (synchronous config))	n/a (synchronous config)	lifecycle+room	applyPerHandleSettings/setCallMediaCapable	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_calls_candidates	send	callCandidates	op_id	checked (error string)	call_send_result	lifecycle+room	callCandidates	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_calls_turn_servers	accepted	requestCallTurnServers	op_id	checked (error string)	call_turn_servers	lifecycle	requestCallTurnServers	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_rtc_session	accepted	rtcSession	op_id	checked (error string)	rtc_session	lifecycle	rtcSession	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_rtc_transports	accepted	rtcTransports	op_id	checked (error string)	rtc_transports	lifecycle	rtcTransports	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_rtc_notify	send	rtcNotify	op_id	checked (error string)	rtc_send_result	lifecycle+room	rtcNotify	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_rtc_send_call_reaction	send	rtcSendCallReaction	op_id	checked (error string)	rtc_send_result	lifecycle+room	rtcSendCallReaction	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_rtc_set_hand	send	rtcSetHandRaised	op_id	checked (error string)	rtc_hand_result	lifecycle+room	rtcSetHandRaised	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_rtc_read_hands	accepted	rtcReadRaisedHands	op_id	checked (error string)	rtc_hands	lifecycle	rtcReadRaisedHands	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_rtc_publish_membership	send	rtcPublishMembership	op_id	checked (error string)	rtc_membership_published	lifecycle+room	rtcPublishMembership	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_rtc_restart_delayed_leave	send	rtcRestartDelayedLeave	op_id	checked (error string)	rtc_delayed_updated	lifecycle+room	rtcRestartDelayedLeave	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_rtc_retract_membership	send	rtcRetractMembership	op_id	checked (error string)	rtc_membership_retracted	lifecycle+room	rtcRetractMembership	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_rtc_send_media_key	send	rtcSendMediaKey	op_id	checked (error string)	rtc_send_result / rtc_key_received (inbound)	lifecycle+room	rtcSendMediaKey	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_sfu_connect	sub	sfuConnect	op_id	checked (error string)	sfu_state, sfu_joined, sfu_participants, sfu_track_published, sfu_speakers, sfu_quality, sfu_server_mute	lifecycle+room	sfuConnect	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_sfu_connect_many	sub	sfuConnectMany	op_id	checked (error string)	sfu_state, sfu_joined, sfu_participants	lifecycle+room	sfuConnectMany	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_sfu_local_description_for	sub	sfuLocalDescriptionFor	generation	IGNORED (legacy contract: sfu_remote_description (peer); sfu_state)	sfu_remote_description (peer); sfu_state	lifecycle+room	sfuLocalDescriptionFor	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_sfu_local_candidate_for	sub	sfuLocalCandidateFor	generation	IGNORED (legacy contract: sfu_remote_candidate (peer); sfu_state)	sfu_remote_candidate (peer); sfu_state	lifecycle+room	sfuLocalCandidateFor	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_sfu_local_description	sub	sfuLocalDescription	none	IGNORED (legacy contract: sfu_remote_description (peer); sfu_state)	sfu_remote_description (peer); sfu_state	lifecycle+room	sfuLocalDescription	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_sfu_local_candidate	sub	sfuLocalCandidate	none	IGNORED (legacy contract: sfu_remote_candidate (peer); sfu_state)	sfu_remote_candidate (peer); sfu_state	lifecycle+room	sfuLocalCandidate	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_sfu_add_track	sub	sfuAddTrack	none	IGNORED (legacy contract: sfu_track_published)	sfu_track_published	lifecycle+room	sfuAddTrack	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_sfu_add_track_for	sub	sfuAddTrackFor	generation	IGNORED (legacy contract: sfu_track_published)	sfu_track_published	lifecycle+room	sfuAddTrackFor	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_sfu_add_share_backup_for	sub	sfuAddShareWithBackupFor	generation	IGNORED (legacy contract: sfu_track_published)	sfu_track_published	lifecycle+room	sfuAddShareWithBackupFor	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_sfu_mute_track	sub	sfuMuteTrack	none	IGNORED (legacy contract: sfu_server_mute)	sfu_server_mute	lifecycle+room	sfuMuteTrack	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_sfu_mute_track_for	sub	sfuMuteTrackFor	generation	IGNORED (legacy contract: sfu_server_mute)	sfu_server_mute	lifecycle+room	sfuMuteTrackFor	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_sfu_disconnect	sub	sfuDisconnect	none	IGNORED (legacy contract: sfu_state (closed))	sfu_state (closed)	lifecycle+room	sfuDisconnect	ffi-wrapper-contract	Continuous subscription; consumers reject stale generations after close/switch.
mx_rust_delete_devices	accepted	deleteDevices	op_id	checked (error string)	device_delete_result / uia_required	lifecycle	deleteDevices	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_uia_submit_password	accepted	uiaSubmitPassword	uia_id	checked (error string)	device_delete_result / password_change_result	lifecycle	uiaSubmitPassword	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_uia_cancel	control	uiaCancel	uia_id	n/a (no terminal)	n/a (control)	none	uiaCancel	ffi-wrapper-contract	Synchronous control; no terminal event by design.
mx_rust_oauth_management_url	accepted	requestOAuthManagementUrl	op_id	checked (error string)	oauth_management_url	lifecycle	requestOAuthManagementUrl	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_change_password	accepted	changePassword	op_id	checked (error string)	password_change_result	lifecycle	changePassword	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_password_change_probe	accepted	probePasswordChange	op_id	checked (error string)	password_change_probe	lifecycle	probePasswordChange	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_homeserver_info	accepted	requestHomeserverInfo	op_id	checked (error string)	homeserver_info	lifecycle	requestHomeserverInfo	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_account_data_listing	accepted	requestAccountDataListing	op_id	checked (error string)	account_data_listing	lifecycle	requestAccountDataListing	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_event_cache_clear	accepted	clearEventCache	op_id	checked (error string)	event_cache_cleared	lifecycle	clearEventCache	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_user_clients	accepted	requestUserClients	op_id	checked (error string)	user_clients	lifecycle	requestUserClients	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_search_messages	accepted	searchMessages	op_id	checked (error string)	message_search_result	lifecycle	searchMessages	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_space_children	accepted	requestSpaceChildren	op_id	checked (error string)	space_children_result	lifecycle	requestSpaceChildren	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_cancel_space_children	control	cancelSpaceChildren	op_id	n/a (no terminal)	n/a (no answer follows; late result dropped by op id)	none	cancelSpaceChildren	ffi-wrapper-contract	Synchronous control; no terminal event by design.
mx_rust_add_room_to_space	accepted	addRoomToSpace	op_id	checked (error string)	space_child_result	lifecycle	addRoomToSpace	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_space_child_order	accepted	setSpaceChildOrder	op_id	checked (error string)	space_child_order_result	lifecycle	setSpaceChildOrder	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_set_space_child_suggested	accepted	setSpaceChildSuggested	op_id	checked (error string)	space_child_suggested_result	lifecycle	setSpaceChildSuggested	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_remove_room_from_space	accepted	removeRoomFromSpace	op_id	checked (error string)	space_child_removed_result	lifecycle	removeRoomFromSpace	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_timeline_send_attachment	send	sendAttachment	none (bridge-global; additive entry point required)	checked (error string)	SDK timeline_diff; timeline_send_failed	lifecycle+room	sendAttachment	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_timeline_send_video	send	sendVideo	none (bridge-global; additive entry point required)	checked (error string)	SDK timeline_diff; timeline_send_failed	lifecycle+room	sendVideo	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_send_spoiler_media	send	mediaUpload	op_id	checked (error string)	attachment_send_result	lifecycle+room	mediaUpload	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_timeline_send_image	send	sendImageWithThumbnail	none (bridge-global; additive entry point required)	checked (error string)	SDK timeline_diff; timeline_send_failed	lifecycle+room	sendImageWithThumbnail	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_thread_send_image	send	sendThreadImageWithThumbnail	none (bridge-global; additive entry point required)	checked (error string)	attachment_send_result	lifecycle+room	sendThreadImageWithThumbnail	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_timeline_send_voice	send	sendVoiceMessage	none (bridge-global; additive entry point required)	checked (error string)	SDK timeline_diff; timeline_send_failed	lifecycle+room	sendVoiceMessage	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_thread_send_voice	send	sendThreadVoiceMessage	none (bridge-global; additive entry point required)	checked (error string)	attachment_send_result	lifecycle+room	sendThreadVoiceMessage	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_timeline_send_attachment_bytes	send	sendAttachmentBytes/sendCaptionedAttachmentBytes	none (bridge-global; additive entry point required)	checked (error string)	SDK timeline_diff; timeline_send_failed	lifecycle+room	sendAttachmentBytes/sendCaptionedAttachmentBytes	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_thread_send_attachment	send	sendThreadAttachment	none (bridge-global; additive entry point required)	checked (error string)	attachment_send_result	lifecycle+room	sendThreadAttachment	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_thread_send_video	send	sendThreadVideo	none (bridge-global; additive entry point required)	checked (error string)	attachment_send_result	lifecycle+room	sendThreadVideo	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_thread_send_attachment_bytes	send	sendCaptionedAttachmentBytes/sendThreadAttachmentBytes	none (bridge-global; additive entry point required)	checked (error string)	attachment_send_result	lifecycle+room	sendCaptionedAttachmentBytes/sendThreadAttachmentBytes	ffi-wrapper-contract	SDK-owned send path; completion is the SDK timeline/attachment result.
mx_rust_media_fetch	accepted	fetchMedia	op_id	checked (error string)	account_pref, account_pref_failed, account_pref_written, media_failed, media_ready	lifecycle	fetchMedia	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_media_fetch_mxc	accepted	fetchMxcThumbnail	op_id	checked (error string)	media_failed, media_ready	lifecycle	fetchMxcThumbnail	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_link_media_fetch	accepted	fetchLinkMedia	op_id	checked (error string)	media_failed, media_ready	lifecycle	fetchLinkMedia	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_media_cancel	control	cancelMediaFetch	op_id	n/a (no terminal)	n/a (control)	none	cancelMediaFetch	ffi-wrapper-contract	Synchronous control; no terminal event by design.
mx_rust_media_take	sync	handleMediaReady/handleRoomCommandEvent	none	n/a (synchronous)	n/a (synchronous value)	none	handleMediaReady/handleRoomCommandEvent	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_media_free	control	handleMediaReady/handleRoomCommandEvent	none	n/a (no terminal)	n/a (control)	none	handleMediaReady/handleRoomCommandEvent	ffi-wrapper-contract	Synchronous control; no terminal event by design.
mx_rust_fetch_upload_limit	accepted	handleRustEvent	none (bridge-global; additive entry point required)	IGNORED (legacy contract: upload_limit)	upload_limit	lifecycle	handleRustEvent	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
mx_rust_shutdown_tasks	sync	logout/retireRustHandleAsync	none	n/a (synchronous)	n/a (synchronous)	none	logout/retireRustHandleAsync	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_final_session_tokens	sync	handleRustEvent/retireRustHandleAsync/retryRotatedTokenWrite	none	n/a (synchronous)	n/a (synchronous value)	none	handleRustEvent/retireRustHandleAsync/retryRotatedTokenWrite	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_session_tokens_persisted	auth	handleRustEvent/reconcileAdoptedTokens	generation	checked (error string)	n/a (releases Rust wait; no event)	lifecycle	handleRustEvent/reconcileAdoptedTokens	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_token_ledger_retain	auth	retireRustHandleAsync	none	checked (error string)	n/a (returns ledger handle)	lifecycle	retireRustHandleAsync	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_token_ledger_latest	sync	retireRustHandleAsync	none	n/a (synchronous)	n/a (synchronous value)	none	retireRustHandleAsync	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_token_ledger_release	auth	retireRustHandleAsync	none	checked (error string)	n/a (releases ledger handle)	lifecycle	retireRustHandleAsync	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_supports_e2ee	sync	rustSupportsE2ee	none	n/a (synchronous)	n/a (synchronous value)	none	rustSupportsE2ee	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_free_cstring	control	?	none	n/a (no terminal)	n/a (control)	none	?	ffi-wrapper-contract	Synchronous control; no terminal event by design.
mx_rust_labs_enable	auth	RustBridgeApi	none	checked (error string)	n/a (process-wide flag)	lifecycle	RustBridgeApi	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_labs_active	sync	RustBridgeApi	none	n/a (synchronous)	n/a (synchronous value)	none	RustBridgeApi	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_handle_serial	sync	RustBridgeApi	none	n/a (synchronous)	n/a (synchronous value)	none	RustBridgeApi	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_create_background	auth	RustBridgeApi	none	checked (error string)	account_pref_written	lifecycle	RustBridgeApi	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_bg_poll	sync	RustBridgeApi	none	n/a (synchronous)	n/a (synchronous value)	none	RustBridgeApi	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_bg_take	sync	RustBridgeApi	none	n/a (synchronous)	n/a (synchronous value)	none	RustBridgeApi	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_bg_take_session_state	sync	RustBridgeApi	none	n/a (synchronous)	n/a (synchronous value)	none	RustBridgeApi	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_bg_set_local_rules	auth	RustBridgeApi	none	checked (error string)	account_pref_written	lifecycle	RustBridgeApi	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_bg_set_send_queue_enabled	auth	RustBridgeApi	none	checked (error string)	n/a (synchronous config)	lifecycle	RustBridgeApi	ffi-wrapper-contract	Lifecycle/auth flow; completion is the named login/logout event or a synchronous lifetime action.
mx_rust_bg_promote	sync	adoptLiveSession	none	n/a (synchronous)	n/a (synchronous value)	none	adoptLiveSession	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_take_custody	sync	reconcileAdoptedTokens	none	n/a (synchronous)	n/a (synchronous value)	none	reconcileAdoptedTokens	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_store_any_held	sync	RustBridgeApi	none	n/a (synchronous)	n/a (synchronous value)	none	RustBridgeApi	ffi-wrapper-contract	Synchronous value; no operation identity or poll event.
mx_rust_space_community	accepted	spaceCommunityAction	op_id	checked (error string)	space_community_result	lifecycle	spaceCommunityAction	ffi-wrapper-contract	One-shot accepted operation answered by its named poll event.
```
<!-- ffi-inventory:end -->

## Ignored-return sites

Each row is one `takeRustString(mx_rust_*...)` statement whose value is discarded. `legacy-contract`
rows are the risk: the only completion is the named asynchronous event. `fire-and-forget` rows have
no caller waiting on a terminal. This is an explicit list, not a wildcard allow-list.

Format: `file ffi_function wrapper category legacy_contract`.

<!-- ffi-ignored-returns:begin -->
```tsv
src/matrix/RustSdkMatrixClient.cpp	mx_rust_set_media_store_key	applyMediaStoreKey	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_send_typing	retireRustHandleAsync	legacy-contract	typing_sent
src/matrix/RustSdkMatrixClient.cpp	mx_rust_set_receipt_privacy	applyPerHandleSettings	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_timeline_set_threads_in_live	applyPerHandleSettings	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_set_unthreaded_receipts	applyPerHandleSettings	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_search_index_all_hold	applyPerHandleSettings	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_calls_set_media_capable	applyPerHandleSettings	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_bg_promote	adoptLiveSession	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_oauth_abort	startOAuthAttempt	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_oauth_abort	startOAuthAttempt	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_oauth_abort	cancelOAuthLogin	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_sso_providers	requestSsoProviders	legacy-contract	sso_providers
src/matrix/RustSdkMatrixClient.cpp	mx_rust_sso_abort	beginSsoLogin	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_sso_abort	beginSsoLogin	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_sso_abort	cancelSsoLogin	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_send_typing	logout	legacy-contract	typing_sent
src/matrix/RustSdkMatrixClient.cpp	mx_rust_oauth_logout	logout	legacy-contract	logged_out
src/matrix/RustSdkMatrixClient.cpp	mx_rust_policy_check	checkPolicyEntity	legacy-contract	policy_check
src/matrix/RustSdkMatrixClient.cpp	mx_rust_qr_login_cancel	qrLoginCancel	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_thread_close	closeThread	legacy-contract	thread_closed
src/matrix/RustSdkMatrixClient.cpp	mx_rust_query_crypto_health	queryCryptoHealth	legacy-contract	crypto_health
src/matrix/RustSdkMatrixClient.cpp	mx_rust_list_devices	requestDeviceList	legacy-contract	device_list
src/matrix/RustSdkMatrixClient.cpp	mx_rust_thread_list_close	closeThreadList	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_thread_list_paginate	paginateThreadList	legacy-contract	thread_list_reset
src/matrix/RustSdkMatrixClient.cpp	mx_rust_thread_subscription_query	queryThreadSubscription	legacy-contract	thread_subscription_state
src/matrix/RustSdkMatrixClient.cpp	mx_rust_thread_set_subscribed	setThreadSubscribed	legacy-contract	thread_subscription_result
src/matrix/RustSdkMatrixClient.cpp	mx_rust_context_close	closeEventContext	legacy-contract	context_closed
src/matrix/RustSdkMatrixClient.cpp	mx_rust_timeline_close	closeRoomTimeline	legacy-contract	timeline_closed
src/matrix/RustSdkMatrixClient.cpp	mx_rust_fetch_upload_limit	handleRustEvent	legacy-contract	upload_limit
src/matrix/RustSdkMatrixClient.cpp	mx_rust_resync_rooms	handleRustEvent	legacy-contract	room_list_reset (sliding)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_fetch_unread_events	flushHighlightGaps	legacy-contract	unread_fetch_done
src/matrix/RustSdkMatrixClient.cpp	mx_rust_resync_rooms	requestRoomListReset	legacy-contract	room_list_reset (sliding)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_request_room_directory_visibility	requestRoomDirectoryVisibility	legacy-contract	room_directory_visibility
src/matrix/RustSdkMatrixClient.cpp	mx_rust_probe_delayed_events	probeDelayedEvents	legacy-contract	delayed_events_support
src/matrix/RustSdkMatrixClient.cpp	mx_rust_request_edit_history	requestEditHistory	legacy-contract	message_edit_history
src/matrix/RustSdkMatrixClient.cpp	mx_rust_request_event_source	requestEventSource	legacy-contract	event_source
src/matrix/RustSdkMatrixClient.cpp	mx_rust_event_at_timestamp	eventAtTimestamp	legacy-contract	timestamp_event
src/matrix/RustSdkMatrixClient.cpp	mx_rust_local_search	localSearch	legacy-contract	local_search_result
src/matrix/RustSdkMatrixClient.cpp	mx_rust_set_room_member_display_name	setRoomDisplayName	legacy-contract	room_profile_result
src/matrix/RustSdkMatrixClient.cpp	mx_rust_set_room_member_avatar	setRoomMemberAvatar	legacy-contract	room_profile_result
src/matrix/RustSdkMatrixClient.cpp	mx_rust_media_history_page	requestMediaHistoryPage	legacy-contract	media_history_page
src/matrix/RustSdkMatrixClient.cpp	mx_rust_room_widgets	roomWidgets	legacy-contract	room_widgets
src/matrix/RustSdkMatrixClient.cpp	mx_rust_room_bridges	roomBridges	legacy-contract	room_bridges
src/matrix/RustSdkMatrixClient.cpp	mx_rust_search_index_stats	searchIndexStats	legacy-contract	search_index_stats
src/matrix/RustSdkMatrixClient.cpp	mx_rust_cancel_room_search_index	cancelRoomSearchIndex	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_search_index_forget_event	forgetIndexedEvent	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_search_index_forget_room	forgetIndexedRoom	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_search_index_all_pause	pauseIndexAll	legacy-contract	search_index_all
src/matrix/RustSdkMatrixClient.cpp	mx_rust_search_index_all_cancel	cancelIndexAll	legacy-contract	search_index_all
src/matrix/RustSdkMatrixClient.cpp	mx_rust_search_index_all_status	requestIndexAllStatus	legacy-contract	search_index_all
src/matrix/RustSdkMatrixClient.cpp	mx_rust_search_index_all_hold	setIndexAllHold	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_request_backup_progress	requestBackupProgress	legacy-contract	backup_progress
src/matrix/RustSdkMatrixClient.cpp	mx_rust_request_room_versions	requestRoomVersions	legacy-contract	room_versions
src/matrix/RustSdkMatrixClient.cpp	mx_rust_sfu_local_description_for	sfuLocalDescriptionFor	legacy-contract	sfu_remote_description (peer); sfu_state
src/matrix/RustSdkMatrixClient.cpp	mx_rust_sfu_local_candidate_for	sfuLocalCandidateFor	legacy-contract	sfu_remote_candidate (peer); sfu_state
src/matrix/RustSdkMatrixClient.cpp	mx_rust_sfu_local_description	sfuLocalDescription	legacy-contract	sfu_remote_description (peer); sfu_state
src/matrix/RustSdkMatrixClient.cpp	mx_rust_sfu_local_candidate	sfuLocalCandidate	legacy-contract	sfu_remote_candidate (peer); sfu_state
src/matrix/RustSdkMatrixClient.cpp	mx_rust_sfu_add_track	sfuAddTrack	legacy-contract	sfu_track_published
src/matrix/RustSdkMatrixClient.cpp	mx_rust_sfu_add_track_for	sfuAddTrackFor	legacy-contract	sfu_track_published
src/matrix/RustSdkMatrixClient.cpp	mx_rust_sfu_add_share_backup_for	sfuAddShareWithBackupFor	legacy-contract	sfu_track_published
src/matrix/RustSdkMatrixClient.cpp	mx_rust_sfu_mute_track	sfuMuteTrack	legacy-contract	sfu_server_mute
src/matrix/RustSdkMatrixClient.cpp	mx_rust_sfu_mute_track_for	sfuMuteTrackFor	legacy-contract	sfu_server_mute
src/matrix/RustSdkMatrixClient.cpp	mx_rust_sfu_disconnect	sfuDisconnect	legacy-contract	sfu_state (closed)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_calls_set_media_capable	setCallMediaCapable	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_uia_cancel	uiaCancel	fire-and-forget	none (no caller waits)
src/matrix/RustSdkMatrixClient.cpp	mx_rust_cancel_space_children	cancelSpaceChildren	fire-and-forget	none (no caller waits)
```
<!-- ffi-ignored-returns:end -->

## Exclusions

Nothing is excluded from the inventory: every declaration has a row. `sync` and `control` rows are
non-asynchronous and carry a concrete reason in their `note` column, because they have no poll event
to map. The two `poll_event`/`poll_command_event` drains are synchronous by design; they are the
transport, not operations. Handle constructors/destructors and one-shot probes return their value
synchronously and are covered by the same rule.

## Decisions for review

- The inventory is derived from the current header and Rust bodies, not from the audit snapshot; the
  totals above are the inspected counts on this branch.
- Existing signatures stay unchanged. The 62 uncorrelated asynchronous rows need additive
  operation-aware entry points in later cards; this card only records them.
- The guard fails closed on an unreadable inventory or header, so a missing file cannot pass.
