/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "http_client.h"
#include "json.h"
#include "models.h"
#include "queue_api.h"
#include "soloist_client.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace spotify {

uint64_t monotonic_ms();

// Asynchronous client for the go-librespot daemon API.
//
// Two background threads do all network I/O:
//  * the poller keeps EngineState / PlayerStatus / PairingInfo fresh, and
//  * the command worker runs user actions and list fetches in order.
// Completion callbacks are queued and executed on the UI thread by pump(),
// so callers never touch LVGL from a worker thread.
class EngineClient {
public:
    using PageCallback = std::function<void(const Page&)>;
    using DoneCallback = std::function<void(const HttpResponse&)>;
    using BoolCallback = std::function<void(bool ok, bool value)>;

    EngineClient(std::string host, uint16_t port);
    ~EngineClient();

    EngineClient(const EngineClient&) = delete;
    EngineClient& operator=(const EngineClient&) = delete;

    void start();
    void stop();

    // UI thread: run completed callbacks. Call from an LVGL timer.
    void pump();

    // Use Spotify Soloist for playback (go-librespot keeps login, library,
    // search, likes and track listings). Call before start(); not owned.
    void use_soloist(SoloistClient* soloist) { soloist_ = soloist; }
    bool soloist_mode() const { return soloist_ != nullptr; }
    const SoloistState* soloist_state() const { return soloist_ ? &soloist_->state() : nullptr; }

    // UI-thread snapshots, updated by pump().
    EngineState state() const;
    const PlayerStatus& status() const { return status_; }
    const PairingInfo& pairing() const { return pairing_; }
    const std::string& last_error() const { return last_error_; }
    uint64_t status_generation() const { return status_generation_; }

    // Estimated playback position, interpolated between status polls.
    int64_t estimated_position_ms() const;

    // Ask the poller to refresh soon (after a command).
    void poke();
    // Soloist mode polls go-librespot only until signed in; this has it
    // look again for `ms` (a sign-out, a failed library request).
    void watch_engine(uint64_t ms);

    // --- Browsing -----------------------------------------------------------
    void library_playlists(int offset, int limit, PageCallback done);
    void library_albums(int offset, int limit, PageCallback done);
    void library_artists(int offset, int limit, PageCallback done);
    void context_tracks(const std::string& uri, PageCallback done);
    void search(SearchType type, const std::string& query, int offset, int limit, PageCallback done);
    void queue(PageCallback done);
    // Takes a song out of Up Next (an entry of queue()).
    void remove_from_queue(const ListItem& item, DoneCallback done = {});
    // Empties Up Next after the song playing now.
    void clear_queue(DoneCallback done = {});
    // Adds a whole list (album, playlist, Liked Songs) to the end of Up Next.
    // A whole album / playlist to Up Next: at the end, or next (before the
    // other queued songs).
    void add_list_to_queue(const std::string& context_uri, const std::string& context_name, bool next = false,
                           DoneCallback done = {});
    // Play this song now; Up Next carries on after it (Up Next's played songs).
    void play_now_keep_queue(const ListItem& item, DoneCallback done = {});
    // The song playing, from the start (playing again if it was paused).
    void restart_song();
    // Plays an Up Next entry now.
    void jump_to(const ListItem& item, DoneCallback done = {});
    // Sleep timer (Up Next): pause after `minutes`, or (end_of_song) when the
    // song playing ends; neither turns it off.
    void set_sleep_timer(int minutes, bool end_of_song, DoneCallback done = {});
    // Who goes on after the end of Up Next: Up Next itself, with songs from
    // the library engine, or Spotify's autoplay in Soloist. Applies at once.
    void set_autoplay(bool upnext, DoneCallback done = {});

    // --- Playback -----------------------------------------------------------
    void play(const std::string& uri, const std::string& skip_to_uri = "", DoneCallback done = {});
    void play_pause();
    void pause();
    // Hold Esc: stop the music and clear Up Next.
    void stop_all();
    void next(const std::string& uri = "");
    void prev();
    void seek(int64_t position_ms, bool relative);
    void set_volume(int volume, bool relative);
    void set_shuffle(bool enabled);
    void set_repeat(bool context, bool track);
    // Adds a song to Up Next: after the songs already queued, or (next)
    // before them.
    void add_to_queue(const ListItem& item, bool next = false, DoneCallback done = {});
    // Plays a list (playlist, album, Liked Songs) from `start` (or its
    // beginning), then the rest of it in order. shuffle: -1 keeps the
    // current setting, 0 off, 1 on (a random start without `start`).
    void play_list(const std::string& context_uri,
                   const std::string& context_name,
                   const ListItem* start = nullptr,
                   int start_index = -1,
                   int shuffle = -1,
                   DoneCallback done = {});
    // Plays one song on its own (songs you queued follow it).
    void play_track(const ListItem& item, DoneCallback done = {});
    // The queue service (zerospot-queue) keeps Up Next with Soloist.
    const QueueSnapshot& queue_state() const { return queue_; }
    bool queue_driving() const { return soloist_ && queue_.driving(); }
    bool queue_available() const { return soloist_ && queue_.reachable; }
    // Soloist signed in to another account than go-librespot (the library):
    // its account id, else empty. Known once Soloist names its account in a
    // context (spotify:user:<id>:collection, Liked Songs).
    std::string soloist_other_account() const;

