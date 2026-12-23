/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "engine_client.h"
#include "song_match.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <optional>

namespace spotify {
namespace {

std::string join_strings(const json::Value& array, const char* separator) {
    std::string out;
    for (const auto& item : array.items()) {
        const std::string text = item.str();
        if (text.empty()) continue;
        if (!out.empty()) out += separator;
        out += text;
    }
    return out;
}

std::string describe_failure(const HttpResponse& response, const char* what) {
    if (response.transport_failed()) {
        return "Engine not reachable";
    }
    switch (response.status) {
        case 204:
            return "Not signed in to Spotify yet";
        case 404:
            return std::string(what) + " is not available in this engine build";
        case 429: {
            std::string message = "Spotify is rate limiting, try again";
            if (response.retry_after_seconds > 0) {
                message += " in " + std::to_string(response.retry_after_seconds) + "s";
            }
            return message;
        }
        default:
            break;
    }
    std::string message = std::string(what) + " failed (HTTP " + std::to_string(response.status) + ")";
    if (!response.body.empty() && response.body.size() < 160) {
        std::string body = response.body;
        body.erase(std::remove(body.begin(), body.end(), '\n'), body.end());
        message += ": " + body;
    }
    return message;
}

std::string album_subtitle(const json::Value& item) {
    std::string subtitle = join_strings(item["artist_names"], ", ");
    const int year = item["year"].i32();
    if (year > 0) {
        if (!subtitle.empty()) subtitle += " \xC2\xB7 ";
        subtitle += std::to_string(year);
    }
    return subtitle;
}

// artist_names / artist_uris side by side (uris may be missing or shorter).
std::vector<ArtistRef> artist_refs(const json::Value& track) {
    std::vector<ArtistRef> out;
    const auto& names = track["artist_names"];
    const auto& uris = track["artist_uris"];
    for (size_t i = 0; i < names.size(); ++i) {
        ArtistRef artist;
        artist.name = names[i].str();
        if (i < uris.size()) artist.uri = uris[i].str();
        if (!artist.name.empty()) out.push_back(std::move(artist));
    }
    return out;
}

ListItem item_from_track_json(const json::Value& track, const std::string& uri_fallback) {
    ListItem item;
    item.uri = track["uri"].str(uri_fallback);
    item.kind = kind_from_uri(item.uri);
    if (item.kind != ItemKind::Episode) item.kind = ItemKind::Track;
    item.title = track["name"].str();
    item.subtitle = join_strings(track["artist_names"], ", ");
    if (item.subtitle.empty()) item.subtitle = track["album_name"].str();
    item.image_url = track["album_cover_url"].str();
    item.duration_ms = track["duration"].i64();
    item.album_uri = track["album_uri"].str();
    item.album_name = track["album_name"].str();
    if (track["artist_uris"].size() > 0) item.artist_uri = track["artist_uris"][0].str();
    if (track["artist_names"].size() > 0) item.artist_name = track["artist_names"][0].str();
    item.artists = artist_refs(track);
    return item;
}

} // namespace

uint64_t monotonic_ms() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

const char* search_type_label(SearchType type) {
    switch (type) {
        case SearchType::Tracks: return "Songs";
        case SearchType::Albums: return "Albums";
        case SearchType::Artists: return "Artists";
        case SearchType::Playlists: return "Playlists";
    }
    return "";
}

const char* search_type_path(SearchType type) {
    switch (type) {
        case SearchType::Tracks: return "tracks";
        case SearchType::Albums: return "albums";
        case SearchType::Artists: return "artists";
        case SearchType::Playlists: return "playlists";
    }
    return "tracks";
}

ItemKind kind_from_uri(const std::string& uri) {
    auto has = [&](const char* needle) { return uri.find(needle) != std::string::npos; };
    if (has(":collection")) return ItemKind::Liked;
    if (has(":episode:")) return ItemKind::Episode;
    if (has(":track:")) return ItemKind::Track;
    if (has(":album:")) return ItemKind::Album;
    if (has(":artist:")) return ItemKind::Artist;
    if (has(":playlist:")) return ItemKind::Playlist;
    if (has(":show:")) return ItemKind::Show;
    return ItemKind::Track;
}

std::string format_duration(int64_t ms) {
    if (ms < 0) ms = 0;
    const int64_t total_seconds = ms / 1000;
    const int64_t hours = total_seconds / 3600;
    const int64_t minutes = (total_seconds / 60) % 60;
    const int64_t seconds = total_seconds % 60;
    char buffer[24];
    if (hours > 0) {
        std::snprintf(buffer, sizeof(buffer), "%lld:%02lld:%02lld",
                      static_cast<long long>(hours), static_cast<long long>(minutes),
                      static_cast<long long>(seconds));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%lld:%02lld",
                      static_cast<long long>(minutes), static_cast<long long>(seconds));
    }
    return buffer;
}

EngineClient::EngineClient(std::string host, uint16_t port) : http_(std::move(host), port) {}

EngineClient::~EngineClient() {
    stop();
}

void EngineClient::start() {
    if (running_.exchange(true)) {
        return;
    }
    if (::pipe(queue_cancel_fd_) == 0) {
        ::fcntl(queue_cancel_fd_[0], F_SETFD, FD_CLOEXEC);
        ::fcntl(queue_cancel_fd_[1], F_SETFD, FD_CLOEXEC);
    }
    poller_ = std::thread([this] { poller_loop(); });
    queue_watcher_ = std::thread([this] { queue_watch_loop(); });
    worker_ = std::thread([this] { worker_loop(); });
}

void EngineClient::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(poll_mutex_);
        poke_requested_ = true;
    }
    if (queue_cancel_fd_[1] >= 0) {
        const char one = 1;
        (void)!::write(queue_cancel_fd_[1], &one, 1); // ends a waiting /state?wait=
    }
    poll_cv_.notify_all();
    job_cv_.notify_all();
    if (poller_.joinable()) poller_.join();
    if (queue_watcher_.joinable()) queue_watcher_.join();
    for (int& fd : queue_cancel_fd_) {
        if (fd >= 0) ::close(fd);
        fd = -1;
    }
    if (worker_.joinable()) worker_.join();
}

