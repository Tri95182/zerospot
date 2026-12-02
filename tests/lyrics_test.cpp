// SPDX-FileCopyrightText: 2026 ZeroSpot contributors
// SPDX-License-Identifier: MIT
//
// Lyrics parser + LyricsService against tools/mock_engine.py (mock LRCLIB):
//   python3 tools/mock_engine.py --port 3999 &
//   g++ -std=c++17 -Isrc/spotify tests/lyrics_test.cpp src/spotify/*.cpp -lpthread -o lyrics_test
//   ./lyrics_test 3999

#include "lyrics.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

#include <unistd.h>

using namespace spotify;

static int failures = 0;

static void check(const char* name, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", name);
    if (!ok) ++failures;
}

// Fields by name: Track may gain members.
static Track make_track(const char* uri, const char* name, const char* artists, const char* album, int64_t duration_ms) {
    Track t;
    t.uri = uri;
    t.name = name;
    t.artists = artists;
    t.album = album;
    t.duration_ms = duration_ms;
    return t;
}

static Lyrics wait_for(LyricsService& service, const Track& track) {
    Lyrics result;
    bool done = false;
    service.fetch(track, [&](const Lyrics& lyrics) {
        result = lyrics;
        done = true;
    });
    for (int i = 0; i < 300 && !done; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        service.pump();
    }
    return result;
}

int main(int argc, char** argv) {
    // --- Parser -------------------------------------------------------------------
    const auto lines = parse_lrc(
        "[ar:Someone]\n[ti:Title]\n[00:12.50] second\r\n[00:01.00]first\n"
        "[01:02.345][00:20.00] twice\nno tag here\n[00:30.00]\n[bad] x\n");
    check("lrc: metadata and untagged lines skipped", lines.size() == 5);
    check("lrc: sorted by time", lines.size() == 5 && lines[0].text == "first" && lines[0].time_ms == 1000 &&
                                     lines[1].time_ms == 12500 && lines[1].text == "second");
    check("lrc: several tags on one line", lines.size() == 5 && lines[2].time_ms == 20000 &&
                                               lines[4].time_ms == 62345 && lines[4].text == "twice");
    check("lrc: empty line kept (instrumental gap)", lines.size() == 5 && lines[3].text.empty());
    check("current line before start", current_line(lines, 500) == -1);
    check("current line exact", current_line(lines, 12500) == 1);
    check("current line between", current_line(lines, 25000) == 2);
    check("current line after end", current_line(lines, 999999) == 4);
    const auto plain = split_plain("one\r\n\ntwo\n\n\n");
    check("plain: keeps blank lines inside, trims the end", plain.size() == 3 && plain[1].text.empty() &&
                                                                plain[2].text == "two" && plain[0].time_ms == -1);

    if (argc < 2) {
        std::printf(failures ? "%d failed\n" : "parser passed (no mock port given)\n", failures);
        return failures ? 1 : 0;
    }

    // --- Service against the mock LRCLIB ---------------------------------------------
    const std::string cache = std::filesystem::temp_directory_path() / ("zerospot-lyrics-test-" + std::to_string(::getpid()));
    std::filesystem::remove_all(cache);
    ::setenv("ZEROSPOT_LYRICS_URL", ("http://127.0.0.1:" + std::string(argv[1])).c_str(), 1);
    {
        LyricsService service(cache);
        service.start();
        check("curl available", service.available());

        Track synced = make_track("spotify:track:aaa", "Golden Hours - Remastered 2011", "Kaito Mori, Nova Lines", "Glass", 200000);
        Lyrics a = wait_for(service, synced);
        check("exact match gives synced lyrics", a.kind == Lyrics::Kind::Synced && a.lines.size() > 20 &&
                                                     a.track_uri == synced.uri);
        check("synced lines are timed", !a.lines.empty() && a.lines[0].time_ms == 2000);

        Track paper = make_track("spotify:track:bbb", "Paper Satellite (feat. X)", "Juniper & Ash", "Hours", 201000);
        Lyrics b = wait_for(service, paper);
        check("search fallback gives plain lyrics", b.kind == Lyrics::Kind::Plain && b.lines.size() > 10 &&
                                                        b.lines[0].time_ms == -1);

        Track ocean = make_track("spotify:track:ccc", "Ocean Echoes", "Nobody", "", 150000);
        Lyrics c = wait_for(service, ocean);
        check("missing song is NotFound", c.kind == Lyrics::Kind::NotFound);

        // Served from the cache now, even with the server unreachable.
        ::setenv("ZEROSPOT_LYRICS_URL", "http://127.0.0.1:1", 1);
        LyricsService offline(cache);
        offline.start();
        Lyrics a2 = wait_for(offline, synced);
        check("cache hit works offline", a2.kind == Lyrics::Kind::Synced && a2.lines.size() == a.lines.size() &&
                                             a2.lines[5].time_ms == a.lines[5].time_ms &&
                                             a2.lines[5].text == a.lines[5].text);
        Lyrics c2 = wait_for(offline, ocean);
        check("not-found is cached too", c2.kind == Lyrics::Kind::NotFound);
        Track fresh = make_track("spotify:track:ddd", "Golden Glass", "Kaito Mori", "", 200000);
        Lyrics d = wait_for(offline, fresh);
        check("no network and no cache is Error", d.kind == Lyrics::Kind::Error);
    }
    std::filesystem::remove_all(cache);
    std::printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
