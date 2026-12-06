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
    Page page;             // a /context/tracks request
    HttpResponse response; // a raw request (request_raw)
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
            pending_raw_ = false;
        }
        cv_.notify_all();
    }
    // GET <path> as is; the reply comes back in FetchResult::response.
    void request_raw(uint64_t ticket, const std::string& path) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_ = {ticket, path};
            pending_raw_ = true;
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
            bool raw = false;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this] { return stop_ || pending_.first != 0; });
                if (stop_) return;
                job = pending_;
                raw = pending_raw_;
                pending_ = {0, ""};
            }
            FetchResult result;
            result.ticket = job.first;
            if (raw) {
                result.response = http.get(job.second);
            } else {
                result.page =
                    EngineClient::parse_context_tracks(http.get("/context/tracks?uri=" + HttpClient::url_encode(job.second)));
            }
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
    bool pending_raw_{false};
    std::deque<FetchResult> results_;
};

// --- The service -----------------------------------------------------------

class QueueService {
public:
    QueueService(SoloistClient& soloist, Fetcher& fetcher, Fetcher& list_fetcher, Fetcher& autoplay_fetcher)
        : soloist_(soloist), fetcher_(fetcher), list_fetcher_(list_fetcher), autoplay_fetcher_(autoplay_fetcher) {
        // Test build: autoplay songs from the library engine, on unless
        // ZEROSPOT_AUTOPLAY=0.
        const char* env = std::getenv("ZEROSPOT_AUTOPLAY");
        autoplay_enabled_ = !(env && std::strcmp(env, "0") == 0);
    }

    void tick();
    std::string handle(const std::string& method, const std::string& path, const json::Value& body, int& status);

private:
    enum class Mode { Idle, Ours, External };

