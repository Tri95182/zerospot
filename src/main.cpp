/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#include "app.h"

#include <cstdlib>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <filesystem>
#include <string>

namespace {

// ZeroSpot was called ZeroTune: drop the old album art / lyrics cache
// (~/.cache/zerotune). It is rebuilt under ~/.cache/zerospot as needed.
void remove_old_cache() {
    std::string base;
    if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg && xdg[0] == '/') {
        base = xdg;
    } else if (const char* home = std::getenv("HOME"); home && home[0] == '/') {
        base = std::string(home) + "/.cache";
    } else {
        return;
    }
    const std::filesystem::path old = std::filesystem::path(base) / "zerotune";
    std::error_code ec;
    // Only a real folder of ours, never through a symlink.
    if (std::filesystem::is_directory(std::filesystem::symlink_status(old, ec))) {
        std::filesystem::remove_all(old, ec);
    }
}

} // namespace

int main() {
#ifdef __GLIBC__
    // glibc gives each thread that allocates its own heap ("arena"), each
    // keeping freed memory for itself. ZeroSpot has 7 threads (UI, LVGL
    // drawing, polling, commands, Soloist, covers, lyrics) that mostly pass
    // small strings around: two shared arenas keep less memory idle.
    mallopt(M_ARENA_MAX, 2);
#endif
    remove_old_cache();
    app::Application application;
    return application.run();
}
