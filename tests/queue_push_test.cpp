/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

// The app's side of Up Next's push channel: EngineClient (Soloist mode)
// against the real queue service and the mock engine. Run by
// tests/queue_daemon_test.py while Up Next plays a list:
//     queue_push_test <engine port> <soloist port> <queue port>
// Checks: a change made elsewhere (e.g. Next from the phone) shows within a
// moment without polling; stop() returns at once while a wait is open; a
// restored Up Next shows its song paused where it was.

#include "engine_client.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

using namespace spotify;

namespace {
int failures = 0;

void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++failures;
}

template <typename Pred>
bool pump_until(EngineClient& c, Pred pred, int ms) {
    const uint64_t end = monotonic_ms() + static_cast<uint64_t>(ms);
    while (monotonic_ms() < end) {
        c.pump();
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: queue_push_test <engine port> <soloist port> <queue port> [resume]\n");
        return 2;
    }
    const auto engine_port = static_cast<uint16_t>(std::atoi(argv[1]));
    const auto soloist_port = static_cast<uint16_t>(std::atoi(argv[2]));
    const auto queue_port = static_cast<uint16_t>(std::atoi(argv[3]));
    const bool resume = argc > 4 && std::string(argv[4]) == "resume";

    EngineClient c("127.0.0.1", engine_port);
    SoloistClient s("127.0.0.1", soloist_port);
    c.use_soloist(&s);
    c.set_queue_port(queue_port);
    s.start();
    c.start();
    check(pump_until(c, [&] { return c.state() == EngineState::Ready && c.queue_available(); }, 8000),
          "signed in, Up Next reachable");

    if (resume) {
        // Up Next restored from the last run: its song, paused, where it was.
        const QueueSnapshot& q = c.queue_state();
        check(q.resume && q.has_current, "restored Up Next seen");
        check(pump_until(c, [&] { return c.status().has_track; }, 2000) &&
                  c.status().track.uri == q.current.item.uri && c.status().paused,
              "Now Playing shows the restored song, paused");
        check(q.resume_position_ms > 0 && std::llabs(c.estimated_position_ms() - q.resume_position_ms) < 2000,
              "at its saved place (" + std::to_string(c.estimated_position_ms()) + " ms)");
    } else {
        check(pump_until(c, [&] { return c.queue_driving() && c.queue_state().has_current; }, 3000),
              "Up Next is playing a list");
        const std::string before = c.queue_state().current.item.uri;
        // Give the watcher time to be waiting with the current tag.
        pump_until(c, [] { return false; }, 400);
        HttpClient queue("127.0.0.1", queue_port);
        const uint64_t sent = monotonic_ms();
        const HttpResponse r = queue.post("/next", "{}"); // from elsewhere, not through this client
        check(r.status == 200, "next sent to Up Next directly");
        const bool moved = pump_until(c, [&] { return c.queue_state().current.item.uri != before; }, 3000);
        const uint64_t after = monotonic_ms() - sent;
        check(moved && after < 800, "the change is pushed to the app (" + std::to_string(after) + " ms)");
    }

    // Closing while the watcher waits on /state?wait=: no 25 s hang.
    pump_until(c, [] { return false; }, 300);
    const uint64_t t0 = monotonic_ms();
    c.stop();
    const uint64_t took = monotonic_ms() - t0;
    check(took < 1000, "stop() with a wait open returns at once (" + std::to_string(took) + " ms)");
    s.stop();
    if (failures) std::printf("QUEUE PUSH: %d failure(s)\n", failures);
    else std::printf("QUEUE PUSH OK\n");
    return failures ? 1 : 0;
}