void EngineClient::pump() {
    std::deque<std::function<void()>> ready;
    {
        std::lock_guard<std::mutex> lock(done_mutex_);
        ready.swap(completed_);
    }
    for (auto& callback : ready) {
        callback();
    }
    if (soloist_ && pending_seek_ms_ >= 0 && monotonic_ms() - last_seek_sent_ms_ >= kSeekSendMs) {
        // Not into the next song if this one ended meanwhile.
        if (soloist_->state().item.uri == pending_seek_uri_) soloist_->seek(pending_seek_ms_);
        last_seek_sent_ms_ = monotonic_ms();
        pending_seek_ms_ = -1;
    }
    if (soloist_ && soloist_->pump()) {
        merge_soloist();
        ++status_generation_;
    }
}

EngineState EngineClient::state() const {
    if (state_ != EngineState::Ready || !soloist_) {
        return state_;
    }
    const SoloistState& s = soloist_->state();
    if (!s.connected) return EngineState::PlaybackOffline;
    if (!s.logged_in) return EngineState::PlaybackNeedsConnect;
    return EngineState::Ready;
}

std::string EngineClient::soloist_other_account() const {
    if (!soloist_ || soloist_account_.empty() || status_.username.empty()) return "";
    const auto lower = [](std::string t) {
        for (auto& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return t;
    };
    return lower(soloist_account_) == lower(status_.username) ? "" : soloist_account_;
}

bool EngineClient::soloist_ready() const {
    return soloist_ && soloist_->state().connected && soloist_->state().logged_in;
}

void EngineClient::merge_soloist() {
    if (!soloist_) return;
    const SoloistState& s = soloist_->state();
    // Which account Soloist plays for: its Liked Songs context names it.
    static const std::string kUserPrefix = "spotify:user:";
    if (s.context_uri.compare(0, kUserPrefix.size(), kUserPrefix) == 0) {
        const size_t end = s.context_uri.find(':', kUserPrefix.size());
        if (end != std::string::npos && s.context_uri.compare(end, 11, ":collection") == 0) {
            soloist_account_ = s.context_uri.substr(kUserPrefix.size(), end - kUserPrefix.size());
        }
    }
    status_.has_track = s.has_item;
    status_.track = s.item;
    status_.track.position_ms = soloist_->position_ms();
    status_.received_at_ms = monotonic_ms();
    status_.buffering = s.status == "buffering";
    status_.paused = !(s.status == "playing" || s.status == "buffering");
    status_.stopped = !s.has_item || s.status == "idle";
    status_.volume = s.volume;
    status_.volume_steps = 100;
    status_.shuffle = s.shuffle;
    status_.can_shuffle = s.can_shuffle;
    status_.can_repeat = s.can_repeat;
    status_.in_autoplay = s.item_source == "autoplay"; // Spotify's own autoplay
    status_.quality = s.has_item ? quality_label(s.quality_tier, s.quality_bits) : "";
    // Up Next does repeat one itself where Spotify won't (its autoplay).
    const bool queue_repeat_one = queue_.reachable && queue_.repeat == "track";
    status_.repeat_track = s.repeat == "track" || queue_repeat_one;
    status_.repeat_context = s.repeat == "context" && !status_.repeat_track;
    status_.context_uri = s.context_uri;
    status_.context_name = s.context_name;
    status_.has_next = !s.upcoming.empty();
    if (queue_.driving()) {
        // ZeroSpot's queue service plays the songs one by one: the list,
        // shuffle, repeat and what's next are its.
        status_.context_uri = queue_.context_uri;
        status_.context_name = queue_.context_name;
        status_.shuffle = queue_.shuffle;
        // Up Next's own autoplay, after the list: nothing to shuffle or to
        // repeat as a whole.
        status_.in_autoplay = queue_.has_current && queue_.current.autoplay;
        if (status_.in_autoplay) status_.context_name = "Autoplay";
        status_.can_shuffle = !queue_.context_uri.empty() && !status_.in_autoplay;
        status_.can_repeat = true;
        status_.repeat_context = queue_.repeat == "context";
        status_.repeat_track = queue_.repeat == "track";
        status_.has_next = !queue_.upcoming.empty();
        // Soloist often leaves out album / artist links; the list has them.
        const ListItem& item = queue_.current.item;
        if (queue_.has_current && same_song(item, status_.track)) {
            Track& t = status_.track;
            if (t.album_uri.empty()) t.album_uri = item.album_uri;
            if (t.album.empty()) t.album = item.album_name;
            if (t.artist_uri.empty()) t.artist_uri = item.artist_uri;
            if (t.cover_url.empty()) t.cover_url = item.image_url;
            if (t.artist_list.empty() || std::all_of(t.artist_list.begin(), t.artist_list.end(),
                                                      [](const ArtistRef& a) { return a.uri.empty(); })) {
                if (!item.artists.empty()) t.artist_list = item.artists;
            }
        }
        const bool soloist_playing = s.status == "playing" || s.status == "buffering";
        if (queue_.resume && queue_.has_current && !soloist_playing) {
            // Up Next from the last time ZeroSpot was open: its song, paused
            // where it was (play goes on from there).
            Track t;
            t.uri = item.uri;
            t.name = item.title;
            for (const auto& a : item.artists) t.artists += (t.artists.empty() ? "" : ", ") + a.name;
            if (t.artists.empty()) t.artists = item.artist_name;
            t.album = item.album_name;
            t.album_uri = item.album_uri;
            t.artist_uri = item.artist_uri;
            t.artist_list = item.artists;
            t.cover_url = item.image_url;
            t.duration_ms = item.duration_ms;
            t.position_ms = queue_.resume_position_ms;
            status_.track = std::move(t);
            status_.has_track = true;
            status_.paused = true;
            status_.stopped = false;
            status_.buffering = false;
            status_.quality.clear(); // not streaming yet
        }
    }
    if (!s.device_name.empty()) status_.device_name = s.device_name;
}

void EngineClient::post_result(DoneCallback done, bool sent) {
    if (!done) return;
    HttpResponse response;
    response.status = sent ? 200 : 0;
    if (!sent) response.error = "Soloist is not connected";
    post([done, response]() { done(response); });
}

int64_t EngineClient::estimated_position_ms() const {
    if (soloist_) {
        // The restored song (Up Next from last time) isn't in Soloist yet.
        if (queue_.resume && status_.has_track && status_.track.uri == queue_.current.item.uri &&
            soloist_->state().item.uri != status_.track.uri) {
            return status_.track.position_ms;
        }
        return soloist_->position_ms();
    }
    if (!status_.has_track) {
        return 0;
    }
    int64_t position = status_.track.position_ms;
    if (!status_.paused && !status_.stopped && !status_.buffering && status_.received_at_ms) {
        position += static_cast<int64_t>(monotonic_ms() - status_.received_at_ms);
    }
    if (status_.track.duration_ms > 0) {
        position = std::min(position, status_.track.duration_ms);
    }
    return std::max<int64_t>(position, 0);
}

void EngineClient::watch_engine(uint64_t ms) {
    const uint64_t until = monotonic_ms() + ms;
    if (until > watch_engine_until_ms_.load()) watch_engine_until_ms_ = until;
    poke();
}

void EngineClient::poke() {
    {
        std::lock_guard<std::mutex> lock(poll_mutex_);
        poke_requested_ = true;
    }
    poll_cv_.notify_all();
}

void EngineClient::post(std::function<void()> callback) {
    std::lock_guard<std::mutex> lock(done_mutex_);
    completed_.push_back(std::move(callback));
}

void EngineClient::enqueue_job(Job job) {
    {
        std::lock_guard<std::mutex> lock(job_mutex_);
        jobs_.push_back(std::move(job));
    }
    job_cv_.notify_one();
}

void EngineClient::worker_loop() {
    while (running_) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(job_mutex_);
            job_cv_.wait(lock, [this] { return !running_ || !jobs_.empty(); });
            if (!running_) break;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        if (job) job();
    }
}

