/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "soloist_client.h"

#include <algorithm>
#include <chrono>

namespace spotify {
namespace {

std::string entity_name(const json::Value& entity) {
    return entity["decorations"]["identity"]["name"].str();
}

void apply_position(SoloistState& state, const json::Value& position) {
    if (!position.is_object()) return;
    state.anchor_position_ms = position["position_ms"].i64();
    state.anchor_timestamp_ms = position["timestamp_ms"].i64(unix_time_ms());
    state.speed = position["speed"].num(state.status == "playing" ? 1.0 : 0.0);
}

void apply_options(SoloistState& state, const json::Value& options) {
    if (!options.is_object()) return;
    state.shuffle = options["shuffle"].boolean(state.shuffle);
    state.repeat = options["repeat"].str(state.repeat);
}

// available_actions: an object of booleans (or a list of names). Missing
// means allowed.
void apply_actions(SoloistState& state, const json::Value& actions) {
    if (actions.is_object()) {
        state.can_shuffle = actions["shuffle"].boolean(true);
        state.can_repeat = actions["set_repeat"].boolean(true);
    } else if (actions.is_array()) {
        bool shuffle = false, repeat = false;
        for (const auto& a : actions.items()) {
            if (a.str() == "shuffle") shuffle = true;
            if (a.str() == "set_repeat") repeat = true;
        }
        state.can_shuffle = shuffle;
        state.can_repeat = repeat;
    }
}

void apply_item(SoloistState& state, const json::Value& item) {
    if (!item.is_object() || item["uri"].str().empty()) {
        state.has_item = false;
        state.item = Track{};
        state.item_source.clear();
        return;
    }
    const std::string previous_uri = state.has_item ? state.item.uri : std::string();
    state.item = SoloistClient::parse_entity(item);
    state.has_item = true;
    if (state.item.uri != previous_uri) {
        // A new song: where did Soloist list it before it started?
        state.item_source.clear();
        for (const auto& upcoming : state.upcoming) {
            if (upcoming.uri == state.item.uri) {
                state.item_source = upcoming.source;
                break;
            }
        }
    }
}

void apply_context(SoloistState& state, const json::Value& context) {
    state.context_uri = context["uri"].str();
    state.context_name = entity_name(context);
}

} // namespace

int64_t unix_time_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

SoloistClient::SoloistClient(std::string host, uint16_t port) : host_(std::move(host)), port_(port) {}

SoloistClient::~SoloistClient() {
    stop();
}

void SoloistClient::start() {
    if (running_.exchange(true)) return;
    thread_ = std::thread([this] { loop(); });
}

void SoloistClient::stop() {
    if (!running_.exchange(false)) return;
    ws_.interrupt();
    if (thread_.joinable()) thread_.join();
}

Track SoloistClient::parse_entity(const json::Value& entity) {
    Track track;
    track.uri = entity["uri"].str();
    const auto& decorations = entity["decorations"];
    track.name = decorations["identity"]["name"].str();
    std::string artists;
    for (const auto& creator : decorations["creators"].items()) {
        const auto& who = creator.has("entity") ? creator["entity"] : creator;
        const std::string name = entity_name(who);
        if (name.empty()) continue;
        if (track.artist_uri.empty()) track.artist_uri = who["uri"].str();
        track.artist_list.push_back({who["uri"].str(), name});
        if (!artists.empty()) artists += ", ";
        artists += name;
    }
    track.artists = artists;
    const auto& parent = decorations["parent"]["entity"];
    track.album = entity_name(parent);
    track.album_uri = parent["uri"].str();
    std::string cover;
    for (const auto& image : decorations["visual_identity"]["cover"].items()) {
        const std::string size = image["size"].str();
        if (cover.empty() || size == "default") cover = image["url"].str();
        if (size == "default") break;
    }
    track.cover_url = cover;
    track.duration_ms = decorations["playback"]["duration_ms"].i64();
    return track;
}

void SoloistClient::apply_event(SoloistState& state, const json::Value& event) {
    const std::string type = event["type"].str();
    if (type == "auth_state") {
        state.logged_in = event["logged_in"].boolean();
        state.is_active = event["is_active"].boolean();
        state.device_name = event["device_name"].str(state.device_name);
        if (!state.logged_in) {
            state.status = "idle";
            state.has_item = false;
            state.upcoming.clear();
            state.previous.clear();
        }
    } else if (type == "playback_state") {
        state.status = event["status"].str("idle");
        apply_item(state, event["item"]);
        apply_context(state, event["context"]);
        apply_position(state, event["position"]);
        state.volume = event["volume"].i32(state.volume);
        state.is_active = event["is_active"].boolean(state.is_active);
        apply_options(state, event["options"]);
        const json::Value& quality = event["audio_quality"];
        if (quality.is_object()) {
            state.quality_tier = quality["tier"].str();
            state.quality_bits = quality["source_bit_depth"].i32(0);
        }
        apply_actions(state, event["available_actions"]);
    } else if (type == "track_changed") {
        apply_item(state, event["item"]);
    } else if (type == "playback_changed") {
        state.status = event["status"].str(state.status);
    } else if (type == "volume_changed") {
        state.volume = event["volume"].i32(state.volume);
    } else if (type == "device_changed") {
        state.is_active = event["is_active"].boolean(state.is_active);
        state.device_name = event["device_name"].str(state.device_name);
    } else if (type == "context_changed") {
        apply_context(state, event["context"]);
    } else if (type == "options_changed") {
        apply_options(state, event["options"]);
        const json::Value& actions = event["available_actions"];
        if (actions.is_object() || actions.is_array()) apply_actions(state, actions);
    } else if (type == "position_sync") {
        apply_position(state, event["position"]);
    } else if (type == "queue_changed") {
        auto to_item = [](const json::Value& entry, bool played) {
            const Track track = parse_entity(entry["item"]);
            ListItem item;
            item.uri = track.uri;
            item.uid = entry["uid"].str();
            item.kind = kind_from_uri(track.uri) == ItemKind::Episode ? ItemKind::Episode : ItemKind::Track;
            item.title = track.name.empty() ? track.uri : track.name;
            const std::string source = entry["source"].str();
            item.source = source;
            item.subtitle = played                 ? "Played \xC2\xB7 " + track.artists
                            : source == "queue"    ? "Queued \xC2\xB7 " + track.artists
                            : source == "autoplay" ? "Autoplay \xC2\xB7 " + track.artists
                                                   : track.artists;
            item.duration_ms = track.duration_ms;
            item.image_url = track.cover_url;
            item.album_uri = track.album_uri;
            item.album_name = track.album;
            item.artist_uri = track.artist_uri;
            item.artist_name = track.artists.substr(0, track.artists.find(", "));
            item.artists = track.artist_list;
            return item;
        };
        state.upcoming.clear();
        for (const auto& entry : event["upcoming"].items()) {
            ListItem item = to_item(entry, false);
            if (!item.uri.empty()) state.upcoming.push_back(std::move(item));
        }
        // "previous" is most recent first; keep it oldest first for display.
        state.previous.clear();
        for (const auto& entry : event["previous"].items()) {
            ListItem item = to_item(entry, true);
            if (!item.uri.empty()) state.previous.insert(state.previous.begin(), std::move(item));
        }
        state.queue_known = true;
    } else if (type == "error") {
        state.last_error = event["message"].str();
        ++state.error_count;
    }
}

void SoloistClient::loop() {
    while (running_) {
        std::string error;
        if (!ws_.connect(host_, port_, "/", 2000, error)) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (shared_.connected || shared_.generation == 0) {
                    shared_ = SoloistState{};
                    shared_.last_error = error;
                    ++shared_.generation;
                }
            }
            for (int i = 0; i < 20 && running_; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            shared_.connected = true;
            shared_.last_error.clear();
            ++shared_.generation;
        }
        send_command([] {
            json::Value c = json::Value::make_object();
            c.set("command", json::Value::make_string("get_auth_state"));
            return c;
        }());

        bool was_logged_in = false;
        while (running_) {
            std::string message;
            const auto result = ws_.read_message(message, 1000);
            if (result == WsClient::ReadResult::Timeout) continue;
            if (result == WsClient::ReadResult::Closed) break;
            const json::Value event = json::parse(message);
            if (!event.is_object()) continue;
            bool logged_in = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                apply_event(shared_, event);
                ++shared_.generation;
                logged_in = shared_.logged_in;
            }
            if (logged_in && !was_logged_in) {
                // Full snapshot plus a longer queue than the broadcasts carry.
                json::Value c = json::Value::make_object();
                c.set("command", json::Value::make_string("get_state"));
                send_command(c);
                request_queue(50);
            }
            was_logged_in = logged_in;
        }
        ws_.close();
        std::lock_guard<std::mutex> lock(mutex_);
        shared_.connected = false;
        shared_.logged_in = false;
        ++shared_.generation;
    }
}

