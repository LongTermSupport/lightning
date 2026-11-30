//! Correlated redaction of the account's own already-sent events.
//!
//! Unlike the interactive path this needs no open timeline: the event is
//! fetched through the SDK, its outer sender is checked against the session,
//! and only then is `Room::redact` sent.

use matrix_sdk::{Client, RoomState};
use serde_json::json;
use std::sync::Arc;

use crate::timeline::TimelineRegistry;
use crate::EventQueueRef;

pub(crate) const LOOKUP_TIMEOUT: std::time::Duration =
    std::time::Duration::from_secs(15);

fn redaction_failure(err: &matrix_sdk::HttpError) -> (&'static str, Option<u64>) {
    (
        crate::timeline::redaction_error_category(
            err.client_api_error_kind(),
            &err.to_string(),
        ),
        crate::timeline::redaction_retry_after_ms(err),
    )
}

fn fetch_failure(err: &matrix_sdk::Error) -> &'static str {
    crate::rooms::classify_room_error(&err.to_string())
}

#[allow(clippy::too_many_arguments)]
fn finish(
    events: &EventQueueRef,
    timelines: &TimelineRegistry,
    lifecycle: u64,
    op_id: u64,
    room_id: &str,
    event_id: &str,
    ok: bool,
    category: &str,
    retry_after_ms: Option<u64>,
) {
    if !timelines.lifecycle_current(lifecycle) {
        return;
    }
    let mut payload = json!({
        "type": "scheduled_redaction_finished",
        "op_id": op_id,
        "lifecycle": lifecycle,
        "room_id": room_id,
        "event_id": event_id,
        "ok": ok,
        "category": category,
    });
    if let Some(ms) = retry_after_ms {
        payload["retry_after_ms"] = ms.into();
    }
    crate::enqueue(events, payload);
}

