/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

// Up Next, without any I/O: a list (playlist, album, Liked Songs) in play
// order, the songs you queued (they go first), what played, shuffle and
// repeat. The queue service (queue_daemon.cpp) tells Soloist what to play
// from this.

#include "models.h"
#include "queue_api.h"

#include <cstdint>
#include <deque>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace zerospot {

using spotify::ListItem;
using spotify::QueueEntry;

enum class Repeat { Off, Context, Track };
Repeat repeat_from_string(const std::string& text);
const char* repeat_to_string(Repeat repeat);

class QueueCore {
public:
    explicit QueueCore(uint32_t seed = std::random_device{}());

    // Starts a list. `start` (optional) plays right away, before the list
    // has loaded; load_context() then finds it in the list. Without it the
    // list's first song (or a random one, with shuffle) plays once loaded.
    void begin_context(const std::string& uri, const std::string& name, const std::optional<ListItem>& start,
                       int start_hint, bool shuffle);
    // The list's songs arrived (or refreshed with more metadata). Returns
    // true if this made a song current (a list started without `start`).
    bool load_context(const std::vector<ListItem>& tracks);
    bool context_loaded() const { return loaded_; }
    // One song on its own (no list); queued songs still follow it.
    void play_single(const ListItem& item);
    void clear();

    bool has_current() const { return has_current_; }
    const QueueEntry& current() const { return current_; }
    // What advance() would play (natural end: repeat-one replays the song).
    std::optional<QueueEntry> peek_next(bool natural_end) const;
    // Next song. False (and nothing current) at the end of everything.
    bool advance(bool natural_end);
    // Previous song. False if there is none.
    bool back();
    // Play an Up Next entry now (queued songs before it stay queued).
    bool jump(const std::string& id);

    void enqueue(const ListItem& item, bool front);
    // Empties Up Next: nothing plays after the current song.
    void clear_upcoming();
    // Spotify's autoplay: songs that follow once the list (or a single song)
    // has run out, with repeat off. They play after queued songs and the
    // list, and go when a new list starts.
    void set_autoplay(const std::vector<ListItem>& items);
    // True when the last list song (or the one before it) plays and there is
    // nothing after it: time to fetch autoplay songs.
    bool needs_autoplay() const;
    // Up to max recently played song URIs (oldest first), the seed Spotify
    // picks autoplay songs from.
    std::vector<std::string> autoplay_seed(size_t max) const;
    bool has_autoplay() const { return !autoplay_.empty(); }
    bool remove(const std::string& id);

    void set_shuffle(bool shuffle);
    bool shuffle() const { return shuffle_; }
    void set_repeat(Repeat repeat) { repeat_ = repeat; ++generation_; }
    Repeat repeat() const { return repeat_; }

    const std::string& context_uri() const { return context_uri_; }
    const std::string& context_name() const { return context_name_; }
    std::vector<QueueEntry> upcoming(size_t limit, int* total = nullptr) const;
    const std::deque<QueueEntry>& history() const { return history_; }
    uint64_t generation() const { return generation_; }

private:
    QueueEntry context_entry(int track_index) const;
    // The list has no songs left to play (or there is no list).
    bool list_done() const;
    bool take_autoplay();
    void push_history();
    void rebuild_order(int anchor);

    std::mt19937 rng_;
    std::string context_uri_;
    std::string context_name_;
    std::vector<ListItem> tracks_;
    std::vector<int> order_; // indexes into tracks_, play order
    std::vector<bool> removed_; // taken out of Up Next (stay out when shuffling)
    int pos_{-1};            // where in order_ the list is (last list song played)
    bool loaded_{false};
    bool pending_start_{false}; // current came from begin_context(start) before the list loaded
    int start_hint_{-1};
    bool shuffle_{false};
    Repeat repeat_{Repeat::Off};
    std::deque<QueueEntry> queue_;
    std::deque<QueueEntry> autoplay_;
    uint64_t next_autoplay_id_{1};
    std::deque<QueueEntry> history_;
    bool has_current_{false};
    QueueEntry current_;
    uint64_t next_queue_id_{1};
    uint64_t generation_{1};
};

} // namespace zerospot
