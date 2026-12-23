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
    // Goes on from an autoplay song of the last run: it is current, `next`
    // are the autoplay songs after it, and there is no list any more.
    void restore_autoplay(const ListItem& current, const std::vector<ListItem>& next);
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
    bool remove(const std::string& id);

    // Autoplay: songs that follow once the list (or a single song) and the
    // queued songs have run out. Repeat-all keeps them back, a new list drops
    // them. Shuffle leaves them alone.
    void set_autoplay(const std::vector<ListItem>& items);
    // Drops them, except the first one if `keep_first`.
    void drop_autoplay(bool keep_first);
    // Time to fetch some: nothing but the playing song, or one more of the
    // list, is left. Not with repeat on, for podcasts or after
    // clear_upcoming() ("nothing after this song").
    bool needs_autoplay() const;
    // The songs played last (oldest first, the current one last), which
    // Spotify picks autoplay songs from.
    std::vector<std::string> autoplay_seed(size_t max) const;
    // Changes with every new list or song started.
    uint64_t run() const { return run_; }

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
    void push_history();
    void rebuild_order(int anchor);
    // A song plays once: playing it from a list or on its own drops its
    // queued copies, and a queued song takes the place of its next turn in
    // the list (that turn is skipped, and comes back if you unqueue it).
    void drop_queued(const std::string& uri);
    void skip_in_context(const std::string& uri, const std::string& queue_id);
    void unskip_entry(const std::string& queue_id);
    void unskip_track(int track_index);
    void reapply_skips();
    bool skipped(int track_index) const;
    // Next place in order_ after `from` that isn't skipped; -1 at the end.
    int next_pos(int from) const;
    bool list_done() const; // no list, or nothing left of it
    bool take_autoplay();
    QueueEntry autoplay_entry(const ListItem& item);
    void drop_autoplay_song(const std::string& uri);

    std::mt19937 rng_;
    std::string context_uri_;
    std::string context_name_;
    std::vector<ListItem> tracks_;
    std::vector<int> order_; // indexes into tracks_, play order
    std::vector<bool> removed_; // taken out of Up Next (stay out when shuffling)
    struct Skip {
        int track_index; // into tracks_
        std::string queue_id; // the queued copy that plays instead
    };
    std::vector<Skip> skip_once_;
    int pos_{-1};            // where in order_ the list is (last list song played)
    bool loaded_{false};
    bool pending_start_{false}; // current came from begin_context(start) before the list loaded
    int start_hint_{-1};
    bool shuffle_{false};
    Repeat repeat_{Repeat::Off};
    std::deque<QueueEntry> queue_;
    std::deque<QueueEntry> autoplay_;
    bool cleared_{false}; // clear_upcoming(): no autoplay either
    std::deque<QueueEntry> history_;
    bool has_current_{false};
    QueueEntry current_;
    uint64_t next_queue_id_{1};
    uint64_t next_autoplay_id_{1};
    uint64_t run_{1};
    uint64_t generation_{1};
};

} // namespace zerospot
