/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

// zerospot-queue: keeps Up Next and feeds Spotify Soloist one song at a
// time, so the queue works the same whether the ZeroSpot screen is open or
// not (Esc twice closes the screen; the music and the queue go on).
//
//  * Lists (playlists, albums, Liked Songs) come from go-librespot
//    (127.0.0.1:3678, /context/tracks), in their real order.
//  * Soloist (127.0.0.1:9878) plays one song; once it has started, the
//    next one goes into Soloist's own queue, so it follows without a gap
//    and the phone's skip button reaches it.
//    Soloist can't take songs out of its queue, so if Up Next changed after
//    that, the service plays the right song as soon as the old one starts.
//  * Skips made on the phone are followed: the next or previous song moves
//    Up Next along; anything else the phone starts hands over ("external").
//  * The ZeroSpot app talks to this over HTTP on 127.0.0.1:3679 only.

#include "engine_client.h"
#include "http_client.h"
#include "json.h"
#include "queue_api.h"
#include "queue_core.h"
#include "soloist_client.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace spotify;
using zerospot::QueueCore;
using zerospot::Repeat;

namespace {

std::atomic<bool> g_running{true};

void on_signal(int) { g_running = false; }

uint64_t now_ms() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

void log_line(const std::string& text) {
    std::fprintf(stderr, "zerospot-queue: %s\n", text.c_str());
    std::fflush(stderr);
}

// --- List fetches (go-librespot), off the main loop -------------------------

struct FetchResult {
    uint64_t ticket{0};
    Page page; // a /context/tracks request
};

class Fetcher {
public:
    Fetcher(std::string host, uint16_t port) : host_(std::move(host)), port_(port) {
        thread_ = std::thread([this] { loop(); });
    }
    ~Fetcher() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        cv_.notify_all();
        if (thread_.joinable()) thread_.join();
    }
    void request(uint64_t ticket, const std::string& uri) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_ = {ticket, uri};
        }
        cv_.notify_all();
    }
    std::optional<FetchResult> take() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (results_.empty()) return std::nullopt;
        FetchResult r = std::move(results_.front());
        results_.pop_front();
        return r;
    }

private:
    void loop() {
        HttpClient http(host_, port_);
        http.set_timeout_ms(10000);
        while (true) {
            std::pair<uint64_t, std::string> job;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this] { return stop_ || pending_.first != 0; });
                if (stop_) return;
                job = pending_;
                pending_ = {0, ""};
            }
            FetchResult result;
            result.ticket = job.first;
            result.page =
                EngineClient::parse_context_tracks(http.get("/context/tracks?uri=" + HttpClient::url_encode(job.second)));
            std::lock_guard<std::mutex> lock(mutex_);
            results_.push_back(std::move(result));
        }
    }

    std::string host_;
    uint16_t port_;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool stop_{false};
    std::pair<uint64_t, std::string> pending_{0, ""};
    std::deque<FetchResult> results_;
};

// --- The service -----------------------------------------------------------

class QueueService {
public:
    QueueService(SoloistClient& soloist, Fetcher& fetcher, Fetcher& list_fetcher)
        : soloist_(soloist), fetcher_(fetcher), list_fetcher_(list_fetcher) {}

    void tick();
    void tick_repeat_one();
    void tick_waiting_list();
    void take_over_waiting_list();
    std::string handle(const std::string& method, const std::string& path, const json::Value& body, int& status);

private:
    enum class Mode { Idle, Ours, External };

    void start_fetch();
    void on_fetch(const FetchResult& result);
    void on_soloist();
    void on_track_changed(const std::string& uri, const std::string& title);
    void hand_over(const std::string& uri);
    void skip_past_end();
    void play_current();
    void maybe_preload();
    // Soloist plays Up Next's current song (same id, or same name: relinked).
    bool soloist_on_current() const {
        const SoloistState& s = soloist_.state();
        if (!core_.has_current() || !s.has_item) return false;
        const ListItem& item = core_.current().item;
        return s.item.uri == item.uri || (!s.item.name.empty() && s.item.name == item.title);
    }
    void prune_added();
    bool in_added(const std::string& uri) const;
    void erase_added(const std::string& uri);
    void sync_repeat();
    QueueSnapshot snapshot() const;

    SoloistClient& soloist_;
    Fetcher& fetcher_;
    // Lists added to the queue with P: fetched one after another.
    Fetcher& list_fetcher_;
    struct ListJob {
        std::string uri;
        std::string fetch_uri;
        bool next{false}; // play the list next (before the other queued songs)
        int attempts{0};
        uint64_t due_ms{0};
    };
    std::deque<ListJob> list_jobs_;
    uint64_t list_ticket_{0};
    bool list_fetching_{false};
    void tick_list_jobs();
    QueueCore core_;
    Mode mode_{Mode::Idle};

