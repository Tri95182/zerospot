/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "queue_api.h"

#include <cstdio>

namespace spotify {

json::Value item_to_json(const ListItem& item) {
    json::Value v = json::Value::make_object();
    v.set("uri", json::Value::make_string(item.uri));
    v.set("title", json::Value::make_string(item.title));
    if (!item.subtitle.empty()) v.set("subtitle", json::Value::make_string(item.subtitle));
    if (!item.image_url.empty()) v.set("image_url", json::Value::make_string(item.image_url));
    if (item.duration_ms > 0) v.set("duration_ms", json::Value::make_number(static_cast<double>(item.duration_ms)));
    if (item.placeholder) v.set("placeholder", json::Value::make_bool(true));
    if (!item.album_uri.empty()) v.set("album_uri", json::Value::make_string(item.album_uri));
    if (!item.album_name.empty()) v.set("album_name", json::Value::make_string(item.album_name));
    if (!item.artist_uri.empty()) v.set("artist_uri", json::Value::make_string(item.artist_uri));
    if (!item.artist_name.empty()) v.set("artist_name", json::Value::make_string(item.artist_name));
    if (!item.artists.empty()) {
        json::Value artists = json::Value::make_array();
        for (const auto& a : item.artists) {
            json::Value artist = json::Value::make_object();
            artist.set("uri", json::Value::make_string(a.uri));
            artist.set("name", json::Value::make_string(a.name));
            artists.push(std::move(artist));
        }
        v.set("artists", std::move(artists));
    }
    return v;
}

ListItem item_from_json(const json::Value& v) {
    ListItem item;
    item.uri = v["uri"].str();
    item.kind = kind_from_uri(item.uri) == ItemKind::Episode ? ItemKind::Episode : ItemKind::Track;
    item.title = v["title"].str();
    item.subtitle = v["subtitle"].str();
    item.image_url = v["image_url"].str();
    item.duration_ms = v["duration_ms"].i64();
    item.placeholder = v["placeholder"].boolean();
    item.album_uri = v["album_uri"].str();
    item.album_name = v["album_name"].str();
    item.artist_uri = v["artist_uri"].str();
    item.artist_name = v["artist_name"].str();
    for (const auto& a : v["artists"].items()) item.artists.push_back({a["uri"].str(), a["name"].str()});
    return item;
}

json::Value entry_to_json(const QueueEntry& entry) {
    json::Value v = json::Value::make_object();
    v.set("id", json::Value::make_string(entry.id));
    v.set("queued", json::Value::make_bool(entry.queued));
    if (entry.autoplay) v.set("autoplay", json::Value::make_bool(true));
    v.set("item", item_to_json(entry.item));
    return v;
}

QueueEntry entry_from_json(const json::Value& v) {
    QueueEntry entry;
    entry.id = v["id"].str();
    entry.queued = v["queued"].boolean();
    entry.autoplay = v["autoplay"].boolean();
    entry.item = item_from_json(v["item"]);
    return entry;
}

json::Value snapshot_to_json(const QueueSnapshot& s) {
    json::Value v = json::Value::make_object();
    v.set("mode", json::Value::make_string(s.mode));
    v.set("context_uri", json::Value::make_string(s.context_uri));
    v.set("context_name", json::Value::make_string(s.context_name));
    v.set("loading", json::Value::make_bool(s.loading));
    v.set("shuffle", json::Value::make_bool(s.shuffle));
    v.set("repeat", json::Value::make_string(s.repeat));
    v.set("generation", json::Value::make_number(static_cast<double>(s.generation)));
    if (!s.instance.empty()) v.set("instance", json::Value::make_string(s.instance));
    if (s.sleep_at_epoch_ms > 0) v.set("sleep_at", json::Value::make_number(static_cast<double>(s.sleep_at_epoch_ms)));
    if (s.sleep_end_of_song) v.set("sleep_end_of_song", json::Value::make_bool(true));
    v.set("autoplay", json::Value::make_string(s.upnext_autoplay ? "upnext" : "spotify"));
    if (s.resume) {
        v.set("resume", json::Value::make_bool(true));
        v.set("resume_position_ms", json::Value::make_number(static_cast<double>(s.resume_position_ms)));
    }
    if (s.has_current) v.set("current", entry_to_json(s.current));
    json::Value history = json::Value::make_array();
    for (const auto& e : s.history) history.push(entry_to_json(e));
    v.set("history", std::move(history));
    json::Value upcoming = json::Value::make_array();
    for (const auto& e : s.upcoming) upcoming.push(entry_to_json(e));
    v.set("upcoming", std::move(upcoming));
    v.set("upcoming_total", json::Value::make_number(s.upcoming_total));
    return v;
}

QueueSnapshot snapshot_from_json(const json::Value& v) {
    QueueSnapshot s;
    if (!v.is_object()) return s;
    s.reachable = true;
    s.mode = v["mode"].str("idle");
    s.context_uri = v["context_uri"].str();
    s.context_name = v["context_name"].str();
    s.loading = v["loading"].boolean();
    s.shuffle = v["shuffle"].boolean();
    s.repeat = v["repeat"].str("off");
    s.generation = static_cast<uint64_t>(v["generation"].i64());
    s.instance = v["instance"].str();
    s.resume = v["resume"].boolean();
    s.upnext_autoplay = v["autoplay"].str() == "upnext";
    s.sleep_at_epoch_ms = v["sleep_at"].i64();
    s.sleep_end_of_song = v["sleep_end_of_song"].boolean();
    s.resume_position_ms = v["resume_position_ms"].i64();
    s.has_current = v["current"].is_object();
    if (s.has_current) s.current = entry_from_json(v["current"]);
    for (const auto& e : v["history"].items()) s.history.push_back(entry_from_json(e));
    for (const auto& e : v["upcoming"].items()) s.upcoming.push_back(entry_from_json(e));
    s.upcoming_total = v["upcoming_total"].i32(static_cast<int>(s.upcoming.size()));
    return s;
}

std::string state_tag(const std::string& body) {
    uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char c : body) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    char out[17];
    std::snprintf(out, sizeof out, "%016llx", static_cast<unsigned long long>(hash));
    return out;
}

} // namespace spotify