void EngineClient::poller_loop() {
    // Short timeouts: the engine is local, a slow answer means it is busy.
    HttpClient http(http_.host(), http_.port());
    http.set_timeout_ms(2500);

    while (running_) {
        EngineState state = EngineState::Unreachable;
        PlayerStatus status;
        PairingInfo pairing;
        std::string error;

        const uint64_t request_started_ms = monotonic_ms();
        const HttpResponse response = http.get("/status");
        if (response.transport_failed()) {
            error = response.error;
        } else if (response.status == 200) {
            std::string parse_error;
            const json::Value root = json::parse(response.body, &parse_error);
            if (root.is_object()) {
                status = parse_status(root);
                status.received_at_ms = monotonic_ms();
                state = EngineState::Ready;
            } else {
                state = EngineState::LoggingIn;
                error = "bad status JSON: " + parse_error;
            }
        } else if (response.status == 204) {
            const HttpResponse auth = http.get("/auth/code");
            if (auth.status == 200) {
                const json::Value root = json::parse(auth.body);
                pairing.url = root["url"].str();
                pairing.code = root["code"].str();
                pairing.expires_at = root["expires_at"].str();
                state = EngineState::NeedsPairing;
            } else {
                state = EngineState::LoggingIn;
            }
        } else {
            state = EngineState::LoggingIn;
            error = "engine answered HTTP " + std::to_string(response.status);
        }

        const bool playing = !soloist_ && state == EngineState::Ready && status.has_track && !status.paused;
        post([this, state, status, pairing, error, request_started_ms]() mutable {
            // A snapshot taken before the user's last command would undo the
            // optimistic update (e.g. flash "paused" again); the poke after
            // the command brings a fresh one right away.
            if (state == EngineState::Ready && state_ == EngineState::Ready &&
                request_started_ms < last_local_change_ms_) {
                return;
            }
            state_ = state;
            if (state == EngineState::Ready) {
                status_ = std::move(status);
            } else {
                status_ = PlayerStatus{};
            }
            // In Soloist mode go-librespot only provides the account; the
            // playback fields come from Soloist.
            merge_soloist();
            pairing_ = std::move(pairing);
            last_error_ = error;
            ++status_generation_;
        });

        // Soloist mode, signed in: go-librespot only answers questions (the
        // library, search) and Soloist and Up Next push their changes, so no
        // more polling. A failed library request or a sign-out has it look
        // again for a while (watch_engine).
        const bool settled =
            soloist_ && state == EngineState::Ready && monotonic_ms() >= watch_engine_until_ms_.load();
        const auto interval = std::chrono::milliseconds(playing ? 1000 : 1500);
        std::unique_lock<std::mutex> lock(poll_mutex_);
        if (settled) {
            poll_cv_.wait(lock, [this] { return poke_requested_ || !running_; });
        } else {
            poll_cv_.wait_for(lock, interval, [this] { return poke_requested_ || !running_; });
        }
        if (poke_requested_) {
            poke_requested_ = false;
            lock.unlock();
            // Give the engine a moment to apply the command before re-reading.
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
        }
    }
}

