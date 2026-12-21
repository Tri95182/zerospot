/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#include "app.h"

#include <csignal>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <sstream>
#include <unistd.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <filesystem>
#include <string>
#include <sys/stat.h>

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

bool file_mentions(const std::filesystem::path& path, const char* text) {
    std::ifstream in(path);
    std::stringstream content;
    content << in.rdbuf();
    return content.str().find(text) != std::string::npos;
}

// Versions before 1.1 ran a PipeWire sound relay as you (started by the app
// and by an autostart entry) and once added a PipeWire setting. Soloist now
// plays through PipeWire directly: remove what is left. Only ZeroSpot's own
// files and processes.
void remove_old_sound_relay() {
    std::string config;
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && xdg[0] == '/') {
        config = xdg;
    } else if (const char* home = std::getenv("HOME"); home && home[0] == '/') {
        config = std::string(home) + "/.config";
    } else {
        return;
    }
    std::error_code ec;
    for (const char* file : {"/autostart/zerospot-pulse-relay.desktop",
                             "/pipewire/pipewire-pulse.conf.d/90-zerospot.conf"}) {
        const std::filesystem::path path = config + file;
        if (std::filesystem::is_regular_file(std::filesystem::symlink_status(path, ec)) &&
            file_mentions(path, "zerospot")) {
            std::filesystem::remove(path, ec);
        }
    }
    // A relay still running from before the upgrade (its program is gone).
    DIR* proc = ::opendir("/proc");
    if (!proc) return;
    const uid_t me = ::getuid();
    while (dirent* entry = ::readdir(proc)) {
        char* end = nullptr;
        const long pid = std::strtol(entry->d_name, &end, 10);
        if (pid <= 1 || !end || *end) continue;
        const std::string base = std::string("/proc/") + entry->d_name;
        struct stat st {};
        if (::stat(base.c_str(), &st) != 0 || st.st_uid != me) continue;
        char exe[256] = {};
        const ssize_t n = ::readlink((base + "/exe").c_str(), exe, sizeof exe - 1);
        if (n > 0 && std::string(exe, static_cast<size_t>(n)).rfind("/usr/lib/zerospot/zerospot-pulse-relay", 0) == 0) {
            ::kill(static_cast<pid_t>(pid), SIGTERM);
        }
    }
    ::closedir(proc);
}

} // namespace

int main() {
#ifdef __GLIBC__
    // glibc gives each thread that allocates its own heap ("arena"), each
    // keeping freed memory for itself. ZeroSpot's threads (UI, polling,
    // commands, Soloist, covers, lyrics, helpers) mostly pass small strings
    // around: one shared arena keeps the least memory idle. Blocks of 64 KB
    // and more (decoded covers, JSON of long lists) get their own pages and
    // go back to the system when freed, and free memory at the top of the
    // heap is returned from 64 KB on. Costs a little CPU; RAM is scarcer.
    mallopt(M_ARENA_MAX, 1);
    mallopt(M_MMAP_THRESHOLD, 64 * 1024);
    mallopt(M_TRIM_THRESHOLD, 64 * 1024);
#endif
    remove_old_cache();
    remove_old_sound_relay();
    app::Application application;
    return application.run();
}