#[allow(clippy::too_many_arguments)]
pub(crate) fn redact_own_scheduled(
    runtime: &tokio::runtime::Runtime,
    client: Client,
    events: EventQueueRef,
    timelines: Arc<TimelineRegistry>,
    room_id: String,
    event_id: String,
    op_id: u64,
    lifecycle: u64,
) {
    if !timelines.lifecycle_current(lifecycle) {
        return;
    }
    runtime.spawn(async move {
        let Some(room) = matrix_sdk::ruma::RoomId::parse(&room_id)
            .ok()
            .and_then(|id| client.get_room(&id))
            .filter(|room| room.state() == RoomState::Joined)
        else {
            finish(&events, &timelines, lifecycle, op_id, &room_id, &event_id,
                   false, "not_joined", None);
            return;
        };
        let Ok(target) = matrix_sdk::ruma::EventId::parse(&event_id) else {
            finish(&events, &timelines, lifecycle, op_id, &room_id, &event_id,
                   false, "rejected", None);
            return;
        };
        let loaded = tokio::time::timeout(
            LOOKUP_TIMEOUT,
            room.load_or_fetch_event(&target, None),
        )
        .await;
        if !timelines.lifecycle_current(lifecycle) {
            return;
        }
        let event = match loaded {
            Err(_) => {
                finish(&events, &timelines, lifecycle, op_id, &room_id,
                       &event_id, false, "timeout", None);
                return;
            }
            Ok(Err(err)) => {
                finish(&events, &timelines, lifecycle, op_id, &room_id,
                       &event_id, false, fetch_failure(&err), None);
                return;
            }
            Ok(Ok(event)) => event,
        };
        let Ok(raw) = event.raw().deserialize_as::<serde_json::Value>() else {
            finish(&events, &timelines, lifecycle, op_id, &room_id, &event_id,
                   false, "rejected", None);
            return;
        };
        let sender = raw.get("sender").and_then(|v| v.as_str()).unwrap_or("");
        if sender != room.own_user_id().as_str() {
            finish(&events, &timelines, lifecycle, op_id, &room_id, &event_id,
                   false, "not_own", None);
            return;
        }
        if raw
            .get("unsigned")
            .and_then(|u| u.get("redacted_because"))
            .is_some()
        {
            finish(&events, &timelines, lifecycle, op_id, &room_id, &event_id,
                   true, "already_redacted", None);
            return;
        }
        let result = room.redact(&target, None, None).await;
        if !timelines.lifecycle_current(lifecycle) {
            return;
        }
        match result {
            Ok(_) => finish(&events, &timelines, lifecycle, op_id, &room_id,
                            &event_id, true, "", None),
            Err(err) => {
                let (category, retry) = redaction_failure(&err);
                finish(&events, &timelines, lifecycle, op_id, &room_id,
                       &event_id, false, category, retry);
            }
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;
    use matrix_sdk::deserialized_responses::TimelineEvent;
    use matrix_sdk::ruma::{
        api::error::{
            Error as ApiError, ErrorBody, ErrorKind, FromHttpResponseError,
            LimitExceededErrorData, RetryAfter, StandardErrorBody,
        },
        event_id, room_id,
        serde::Raw,
    };
    use matrix_sdk::test_utils::mocks::MatrixMockServer;
    use serde_json::{json, Value};
    use std::collections::VecDeque;
    use std::sync::Mutex;
    use std::time::{Duration, Instant};

    fn runtime() -> tokio::runtime::Runtime {
        tokio::runtime::Builder::new_multi_thread()
            .worker_threads(2)
            .enable_all()
            .build()
            .expect("test runtime")
    }

    fn queue() -> EventQueueRef {
        Arc::new(Mutex::new(VecDeque::new()))
    }

    fn message(id: &str, sender: &str) -> Value {
        json!({
            "type": "m.room.message",
            "event_id": id,
            "sender": sender,
            "origin_server_ts": 1_700_000_000_000u64,
            "content": {"msgtype": "m.text", "body": "scheduled"},
        })
    }

    fn redacted(redactor: &str) -> Value {
        json!({
            "type": "m.room.redaction",
            "event_id": "$old-redaction:scheduled",
            "sender": redactor,
            "origin_server_ts": 1_700_000_000_001u64,
            "content": {"redacts": "$mine:scheduled"},
        })
    }

    fn served(value: &Value) -> TimelineEvent {
        TimelineEvent::from_plaintext(
            Raw::from_json_string(value.to_string()).expect("raw event"),
        )
    }

    fn take(events: &EventQueueRef) -> Option<Value> {
        events.lock().ok()?.iter().find_map(|raw| {
            let value: Value = serde_json::from_str(raw).ok()?;
            (value["type"] == "scheduled_redaction_finished").then_some(value)
        })
    }

    async fn wait_for(events: &EventQueueRef) -> Value {
        let deadline = Instant::now() + Duration::from_secs(5);
        loop {
            if let Some(value) = take(events) {
                return value;
            }
            assert!(Instant::now() < deadline, "no scheduled_redaction_finished");
            tokio::time::sleep(Duration::from_millis(10)).await;
        }
    }

    fn http_error(status: u16, kind: ErrorKind) -> matrix_sdk::HttpError {
        let api = ApiError::new(
            matrix_sdk::reqwest::StatusCode::from_u16(status).expect("status"),
            ErrorBody::Standard(StandardErrorBody::new(kind, "refused".to_owned())),
        );
        matrix_sdk::HttpError::from(FromHttpResponseError::Server(
            matrix_sdk::RumaApiError::MatrixError(api),
        ))
    }

    #[test]
    fn scheduled_redact_an_own_event_sends_one_redaction() {
        let rt = runtime();
        rt.block_on(async {
            let server = MatrixMockServer::new().await;
            let client = server.client_builder().build().await;
            server
                .sync_joined_room(&client, room_id!("!scheduled:localhost"))
                .await;
            server
                .mock_room_event()
                .ok(served(&message("$mine:scheduled", "@example:localhost")))
                .expect(1)
                .mount()
                .await;
            server
                .mock_room_redact()
                .ok(event_id!("$redaction:scheduled"))
                .expect(1)
                .mount()
                .await;
            let events = queue();
            let timelines = Arc::new(TimelineRegistry::new(Arc::clone(&events)));
            let lifecycle = timelines.lifecycle();
            redact_own_scheduled(
                &rt,
                client,
                Arc::clone(&events),
                timelines,
                "!scheduled:localhost".to_owned(),
                "$mine:scheduled".to_owned(),
                7,
                lifecycle,
            );
            let payload = wait_for(&events).await;
            assert_eq!(payload["op_id"], json!(7));
            assert_eq!(payload["lifecycle"], json!(lifecycle));
            assert_eq!(payload["room_id"], json!("!scheduled:localhost"));
            assert_eq!(payload["event_id"], json!("$mine:scheduled"));
            assert_eq!(payload["ok"], json!(true));
            assert_eq!(payload["category"], json!(""));
            assert!(payload.get("retry_after_ms").is_none());
        });
    }

    #[test]
    fn scheduled_redact_another_senders_event_is_not_own() {
        let rt = runtime();
        rt.block_on(async {
            let server = MatrixMockServer::new().await;
            let client = server.client_builder().build().await;
            server
                .sync_joined_room(&client, room_id!("!scheduled:localhost"))
                .await;
            server
                .mock_room_event()
                .ok(served(&message("$theirs:scheduled", "@mallory:localhost")))
                .expect(1)
                .mount()
                .await;
            server
                .mock_room_redact()
                .ok(event_id!("$redaction:scheduled"))
                .expect(0)
                .mount()
                .await;
            let events = queue();
            let timelines = Arc::new(TimelineRegistry::new(Arc::clone(&events)));
            let lifecycle = timelines.lifecycle();
            redact_own_scheduled(
                &rt,
                client,
                Arc::clone(&events),
                timelines,
                "!scheduled:localhost".to_owned(),
                "$theirs:scheduled".to_owned(),
                8,
                lifecycle,
            );
            let payload = wait_for(&events).await;
            assert_eq!(payload["ok"], json!(false));
            assert_eq!(payload["category"], json!("not_own"));
        });
    }

    #[test]
    fn scheduled_redact_an_already_redacted_event_sends_nothing() {
        let rt = runtime();
        rt.block_on(async {
            let server = MatrixMockServer::new().await;
            let client = server.client_builder().build().await;
            server
                .sync_joined_room(&client, room_id!("!scheduled:localhost"))
                .await;
            let mut event = message("$mine:scheduled", "@example:localhost");
            event["unsigned"] = json!({
                "redacted_because": redacted("@example:localhost"),
            });
            server
                .mock_room_event()
                .ok(served(&event))
                .expect(1)
                .mount()
                .await;
            server
                .mock_room_redact()
                .ok(event_id!("$redaction:scheduled"))
                .expect(0)
                .mount()
                .await;
            let events = queue();
            let timelines = Arc::new(TimelineRegistry::new(Arc::clone(&events)));
            let lifecycle = timelines.lifecycle();
            redact_own_scheduled(
                &rt,
                client,
                Arc::clone(&events),
                timelines,
                "!scheduled:localhost".to_owned(),
                "$mine:scheduled".to_owned(),
                9,
                lifecycle,
            );
            let payload = wait_for(&events).await;
            assert_eq!(payload["ok"], json!(true));
            assert_eq!(payload["category"], json!("already_redacted"));
        });
    }

    #[test]
    fn scheduled_redact_missing_event_reports_not_found() {
        let rt = runtime();
        rt.block_on(async {
            let server = MatrixMockServer::new().await;
            let client = server.client_builder().build().await;
            server
                .sync_joined_room(&client, room_id!("!scheduled:localhost"))
                .await;
            let events = queue();
            let timelines = Arc::new(TimelineRegistry::new(Arc::clone(&events)));
            let lifecycle = timelines.lifecycle();
            redact_own_scheduled(
                &rt,
                client,
                Arc::clone(&events),
                timelines,
                "!scheduled:localhost".to_owned(),
                "$missing:scheduled".to_owned(),
                10,
                lifecycle,
            );
            let payload = wait_for(&events).await;
            assert_eq!(payload["ok"], json!(false));
            assert_eq!(payload["category"], json!("not_found"));
        });
    }

    #[test]
    fn scheduled_redact_forbidden_category() {
        let (category, retry) = redaction_failure(&http_error(403, ErrorKind::Forbidden));
        assert_eq!(category, "forbidden");
        assert_eq!(retry, None);
    }

    #[test]
    fn scheduled_redact_rate_limit_carries_retry_after() {
        let mut data = LimitExceededErrorData::new();
        data.retry_after = Some(RetryAfter::Delay(Duration::from_millis(2500)));
        let (category, retry) = redaction_failure(&http_error(
            429,
            ErrorKind::LimitExceeded(data),
        ));
        assert_eq!(category, "rate_limited");
        assert_eq!(retry, Some(2500));
    }

    #[test]
    fn scheduled_redact_stale_lifecycle_emits_nothing() {
        let rt = runtime();
        rt.block_on(async {
            let server = MatrixMockServer::new().await;
            let client = server.client_builder().build().await;
            server
                .sync_joined_room(&client, room_id!("!scheduled:localhost"))
                .await;
            let events = queue();
            let timelines = Arc::new(TimelineRegistry::new(Arc::clone(&events)));
            let stale = timelines.lifecycle();
            timelines.advance_lifecycle();
            redact_own_scheduled(
                &rt,
                client,
                Arc::clone(&events),
                timelines,
                "!scheduled:localhost".to_owned(),
                "$mine:scheduled".to_owned(),
                11,
                stale,
            );
            tokio::time::sleep(Duration::from_millis(200)).await;
            assert!(take(&events).is_none(), "a stale lifecycle answered");
        });
    }
}
