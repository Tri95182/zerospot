/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "models.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace spotify {

struct LyricLine {
    int64_t time_ms{-1}; // -1 for plain (untimed) lyrics
    std::string text;
};

struct Lyrics {
    enum class Kind { Synced, Plain, Instrumental, NotFound, Error };
    Kind kind{Kind::NotFound};
    std::vector<LyricLine> lines;
    std::string track_uri;
};

// "[01:02.50] text" lines (several tags per line allowed, [ar:..] style
// metadata skipped), sorted by time.
std::vector<LyricLine> parse_lrc(const std::string& text);
std::vector<LyricLine> split_plain(const std::string& text);
// Index of the line playing at position_ms, or -1 before the first line.
int current_line(const std::vector<LyricLine>& lines, int64_t position_ms);

// Lyrics from LRCLIB (lrclib.net: free, open, no account), fetched with the
// system `curl` binary like album covers, and kept in a small disk cache so a
// song's lyrics are downloaded once. Callbacks run on the UI thread (pump()).
class LyricsService {
public:
    using Callback = std::function<void(const Lyrics&)>;

    explicit LyricsService(std::string cache_dir = default_cache_dir());
    ~LyricsService();
    LyricsService(const LyricsService&) = delete;
    LyricsService& operator=(const LyricsService&) = delete;

    void start();
    void stop();
    bool available() const { return available_; }

    // A newer request replaces any request still waiting.
    void fetch(const Track& track, Callback done);
    void pump();

    static std::string default_cache_dir();

private:
    struct Request {
        Track track;
        Callback done;
    };

    void loop();
    Lyrics lookup(const Track& track);
    bool read_cache(const Track& track, Lyrics& out) const;
    void write_cache(const Track& track, const Lyrics& lyrics) const;
    std::string cache_path(const Track& track) const;
    // GET via curl; returns the HTTP status (0 = no answer) and fills body.
    int http_get(const std::string& url, std::string& body) const;
    void prune() const;

    std::string dir_;
    std::string base_url_;
    bool allow_http_{false};
    bool available_{false};
    std::thread thread_;
    bool running_{false};
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Request> queue_;
    std::mutex done_mutex_;
    std::vector<std::function<void()>> completed_;
};

} // namespace spotify