void EngineClient::queue_watch_loop() {
    // Up Next pushes its changes: GET /state?wait=<tag> returns as soon as
    // they differ from <tag> (or 304 after ~25 s, then we ask again).
    std::string tag; // fingerprint of the last /state body we have
    bool reachable = false;
    while (running_) {
        if (!soloist_) {
            std::unique_lock<std::mutex> lock(poll_mutex_);
            poll_cv_.wait_for(lock, std::chrono::seconds(1), [this] { return !running_.load(); });
            continue;
        }
        HttpClient http("127.0.0.1", queue_port_);
        http.set_cancel_fd(queue_cancel_fd_[0]);
        http.set_timeout_ms(reachable ? 35000 : 1500);
        if (queue_refetch_.exchange(false)) tag.clear();
        const HttpResponse q = http.get("/state?wait=" + tag);
        if (!running_) break;
        if (q.status == 304) continue; // unchanged for a while: ask again
        if (q.status == 200) {
            QueueSnapshot snapshot = snapshot_from_json(json::parse(q.body));
            tag = state_tag(q.body);
            reachable = true;
            post([this, snapshot = std::move(snapshot)]() mutable {
                // Not over a newer answer to a command sent meanwhile (the
                // same run of the service counts up its generation).
                if (queue_.reachable && snapshot.instance == queue_.instance &&
                    snapshot.generation < queue_.generation) {
                    queue_refetch_ = true;
                    return;
                }
                queue_ = std::move(snapshot);
                merge_soloist();
                ++status_generation_;
            });
            continue;
        }
        // Not answering (starting, or gone): say so, try again shortly.
        tag.clear();
        if (reachable) {
            post([this]() {
                if (!queue_.reachable) return;
                queue_ = QueueSnapshot{};
                merge_soloist();
                ++status_generation_;
            });
        }
        reachable = false;
        std::unique_lock<std::mutex> lock(poll_mutex_);
        poll_cv_.wait_for(lock, std::chrono::seconds(1), [this] { return !running_.load(); });
    }
}

// ---------------------------------------------------------------------------
// Parsing
// ---------------------------------------------------------------------------

Track EngineClient::parse_track(const json::Value& value) {
    Track track;
    track.uri = value["uri"].str();
    track.name = value["name"].str();
    track.artists = join_strings(value["artist_names"], ", ");
    track.album = value["album_name"].str();
    track.album_uri = value["album_uri"].str();
    if (value["artist_uris"].size() > 0) track.artist_uri = value["artist_uris"][0].str();
    track.artist_list = artist_refs(value);
    track.cover_url = value["album_cover_url"].str();
    track.position_ms = value["position"].i64();
    track.duration_ms = value["duration"].i64();
    return track;
}

PlayerStatus EngineClient::parse_status(const json::Value& root) {
    PlayerStatus status;
    status.username = root["username"].str();
    status.device_name = root["device_name"].str();
    status.context_uri = root["context_uri"].str();
    status.context_name = root["context_name"].str();
    status.stopped = root["stopped"].boolean(true);
    status.paused = root["paused"].boolean(true);
    status.buffering = root["buffering"].boolean(false);
    status.volume = root["volume"].i32();
    status.volume_steps = std::max(1, root["volume_steps"].i32(100));
    status.repeat_context = root["repeat_context"].boolean();
    status.repeat_track = root["repeat_track"].boolean();
    status.shuffle = root["shuffle_context"].boolean();
    const auto& track = root["track"];
    status.has_track = track.is_object() && !track["uri"].str().empty();
    if (status.has_track) {
        status.track = parse_track(track);
    }
    const auto& next = root["next_track"];
    status.has_next = next.is_object() && !next["uri"].str().empty();
    if (status.has_next) {
        status.next_track = parse_track(next);
    }
    return status;
}

Page EngineClient::parse_list(const HttpResponse& response, ItemKind default_kind) {
    Page page;
    page.http_status = response.status;
    if (!response.ok() || response.status == 204) {
        page.error = describe_failure(response, "This list");
        return page;
    }
    std::string parse_error;
    const json::Value root = json::parse(response.body, &parse_error);
    if (!root.is_object()) {
        page.error = "Unexpected engine response";
        return page;
    }
    page.total = root["total"].i32();
    page.offset = root["offset"].i32();
    for (const auto& entry : root["items"].items()) {
        ListItem item;
        item.uri = entry["uri"].str();
        item.title = entry["name"].str();
        item.image_url = entry["image_url"].str(entry["album_cover_url"].str());
        item.kind = item.uri.empty() ? default_kind : kind_from_uri(item.uri);
        switch (item.kind) {
            case ItemKind::Track:
            case ItemKind::Episode:
                item = item_from_track_json(entry, item.uri);
                break;
            case ItemKind::Album:
                item.subtitle = album_subtitle(entry);
                break;
            case ItemKind::Artist:
                item.subtitle = "Artist";
                break;
            case ItemKind::Playlist: {
                const std::string owner = entry["owner_username"].str();
                const int length = entry["length"].i32(-1);
                std::string subtitle;
                const auto& folders = entry["folder"];
                if (folders.size() > 0) {
                    subtitle = join_strings(folders, " / ") + " \xC2\xB7 ";
                }
                if (length >= 0) {
                    subtitle += std::to_string(length) + (length == 1 ? " song" : " songs");
                } else if (!owner.empty()) {
                    subtitle += "by " + owner;
                }
                if (length >= 0 && !owner.empty() && folders.size() == 0) {
                    subtitle += " \xC2\xB7 " + owner;
                }
                item.subtitle = subtitle;
                item.editable = entry["can_edit"].boolean();
                if (item.title.empty()) item.title = "Untitled playlist"; // Spotify allows a blank name
                break;
            }
            default:
                item.subtitle = entry["description"].str();
                break;
        }
        page.items.push_back(std::move(item));
    }
    return page;
}

Page EngineClient::parse_context_tracks(const HttpResponse& response) {
    Page page;
    page.http_status = response.status;
    if (!response.ok() || response.status == 204) {
        page.error = describe_failure(response, "Track listing");
        return page;
    }
    const json::Value root = json::parse(response.body);
    if (!root.is_object()) {
        page.error = "Unexpected engine response";
        return page;
    }
    page.ready = root["ready"].boolean(true);
    page.total = root["length"].i32();
    page.cached = root["cached"].i32();
    for (const auto& entry : root["tracks"].items()) {
        const std::string uri = entry["uri"].str();
        const auto& track = entry["track"];
        ListItem item;
        if (track.is_object()) {
            item = item_from_track_json(track, uri);
        } else {
            item.uri = uri;
            item.kind = kind_from_uri(uri) == ItemKind::Episode ? ItemKind::Episode : ItemKind::Track;
            item.title = "Loading\xE2\x80\xA6";
            item.placeholder = true;
        }
        page.items.push_back(std::move(item));
    }
    return page;
}