    void start_fetch();
    void on_fetch(const FetchResult& result);
    void tick_autoplay();
    void tick_resume();
    void on_autoplay(const FetchResult& result);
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
    Fetcher& autoplay_fetcher_;
    // Spotify's autoplay, from the library engine (go-librespot, ZeroSpot
    // patch 0002): near the end of the list, GET /context/autoplay gives a
    // station; its songs (GET /context/tracks) follow the list in Up Next.
    enum class AutoplayStage { Idle, Station, Tracks };
    bool autoplay_enabled_{true};
    AutoplayStage autoplay_stage_{AutoplayStage::Idle};
    uint64_t autoplay_ticket_{0};
    std::string autoplay_for_;   // context + current song it was asked for
    std::string autoplay_station_;
    int autoplay_attempts_{0};
    uint64_t autoplay_due_ms_{0};   // next /context/tracks poll
    uint64_t autoplay_retry_ms_{0}; // after a failure, not before this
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
    // /adopt: once Soloist plays this song again, seek back to resume_at_ms_.
    std::string resume_uri_;
    std::string resume_title_;
    int64_t resume_at_ms_{0};
    uint64_t resume_until_ms_{0}; // only right after /adopt
    // A song we didn't ask for that started while our own request was still
    // on its way: often a late event from before it (e.g. the phone's last
    // skip), followed at once by ours. Decided within kForeignWaitMs: ours
    // started -> ignored; otherwise, if Soloist still plays it, the phone
    // took over.
    static constexpr uint64_t kForeignWaitMs = 1500;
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
    if (started) {
        mode_ = Mode::Ours;
        play_current();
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
    tick_autoplay();
    tick_resume();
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
        // was missed): go on ourselves.
        if (duration > 0 && remaining < 1500 && s.status != "playing" && s.status != "buffering" &&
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

// After /adopt: the song starts again from 0:00 (same song, so no "track
// changed"); once that shows, seek back to where it was.
void QueueService::tick_resume() {
    if (resume_uri_.empty()) return;
    if (now_ms() > resume_until_ms_) {
        resume_uri_.clear();
        return;
    }
    const SoloistState& s = soloist_.state();
    if (!s.has_item || s.status != "playing") return;
    if (s.item.uri != resume_uri_ && (resume_title_.empty() || s.item.name != resume_title_)) return;
    if (soloist_.position_ms() + 3000 > resume_at_ms_) return; // not restarted yet
    soloist_.seek(resume_at_ms_);
    resume_uri_.clear();
}

void QueueService::tick_autoplay() {
    while (auto result = autoplay_fetcher_.take()) on_autoplay(*result);
    const uint64_t now = now_ms();
    if (autoplay_stage_ == AutoplayStage::Tracks && autoplay_due_ms_ && now >= autoplay_due_ms_) {
        autoplay_due_ms_ = 0;
        autoplay_fetcher_.request(autoplay_ticket_, autoplay_station_);
        return;
    }
    if (!autoplay_enabled_ || autoplay_stage_ != AutoplayStage::Idle || mode_ != Mode::Ours) return;
    if (!core_.needs_autoplay()) return;
    const std::string key = core_.context_uri() + "|" + core_.current().id + "|" + core_.current().item.uri;
    if (key == autoplay_for_ && now < autoplay_retry_ms_) return;
    const std::vector<std::string> seed = core_.autoplay_seed(50);
    if (seed.empty()) return;
    std::string recent;
    for (const auto& uri : seed) recent += (recent.empty() ? "" : ",") + uri;
    // A single song has no list: its own URI stands in for the context.
    const std::string context = core_.context_uri().empty() ? core_.current().item.uri : core_.context_uri();
    autoplay_for_ = key;
    autoplay_stage_ = AutoplayStage::Station;
    autoplay_fetcher_.request_raw(++autoplay_ticket_, "/context/autoplay?context_uri=" + HttpClient::url_encode(context) +
                                                          "&recent=" + HttpClient::url_encode(recent));
}

void QueueService::on_autoplay(const FetchResult& result) {
    if (result.ticket != autoplay_ticket_) return; // an older request
    const auto give_up = [&](const std::string& why) {
        log_line("autoplay: " + why);
        autoplay_stage_ = AutoplayStage::Idle;
        autoplay_retry_ms_ = now_ms() + 5 * 60 * 1000; // not again for this song soon
    };
    const std::string key = core_.context_uri() + "|" + (core_.has_current() ? core_.current().id : "") + "|" +
                            (core_.has_current() ? core_.current().item.uri : "");
    if (key != autoplay_for_ || !core_.needs_autoplay()) {
        autoplay_stage_ = AutoplayStage::Idle; // Up Next moved on meanwhile
        return;
    }
    if (autoplay_stage_ == AutoplayStage::Station) {
        if (result.response.status != 200) {
            give_up("no station from the library engine (HTTP " + std::to_string(result.response.status) + ")");
            return;
        }
        autoplay_station_ = json::parse(result.response.body)["uri"].str();
        if (autoplay_station_.rfind("spotify:station:", 0) != 0) {
            give_up("the library engine sent no station");
            return;
        }
        autoplay_stage_ = AutoplayStage::Tracks;
        autoplay_attempts_ = 0;
        autoplay_fetcher_.request(autoplay_ticket_, autoplay_station_);
        return;
    }
    if (autoplay_stage_ != AutoplayStage::Tracks) return;
    const Page& page = result.page;
    ++autoplay_attempts_;
    const bool placeholders =
        std::any_of(page.items.begin(), page.items.end(), [](const ListItem& i) { return i.placeholder; });
    if ((!page.ok() || !page.ready || placeholders || page.items.empty()) && autoplay_attempts_ < 20) {
        autoplay_due_ms_ = now_ms() + (page.ok() ? 700 : 1500);
        return;
    }
    std::vector<ListItem> items;
    for (const auto& item : page.items) {
        if (item.uri.empty() || item.placeholder || item.uri == core_.current().item.uri) continue;
        items.push_back(item);
        if (items.size() >= 50) break;
    }
    if (items.empty()) {
        give_up("the station " + autoplay_station_ + " has no songs");
        return;
    }
    core_.set_autoplay(items);
    autoplay_stage_ = AutoplayStage::Idle;
    preloaded_for_.clear(); // preload the first autoplay song if it is next
    ++version_;
    log_line("autoplay: " + std::to_string(items.size()) + " songs from " + autoplay_station_);
}

QueueSnapshot QueueService::snapshot() const {
    QueueSnapshot snap;
    snap.reachable = true;
    const bool has = core_.has_current() || loading_;
    snap.mode = mode_ == Mode::External ? "external" : (has ? "zerospot" : "idle");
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
    } else if (path == "/adopt") {
        // {item, position_ms}: Up Next takes over the song Soloist plays on
        // its own (Spotify's autoplay, where Spotify refuses shuffle and
        // repeat): it plays it again as a song of ours, from where it was,
        // and ZeroSpot's autoplay follows it.
        const ListItem item = item_from_json(body["item"]);
        if (item.uri.empty()) {
            status = 400;
            return "{\"error\":\"nothing to adopt\"}";
        }
        core_.play_single(item);
        loading_ = false;
        next_after_load_ = false;
        fetch_due_ms_ = 0;
        mode_ = Mode::Ours;
        added_.clear();
        const int64_t at = body["position_ms"].i64();
        resume_uri_ = at > 3000 ? item.uri : std::string();
        resume_title_ = item.title;
        resume_at_ms_ = at;
        resume_until_ms_ = now_ms() + 10000;
        log_line("taking over " + item.uri + " from Spotify (at " + std::to_string(at / 1000) + " s)");
        sync_repeat();
        soloist_.set_shuffle(false);
        play_current();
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
        } else if (external) {
            status = 409;
            return "{\"error\":\"Spotify is playing its own queue\"}";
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
            } else if (external) {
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
        if (external) {
            soloist_.set_repeat(zerospot::repeat_to_string(repeat));
        } else {
            core_.set_repeat(repeat);
            sync_repeat();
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
    Fetcher autoplay_fetcher("127.0.0.1", engine_port);
    QueueService service(soloist, fetcher, list_fetcher, autoplay_fetcher);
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