    // List loading
    std::string fetch_uri_;
    uint64_t fetch_ticket_{0};
    uint64_t fetch_due_ms_{0};
    int fetch_attempts_{0};
    bool fetching_{false};
    bool loading_{false};
    bool next_after_load_{false}; // next pressed while the list was loading

    // Soloist bookkeeping
    std::string last_item_uri_;
    // Songs we asked Soloist to play, oldest first; the last one is what
    // should be playing. Soloist's track events can lag behind commands.
    struct Requested {
        std::string uri;
        uint64_t at_ms;
    };
    std::vector<Requested> requested_;
    std::string skipping_uri_;   // a stale preload we skip through on the way
    uint64_t repeat_one_quiet_until_ms_{0}; // tick_repeat_one: once per song end
    // P / Space on a list while Spotify plays its own (the phone's list or
    // its autoplay): the list loads, its first song waits in Spotify's queue
    // (it plays after the current song), and Up Next takes over once it
    // starts.
    bool start_after_current_{false};
    std::string waiting_uri_;
    std::string waiting_title_;
    // A song we didn't ask for that started while our own request was still
    // on its way: often a late event from before it (e.g. the phone's last
    // skip), followed at once by ours. Decided within kForeignWaitMs: ours
    // started -> ignored; otherwise, if Soloist still plays it, the phone
    // took over.
    static constexpr uint64_t kForeignWaitMs = 1500;
    // How close to the end a stop must be to count as the song ending
    // (the tick runs every 100 ms; Soloist's events lag a little).
    static constexpr int64_t kEndedSlackMs = 400;
    std::string foreign_uri_;
    uint64_t foreign_at_ms_{0};
    struct Added {
        std::string uri;
        uint64_t at_ms;
    };
    std::vector<Added> added_;   // songs we put in Soloist's queue, not played yet
    std::string preloaded_for_;  // current entry id the next song was preloaded for
    int64_t last_remaining_ms_{-1};
    bool was_playing_{false}; // last tick: Soloist was playing our current song
    uint64_t last_seen_generation_{0};
    uint64_t version_{1};
};

void QueueService::start_fetch() {
    if (core_.context_uri().empty()) return;
    std::string uri = core_.context_uri();
    if (kind_from_uri(uri) == ItemKind::Liked) uri = "spotify:collection:tracks";
    fetch_uri_ = uri;
    fetch_ticket_ = core_.generation() * 1000 + static_cast<uint64_t>(fetch_attempts_);
    fetching_ = true;
    fetcher_.request(fetch_ticket_, uri);
}

void QueueService::on_fetch(const FetchResult& result) {
    if (result.ticket != fetch_ticket_) return; // an older list
    fetching_ = false;
    const Page& page = result.page;
    ++fetch_attempts_;
    if (!page.ok()) {
        // The library engine may still be signing in: keep trying for a while.
        if (fetch_attempts_ < 60) fetch_due_ms_ = now_ms() + 1000;
        else {
            loading_ = false;
            log_line("couldn't load " + fetch_uri_ + ": " + page.error);
        }
        return;
    }
    if (!page.ready) {
        fetch_due_ms_ = now_ms() + 700;
        return;
    }
    const bool started = core_.load_context(page.items);
    loading_ = false;
    ++version_;
    if (started && start_after_current_) {
        // After Spotify's current song: its first song into Spotify's queue.
        waiting_uri_ = core_.current().item.uri;
        waiting_title_ = core_.current().item.title;
        if (soloist_.add_to_queue(waiting_uri_)) {
            added_.push_back({waiting_uri_, now_ms()});
            soloist_.request_queue(10);
        }
        log_line(core_.context_name() + " plays after this song (" + waiting_uri_ + " in Spotify's queue)");
    } else if (started) {
        mode_ = Mode::Ours;
        play_current();
    } else if (start_after_current_) {
        start_after_current_ = false; // nothing to play in that list
    }
    if (next_after_load_) {
        // Next was pressed while the list loaded: do it now.
        next_after_load_ = false;
        if (core_.advance(false)) play_current();
        else skip_past_end();
    }
    // Song names still resolving: refresh a few times.
    const bool placeholders =
        std::any_of(page.items.begin(), page.items.end(), [](const ListItem& i) { return i.placeholder; });
    if (placeholders && fetch_attempts_ < 25) fetch_due_ms_ = now_ms() + 2000;
}

