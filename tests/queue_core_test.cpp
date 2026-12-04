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
    if (failures) {
        std::printf("QUEUE CORE: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("QUEUE CORE OK\n");
    return 0;
}
