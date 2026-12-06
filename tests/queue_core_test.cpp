/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

// Up Next logic of the queue service (src/queue/queue_core.cpp).
// g++ -std=c++17 -Isrc/spotify -Isrc/queue tests/queue_core_test.cpp src/queue/queue_core.cpp src/spotify/*.cpp -lpthread

#include "queue_core.h"

#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

using namespace zerospot;
using spotify::ListItem;

namespace {
int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::printf("FAIL line %d: %s\n", line, what);
        ++failures;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

ListItem song(int i) {
    ListItem item;
    item.uri = "spotify:track:t" + std::to_string(i);
    item.title = "Song " + std::to_string(i);
    return item;
}

std::vector<ListItem> songs(int n) {
    std::vector<ListItem> out;
    for (int i = 0; i < n; ++i) out.push_back(song(i));
    return out;
}

std::string cur(const QueueCore& q) { return q.has_current() ? q.current().item.uri : "-"; }
} // namespace

int main() {
    {
        // Start in the middle: plays on through the whole list (not 16 songs).
        QueueCore q(1);
        q.begin_context("spotify:playlist:p", "Road Trip", song(30), 30, false);
        CHECK(cur(q) == song(30).uri);
        CHECK(!q.peek_next(true)); // list not loaded yet
        q.load_context(songs(84));
        CHECK(q.current().id == "c30");
        int played = 1;
        while (q.advance(true)) ++played;
        CHECK(played == 54); // songs 30..83
        CHECK(!q.has_current());
    }
    {
        // Queued songs go first, in order; "play next" goes before them.
        QueueCore q(1);
        q.begin_context("spotify:playlist:p", "P", song(0), 0, false);
        q.load_context(songs(5));
        q.enqueue(song(100), false);
        q.enqueue(song(101), false);
        q.enqueue(song(102), true);
        int total = 0;
        auto up = q.upcoming(10, &total);
        CHECK(total == 7);
        CHECK(up[0].item.uri == song(102).uri && up[1].item.uri == song(100).uri && up[2].item.uri == song(101).uri);
        CHECK(up[3].item.uri == song(1).uri);
        q.advance(true);
        CHECK(cur(q) == song(102).uri);
        q.advance(true);
        q.advance(true);
        q.advance(true);
        CHECK(cur(q) == song(1).uri); // back to the list where it left off
    }
    {
        // Previous goes back; a queued song you went back from stays queued.
        QueueCore q(1);
        q.begin_context("spotify:album:a", "A", song(0), 0, false);
        q.load_context(songs(4));
        q.enqueue(song(50), false);
        q.advance(false); // queued song
        CHECK(cur(q) == song(50).uri);
        CHECK(q.back());
        CHECK(cur(q) == song(0).uri);
        CHECK(q.peek_next(true)->item.uri == song(50).uri);
        CHECK(!q.back());
        // Back from a list song after a queued one: next returns to it.
        q.advance(false);
        q.advance(false);
        CHECK(cur(q) == song(1).uri);
        q.back();
        CHECK(cur(q) == song(50).uri);
        CHECK(q.peek_next(true)->item.uri == song(1).uri);
        // Removed songs stay out when shuffle is turned on and off.
        CHECK(q.remove("c2"));
        q.set_shuffle(true);
        q.set_shuffle(false);
        CHECK(q.peek_next(true)->item.uri == song(1).uri);
        q.advance(true);
        CHECK(q.peek_next(true)->item.uri == song(3).uri);
    }
    {
        // Remove and jump.
        QueueCore q(1);
        q.begin_context("spotify:playlist:p", "P", song(0), 0, false);
        q.load_context(songs(6));
        CHECK(q.remove("c1"));
        CHECK(q.peek_next(true)->item.uri == song(2).uri);
        q.enqueue(song(70), false);
        CHECK(q.remove(q.upcoming(1)[0].id));
        CHECK(q.jump("c4"));
        CHECK(cur(q) == song(4).uri);
        CHECK(q.peek_next(true)->item.uri == song(5).uri);
        CHECK(!q.jump("c99"));
    }
    {
        // Shuffle: every song once, the current one not again; off: back in order.
        QueueCore q(7);
        q.begin_context("spotify:playlist:p", "P", song(10), 10, false);
        q.load_context(songs(40));
        q.set_shuffle(true);
        std::set<std::string> seen{cur(q)};
        int count = 0;
        while (q.advance(true)) {
            seen.insert(cur(q));
            ++count;
            if (count == 5) {
                q.set_shuffle(false);
                const std::string at = cur(q);
                const int index = std::atoi(at.substr(at.rfind(":t") + 2).c_str());
                if (index + 1 < 40) CHECK(q.peek_next(true)->item.uri == song(index + 1).uri);
                q.set_shuffle(true);
            }
        }
        CHECK(seen.size() == 40);
    }
    {
        // Shuffle play without a start song starts somewhere random once loaded.
        QueueCore q(3);
        q.begin_context("spotify:playlist:p", "P", std::nullopt, -1, true);
        CHECK(!q.has_current());
        CHECK(q.load_context(songs(20)));
        CHECK(q.has_current());
        int total = 0;
        q.upcoming(100, &total);
        CHECK(total == 19);
    }
    {
        // Repeat: the list wraps; one song repeats on its own end but next skips.
        QueueCore q(1);
        q.begin_context("spotify:album:a", "A", song(2), 2, false);
        q.load_context(songs(3));
        q.set_repeat(Repeat::Context);
        q.advance(true);
        CHECK(cur(q) == song(0).uri); // wrapped after song 2
        q.set_repeat(Repeat::Track);
        CHECK(q.peek_next(true)->item.uri == song(0).uri);
        q.advance(true);
        CHECK(cur(q) == song(0).uri);
        q.advance(false);
        CHECK(cur(q) == song(1).uri);
    }
    {
        // A list whose start song isn't in it (e.g. relinked): plays it, then the list from the top.
        QueueCore q(1);
        ListItem odd = song(999);
        q.begin_context("spotify:playlist:p", "P", odd, 3, false);
        q.load_context(songs(3));
        CHECK(cur(q) == odd.uri);
        CHECK(q.peek_next(true)->item.uri == song(0).uri);
        // A metadata refresh keeps the place.
        auto more = songs(3);
        more[1].title = "Named";
        q.load_context(more);
        CHECK(q.peek_next(true)->item.uri == song(0).uri);
    }
    {
        // One song on its own, then the queue; clear forgets everything.
        QueueCore q(1);
        q.play_single(song(5));
        CHECK(!q.peek_next(true));
        q.enqueue(song(6), false);
        CHECK(q.advance(true));
        CHECK(cur(q) == song(6).uri);
        q.clear();
        CHECK(!q.has_current() && q.history().empty() && q.upcoming(5).empty());
    }
    {
        // Clear: nothing after the current song; repeat-all is turned off.
        QueueCore q(1);
        q.begin_context("spotify:playlist:p", "P", song(3), 3, false);
        q.load_context(songs(10));
        q.enqueue(song(50), false);
        q.set_repeat(Repeat::Context);
        q.clear_upcoming();
        CHECK(cur(q) == song(3).uri);
        CHECK(q.upcoming(10).empty());
        CHECK(!q.peek_next(true));
        CHECK(q.repeat() == Repeat::Off);
        CHECK(!q.advance(true));
        // A new list plays normally again.
        q.begin_context("spotify:album:a", "A", song(0), 0, false);
        q.load_context(songs(4));
        CHECK(q.peek_next(true)->item.uri == song(1).uri);
    }
    {
        // Autoplay: asked for near the end of the list, plays after it.
        QueueCore q(5);
        q.begin_context("spotify:album:a", "Album", song(7), 7, false);
        CHECK(!q.needs_autoplay()); // list still loading
        q.load_context(songs(10));
        CHECK(!q.needs_autoplay()); // 2 songs left after song 7
        CHECK(q.advance(true));      // song 8: one left
        CHECK(q.needs_autoplay());
        const auto seed = q.autoplay_seed(50);
        CHECK(!seed.empty() && seed.back() == song(8).uri);
        q.set_autoplay({song(100), song(101), song(102)});
        CHECK(!q.needs_autoplay());
        auto up = q.upcoming(10);
        CHECK(up.size() == 4 && up[0].item.uri == song(9).uri && up[1].autoplay && up[1].item.uri == song(100).uri);
        CHECK(q.advance(true) && cur(q) == song(9).uri); // the list first
        CHECK(q.peek_next(true) && q.peek_next(true)->autoplay);
        CHECK(q.advance(true) && cur(q) == song(100).uri && q.current().autoplay);
        CHECK(q.back() && cur(q) == song(9).uri); // back: song 100 comes next again
        CHECK(q.peek_next(true)->item.uri == song(100).uri);
        // Queued songs still come first.
        q.enqueue(song(50), false);
        CHECK(q.peek_next(true)->item.uri == song(50).uri);
        // Remove, jump, clear.
        up = q.upcoming(10);
        CHECK(q.remove(up[2].id)); // song 101
        up = q.upcoming(10);
        CHECK(up.size() == 3 && up[2].item.uri == song(102).uri);
        CHECK(q.jump(up[2].id) && cur(q) == song(102).uri);
        CHECK(q.upcoming(10).size() == 1); // the queued song stays
        q.clear_upcoming();
        CHECK(q.upcoming(10).empty());
    }
    {
        // Repeat (list or song) never uses autoplay; a new list drops it.
        QueueCore q(6);
        q.begin_context("spotify:album:a", "Album", std::nullopt, -1, false);
        q.load_context(songs(2));
        CHECK(q.needs_autoplay());
        q.set_autoplay({song(100)});
        q.set_repeat(Repeat::Context);
        CHECK(!q.needs_autoplay());
        for (const auto& e : q.upcoming(10)) CHECK(!e.autoplay); // the list again, no autoplay
        q.set_repeat(Repeat::Off);
        q.begin_context("spotify:album:b", "Other", std::nullopt, -1, false);
        q.load_context(songs(5));
        CHECK(!q.has_autoplay());
    }
    {
        // A single song: autoplay follows it too; next on it plays autoplay.
        QueueCore q(7);
        q.play_single(song(3));
        CHECK(q.needs_autoplay());
        q.set_autoplay({song(200), song(201)});
        CHECK(q.advance(false) && cur(q) == song(200).uri);
        CHECK(q.advance(false) && cur(q) == song(201).uri);
        CHECK(q.needs_autoplay()); // ran out: fetch more
        CHECK(!q.advance(false));
    }
    {
        // Shuffle during autoplay (the app doesn't offer it; in case): the
        // finished list doesn't come back into Up Next, and autoplay songs
        // keep their order.
        QueueCore q(8);
        q.begin_context("spotify:album:a", "Album", song(8), 8, false);
        q.load_context(songs(10));
        CHECK(q.advance(true) && cur(q) == song(9).uri);
        std::vector<ListItem> extra;
        for (int i = 100; i < 120; ++i) extra.push_back(song(i));
        q.set_autoplay(extra);
        auto up = q.upcoming(50);
        CHECK(up.size() == 20 && up[2].autoplay);
        CHECK(q.jump(up[2].id) && cur(q) == song(102).uri && q.current().autoplay);
        q.set_shuffle(true);
        CHECK(q.current().autoplay && cur(q) == song(102).uri); // the playing song stays
        up = q.upcoming(50);
        bool all_autoplay = true, in_order = true;
        for (size_t i = 0; i < up.size(); ++i) {
            if (!up[i].autoplay) all_autoplay = false;
            if (up[i].item.uri != song(103 + static_cast<int>(i)).uri) in_order = false;
        }
        CHECK(up.size() == 17 && all_autoplay); // no list songs came back
        CHECK(in_order);                        // autoplay keeps Spotify's order
        CHECK(q.advance(true) && q.current().autoplay);
        q.set_shuffle(false);
        for (const auto& e : q.upcoming(50)) CHECK(e.autoplay); // still only autoplay
        // Repeat one repeats the autoplay song; off: autoplay goes on.
        const std::string playing = cur(q);
        q.set_repeat(Repeat::Track);
        CHECK(q.advance(true) && cur(q) == playing);
        q.set_repeat(Repeat::Off);
        CHECK(q.advance(true) && cur(q) != playing && q.current().autoplay);
    }
    if (failures) {
        std::printf("QUEUE CORE: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("QUEUE CORE OK\n");
    return 0;
}