Page EngineClient::parse_queue(const HttpResponse& response) {
    Page page;
    page.http_status = response.status;
    if (response.status == 204) {
        return page; // empty order
    }
    if (!response.ok()) {
        page.error = describe_failure(response, "Queue");
        return page;
    }
    const json::Value root = json::parse(response.body);
    auto add_entry = [&page](const json::Value& entry, bool current) {
        const std::string uri = entry["uri"].str();
        if (uri.empty()) return;
        const auto& track = entry["track"];
        ListItem item;
        if (track.is_object()) {
            item = item_from_track_json(track, uri);
        } else {
            item.uri = uri;
            item.title = "Loading\xE2\x80\xA6";
            item.placeholder = true;
        }
        const std::string provider = entry["provider"].str();
        if (current) {
            item.subtitle = "Now playing \xC2\xB7 " + item.subtitle;
        } else if (provider == "queue") {
            item.subtitle = "Queued \xC2\xB7 " + item.subtitle;
        } else if (provider == "autoplay") {
            item.subtitle = "Autoplay \xC2\xB7 " + item.subtitle;
        }
        page.items.push_back(std::move(item));
    };
    if (root["track"].is_object()) {
        page.current = 0;
        add_entry(root["track"], true);
    }
    for (const auto& entry : root["next_tracks"].items()) {
        add_entry(entry, false);
    }
    page.total = static_cast<int>(page.items.size());
    return page;
}

// ---------------------------------------------------------------------------
// Requests
// ---------------------------------------------------------------------------

void EngineClient::fetch_page(const std::string& path, ItemKind kind, PageCallback done) {
    enqueue_job([this, path, kind, done = std::move(done)]() {
        HttpClient http(http_.host(), http_.port());
        http.set_timeout_ms(15000); // library and search calls can take a while
        const HttpResponse response = http.get(path);
        Page page = parse_list(response, kind);
        // The engine gone or signed out: have the poller look again.
        if (response.transport_failed() || response.status == 204) watch_engine(15000);
        post([done, page = std::move(page)]() {
            if (done) done(page);
        });
    });
}

void EngineClient::library_playlists(int offset, int limit, PageCallback done) {
    fetch_page("/library/playlists?offset=" + std::to_string(offset) +
                   "&limit=" + std::to_string(limit),
               ItemKind::Playlist, std::move(done));
}

void EngineClient::library_albums(int offset, int limit, PageCallback done) {
    fetch_page("/library/albums?offset=" + std::to_string(offset) +
                   "&limit=" + std::to_string(limit),
               ItemKind::Album, std::move(done));
}

void EngineClient::library_artists(int offset, int limit, PageCallback done) {
    fetch_page("/library/artists?offset=" + std::to_string(offset) +
                   "&limit=" + std::to_string(limit),
               ItemKind::Artist, std::move(done));
}

void EngineClient::search(SearchType type,
                          const std::string& query,
                          int offset,
                          int limit,
                          PageCallback done) {
    const ItemKind kind = type == SearchType::Albums      ? ItemKind::Album
                          : type == SearchType::Artists   ? ItemKind::Artist
                          : type == SearchType::Playlists ? ItemKind::Playlist
                                                          : ItemKind::Track;
    fetch_page(std::string("/search/") + search_type_path(type) +
                   "?q=" + HttpClient::url_encode(query) +
                   "&offset=" + std::to_string(offset) + "&limit=" + std::to_string(limit),
               kind, std::move(done));
}

void EngineClient::context_tracks(const std::string& uri, PageCallback done) {
    enqueue_job([this, uri, done = std::move(done)]() {
        HttpClient http(http_.host(), http_.port());
        http.set_timeout_ms(8000);
        const HttpResponse response =
            http.get("/context/tracks?uri=" + HttpClient::url_encode(uri));
        Page page = parse_context_tracks(response);
        post([done, page = std::move(page)]() {
            if (done) done(page);
        });
    });
}

void EngineClient::queue(PageCallback done) {
    if (queue_driving()) {
        Page page;
        page.http_status = 200;
        auto add = [&page](const QueueEntry& entry, const char* prefix) {
            ListItem item = entry.item;
            item.uid = entry.id;
            const std::string artists = item.artist_name.empty() ? item.subtitle : item.artist_name;
            std::string all;
            for (const auto& a : item.artists) all += (all.empty() ? "" : ", ") + a.name;
            item.subtitle = std::string(prefix) + (all.empty() ? artists : all);
            page.items.push_back(std::move(item));
        };
        for (const auto& e : queue_.history) add(e, "Played \xC2\xB7 ");
        if (queue_.has_current) {
            page.current = static_cast<int>(page.items.size());
            add(queue_.current, "Now playing \xC2\xB7 ");
        }
        for (const auto& e : queue_.upcoming) {
            add(e, e.queued ? "Queued \xC2\xB7 " : e.autoplay ? "Autoplay \xC2\xB7 " : "");
        }
        page.total = static_cast<int>(page.items.size());
        post([done, page]() {
            if (done) done(page);
        });
        return;
    }
    if (soloist_) {
        // Current entry + Soloist's upcoming list (asks for a fresh one too).
        soloist_->request_queue(50);
        Page page;
        page.http_status = soloist_ready() ? 200 : 0;
        if (!soloist_ready()) {
            page.error = "Spotify Soloist is not connected";
        } else {
            const SoloistState& st = soloist_->state();
            // Played songs (oldest first), the current one, then what's next.
            page.items.insert(page.items.end(), st.previous.begin(), st.previous.end());
            if (st.has_item) {
                ListItem current;
                current.uri = st.item.uri;
                current.title = st.item.name;
                current.subtitle = "Now playing \xC2\xB7 " + st.item.artists;
                current.duration_ms = st.item.duration_ms;
                current.album_uri = st.item.album_uri;
                current.album_name = st.item.album;
                current.artist_uri = st.item.artist_uri;
                current.artist_name = st.item.artists.substr(0, st.item.artists.find(", "));
                current.artists = st.item.artist_list;
                page.current = static_cast<int>(page.items.size());
                page.items.push_back(current);
            }
            for (const auto& item : st.upcoming) page.items.push_back(item);
            page.total = static_cast<int>(page.items.size());
        }
        post([done, page]() {
            if (done) done(page);
        });
        return;
    }
    enqueue_job([this, done = std::move(done)]() {
        const HttpResponse response = http_.get("/player/queue");
        Page page = parse_queue(response);
        post([done, page = std::move(page)]() {
            if (done) done(page);
        });
    });
}