bool QueueService::in_added(const std::string& uri) const {
    return std::any_of(added_.begin(), added_.end(), [&](const Added& a) { return a.uri == uri; });
}

void QueueService::erase_added(const std::string& uri) {
    const auto it = std::find_if(added_.begin(), added_.end(), [&](const Added& a) { return a.uri == uri; });
    if (it != added_.end()) added_.erase(it);
}

// Forget songs Soloist no longer has queued (e.g. it cleared its queue).
void QueueService::prune_added() {
    const SoloistState& s = soloist_.state();
    if (!s.queue_known) return;
    const uint64_t now = now_ms();
    added_.erase(std::remove_if(added_.begin(), added_.end(),
                                [&](const Added& a) {
                                    if (now - a.at_ms < 4000) return false;
                                    return std::none_of(s.upcoming.begin(), s.upcoming.end(), [&](const ListItem& u) {
                                        return u.uri == a.uri && u.source == "queue";
                                    });
                                }),
                 added_.end());
}

void QueueService::sync_repeat() {
    // Soloist repeats a single song by itself; repeating the list is ours.
    soloist_.set_repeat(core_.repeat() == Repeat::Track ? "track" : "off");
}

void QueueService::play_current() {
    if (!core_.has_current()) return;
    const std::string uri = core_.current().item.uri;
    const SoloistState& s = soloist_.state();
    requested_.push_back({uri, now_ms()});
    if (requested_.size() > 8) requested_.erase(requested_.begin());
    preloaded_for_.clear();
    last_remaining_ms_ = -1;
    was_playing_ = false;
    log_line("play " + uri + (core_.context_name().empty() ? "" : " from " + core_.context_name()));
    if (!s.is_active) soloist_.activate();
    // Already next in Soloist's queue (preloaded): skip to it, which uses
    // up that queue entry instead of leaving it behind.
    const bool ours_first = !s.upcoming.empty() && s.upcoming.front().source == "queue" &&
                            in_added(s.upcoming.front().uri);
    if (ours_first && s.upcoming.front().uri == uri) {
        erase_added(uri);
        soloist_.skip_next();
    } else {
        if (ours_first) {
            // A song we preloaded that isn't next any more: skip past it
            // (Soloist can't remove it), straight into the right one.
            skipping_uri_ = s.upcoming.front().uri;
            erase_added(skipping_uri_);
            soloist_.skip_next();
        }
        soloist_.play(uri);
    }
    ++version_;
}

void QueueService::maybe_preload() {
    if (mode_ != Mode::Ours || !core_.has_current() || core_.repeat() == Repeat::Track) return;
    const SoloistState& s = soloist_.state();
    if (!soloist_on_current() || s.status != "playing") return;
    if (preloaded_for_ == core_.current().id) return;
    const int64_t duration = s.item.duration_ms;
    if (duration <= 0) return;
    // Once the song has really started: then a skip on the phone (or the
    // song ending) goes straight to it.
    if (soloist_.position_ms() < 2000 && duration - soloist_.position_ms() > 12000) return;
    const auto next = core_.peek_next(true);
    if (!next) return;
    // Only into an empty Soloist queue: at most one of our songs waits there.
    const bool queue_busy = std::any_of(s.upcoming.begin(), s.upcoming.end(),
                                        [](const ListItem& u) { return u.source == "queue"; });
    if (queue_busy && !in_added(next->item.uri)) return; // retry once it has played
    preloaded_for_ = core_.current().id;
    if (in_added(next->item.uri)) return; // already waiting in Soloist's queue
    if (soloist_.add_to_queue(next->item.uri)) {
        added_.push_back({next->item.uri, now_ms()});
        soloist_.request_queue(10);
    }
}

