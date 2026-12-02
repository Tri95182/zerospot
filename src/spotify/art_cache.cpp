/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "art_cache.h"
#include "private_dir.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <system_error>

#include <cerrno>
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace spotify {
namespace {

// ~300 KB each at the default 300 px size: about 150 MB at most.
constexpr size_t kMaxCachedFiles = 500;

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
        if (!dir.empty()) {
            const std::string candidate = dir + "/" + name;
            if (::access(candidate.c_str(), X_OK) == 0) {
                return true;
            }
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return false;
}

bool is_allowed_url(const std::string& url) {
    // Only fetch HTTPS URLs and never anything that could be read as a curl
    // option: the URL comes from the engine, which got it from Spotify.
    return url.rfind("https://", 0) == 0 && url.find_first_of(" \n\r\t") == std::string::npos;
}

} // namespace

std::string ArtCache::default_cache_dir() {
    // Persistent, so covers are not downloaded again after every reboot.
    if (const char* cache = std::getenv("XDG_CACHE_HOME")) {
        if (cache[0] == '/') {
            return std::string(cache) + "/zerospot/art";
        }
    }
    if (const char* home = std::getenv("HOME")) {
        if (home[0] == '/') {
            return std::string(home) + "/.cache/zerospot/art";
        }
    }
    return "/tmp/zerospot-art-" + std::to_string(::getuid());
}

ArtCache::ArtCache(std::string cache_dir) : dir_(std::move(cache_dir)) {}

ArtCache::~ArtCache() {
    stop();
}

void ArtCache::start() {
    if (running_) return;
    available_ = find_in_path("curl");
    if (!available_) {
        return;
    }
    if (!ensure_private_dir(dir_)) {
        dir_ = "/tmp/zerospot-art-" + std::to_string(::geteuid());
        if (!ensure_private_dir(dir_)) { // someone else's folder: no art cache
            available_ = false;
            return;
        }
    }
    running_ = true;
    thread_ = std::thread([this] { loop(); });
}

void ArtCache::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) return;
        running_ = false;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

std::string ArtCache::path_for(const std::string& url) const {
    char name[40];
    std::snprintf(name, sizeof(name), "%016llx.jpg", static_cast<unsigned long long>(fnv1a(url)));
    return dir_ + "/" + name;
}

void ArtCache::fetch(const std::string& url, Callback done) {
    if (!available_ || !is_allowed_url(url)) {
        return;
    }
    const std::string path = path_for(url);
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        std::lock_guard<std::mutex> lock(done_mutex_);
        completed_.push_back([done, path]() { done(path); });
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Keep only the most recent requests: older screens are gone.
        while (queue_.size() >= 8) queue_.pop_front();
        queue_.push_back({url, std::move(done)});
    }
    cv_.notify_one();
}

void ArtCache::pump() {
    std::vector<std::function<void()>> ready;
    {
        std::lock_guard<std::mutex> lock(done_mutex_);
        ready.swap(completed_);
    }
    for (auto& callback : ready) callback();
}

void ArtCache::loop() {
    for (;;) {
        Request request;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return !running_ || !queue_.empty(); });
            if (!running_) return;
            request = std::move(queue_.back()); // newest first
            queue_.pop_back();
        }
        if (failures_[request.url] >= 2) {
            continue;
        }
        const std::string path = path_for(request.url);
        std::error_code ec;
        const bool cached = std::filesystem::exists(path, ec);
        if (cached) {
            // Used again: keep it (pruning drops the least recently used).
            std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ec);
        }
        if (cached || download(request.url, path)) {
            std::lock_guard<std::mutex> lock(done_mutex_);
            completed_.push_back([done = request.done, path]() { done(path); });
        } else {
            ++failures_[request.url];
        }
    }
}

bool ArtCache::download(const std::string& url, const std::string& path) const {
    prune();
    const std::string partial = path + ".part";
    std::vector<std::string> args = {
        "curl", "-fsSL", "--max-time", "10", "--max-filesize", "2000000",
        "--proto", "=https", "--proto-redir", "=https", "--max-redirs", "5", "-o", partial, "--", url,
    };
    std::vector<char*> argv;
    for (auto& arg : args) argv.push_back(arg.data());
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    pid_t pid = 0;
    const int rc = ::posix_spawnp(&pid, "curl", &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (rc != 0) {
        return false;
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return false;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        std::remove(partial.c_str());
        return false;
    }
    return std::rename(partial.c_str(), path.c_str()) == 0;
}

void ArtCache::prune() const {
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

} // namespace spotify
