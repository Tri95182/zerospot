/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

// Up Next logic of the queue service (src/queue/queue_core.cpp).
// g++ -std=c++17 -Isrc/spotify -Isrc/queue tests/queue_core_test.cpp src/queue/queue_core.cpp src/spotify/*.cpp -lpthread

#include "queue_core.h"
#include "song_match.h"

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
        // song_match.h: what Soloist plays vs. a list entry.
        ListItem ours = song(7);
        ours.title = "Intro";
        ours.artist_name = "Band A";
        ours.duration_ms = 61000;
        spotify::Track played;
        played.uri = ours.uri;
        CHECK(spotify::same_song(ours, played)); // same id: nothing else needed
        played.uri = "spotify:track:relinked";
        played.name = "Intro";
        played.artist_list = {{"", "Band A"}};
        played.duration_ms = 62500;
        CHECK(spotify::same_song(ours, played)); // relinked: name, artist, length agree
        played.artist_list = {{"", "Band B"}};
        CHECK(!spotify::same_song(ours, played)); // another band's Intro
        played.artist_list.clear();
        played.artists = "";
        played.duration_ms = 0;
        CHECK(!spotify::same_song(ours, played)); // the name alone
        played.duration_ms = 200000;
        CHECK(!spotify::same_song(ours, played)); // same name, other length
        played.artists = "Band A, Guest";
        played.duration_ms = 61000;
        CHECK(spotify::same_song(ours, played)); // first artist from the joined names
    }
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
        // Two songs called "Intro" (different artists): the one started is
        // found by its id, never by the name alone.
        auto list = songs(6);
        list[1].title = "Intro";
        list[1].artist_name = "Band A";
        list[1].duration_ms = 61000;
        list[4].title = "Intro";
        list[4].artist_name = "Band B";
        list[4].duration_ms = 95000;
        QueueCore q(1);
        q.begin_context("spotify:playlist:p", "P", list[4], -1, false);
        q.load_context(list);
        CHECK(q.current().id == "c4");
        CHECK(q.peek_next(true)->item.uri == list[5].uri);

        // Relinked (another id, same recording): found by its details.
        ListItem relinked = list[4];
        relinked.uri = "spotify:track:relinked";
        QueueCore r(1);
        r.begin_context("spotify:playlist:p", "P", relinked, -1, false);
        r.load_context(list);
        CHECK(r.current().id == "c4");

        // Another artist's "Intro" (not in the list): not mistaken for one.
        ListItem other = list[1];
        other.uri = "spotify:track:other";
        other.artist_name = "Band C";
        QueueCore o(1);
        o.begin_context("spotify:playlist:p", "P", other, -1, false);
        o.load_context(list);
        CHECK(o.current().id != "c1" && o.current().id != "c4");
        CHECK(o.peek_next(true)->item.uri == list[0].uri);

        // Only a name to go on: no match.
        ListItem bare;
        bare.uri = "spotify:track:bare";
        bare.title = "Intro";
        QueueCore b(1);
        b.begin_context("spotify:playlist:p", "P", bare, -1, false);
        b.load_context(list);
        CHECK(b.current().id != "c1" && b.current().id != "c4");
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
        // A queued song that's also later in the list plays once: in the
        // queue's place, and its list turn is skipped.
        QueueCore q(1);
        q.begin_context("spotify:playlist:p", "P", song(0), 0, false);
        q.load_context(songs(6));
        q.enqueue(song(3), false);
        int total = 0;
        auto up = q.upcoming(10, &total);
        CHECK(total == 5);
        CHECK(up[0].item.uri == song(3).uri && up[0].queued);
        CHECK(up[1].item.uri == song(1).uri && up[2].item.uri == song(2).uri && up[3].item.uri == song(4).uri);
        std::vector<std::string> played;
        while (q.advance(true)) played.push_back(cur(q));
        CHECK((played == std::vector<std::string>{song(3).uri, song(1).uri, song(2).uri, song(4).uri, song(5).uri}));
    }
    {
        // Unqueueing it gives the list its turn back.
        QueueCore q(1);
        q.begin_context("spotify:playlist:p", "P", song(0), 0, false);
        q.load_context(songs(6));
        q.enqueue(song(3), false);
        CHECK(q.remove(q.upcoming(1)[0].id));
        int total = 0;
        auto up = q.upcoming(10, &total);
        CHECK(total == 5);
        CHECK(up[2].item.uri == song(3).uri && !up[2].queued);
    }
    {
        // Playing a song from the list (or on its own) drops its queued copies.
        QueueCore q(1);
        q.begin_context("spotify:album:a", "A", song(0), 0, false);
        q.load_context(songs(6));
        q.enqueue(song(4), false);
        q.enqueue(song(50), false);
        CHECK(q.jump("c4"));
        int total = 0;
        auto up = q.upcoming(10, &total);
        CHECK(total == 2);
        CHECK(up[0].item.uri == song(50).uri && up[1].item.uri == song(5).uri);
        // Starting another list at a queued song: same.
        q.enqueue(song(20), false);
        q.begin_context("spotify:album:b", "B", song(20), 0, false);
        up = q.upcoming(10, &total);
        CHECK(total == 1 && up[0].item.uri == song(50).uri);
        q.play_single(song(50));
        CHECK(q.upcoming(10).empty());
    }
    {
        // Songs queued before the list loads still take its turn.
        QueueCore q(1);
        q.begin_context("spotify:playlist:p", "P", song(0), 0, false);
        q.enqueue(song(3), false);
        q.load_context(songs(5));
        int total = 0;
        auto up = q.upcoming(10, &total);
        CHECK(total == 4);
        CHECK(up[0].item.uri == song(3).uri && up[3].item.uri == song(4).uri);
    }
    {
        // With repeat-all the song is back in the next round.
        QueueCore q(1);
        q.begin_context("spotify:album:a", "A", song(0), 0, false);
        q.load_context(songs(3));
        q.set_repeat(Repeat::Context);
        q.enqueue(song(2), false);
        std::vector<std::string> played;
        for (int i = 0; i < 5 && q.advance(true); ++i) played.push_back(cur(q));
        CHECK((played == std::vector<std::string>{song(2).uri, song(1).uri, song(0).uri, song(1).uri, song(2).uri}));
    }
    {
        // The same song queued twice plays once.
        QueueCore q(1);
        q.play_single(song(1));
        q.enqueue(song(9), false);
        q.enqueue(song(9), false);
        q.enqueue(song(10), false);
        CHECK(q.advance(true) && cur(q) == song(9).uri);
        CHECK(q.advance(true) && cur(q) == song(10).uri);
        CHECK(!q.advance(true));
    }
    {
        // Autoplay follows the list, queued songs first.
        QueueCore q(1);
        q.begin_context("spotify:album:a", "A", song(0), 0, false);
        CHECK(!q.needs_autoplay()); // still loading
        q.load_context(songs(4));
        CHECK(!q.needs_autoplay()); // three to go
        CHECK(q.advance(true) && !q.needs_autoplay());
        CHECK(q.advance(true) && q.needs_autoplay()); // one to go
        CHECK((q.autoplay_seed(50) == std::vector<std::string>{song(0).uri, song(1).uri, song(2).uri}));
        CHECK((q.autoplay_seed(2) == std::vector<std::string>{song(1).uri, song(2).uri}));
        q.set_autoplay({song(20), song(21), song(22), song(23)});
        CHECK(!q.needs_autoplay());
        int total = 0;
        auto up = q.upcoming(10, &total);
        CHECK(total == 5 && up[0].id == "c3" && !up[0].autoplay && up[1].autoplay && up[1].item.uri == song(20).uri);
        q.enqueue(song(21), false); // queued: not again in autoplay
        CHECK(q.upcoming(10).size() == 5);
        CHECK(q.advance(true) && cur(q) == song(21).uri);
        CHECK(q.advance(true) && cur(q) == song(3).uri);
        CHECK(q.peek_next(true) && q.peek_next(true)->item.uri == song(20).uri);
        CHECK(q.advance(true) && cur(q) == song(20).uri && q.current().autoplay);
        // Shuffle leaves autoplay alone, and doesn't bring the list back.
        q.set_shuffle(true);
        up = q.upcoming(10);
        CHECK(up.size() == 2 && up[0].item.uri == song(22).uri && up[1].item.uri == song(23).uri);
        // Previous goes back into the list; the autoplay song comes next again.
        q.set_shuffle(false);
        CHECK(q.back() && cur(q) == song(3).uri);
        CHECK(q.advance(true) && cur(q) == song(20).uri);
        // Enter and Del on autoplay songs.
        up = q.upcoming(10);
        CHECK(q.jump(up[1].id) && cur(q) == song(23).uri);
        CHECK(q.upcoming(10).empty() && q.needs_autoplay()); // time for more
        q.set_autoplay({song(30), song(31)});
        CHECK(q.remove(q.upcoming(10)[0].id) && q.upcoming(10)[0].item.uri == song(31).uri);
        // A new list drops them.
        q.begin_context("spotify:album:b", "B", song(0), 0, false);
        q.load_context(songs(2));
        CHECK(q.upcoming(10).size() == 1);
    }
    {
        // Jumping from the list into autoplay skips the rest of the list.
        QueueCore q(1);
        q.begin_context("spotify:album:a", "A", song(0), 0, false);
        q.load_context(songs(2));
        q.set_autoplay({song(20), song(21)});
        CHECK(q.jump(q.upcoming(10)[1].id) && cur(q) == song(20).uri);
        CHECK(q.upcoming(10).size() == 1 && q.advance(true) && cur(q) == song(21).uri && !q.advance(true));
    }
    {
        // Songs taken out of turn (queued ones) count as played: autoplay's
        // turn comes right after the last song that is left.
        QueueCore q(1);
        q.begin_context("spotify:album:a", "A", song(0), 0, false);
        q.load_context(songs(3));
        q.enqueue(song(2), false);
        CHECK(q.advance(true) && cur(q) == song(2).uri);
        CHECK(q.needs_autoplay()); // only song 1 is left
        q.set_autoplay({song(20)});
        CHECK(q.advance(true) && cur(q) == song(1).uri);
        CHECK(q.peek_next(true) && q.peek_next(true)->item.uri == song(20).uri);
        CHECK(q.advance(true) && cur(q) == song(20).uri);
    }
    {
        // A single song; repeat; "nothing after this song"; podcasts.
        QueueCore q(1);
        q.play_single(song(1));
        CHECK(q.needs_autoplay());
        q.set_repeat(Repeat::Track);
        CHECK(!q.needs_autoplay());
        q.set_repeat(Repeat::Off);
        q.set_autoplay({song(20), song(21)});
        q.set_repeat(Repeat::Context);
        CHECK(q.upcoming(10).empty() && !q.peek_next(true));
        q.set_repeat(Repeat::Off);
        q.drop_autoplay(true);
        CHECK(q.upcoming(10).size() == 1);
        q.drop_autoplay(false);
        CHECK(q.upcoming(10).empty());
        q.set_autoplay({song(20)});
        q.clear_upcoming();
        CHECK(q.upcoming(10).empty() && !q.needs_autoplay());
        ListItem episode = song(1);
        episode.uri = "spotify:episode:e1";
        q.play_single(episode);
        CHECK(!q.needs_autoplay());
        q.restore_autoplay(song(5), {song(6)});
        CHECK(q.current().autoplay && cur(q) == song(5).uri && q.upcoming(10).size() == 1);
    }
    if (failures) {
        std::printf("QUEUE CORE: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("QUEUE CORE OK\n");
    return 0;
}