    // --- Library edits --------------------------------------------------------
    void is_liked(const std::string& track_uri, BoolCallback done);
    void set_liked(const std::string& track_uri, bool liked, BoolCallback done);
    // Playlists: whether one holds a song, append a song, create one.
    void playlist_contains(const std::string& playlist_uri, const std::string& track_uri, BoolCallback done);
    void add_to_playlist(const std::string& playlist_uri, const std::string& track_uri, DoneCallback done);
    // Removes the song at `position` (as listed by /context/tracks), or its
    // first occurrence when position < 0.
    void remove_from_playlist(const std::string& playlist_uri, const std::string& track_uri, DoneCallback done,
                              int position = -1);
    using CreatedCallback = std::function<void(bool ok, const std::string& playlist_uri)>;
    void create_playlist(const std::string& name, CreatedCallback done);

    // Optimistic local updates so the UI reacts before the next poll.
    void apply_local_paused(bool paused);
    void apply_local_volume(int volume);

    // Parsers exposed for tests.
    static PlayerStatus parse_status(const json::Value& root);
    static Track parse_track(const json::Value& value);
    static Page parse_list(const HttpResponse& response, ItemKind default_kind);
    static Page parse_context_tracks(const HttpResponse& response);
    static Page parse_queue(const HttpResponse& response);

private:
    using Job = std::function<void()>;

    void poller_loop();
    // Up Next (Soloist mode): GET /state?wait= answers when it changes.
    void queue_watch_loop();
    void worker_loop();
    void enqueue_job(Job job);
    void post(std::function<void()> callback);
    void post_command(const std::string& path, const std::string& body, DoneCallback done = {});
    // POST to the queue service; its answer (the new Up Next) is applied.
    void queue_command(const std::string& path, const json::Value& body, DoneCallback done = {});
    void fetch_page(const std::string& path, ItemKind kind, PageCallback done);
    void mark_local_change();
    void merge_soloist();
    void post_result(DoneCallback done, bool sent);
    bool soloist_ready() const;

    HttpClient http_;

    std::thread poller_;
    std::thread queue_watcher_;
    std::atomic<uint64_t> watch_engine_until_ms_{0};
    int queue_cancel_fd_[2]{-1, -1}; // written on stop: ends the watcher's request
    std::thread worker_;
    std::atomic<bool> running_{false};

    std::mutex poll_mutex_;
    std::condition_variable poll_cv_;
    bool poke_requested_{false};

    std::mutex job_mutex_;
    std::condition_variable job_cv_;
    std::deque<Job> jobs_;

    std::mutex done_mutex_;
    std::deque<std::function<void()>> completed_;

    // UI-thread state
    EngineState state_{EngineState::Unreachable};
    PlayerStatus status_;
    PairingInfo pairing_;
    std::string last_error_;
    uint64_t status_generation_{0};
    uint64_t last_local_change_ms_{0};
    // Held seek: Soloist gets at most one seek per kSeekSendMs (it
    // re-buffers on each); the last target always goes out (pump).
    static constexpr uint64_t kSeekSendMs = 400;
    uint64_t last_seek_sent_ms_{0};
    int64_t pending_seek_ms_{-1};
    std::string pending_seek_uri_; // the song it was for
    uint64_t last_queue_change_ms_{0};
    // Set when Up Next changes locally: the next /state poll fetches the
    // whole list instead of asking "changed since <tag>?".
    std::atomic<bool> queue_refetch_{true};
    SoloistClient* soloist_{nullptr};
    QueueSnapshot queue_; // from zerospot-queue (Soloist mode)
    std::string soloist_account_; // last account id Soloist showed (see above)
    uint16_t queue_port_{kQueuePort};

public:
    // Tests: the queue service's port (default 3679).
    void set_queue_port(uint16_t port) { queue_port_ = port; }
};

} // namespace spotify