void QueueService::on_track_changed(const std::string& uri, const std::string& title) {
    if (std::getenv("ZEROSPOT_QUEUE_DEBUG")) log_line("track -> " + uri);
    if (start_after_current_ && !waiting_uri_.empty() &&
        (uri == waiting_uri_ || (!title.empty() && title == waiting_title_))) {
        take_over_waiting_list(); // the list's first song, from Spotify's queue
        return;
    }
    if (!skipping_uri_.empty() && uri == skipping_uri_) {
        skipping_uri_.clear();
        return;
    }
    const auto asked = std::find_if(requested_.rbegin(), requested_.rend(),
                                    [&](const Requested& r) { return r.uri == uri; });
    if (asked != requested_.rend()) {
        // A song we asked for (maybe an earlier request arriving late).
        requested_.erase(requested_.begin(), asked.base());
        skipping_uri_.clear();
        foreign_uri_.clear();
        if (mode_ != Mode::Ours && core_.has_current() && core_.current().item.uri == uri) mode_ = Mode::Ours;
        return;
    }
    if (mode_ != Mode::Ours) return;
    if (core_.has_current() && uri == core_.current().item.uri) return;
    // Spotify can play a song under another id than the list's (the same
    // song relinked for this market): match by name too.
    const auto same_song = [&](const QueueEntry& e) {
        return e.item.uri == uri || (!title.empty() && e.item.title == title);
    };
    if (!requested_.empty() && core_.has_current() && same_song(core_.current())) {
        requested_.clear();
        skipping_uri_.clear();
        foreign_uri_.clear();
        return;
    }

    const bool ended = last_remaining_ms_ >= 0 && last_remaining_ms_ < 4000;
    const auto next = core_.peek_next(true);
    if (next && same_song(*next)) {
        // The preloaded song started (end of the last one), or the phone skipped.
        erase_added(uri);
        erase_added(next->item.uri);
        core_.advance(true);
        preloaded_for_.clear();
        ++version_;
        return;
    }
    if (in_added(uri) || (ended && next)) {
        // A song we preloaded before Up Next changed, or Soloist went on to
        // something else at the end: play what Up Next says.
        erase_added(uri);
        if (core_.advance(true)) {
            play_current();
        } else {
            soloist_.pause();
            ++version_;
        }
        return;
    }
    if (!core_.history().empty() && same_song(core_.history().back())) {
        core_.back(); // previous, from the phone
        preloaded_for_.clear();
        ++version_;
        return;
    }
    // Our request is still on its way (Soloist was on another song until
    // now): wait for it (see foreign_uri_). If Soloist was already playing
    // the song we asked for (asked again: no change event), it is settled.
    if (!requested_.empty() && last_item_uri_ != requested_.back().uri) {
        foreign_uri_ = uri;
        foreign_at_ms_ = now_ms();
        return;
    }
    requested_.clear();
    hand_over(uri);
}

void QueueService::hand_over(const std::string& uri_in) {
    // The phone (or Spotify) started something else: follow it.
    const std::string uri = uri_in; // may be foreign_uri_ itself, cleared next
    foreign_uri_.clear();
    const auto next = core_.peek_next(true);
    log_line("Soloist plays " + uri + ", not ours (current " +
             (core_.has_current() ? core_.current().item.uri : std::string("-")) + ", next " +
             (next ? next->item.uri : std::string("-")) + "): handing over");
    mode_ = Mode::External;
    added_.clear();
    ++version_;
}

// Next on the last song of Up Next: let Soloist go on, as when the song ends
// by itself. With Spotify's autoplay it plays the next song (Up Next then
// shows Soloist's list); with nothing after it, it stops. Soloist's own list
// decides (our copy of it may not be up to date).
void QueueService::skip_past_end() {
    log_line("end of Up Next: skipping on in Soloist (autoplay, if any)");
    mode_ = Mode::External;
    added_.clear();
    requested_.clear();
    foreign_uri_.clear();
    soloist_.skip_next();
    ++version_;
}

void QueueService::on_soloist() {
    const SoloistState& s = soloist_.state();
    prune_added();
    if (s.has_item && s.item.uri != last_item_uri_) {
        const std::string uri = s.item.uri;
        on_track_changed(uri, s.item.name);
        last_item_uri_ = uri;
    }
}

void QueueService::tick_list_jobs() {
    while (auto result = list_fetcher_.take()) {
        if (result->ticket != list_ticket_ || list_jobs_.empty()) continue;
        list_fetching_ = false;
        ListJob& job = list_jobs_.front();
        ++job.attempts;
        const Page& page = result->page;
        const bool placeholders =
            std::any_of(page.items.begin(), page.items.end(), [](const ListItem& i) { return i.placeholder; });
        if ((!page.ok() || !page.ready || placeholders) && job.attempts < 20) {
            job.due_ms = now_ms() + (page.ok() ? 700 : 1500);
            continue;
        }
        std::vector<ListItem> songs;
        for (const auto& item : page.items) {
            if (!item.uri.empty()) songs.push_back(item);
        }
        if (job.next) {
            // Next, in list order: put them at the front from the last one.
            for (auto it = songs.rbegin(); it != songs.rend(); ++it) core_.enqueue(*it, true);
        } else {
            for (const auto& item : songs) core_.enqueue(item, false);
        }
        log_line(std::string(job.next ? "plays next: " : "queued ") + std::to_string(songs.size()) + " songs from " +
                 job.uri);
        list_jobs_.pop_front();
        ++version_;
        preloaded_for_.clear();
    }
    if (!list_fetching_ && !list_jobs_.empty() && now_ms() >= list_jobs_.front().due_ms) {
        list_fetching_ = true;
        list_fetcher_.request(++list_ticket_, list_jobs_.front().fetch_uri);
    }
}