bool SoloistClient::pump() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (shared_.generation == seen_generation_) return false;
    seen_generation_ = shared_.generation;
    state_ = shared_;
    if (local_seek_until_ms_ && unix_time_ms() < local_seek_until_ms_ && state_.item.uri == local_seek_uri_) {
        state_.anchor_position_ms = local_anchor_ms_;
        state_.anchor_timestamp_ms = local_anchor_at_ms_;
    }
    return true;
}

int64_t SoloistClient::position_ms() const {
    if (!state_.has_item) return 0;
    int64_t position = state_.anchor_position_ms;
    if (state_.status == "playing" && state_.anchor_timestamp_ms > 0) {
        const int64_t elapsed = unix_time_ms() - state_.anchor_timestamp_ms;
        position += static_cast<int64_t>(static_cast<double>(std::max<int64_t>(elapsed, 0)) *
                                         (state_.speed > 0 ? state_.speed : 1.0));
    }
    if (state_.item.duration_ms > 0) position = std::min(position, state_.item.duration_ms);
    return std::max<int64_t>(position, 0);
}

bool SoloistClient::send_command(json::Value command) {
    command.set("type", json::Value::make_string("command"));
    return ws_.connected() && ws_.send_text(command.dump());
}

namespace {
json::Value command(const char* name) {
    json::Value c = json::Value::make_object();
    c.set("command", json::Value::make_string(name));
    return c;
}
} // namespace