void EngineClient::post_command(const std::string& path, const std::string& body, DoneCallback done) {
    enqueue_job([this, path, body, done = std::move(done)]() {
        const HttpResponse response = http_.post(path, body);
        if (done) {
            post([done, response]() { done(response); });
        }
        poke();
    });
}

void EngineClient::play(const std::string& uri, const std::string& skip_to_uri, DoneCallback done) {
    if (queue_available()) {
        const ItemKind kind = kind_from_uri(uri);
        ListItem start;
        start.uri = skip_to_uri.empty() ? uri : skip_to_uri;
        if (kind == ItemKind::Track || kind == ItemKind::Episode) {
            play_track(start, std::move(done));
        } else {
            play_list(uri, "", skip_to_uri.empty() ? nullptr : &start, -1, -1, std::move(done));
        }
        return;
    }
    if (soloist_) {
        // A play sent while another device holds the session is accepted but
        // never plays here: take over first.
        if (!soloist_->state().is_active) soloist_->activate();
        const bool sent = soloist_->play(skip_to_uri.empty() ? uri : skip_to_uri);
        if (sent) soloist_->apply_local_status("buffering");
        post_result(std::move(done), sent);
        return;
    }
    json::Value body = json::Value::make_object();
    body.set("uri", json::Value::make_string(uri));
    if (!skip_to_uri.empty()) {
        body.set("skip_to_uri", json::Value::make_string(skip_to_uri));
    }
    post_command("/player/play", body.dump(), std::move(done));
}

void EngineClient::pause() {
    if (soloist_) {
        soloist_->pause();
        soloist_->apply_local_status("paused");
        mark_local_change();
        merge_soloist();
        ++status_generation_;
        return;
    }
    if (state_ == EngineState::Ready && status_.has_track) apply_local_paused(true);
    post_command("/player/pause", "");
}

void EngineClient::play_pause() {
    if (soloist_) {
        const bool playing = soloist_->state().status == "playing" || soloist_->state().status == "buffering";
        if (!playing && queue_available() && queue_.resume) {
            // Up Next from the last time ZeroSpot was open: from where it was.
            queue_.resume = false;
            queue_command("/resume", json::Value::make_object());
            return;
        }
        if (playing) {
            soloist_->pause();
            soloist_->apply_local_status("paused");
        } else {
            if (!soloist_->state().is_active) soloist_->activate();
            soloist_->play();
            soloist_->apply_local_status("playing");
        }
        mark_local_change();
        merge_soloist();
        ++status_generation_;
        return;
    }
    if (state_ == EngineState::Ready && status_.has_track) {
        apply_local_paused(!status_.paused);
    }
    post_command("/player/playpause", "");
}

void EngineClient::next(const std::string& uri) {
    if (queue_available()) {
        // Up Next decides what plays next ({uri}: on to that song of
        // Spotify's own list, when that is what plays).
        json::Value body = json::Value::make_object();
        if (!uri.empty()) body.set("uri", json::Value::make_string(uri));
        queue_command("/next", body);
        return;
    }
    if (soloist_) {
        // Soloist cannot jump to a queue entry; skip forward to it.
        int skips = 1;
        if (!uri.empty()) {
            const auto& upcoming = soloist_->state().upcoming;
            for (size_t i = 0; i < upcoming.size(); ++i) {
                if (upcoming[i].uri == uri) {
                    skips = static_cast<int>(i) + 1;
                    break;
                }
            }
        }
        for (int i = 0; i < std::min(skips, 30); ++i) soloist_->skip_next();
        return;
    }
    std::string body;
    if (!uri.empty()) {
        json::Value value = json::Value::make_object();
        value.set("uri", json::Value::make_string(uri));
        body = value.dump();
    }
    post_command("/player/next", body);
}

void EngineClient::prev() {
    if (queue_available()) {
        queue_command("/prev", json::Value::make_object());
        return;
    }
    if (soloist_) {
        soloist_->skip_prev();
        return;
    }
    post_command("/player/prev", "");
}

void EngineClient::seek(int64_t position_ms, bool relative) {
    if (soloist_) {
        int64_t target = relative ? soloist_->position_ms() + position_ms : position_ms;
        if (status_.track.duration_ms > 0) target = std::min(target, status_.track.duration_ms - 500);
        target = std::max<int64_t>(target, 0);
        const uint64_t now = monotonic_ms();
        if (now - last_seek_sent_ms_ >= kSeekSendMs) {
            soloist_->seek(target);
            last_seek_sent_ms_ = now;
            pending_seek_ms_ = -1;
        } else {
            pending_seek_ms_ = target; // sent by pump() shortly
            pending_seek_uri_ = soloist_->state().item.uri;
        }
        soloist_->apply_local_position(target);
        mark_local_change();
        merge_soloist();
        ++status_generation_;
        return;
    }
    json::Value body = json::Value::make_object();
    body.set("position", json::Value::make_number(static_cast<double>(position_ms)));
    body.set("relative", json::Value::make_bool(relative));
    if (status_.has_track) {
        const int64_t target = relative ? estimated_position_ms() + position_ms : position_ms;
        status_.track.position_ms = std::clamp<int64_t>(target, 0, status_.track.duration_ms);
        status_.received_at_ms = monotonic_ms();
        mark_local_change();
    }
    post_command("/player/seek", body.dump());
}