void QueueService::tick() {
    if (soloist_.pump()) on_soloist();
    while (auto result = fetcher_.take()) on_fetch(*result);
    tick_list_jobs();
    tick_repeat_one();
    tick_waiting_list();
    if (!fetching_ && fetch_due_ms_ && now_ms() >= fetch_due_ms_) {
        fetch_due_ms_ = 0;
        start_fetch();
    }
    const uint64_t now = now_ms();
    requested_.erase(std::remove_if(requested_.begin(), requested_.end(),
                                    [&](const Requested& r) { return now - r.at_ms > 8000; }),
                     requested_.end());
    if (!foreign_uri_.empty() && (requested_.empty() || now - foreign_at_ms_ > kForeignWaitMs)) {
        // Our song didn't follow. Still the song that came instead?
        const SoloistState& st = soloist_.state();
        if (mode_ == Mode::Ours && st.has_item && st.item.uri == foreign_uri_) {
            requested_.clear();
            hand_over(foreign_uri_);
        } else {
            foreign_uri_.clear();
        }
    }

    const SoloistState& s = soloist_.state();
    if (mode_ == Mode::Ours && soloist_on_current() &&
        requested_.empty()) {
        const int64_t duration = s.item.duration_ms;
        const int64_t remaining = duration > 0 ? duration - soloist_.position_ms() : -1;
        // Soloist stopped at the end without starting anything (the preload
        // was missed): go on ourselves. A pause looks the same to us (Soloist
        // says "paused" either way), so it only counts as the end when the
        // song really got there: the stopped position is at the end, or our
        // last look while it played was a moment before it. Pausing 1 s
        // before the end stays paused.
        const bool reached_end =
            remaining <= kEndedSlackMs || (last_remaining_ms_ >= 0 && last_remaining_ms_ <= kEndedSlackMs);
        if (duration > 0 && reached_end && s.status != "playing" && s.status != "buffering" &&
            was_playing_) {
            last_remaining_ms_ = -1;
            was_playing_ = false;
            if (core_.advance(true)) play_current();
            else ++version_;
            return;
        }
        if (s.status == "playing") last_remaining_ms_ = remaining;
        was_playing_ = s.status == "playing" || s.status == "buffering";
        maybe_preload();
    }
}

// The waiting list's first song started (from Spotify's queue): Up Next plays
// the list from here on.
void QueueService::take_over_waiting_list() {
    start_after_current_ = false;
    erase_added(waiting_uri_);
    waiting_uri_.clear();
    requested_.clear();
    foreign_uri_.clear();
    skipping_uri_.clear();
    mode_ = Mode::Ours;
    sync_repeat();
    soloist_.set_shuffle(false);
    ++version_;
    log_line("playing " + core_.context_name() + " (after Spotify's song)");
}

// The waiting song may be the one that was already playing (Space on the
// list you're listening to): then no song change shows. Once it has left
// Spotify's queue, it is the one playing.
void QueueService::tick_waiting_list() {
    if (!start_after_current_ || waiting_uri_.empty()) return;
    const SoloistState& s = soloist_.state();
    if (!s.has_item || s.item.uri != waiting_uri_ || !s.queue_known) return;
    const auto added = std::find_if(added_.begin(), added_.end(), [&](const Added& a) { return a.uri == waiting_uri_; });
    if (added != added_.end() && now_ms() - added->at_ms < 1500) return; // just queued
    const bool still_queued = std::any_of(s.upcoming.begin(), s.upcoming.end(), [&](const ListItem& u) {
        return u.uri == waiting_uri_ && u.source == "queue";
    });
    if (still_queued) return;
    take_over_waiting_list();
}

// Repeat one while Up Next isn't playing its own list (the phone's list, or
// Spotify's autoplay, where Spotify ignores repeat): just before the song
// ends, back to its start. Soloist stays where it is; nothing is taken over.
void QueueService::tick_repeat_one() {
    if (mode_ == Mode::Ours || core_.repeat() != Repeat::Track) return;
    const SoloistState& s = soloist_.state();
    if (!s.has_item || s.status != "playing" || s.repeat == "track") return; // Soloist repeats it itself
    const int64_t duration = s.item.duration_ms;
    if (duration <= 0) return;
    if (duration - soloist_.position_ms() > 1500) return;
    const uint64_t now = now_ms();
    if (now < repeat_one_quiet_until_ms_) return; // just did
    repeat_one_quiet_until_ms_ = now + 4000;
    log_line("repeat one: back to the start of " + s.item.uri);
    soloist_.seek(0);
}