bool SoloistClient::play(const std::string& uri) {
    json::Value c = command("play");
    if (!uri.empty()) c.set("uri", json::Value::make_string(uri));
    return send_command(c);
}

bool SoloistClient::pause() { return send_command(command("pause")); }
bool SoloistClient::skip_next() { return send_command(command("skip_next")); }
bool SoloistClient::skip_prev() { return send_command(command("skip_prev")); }
bool SoloistClient::activate() { return send_command(command("activate")); }

bool SoloistClient::seek(int64_t position_ms) {
    json::Value c = command("seek");
    c.set("position_ms", json::Value::make_number(static_cast<double>(std::max<int64_t>(position_ms, 0))));
    return send_command(c);
}

bool SoloistClient::set_volume(int volume) {
    json::Value c = command("set_volume");
    c.set("volume", json::Value::make_number(std::clamp(volume, 0, 100)));
    return send_command(c);
}

bool SoloistClient::set_shuffle(bool enabled) {
    json::Value c = command("set_shuffle");
    c.set("enabled", json::Value::make_bool(enabled));
    return send_command(c);
}

bool SoloistClient::set_repeat(const std::string& mode) {
    // Order matters (per the API reference): turn the other mode off first.
    json::Value track = command("set_repeat_track");
    json::Value context = command("set_repeat_context");
    track.set("enabled", json::Value::make_bool(mode == "track"));
    context.set("enabled", json::Value::make_bool(mode == "context"));
    if (mode == "track") {
        return send_command(context) && send_command(track);
    }
    return send_command(track) && send_command(context);
}

bool SoloistClient::add_to_queue(const std::string& track_uri) {
    json::Value c = command("add_to_queue");
    c.set("uri", json::Value::make_string(track_uri));
    return send_command(c);
}

bool SoloistClient::request_queue(int limit) {
    json::Value c = command("get_queue");
    c.set("limit", json::Value::make_number(limit));
    return send_command(c);
}

void SoloistClient::apply_local_status(const std::string& status) {
    state_.anchor_position_ms = position_ms();
    state_.anchor_timestamp_ms = unix_time_ms();
    state_.status = status;
    state_.speed = status == "playing" ? 1.0 : 0.0;
}

void SoloistClient::apply_local_volume(int volume) {
    state_.volume = std::clamp(volume, 0, 100);
}

void SoloistClient::apply_local_position(int64_t position_ms) {
    state_.anchor_position_ms = position_ms;
    state_.anchor_timestamp_ms = unix_time_ms();
    local_anchor_ms_ = state_.anchor_position_ms;
    local_anchor_at_ms_ = state_.anchor_timestamp_ms;
    local_seek_until_ms_ = state_.anchor_timestamp_ms + kLocalSeekHoldMs;
    local_seek_uri_ = state_.item.uri;
}

} // namespace spotify