void EngineClient::set_volume(int volume, bool relative) {
    if (soloist_) {
        const int target = std::clamp(relative ? soloist_->state().volume + volume : volume, 0, 100);
        soloist_->set_volume(target);
        soloist_->apply_local_volume(target);
        mark_local_change();
        merge_soloist();
        ++status_generation_;
        return;
    }
    json::Value body = json::Value::make_object();
    body.set("volume", json::Value::make_number(volume));
    body.set("relative", json::Value::make_bool(relative));
    apply_local_volume(relative ? status_.volume + volume : volume);
    post_command("/player/volume", body.dump());
}

void EngineClient::set_shuffle(bool enabled) {
    if (queue_available()) {
        json::Value body = json::Value::make_object();
        body.set("enabled", json::Value::make_bool(enabled));
        queue_.shuffle = enabled; // shown right away
        status_.shuffle = enabled;
        queue_command("/shuffle", body);
        return;
    }
    if (soloist_) {
        soloist_->set_shuffle(enabled);
        status_.shuffle = enabled;
        mark_local_change();
        return;
    }
    json::Value body = json::Value::make_object();
    body.set("shuffle_context", json::Value::make_bool(enabled));
    status_.shuffle = enabled;
    mark_local_change();
    post_command("/player/shuffle_context", body.dump());
}

void EngineClient::set_repeat(bool context, bool track) {
    // Through Up Next even when it isn't playing its own list: it passes the
    // setting on to Soloist and does repeat one itself where Spotify won't
    // (Spotify's autoplay).
    if (queue_available()) {
        json::Value body = json::Value::make_object();
        const char* mode = track ? "track" : context ? "context" : "off";
        body.set("mode", json::Value::make_string(mode));
        queue_.repeat = mode;
        status_.repeat_context = context && !track;
        status_.repeat_track = track;
        queue_command("/repeat", body);
        return;
    }
    if (soloist_) {
        soloist_->set_repeat(track ? "track" : context ? "context" : "off");
        status_.repeat_context = context && !track;
        status_.repeat_track = track;
        mark_local_change();
        return;
    }
    json::Value context_body = json::Value::make_object();
    context_body.set("repeat_context", json::Value::make_bool(context));
    json::Value track_body = json::Value::make_object();
    track_body.set("repeat_track", json::Value::make_bool(track));
    status_.repeat_context = context;
    status_.repeat_track = track;
    mark_local_change();
    post_command("/player/repeat_context", context_body.dump());
    post_command("/player/repeat_track", track_body.dump());
}

void EngineClient::queue_command(const std::string& path, const json::Value& body, DoneCallback done) {
    const std::string text = body.dump();
    const uint16_t port = queue_port_;
    queue_refetch_ = true; // Up Next is about to differ from the last poll
    enqueue_job([this, path, text, port, done = std::move(done)]() {
        HttpClient http("127.0.0.1", port);
        http.set_timeout_ms(4000);
        const HttpResponse response = http.post(path, text);
        post([this, response, done]() {
            queue_refetch_ = true;
            if (response.status == 200) {
                QueueSnapshot snapshot = snapshot_from_json(json::parse(response.body));
                if (snapshot.reachable &&
                    !(queue_.reachable && snapshot.instance == queue_.instance &&
                      snapshot.generation < queue_.generation)) {
                    queue_ = std::move(snapshot);
                    last_queue_change_ms_ = monotonic_ms();
                    merge_soloist();
                    ++status_generation_;
                }
            }
            if (done) done(response);
        });
    });
}

void EngineClient::set_sleep_timer(int minutes, bool end_of_song, DoneCallback done) {
    if (!queue_available()) {
        post_result(std::move(done), false);
        return;
    }
    json::Value body = json::Value::make_object();
    if (end_of_song) body.set("end_of_song", json::Value::make_bool(true));
    else if (minutes > 0) body.set("minutes", json::Value::make_number(minutes));
    queue_command("/sleep", body, std::move(done));
}

void EngineClient::set_autoplay(bool upnext, DoneCallback done) {
    if (!queue_available()) {
        post_result(std::move(done), false);
        return;
    }
    json::Value body = json::Value::make_object();
    body.set("mode", json::Value::make_string(upnext ? "upnext" : "spotify"));
    queue_command("/autoplay", body, std::move(done));
}

void EngineClient::add_to_queue(const ListItem& item, bool next, DoneCallback done) {
    if (queue_available()) {
        json::Value body = json::Value::make_object();
        body.set("item", item_to_json(item));
        body.set("next", json::Value::make_bool(next));
        queue_command("/queue", body, std::move(done));
        return;
    }
    if (soloist_) {
        const bool sent = soloist_->add_to_queue(item.uri);
        if (sent) soloist_->request_queue(50);
        post_result(std::move(done), sent);
        return;
    }
    json::Value body = json::Value::make_object();
    body.set("uri", json::Value::make_string(item.uri));
    post_command("/player/add_to_queue", body.dump(), std::move(done));
}

void EngineClient::play_list(const std::string& context_uri, const std::string& context_name, const ListItem* start,
                             int start_index, int shuffle, DoneCallback done) {
    if (queue_available()) {
        json::Value body = json::Value::make_object();
        body.set("context_uri", json::Value::make_string(context_uri));
        body.set("context_name", json::Value::make_string(context_name));
        if (start) body.set("start", item_to_json(*start));
        body.set("start_index", json::Value::make_number(start_index));
        if (shuffle >= 0) body.set("shuffle", json::Value::make_bool(shuffle == 1));
        queue_command("/play", body, std::move(done));
        return;
    }
    // Without the queue service (or go-librespot playing): the player's own list.
    if (shuffle >= 0) set_shuffle(shuffle == 1);
    play(context_uri, start ? start->uri : "", std::move(done));
}

void EngineClient::play_track(const ListItem& item, DoneCallback done) {
    if (queue_available()) {
        json::Value body = json::Value::make_object();
        body.set("start", item_to_json(item));
        queue_command("/play", body, std::move(done));
        return;
    }
    play(item.uri, "", std::move(done));
}

