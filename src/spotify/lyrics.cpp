/*
 * SPDX-FileCopyrightText: 2026 ZeroTune contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "lyrics.h"

#include "http_client.h"
#include "json.h"

#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

extern char** environ;

namespace spotify {
namespace {

constexpr size_t kMaxCachedFiles = 1000;   // a few KB each
constexpr long kNotFoundRetrySeconds = 7 * 24 * 3600;
constexpr const char* kUserAgent = "ZeroTune/1.0 (https://github.com/Tri95182/zerotune)";

uint64_t fnv1a(const std::string& text) {
    uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    return hash;
}

bool find_in_path(const char* name) {
    const char* path = std::getenv("PATH");
    std::string paths = path ? path : "/usr/local/bin:/usr/bin:/bin";
    size_t start = 0;
    while (start <= paths.size()) {
        const size_t end = paths.find(':', start);
        const std::string dir = paths.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!dir.empty() && ::access((dir + "/" + name).c_str(), X_OK) == 0) return true;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return false;
}

std::string trim(const std::string& text) {
    size_t begin = 0, end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
    return text.substr(begin, end - begin);
}

// "Song - Remastered 2011" / "Song (feat. X)" -> "Song", for the fuzzy search.
std::string base_title(const std::string& title) {
    std::string out = title;
    for (const char* cut : {" - ", " (feat", " (with", " [feat"}) {
        const size_t at = out.find(cut);
        if (at != std::string::npos && at > 0) out.resize(at);
    }
    return trim(out);
}

std::string first_artist(const std::string& artists) {
    const size_t comma = artists.find(", ");
    return comma == std::string::npos ? artists : artists.substr(0, comma);
}

const char* kind_name(Lyrics::Kind kind) {
    switch (kind) {
        case Lyrics::Kind::Synced: return "synced";
        case Lyrics::Kind::Plain: return "plain";
        case Lyrics::Kind::Instrumental: return "instrumental";
        case Lyrics::Kind::NotFound: return "notfound";
        case Lyrics::Kind::Error: return "error";
    }
    return "error";
}

// LRCLIB record -> Lyrics (synced preferred over plain).
bool from_record(const json::Value& record, Lyrics& out) {
    if (!record.is_object()) return false;
    const std::string synced = record["syncedLyrics"].str();
    const std::string plain = record["plainLyrics"].str();
    if (!synced.empty()) {
        out.lines = parse_lrc(synced);
        if (!out.lines.empty()) {
            out.kind = Lyrics::Kind::Synced;
            return true;
        }
    }
    if (!plain.empty()) {
        out.lines = split_plain(plain);
        out.kind = Lyrics::Kind::Plain;
        return true;
    }
    if (record["instrumental"].boolean()) {
        out.lines.clear();
        out.kind = Lyrics::Kind::Instrumental;
        return true;
    }
    return false;
}

std::string join_lines(const std::vector<LyricLine>& lines, bool timed) {
    std::string text;
    char tag[48];
    for (const auto& line : lines) {
        if (timed) {
            const long ms = static_cast<long>(std::max<int64_t>(0, line.time_ms));
            std::snprintf(tag, sizeof tag, "[%02ld:%02ld.%02ld]", ms / 60000, (ms / 1000) % 60, (ms % 1000) / 10);
            text += tag;
        }
        text += line.text;
        text += '\n';
    }
    return text;
}

} // namespace

std::vector<LyricLine> parse_lrc(const std::string& text) {
    std::vector<LyricLine> lines;
    std::istringstream in(text);
    std::string raw;
    while (std::getline(in, raw)) {
        if (!raw.empty() && raw.back() == '\r') raw.pop_back();
        std::vector<int64_t> times;
        size_t pos = 0;
        while (pos < raw.size() && raw[pos] == '[') {
            const size_t close = raw.find(']', pos);
            if (close == std::string::npos) break;
            const std::string tag = raw.substr(pos + 1, close - pos - 1);
            int minutes = 0;
            double seconds = 0;
            char extra = 0;
            if (std::sscanf(tag.c_str(), "%d:%lf%c", &minutes, &seconds, &extra) == 2 && minutes >= 0 &&
                seconds >= 0 && seconds < 60) {
                times.push_back(static_cast<int64_t>(minutes) * 60000 + static_cast<int64_t>(seconds * 1000 + 0.5));
            } else if (times.empty()) {
                break; // [ar:...] metadata, or not a tag at all
            }
            pos = close + 1;
        }
        if (times.empty()) continue;
        const std::string lyric = trim(raw.substr(pos));
        for (int64_t t : times) lines.push_back({t, lyric});
    }
    std::stable_sort(lines.begin(), lines.end(),
                     [](const LyricLine& a, const LyricLine& b) { return a.time_ms < b.time_ms; });
    return lines;
}

std::vector<LyricLine> split_plain(const std::string& text) {
    std::vector<LyricLine> lines;
    std::istringstream in(text);
    std::string raw;
    while (std::getline(in, raw)) {
        if (!raw.empty() && raw.back() == '\r') raw.pop_back();
        lines.push_back({-1, trim(raw)});
    }
    while (!lines.empty() && lines.back().text.empty()) lines.pop_back();
    return lines;
}

int current_line(const std::vector<LyricLine>& lines, int64_t position_ms) {
    int index = -1;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].time_ms > position_ms) break;
        index = static_cast<int>(i);
    }
    return index;
}

std::string LyricsService::default_cache_dir() {
    if (const char* cache = std::getenv("XDG_CACHE_HOME")) {
        if (cache[0] == '/') return std::string(cache) + "/zerotune/lyrics";
    }
    if (const char* home = std::getenv("HOME")) {
        if (home[0] == '/') return std::string(home) + "/.cache/zerotune/lyrics";
    }
    return "/tmp/zerotune-lyrics-" + std::to_string(::getuid());
}

LyricsService::LyricsService(std::string cache_dir) : dir_(std::move(cache_dir)) {
    base_url_ = "https://lrclib.net";
    // Tests point this at a local mock (plain HTTP allowed only then).
    if (const char* url = std::getenv("ZEROTUNE_LYRICS_URL")) {
        if (url[0]) {
            base_url_ = url;
            allow_http_ = true;
        }
    }
}

LyricsService::~LyricsService() {
    stop();
}

void LyricsService::start() {
    if (running_) return;
    available_ = find_in_path("curl");
    if (!available_) return;
    std::error_code ec;
    std::filesystem::create_directories(dir_, ec);
    if (ec || ::access(dir_.c_str(), W_OK) != 0) {
        dir_ = "/tmp/zerotune-lyrics-" + std::to_string(::getuid());
        std::filesystem::create_directories(dir_, ec);
    }
    ::chmod(dir_.c_str(), 0700);
    running_ = true;
    thread_ = std::thread([this] { loop(); });
}

void LyricsService::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) return;
        running_ = false;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void LyricsService::fetch(const Track& track, Callback done) {
    if (!available_) {
        Lyrics lyrics;
        lyrics.kind = Lyrics::Kind::Error;
        lyrics.track_uri = track.uri;
        std::lock_guard<std::mutex> lock(done_mutex_);
        completed_.push_back([done = std::move(done), lyrics] { done(lyrics); });
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.clear(); // only the newest song matters
        queue_.push_back({track, std::move(done)});
    }
    cv_.notify_one();
}

void LyricsService::pump() {
    std::vector<std::function<void()>> ready;
    {
        std::lock_guard<std::mutex> lock(done_mutex_);
        ready.swap(completed_);
    }
    for (auto& fn : ready) fn();
}

void LyricsService::loop() {
    for (;;) {
        Request request;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return !running_ || !queue_.empty(); });
            if (!running_) return;
            request = std::move(queue_.front());
            queue_.pop_front();
        }
        Lyrics lyrics = lookup(request.track);
        lyrics.track_uri = request.track.uri;
        std::lock_guard<std::mutex> lock(done_mutex_);
        completed_.push_back([done = std::move(request.done), lyrics] { done(lyrics); });
    }
}

Lyrics LyricsService::lookup(const Track& track) {
    Lyrics lyrics;
    if (read_cache(track, lyrics)) return lyrics;

    const std::string artist = first_artist(track.artists);
    const long duration = static_cast<long>((track.duration_ms + 500) / 1000);
    std::string body;

    // 1. Exact match on title, artist, album and length (±2 s on LRCLIB's side).
    std::string url = base_url_ + "/api/get?track_name=" + HttpClient::url_encode(track.name) +
                      "&artist_name=" + HttpClient::url_encode(artist);
    if (!track.album.empty()) url += "&album_name=" + HttpClient::url_encode(track.album);
    if (duration > 0) url += "&duration=" + std::to_string(duration);
    int status = http_get(url, body);
    if (status == 200 && from_record(json::parse(body), lyrics)) {
        write_cache(track, lyrics);
        return lyrics;
    }
    if (status != 200 && status != 404) {
        lyrics.kind = Lyrics::Kind::Error;
        return lyrics;
    }

    // 2. Search by base title + artist, keep a result of about the same length.
    url = base_url_ + "/api/search?track_name=" + HttpClient::url_encode(base_title(track.name)) +
          "&artist_name=" + HttpClient::url_encode(artist);
    status = http_get(url, body);
    if (status != 200) {
        lyrics.kind = status == 404 ? Lyrics::Kind::NotFound : Lyrics::Kind::Error;
        if (lyrics.kind == Lyrics::Kind::NotFound) write_cache(track, lyrics);
        return lyrics;
    }
    const json::Value results = json::parse(body);
    const json::Value* best = nullptr;
    if (results.is_array()) {
        for (const auto& record : results.items()) {
            const double length = record["duration"].num(-1);
            if (duration > 0 && length >= 0 && std::abs(length - static_cast<double>(duration)) > 3.0) continue;
            if (!best) best = &record;
            if (!record["syncedLyrics"].str().empty()) {
                best = &record;
                break;
            }
        }
    }
    lyrics = Lyrics{};
    if (!best || !from_record(*best, lyrics)) lyrics.kind = Lyrics::Kind::NotFound;
    write_cache(track, lyrics);
    return lyrics;
}

std::string LyricsService::cache_path(const Track& track) const {
    const std::string key = track.uri.empty() ? track.name + "\n" + track.artists : track.uri;
    char name[40];
    std::snprintf(name, sizeof name, "%016llx.json", static_cast<unsigned long long>(fnv1a(key)));
    return dir_ + "/" + name;
}

bool LyricsService::read_cache(const Track& track, Lyrics& out) const {
    const std::string path = cache_path(track);
    std::ifstream in(path);
    if (!in) return false;
    // Used again: keep it (pruning drops the least recently used).
    std::error_code ec;
    std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ec);
    std::stringstream buffer;
    buffer << in.rdbuf();
    const json::Value v = json::parse(buffer.str());
    if (!v.is_object()) return false;
    const std::string kind = v["kind"].str();
    const std::string text = v["text"].str();
    if (kind == "synced") {
        out.kind = Lyrics::Kind::Synced;
        out.lines = parse_lrc(text);
    } else if (kind == "plain") {
        out.kind = Lyrics::Kind::Plain;
        out.lines = split_plain(text);
    } else if (kind == "instrumental") {
        out.kind = Lyrics::Kind::Instrumental;
    } else if (kind == "notfound") {
        // Someone may add the song to LRCLIB later: look again after a week.
        if (std::time(nullptr) - static_cast<long>(v["at"].i64()) > kNotFoundRetrySeconds) return false;
        out.kind = Lyrics::Kind::NotFound;
    } else {
        return false;
    }
    return true;
}

void LyricsService::write_cache(const Track& track, const Lyrics& lyrics) const {
    if (lyrics.kind == Lyrics::Kind::Error) return;
    prune();
    json::Value v = json::Value::make_object();
    v.set("kind", json::Value::make_string(kind_name(lyrics.kind)));
    v.set("text", json::Value::make_string(join_lines(lyrics.lines, lyrics.kind == Lyrics::Kind::Synced)));
    v.set("at", json::Value::make_number(static_cast<double>(std::time(nullptr))));
    const std::string path = cache_path(track);
    const std::string partial = path + ".part";
    {
        std::ofstream out(partial, std::ios::trunc);
        if (!out) return;
        out << v.dump();
        if (!out) return;
    }
    std::rename(partial.c_str(), path.c_str());
}

void LyricsService::prune() const {
    std::error_code ec;
    std::vector<std::filesystem::directory_entry> files;
    for (const auto& entry : std::filesystem::directory_iterator(dir_, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        // Leftovers of an interrupted download.
        if (entry.path().extension() == ".part") {
            const auto age = std::filesystem::file_time_type::clock::now() - entry.last_write_time(ec);
            if (!ec && age > std::chrono::hours(1)) std::filesystem::remove(entry.path(), ec);
            continue;
        }
        files.push_back(entry);
    }
    if (files.size() < kMaxCachedFiles) return;
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
        std::error_code e1, e2;
        return a.last_write_time(e1) < b.last_write_time(e2);
    });
    for (size_t i = 0; i + kMaxCachedFiles / 2 < files.size(); ++i) {
        std::filesystem::remove(files[i].path(), ec);
    }
}

int LyricsService::http_get(const std::string& url, std::string& body) const {
    body.clear();
    if (url.find_first_of(" \n\r\t") != std::string::npos) return 0;
    char tmpl[] = "/tmp/zerotune-lyrics-XXXXXX";
    const int fd = ::mkstemp(tmpl);
    if (fd < 0) return 0;
    ::close(fd);
    const std::string out_path = tmpl;

    int pipe_fds[2];
    if (::pipe(pipe_fds) != 0) {
        std::remove(out_path.c_str());
        return 0;
    }
    std::vector<std::string> args = {
        "curl", "-sS", "--max-time", "10", "--max-filesize", "1000000",
        "--proto", allow_http_ ? "=http,https" : "=https",
        "-A", kUserAgent, "-o", out_path, "-w", "%{http_code}", "--", url,
    };
    std::vector<char*> argv;
    for (auto& arg : args) argv.push_back(arg.data());
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, pipe_fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&actions, pipe_fds[0]);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    pid_t pid = 0;
    const int rc = ::posix_spawnp(&pid, "curl", &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    ::close(pipe_fds[1]);
    if (rc != 0) {
        ::close(pipe_fds[0]);
        std::remove(out_path.c_str());
        return 0;
    }
    std::string code;
    char buf[64];
    ssize_t n;
    while ((n = ::read(pipe_fds[0], buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR)) {
        if (n > 0) code.append(buf, static_cast<size_t>(n));
    }
    ::close(pipe_fds[0]);
    int wstatus = 0;
    while (::waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {
    }
    std::ifstream in(out_path);
    if (in) {
        std::stringstream buffer;
        buffer << in.rdbuf();
        body = buffer.str();
    }
    std::remove(out_path.c_str());
    if (!WIFEXITED(wstatus) || WEXITSTATUS(wstatus) != 0) return 0;
    return std::atoi(code.c_str());
}

} // namespace spotify
