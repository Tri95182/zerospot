/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

// The ZeroSpot queue service (zerospot-queue.service, 127.0.0.1:3679) keeps
// Up Next: the playlist or album order (from go-librespot), songs you
// queued, shuffle and repeat. It feeds Spotify Soloist one song at a time,
// so it keeps playing when the ZeroSpot screen is closed. These are the
// shapes both sides use.

#include "json.h"
#include "models.h"

#include <cstdint>
#include <string>
#include <vector>

namespace spotify {

constexpr uint16_t kQueuePort = 3679;

struct QueueEntry {
    std::string id;      // stable within one queue: "c<index>" (list), "q<n>" (queued) or "a<n>" (autoplay)
    ListItem item;
    bool queued{false};  // you queued it (plays before the rest of the list)
    bool autoplay{false}; // Up Next's autoplay, after the list
};

struct QueueSnapshot {
    bool reachable{false};
    // idle: nothing; zerospot: the service drives playback; external:
    // something else (the phone) started what's playing.
    std::string mode{"idle"};
    std::string context_uri;
    std::string context_name;
    bool loading{false}; // the list is still being fetched
    bool shuffle{false};
    std::string repeat{"off"}; // off | context | track
    bool has_current{false};
    QueueEntry current;
    std::vector<QueueEntry> history;  // played, oldest first
    std::vector<QueueEntry> upcoming; // what plays next, in order
    int upcoming_total{0};
    uint64_t generation{0};
    // Changes when the queue service restarts (generation starts over).
    std::string instance;
    // Restored from the last run, not started yet: the app shows `current`
    // paused at resume_position_ms, and play sends /resume.
    bool resume{false};
    int64_t resume_position_ms{0};
    // Sleep timer: music pauses at this time (Unix ms, 0 = none), or at the
    // end of the song playing (sleep_end_of_song).
    int64_t sleep_at_epoch_ms{0};
    bool sleep_end_of_song{false};

    // Who goes on after the end of Up Next: Spotify's autoplay in Soloist
    // (false), or Up Next itself with songs from the library engine.
    bool upnext_autoplay{false};

    bool driving() const { return reachable && mode == "zerospot"; }
};

json::Value item_to_json(const ListItem& item);
ListItem item_from_json(const json::Value& value);
json::Value entry_to_json(const QueueEntry& entry);
QueueEntry entry_from_json(const json::Value& value);
json::Value snapshot_to_json(const QueueSnapshot& snapshot);
QueueSnapshot snapshot_from_json(const json::Value& value);
// Fingerprint of a /state body (FNV-1a 64, hex). The app sends the one it
// has as GET /state?if=<tag>; the service answers 304 with no body when
// Up Next is unchanged, so the app doesn't download and parse it again.
std::string state_tag(const std::string& body);

} // namespace spotify