QueueSnapshot QueueService::snapshot() const {
    QueueSnapshot snap;
    snap.reachable = true;
    const bool has = core_.has_current() || loading_;
    // A list waiting for Spotify's current song (start_after_current_) isn't
    // playing yet: Spotify's own list is what plays.
    snap.mode = mode_ == Mode::External                       ? "external"
                : (start_after_current_ && mode_ != Mode::Ours) ? "idle"
                : has                                          ? "zerospot"
                                                               : "idle";
    snap.context_uri = core_.context_uri();
    snap.context_name = core_.context_name();
    snap.loading = loading_;
    snap.shuffle = core_.shuffle();
    snap.repeat = zerospot::repeat_to_string(core_.repeat());
    snap.has_current = core_.has_current();
    if (snap.has_current) snap.current = core_.current();
    const auto& history = core_.history();
    const size_t first = history.size() > 20 ? history.size() - 20 : 0;
    for (size_t i = first; i < history.size(); ++i) snap.history.push_back(history[i]);
    snap.upcoming = core_.upcoming(100, &snap.upcoming_total);
    snap.generation = core_.generation() * 100000 + version_;
    return snap;
}

std::string QueueService::handle(const std::string& method, const std::string& path, const json::Value& body,
                                 int& status) {
    status = 200;
    if (std::getenv("ZEROSPOT_QUEUE_DEBUG") && method == "POST") log_line(method + " " + path);
    if (method == "GET" && (path == "/state" || path.rfind("/state?if=", 0) == 0)) {
        std::string out = snapshot_to_json(snapshot()).dump();
        if (path.size() > 10 && path.compare(10, std::string::npos, state_tag(out)) == 0) {
            status = 304; // the app already has exactly this
            return "";
        }
        return out;
    }
    if (method != "POST") {
        status = 404;
        return "{\"error\":\"not found\"}";
    }
    const bool external = mode_ == Mode::External;
    if (path == "/play" || path == "/jump" || path == "/stop" || (path == "/queue" && body["now"].boolean())) {
        start_after_current_ = false; // something else plays now
        waiting_uri_.clear();
    }
    if (path == "/play") {
        // {context_uri, context_name, start: item, start_index, shuffle}
        const std::string context = body["context_uri"].str();
        std::optional<ListItem> start;
        if (body["start"].is_object()) start = item_from_json(body["start"]);
        if (context.empty()) {
            if (!start || start->uri.empty()) {
                status = 400;
                return "{\"error\":\"nothing to play\"}";
            }
            core_.play_single(*start);
            loading_ = false;
            fetch_due_ms_ = 0;
        } else {
            const bool shuffle = body["shuffle"].is_bool() ? body["shuffle"].boolean() : core_.shuffle();
            core_.begin_context(context, body["context_name"].str(), start, body["start_index"].i32(-1), shuffle);
            loading_ = true;
            next_after_load_ = false;
            fetch_attempts_ = 0;
            fetch_due_ms_ = 0;
            start_fetch();
        }
        mode_ = Mode::Ours;
        // Songs still in Soloist's queue from before stay in added_: if one
        // starts, the service knows it's stale and plays the right song.
        sync_repeat();
        soloist_.set_shuffle(false);
        if (core_.has_current()) play_current();
    } else if (path == "/next") {
        if (external || mode_ == Mode::Idle) {
            // Not ours (music from the phone, or nothing started here yet):
            // Soloist skips in its own list; Up Next stays as it is.
            soloist_.skip_next();
        } else if (loading_) {
            // The list is still loading, so the next song isn't known yet:
            // skip as soon as it is (see on_fetch).
            next_after_load_ = true;
        } else if (core_.advance(false)) {
            play_current();
        } else {
            skip_past_end();
        }
    } else if (path == "/prev") {
        if (external || mode_ == Mode::Idle) {
            soloist_.skip_prev();
        } else if (soloist_.position_ms() > 3000 || !core_.back()) {
            soloist_.seek(0);
        } else {
            play_current();
        }
    } else if (path == "/queue" && !body["context_uri"].str().empty()) {
        // {context_uri, context_name}: add a whole album / playlist to Up Next.
        const std::string context = body["context_uri"].str();
        const bool idle = mode_ != Mode::Ours && !core_.has_current() && !soloist_.state().has_item;
        if (idle) {
            // Nothing playing: just play it.
            core_.begin_context(context, body["context_name"].str(), std::nullopt, -1, core_.shuffle());
            loading_ = true;
            next_after_load_ = false;
            fetch_attempts_ = 0;
            fetch_due_ms_ = 0;
            mode_ = Mode::Ours;
            sync_repeat();
            start_fetch();
        } else if ((external || mode_ == Mode::Idle) && !start_after_current_) {
            // Spotify plays its own list (the phone's, or its autoplay): the
            // list plays after the current song (see start_after_current_).
            core_.begin_context(context, body["context_name"].str(), std::nullopt, -1, core_.shuffle());
            loading_ = true;
            next_after_load_ = false;
            fetch_attempts_ = 0;
            fetch_due_ms_ = 0;
            start_after_current_ = true;
            waiting_uri_.clear();
            start_fetch();
        } else {
            ListJob job;
            job.uri = context;
            job.fetch_uri = kind_from_uri(context) == ItemKind::Liked ? "spotify:collection:tracks" : context;
            job.next = body["next"].boolean();
            list_jobs_.push_back(job);
        }
    } else if (path == "/clear") {
        // Del x5 in Up Next: nothing after the song playing now.
        if (!external) {
            core_.clear_upcoming();
            list_jobs_.clear();
            preloaded_for_.clear();
            sync_repeat();
        }
    } else if (path == "/queue") {
        // {item, next}: add a song to Up Next (next: before the other queued songs).
        // {item, now}: play it now; Up Next carries on after it.
        const ListItem item = item_from_json(body["item"]);
        if (item.uri.empty()) {
            status = 400;
            return "{\"error\":\"no song\"}";
        }
        if (body["now"].boolean()) {
            if (mode_ == Mode::Ours && core_.has_current()) {
                core_.enqueue(item, true);
                core_.advance(false);
            } else {
                core_.play_single(item); // nothing of ours playing: just this song
            }
            mode_ = Mode::Ours;
            play_current();
        } else if (external || mode_ == Mode::Idle) {
            if (!core_.has_current() && mode_ == Mode::Idle && !soloist_.state().has_item) {
                core_.play_single(item); // nothing playing: just play it
                mode_ = Mode::Ours;
                play_current();
            } else if (external || soloist_.state().has_item) {
                // Music from elsewhere (the phone, Spotify's autoplay): into
                // Spotify's own queue, which plays it next.
                soloist_.add_to_queue(item.uri);
                soloist_.request_queue(50);
            } else {
                core_.enqueue(item, body["next"].boolean());
            }
        } else {
            core_.enqueue(item, body["next"].boolean());
        }
    } else if (path == "/remove") {
        if (!core_.remove(body["id"].str())) status = 404;
    } else if (path == "/jump") {
        if (core_.jump(body["id"].str())) {
            mode_ = Mode::Ours;
            play_current();
        } else {
            status = 404;
        }
    } else if (path == "/shuffle") {
        if (external) soloist_.set_shuffle(body["enabled"].boolean());
        else core_.set_shuffle(body["enabled"].boolean());
        preloaded_for_.clear();
    } else if (path == "/repeat") {
        const Repeat repeat = zerospot::repeat_from_string(body["mode"].str());
        core_.set_repeat(repeat);
        if (mode_ == Mode::Ours) {
            sync_repeat();
        } else {
            // Not our list (the phone's, or Spotify's autoplay): Soloist
            // repeats if Spotify lets it; repeat one Up Next also does itself
            // (tick_repeat_one), as Spotify ignores repeat in its autoplay.
            soloist_.set_repeat(zerospot::repeat_to_string(repeat));
        }
        preloaded_for_.clear();
    } else if (path == "/stop") {
        // Hold Esc: stop the music and forget Up Next.
        soloist_.pause();
        core_.clear();
        mode_ = Mode::Idle;
        loading_ = false;
        fetch_due_ms_ = 0;
        added_.clear();
    } else {
        status = 404;
        return "{\"error\":\"not found\"}";
    }
    ++version_;
    return snapshot_to_json(snapshot()).dump();
}

