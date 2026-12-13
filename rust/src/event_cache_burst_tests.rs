use super::*;
use matrix_sdk::ruma::{api::client::sync::sync_events::msc4186 as v5, room_id, serde::Raw};
use matrix_sdk::test_utils::mocks::MatrixMockServer;
use matrix_sdk_base::RequestedRequiredStates;
use std::time::Duration;

async fn sync(client: &Client, id: &str) {
    let room = room_id!("!burst:localhost");
    let event = json!({"type": "m.room.message", "event_id": id, "sender": "@alice:localhost",
        "origin_server_ts": 1000, "content": {"msgtype": "m.text", "body": id}});
    let mut response = v5::Response::new(id.to_owned());
    let mut entry = v5::response::Room::default();
    entry.timeline = vec![Raw::from_json_string(event.to_string()).unwrap()];
    response.rooms.insert(room.to_owned(), entry);
    client
        .process_sliding_sync_test_helper(&response, &RequestedRequiredStates::default())
        .await
        .unwrap();
}

// Single-threaded and unconstrained so nothing else runs between the syncs.
#[tokio::test]
async fn a_sync_burst_longer_than_the_update_channel_keeps_the_cached_history() {
    let server = MatrixMockServer::new().await;
    let client = server.client_builder().build().await;

    sync(&client, "$kept").await;
    tokio::time::sleep(Duration::from_millis(200)).await;
    let room = client.get_room(room_id!("!burst:localhost")).unwrap();
    let (cache, _handles) = crate::sdk_room_cache(&room).await.unwrap();
    // Keep this room's cache from auto-shrinking while the burst runs, as the
    // removed 0.18 global subscription used to.
    let (_initial, _subscriber) = cache.subscribe().await.unwrap();
    let kept = EventId::parse("$kept").unwrap();
    assert!(cache.find_event(&kept).await.unwrap().is_some());

    tokio::task::unconstrained(async {
        for n in 0..40 {
            sync(&client, &format!("$burst{n}")).await;
        }
    })
    .await;
    tokio::time::sleep(Duration::from_millis(500)).await;

    assert!(cache.find_event(&kept).await.unwrap().is_some(), "the burst cleared the room");
    let last = EventId::parse("$burst39").unwrap();
    assert!(cache.find_event(&last).await.unwrap().is_some());
}

// 0.20 initialises the event cache in ClientBuilder and the sync flow feeds it
// directly, so this response is cached before any timeline subscribes.
//
// On 0.18 the direct-delivery backport only forwarded RoomUpdates after
// EventCache::subscribe() had run, and Room::event_cache() returned
// NotSubscribedYet before that. This test never subscribes, so on 0.18 it stops
// at the room accessor instead of reaching the history assertion below.
#[tokio::test]
async fn a_sync_reaches_the_event_cache_without_a_subscriber() {
    let server = MatrixMockServer::new().await;
    let client = server.client_builder().build().await;

    sync(&client, "$direct").await;

    let room = client.get_room(room_id!("!burst:localhost")).unwrap();
    let (cache, _handles) = crate::sdk_room_cache(&room).await.unwrap();
    let id = EventId::parse("$direct").unwrap();
    let deadline = std::time::Instant::now() + Duration::from_secs(2);
    while cache.find_event(&id).await.unwrap().is_none() {
        assert!(
            std::time::Instant::now() < deadline,
            "the sync response did not reach the event cache without a subscriber"
        );
        tokio::time::sleep(Duration::from_millis(10)).await;
    }
}