void EngineClient::remove_from_queue(const ListItem& item, DoneCallback done) {
    if (!queue_available() || item.uid.empty()) {
        post_result(std::move(done), false);
        return;
    }
    json::Value body = json::Value::make_object();
    body.set("id", json::Value::make_string(item.uid));
    queue_command("/remove", body, std::move(done));
}

void EngineClient::jump_to(const ListItem& item, DoneCallback done) {
    // Up Next shows the service's list only while it drives playback; then
    // its ids are the service's. Otherwise the rows are Soloist's own list
    // (e.g. Spotify's autoplay after a playlist ends), whose ids the service
    // doesn't know.
    if (queue_driving() && !item.uid.empty()) {
        json::Value body = json::Value::make_object();
        body.set("id", json::Value::make_string(item.uid));
        queue_command("/jump", body, std::move(done));
        return;
    }
    // Otherwise skip forward to the song in Soloist.
    next(item.uri);
    post_result(std::move(done), soloist_ != nullptr);
}

void EngineClient::stop_all() {
    // Hold Esc: the music stops; Up Next stays for next time.
    pause();
}

void EngineClient::clear_queue(DoneCallback done) {
    if (!queue_available()) {
        post_result(std::move(done), false);
        return;
    }
    queue_command("/clear", json::Value::make_object(), std::move(done));
}

void EngineClient::add_list_to_queue(const std::string& context_uri, const std::string& context_name, bool next,
                                     DoneCallback done) {
    if (!queue_available()) {
        // Without the queue service a list can't be queued: play it.
        play(context_uri, "", std::move(done));
        return;
    }
    json::Value body = json::Value::make_object();
    body.set("context_uri", json::Value::make_string(context_uri));
    body.set("context_name", json::Value::make_string(context_name));
    body.set("next", json::Value::make_bool(next));
    queue_command("/queue", body, std::move(done));
}

void EngineClient::play_now_keep_queue(const ListItem& item, DoneCallback done) {
    if (!queue_available()) {
        play_track(item, std::move(done));
        return;
    }
    json::Value body = json::Value::make_object();
    body.set("item", item_to_json(item));
    body.set("now", json::Value::make_bool(true));
    queue_command("/queue", body, std::move(done));
}

void EngineClient::restart_song() {
    if (!status_.has_track) return;
    const bool paused = status_.paused;
    seek(0, false);
    if (paused) play_pause();
}

void EngineClient::is_liked(const std::string& track_uri, BoolCallback done) {
    enqueue_job([this, track_uri, done = std::move(done)]() {
        const HttpResponse response =
            http_.get("/library/liked?uris=" + HttpClient::url_encode(track_uri));
        bool ok = response.status == 200;
        bool liked = false;
        if (ok) {
            const json::Value root = json::parse(response.body);
            for (const auto& item : root["items"].items()) {
                if (item["uri"].str() == track_uri) {
                    liked = item["liked"].boolean();
                }
            }
        }
        post([done, ok, liked]() {
            if (done) done(ok, liked);
        });
    });
}

void EngineClient::set_liked(const std::string& track_uri, bool liked, BoolCallback done) {
    json::Value body = json::Value::make_object();
    body.set("uris", json::Value::make_array().push(json::Value::make_string(track_uri)));
    body.set("liked", json::Value::make_bool(liked));
    post_command("/library/liked", body.dump(), [done, liked](const HttpResponse& response) {
        if (done) done(response.ok(), liked);
    });
}

void EngineClient::playlist_contains(const std::string& playlist_uri, const std::string& track_uri,
                                     BoolCallback done) {
    enqueue_job([this, playlist_uri, track_uri, done = std::move(done)]() {
        const HttpResponse response = http_.get("/library/playlists/contains?playlist_uri=" +
                                                HttpClient::url_encode(playlist_uri) +
                                                "&uris=" + HttpClient::url_encode(track_uri));
        const bool ok = response.status == 200;
        bool contained = false;
        if (ok) {
            const json::Value root = json::parse(response.body); // keep alive while iterating
            for (const auto& item : root["items"].items()) {
                if (item["uri"].str() == track_uri) contained = item["contained"].boolean();
            }
        }
        post([done, ok, contained]() {
            if (done) done(ok, contained);
        });
    });
}

void EngineClient::add_to_playlist(const std::string& playlist_uri, const std::string& track_uri,
                                   DoneCallback done) {
    json::Value body = json::Value::make_object();
    body.set("playlist_uri", json::Value::make_string(playlist_uri));
    body.set("uris", json::Value::make_array().push(json::Value::make_string(track_uri)));
    post_command("/library/playlists/add_tracks", body.dump(), std::move(done));
}

void EngineClient::remove_from_playlist(const std::string& playlist_uri, const std::string& track_uri,
                                        DoneCallback done, int position) {
    json::Value body = json::Value::make_object();
    body.set("playlist_uri", json::Value::make_string(playlist_uri));
    body.set("uri", json::Value::make_string(track_uri));
    if (position >= 0) body.set("position", json::Value::make_number(position));
    post_command("/library/playlists/remove_track", body.dump(), std::move(done));
}

void EngineClient::create_playlist(const std::string& name, CreatedCallback done) {
    json::Value body = json::Value::make_object();
    body.set("name", json::Value::make_string(name));
    post_command("/library/playlists/create", body.dump(), [done](const HttpResponse& response) {
        // 409: created but not yet in the library list; it still exists.
        const bool ok = response.status == 200 || response.status == 409;
        const std::string uri = ok ? json::parse(response.body)["uri"].str() : std::string();
        if (done) done(ok && !uri.empty(), uri);
    });
}

void EngineClient::mark_local_change() {
    last_local_change_ms_ = monotonic_ms();
}

void EngineClient::apply_local_paused(bool paused) {
    mark_local_change();
    status_.track.position_ms = estimated_position_ms();
    status_.received_at_ms = monotonic_ms();
    status_.paused = paused;
    ++status_generation_;
}

void EngineClient::apply_local_volume(int volume) {
    mark_local_change();
    status_.volume = std::clamp(volume, 0, status_.volume_steps);
    ++status_generation_;
}

} // namespace spotify
