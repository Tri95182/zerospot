/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "http_client.h"
#include "json.h"
#include "models.h"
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

    // --- Browsing -----------------------------------------------------------
    void library_playlists(int offset, int limit, PageCallback done);
    void library_albums(int offset, int limit, PageCallback done);
    void library_artists(int offset, int limit, PageCallback done);
    void context_tracks(const std::string& uri, PageCallback done);
    void search(SearchType type, const std::string& query, int offset, int limit, PageCallback done);
    void queue(PageCallback done);
    // Soloist can't remove queue entries: hide this one from Up Next and
    // skip it when it starts. Kept in memory only, so nothing is left
    // behind once ZeroSpot exits.
    void hide_from_queue(const ListItem& item);

    // --- Playback -----------------------------------------------------------
    void play(const std::string& uri, const std::string& skip_to_uri = "", DoneCallback done = {});
    void play_pause();
    void pause(); // stop playback (hold Esc: exit and stop the music)
    void next(const std::string& uri = "");
    void prev();
    void seek(int64_t position_ms, bool relative);
    void set_volume(int volume, bool relative);
    void set_shuffle(bool enabled);
    // Soloist can't shuffle a song started with a queue (no playlist plays):
    // the playlist or album it came from, if it can be played as a whole.
    std::string shufflable_list_name() const;
    // Plays that whole list with shuffle on. False if there is none.
    bool shuffle_play_list();
    // Soloist is playing a song started with a queue (no playlist/album
    // context of its own, even if "Playing from" shows the list's name).
    bool playing_without_context() const {
        return soloist_ && soloist_->state().has_item && soloist_->state().context_uri.empty();
    }
    void set_repeat(bool context, bool track);
    void add_to_queue(const std::string& uri, DoneCallback done = {});
    // Plays uris[index] within context_uri, continuing with the following
    // entries. With Soloist (which cannot start a context at a given track,
    // nor play Liked Songs as a context) this plays the track and queues the
    // next few.
    // Names the list just started with play() (shown as "Playing from").
    void remember_started_list(const std::string& uri, const std::string& name);
    void play_from_list(const std::string& context_uri,
                        const std::vector<std::string>& uris,
                        size_t index,
                        DoneCallback done = {},
                        const std::string& context_name = "");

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
    void worker_loop();
    void enqueue_job(Job job);
    void post(std::function<void()> callback);
    void post_command(const std::string& path, const std::string& body, DoneCallback done = {});
    void fetch_page(const std::string& path, ItemKind kind, PageCallback done);
    void mark_local_change();
    void merge_soloist();
    void post_result(DoneCallback done, bool sent);
    bool soloist_ready() const;

    HttpClient http_;

    std::thread poller_;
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
    SoloistClient* soloist_{nullptr};
    struct HiddenEntry {
        std::string uid;
        std::string uri;
    };
    std::vector<HiddenEntry> hidden_;
    std::string merged_track_uri_; // to notice track changes in merge_soloist
    // Soloist mode: the list a "track + queue" play came from, shown as the
    // context while one of its songs plays (Soloist reports none).
    std::string list_context_name_;
    // The playlist / album ZeroSpot last started, for "Playing from" and
    // Go to > Playlist when Soloist reports no context (song + queue, or a
    // context Soloist leaves out of its events).
    std::string started_uri_;
    std::string started_name_;
    std::string seen_context_uri_;
    std::string list_context_uri_;
    std::vector<std::string> list_context_uris_;
};

} // namespace spotify