// --- HTTP (localhost only) ---------------------------------------------------

// The whole request must arrive within this time: one slow local client
// can't hold this single-threaded service (and stall Up Next).
constexpr auto kRequestDeadline = std::chrono::seconds(3);

bool read_request(int fd, std::string& method, std::string& path, std::string& body, std::string& error) {
    std::string data;
    char buf[4096];
    size_t header_end = std::string::npos;
    size_t content_length = 0;
    const auto deadline = std::chrono::steady_clock::now() + kRequestDeadline;
    while (true) {
        if (std::chrono::steady_clock::now() > deadline) {
            error = "request too slow";
            return false;
        }
        if (header_end == std::string::npos) {
            header_end = data.find("\r\n\r\n");
            if (header_end != std::string::npos) {
                const std::string head = data.substr(0, header_end);
                const size_t line_end = head.find("\r\n");
                const std::string request_line = head.substr(0, line_end);
                const size_t a = request_line.find(' ');
                const size_t b = request_line.find(' ', a + 1);
                if (a == std::string::npos || b == std::string::npos) {
                    error = "bad request line";
                    return false;
                }
                method = request_line.substr(0, a);
                path = request_line.substr(a + 1, b - a - 1);
                std::string lower = head;
                std::transform(lower.begin(), lower.end(), lower.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                // A web page can't drive this: browsers always send Origin on POST.
                if (lower.find("\r\norigin:") != std::string::npos) {
                    error = "cross-origin request";
                    return false;
                }
                const size_t cl = lower.find("\r\ncontent-length:");
                if (cl != std::string::npos) content_length = std::strtoul(lower.c_str() + cl + 17, nullptr, 10);
                if (content_length > 512 * 1024) {
                    error = "body too large";
                    return false;
                }
            } else if (data.size() > 16 * 1024) {
                error = "headers too large";
                return false;
            }
        }
        if (header_end != std::string::npos && data.size() >= header_end + 4 + content_length) {
            body = data.substr(header_end + 4, content_length);
            return true;
        }
        const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n <= 0) {
            error = "connection closed";
            return false;
        }
        data.append(buf, static_cast<size_t>(n));
    }
}

