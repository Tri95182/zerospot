/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "json.h"
#include "models.h"
#include "ws_client.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace spotify {

// State of the Spotify Soloist daemon, built from its WebSocket events.
struct SoloistState {
    bool connected{false};   // the WebSocket is up (daemon running)
    bool logged_in{false};
    bool is_active{false};   // Soloist is the account's active Connect device
    std::string device_name;
    std::string status{"idle"}; // idle | playing | paused | buffering
    bool has_item{false};
    Track item;
    // Where the playing song came from, as Soloist listed it among the
    // upcoming songs before it started: "autoplay" (Spotify's autoplay),
    // "queue", "context", or "" (unknown).
    std::string item_source;
    std::string context_uri;
    std::string context_name;
    int64_t anchor_position_ms{0};
    int64_t anchor_timestamp_ms{0}; // Unix epoch ms
    double speed{0.0};
    int volume{0};               // 0..100
    bool shuffle{false};
    bool can_shuffle{true}; // available_actions
    bool can_repeat{true};
    std::string repeat{"off"};   // off | context | track
    // The stream Spotify sends (playback_state audio_quality): low | normal |
    // high | very_high | lossless | unknown, and the lossless source bit depth.
    std::string quality_tier;
    int quality_bits{0};
    std::vector<ListItem> upcoming;
    std::vector<ListItem> previous; // played, oldest first
    bool queue_known{false};
    std::string last_error;
    uint64_t error_count{0};  // increments on every `error` event
    uint64_t generation{0};
};

// "Lossless · 24-bit", "Very high", "High"...; empty when unknown.
inline std::string quality_label(const std::string& tier, int bits) {
    if (tier == "lossless") return bits > 0 ? "Lossless \xC2\xB7 " + std::to_string(bits) + "-bit" : "Lossless";
    if (tier == "very_high") return "Very high";
    if (tier == "high") return "High";
    if (tier == "normal") return "Normal";
    if (tier == "low") return "Low";
    return "";
}

// Client for the Spotify Soloist local WebSocket API
// (developer.spotify.com/documentation/soloist/reference/websocket-api).
// A background thread keeps the connection alive and reconnects; state
// snapshots are published to the UI thread through pump().
class SoloistClient {
public:
    SoloistClient(std::string host, uint16_t port);
    ~SoloistClient();

    SoloistClient(const SoloistClient&) = delete;
    SoloistClient& operator=(const SoloistClient&) = delete;

    void start();
    void stop();

    // UI thread: copies the latest state if it changed. Returns true then.
    bool pump();
    const SoloistState& state() const { return state_; }
    int64_t position_ms() const;

    // Commands (any thread). They return false if not connected.
    bool play(const std::string& uri = "");
    bool pause();
    bool skip_next();
    bool skip_prev();
    bool seek(int64_t position_ms);
    bool set_volume(int volume);
    bool set_shuffle(bool enabled);
    bool set_repeat(const std::string& mode); // off | context | track
    bool add_to_queue(const std::string& track_uri);
    bool activate();
    bool request_queue(int limit = 50);

    // Optimistic local updates for snappy UI.
    void apply_local_status(const std::string& status);
    void apply_local_volume(int volume);
    void apply_local_position(int64_t position_ms);
    // For a moment after a local seek, keep its position over older ones
    // from Soloist (its answers to earlier seeks arrive late while a held
    // key keeps seeking).
    static constexpr int64_t kLocalSeekHoldMs = 1500;

    // Exposed for tests.
    static Track parse_entity(const json::Value& entity);
    static void apply_event(SoloistState& state, const json::Value& event);

private:
    void loop();
    bool send_command(json::Value command);

    std::string host_;
    uint16_t port_;
    WsClient ws_;
    std::thread thread_;
    std::atomic<bool> running_{false};

    std::mutex mutex_;
    SoloistState shared_;      // written by the reader thread
    SoloistState state_;       // UI-thread copy
    uint64_t seen_generation_{~0ULL};
    int64_t local_seek_until_ms_{0};
    int64_t local_anchor_ms_{0};
    int64_t local_anchor_at_ms_{0};
    std::string local_seek_uri_;
};

int64_t unix_time_ms();

} // namespace spotify