void send_response(int fd, int status, const std::string& body) {
    const char* reason = status == 200   ? "OK"
                         : status == 304 ? "Not Modified"
                         : status == 400 ? "Bad Request"
                         : status == 403 ? "Forbidden"
                         : status == 409 ? "Conflict"
                                         : "Not Found";
    std::string out = "HTTP/1.1 " + std::to_string(status) + " " + reason +
                      "\r\nContent-Type: application/json\r\nCache-Control: no-store\r\nConnection: close\r\n"
                      "Content-Length: " +
                      std::to_string(body.size()) + "\r\n\r\n" + body;
    size_t sent = 0;
    while (sent < out.size()) {
        const ssize_t n = ::send(fd, out.data() + sent, out.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) return;
        sent += static_cast<size_t>(n);
    }
}

int open_listener(uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || ::listen(fd, 8) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

uint16_t arg_port(int argc, char** argv, const char* name, uint16_t fallback) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], name) == 0) {
            const long v = std::strtol(argv[i + 1], nullptr, 10);
            if (v > 0 && v < 65536) return static_cast<uint16_t>(v);
        }
    }
    return fallback;
}

} // namespace

int main(int argc, char** argv) {
    const uint16_t port = arg_port(argc, argv, "--port", kQueuePort);
    const uint16_t engine_port = arg_port(argc, argv, "--engine-port", 3678);
    const uint16_t soloist_port = arg_port(argc, argv, "--soloist-port", 9878);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    const int listener = open_listener(port);
    if (listener < 0) {
        log_line("can't listen on 127.0.0.1:" + std::to_string(port) + ": " + std::strerror(errno));
        return 1;
    }
    SoloistClient soloist("127.0.0.1", soloist_port);
    soloist.start();
    Fetcher fetcher("127.0.0.1", engine_port);
    Fetcher list_fetcher("127.0.0.1", engine_port);
    QueueService service(soloist, fetcher, list_fetcher);
    log_line("listening on 127.0.0.1:" + std::to_string(port) + " (Soloist " + std::to_string(soloist_port) +
             ", library " + std::to_string(engine_port) + ")");

    while (g_running) {
        pollfd pfd{listener, POLLIN, 0};
        const int ready = ::poll(&pfd, 1, 100);
        service.tick();
        if (ready <= 0 || !(pfd.revents & POLLIN)) continue;
        const int fd = ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0) continue;
        timeval tv{1, 0}; // per read; read_request also has an overall deadline
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        std::string method, path, body, error;
        if (read_request(fd, method, path, body, error)) {
            int status = 200;
            const json::Value parsed = body.empty() ? json::Value::make_object() : json::parse(body);
            const std::string reply = service.handle(method, path, parsed, status);
            send_response(fd, status, reply);
        } else if (error == "cross-origin request") {
            send_response(fd, 403, "{\"error\":\"forbidden\"}");
        }
        ::close(fd);
        service.tick();
    }
    soloist.stop();
    ::close(listener);
    log_line("stopped");
    return 0;
}
