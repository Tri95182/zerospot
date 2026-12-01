/*
 * SPDX-FileCopyrightText: 2026 ZeroTune contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace spotify {

// Downloads album covers (HTTPS on i.scdn.co) to a small on-disk cache by
// running the system `curl` binary, which keeps TLS out of the app. When curl
// is missing, or a download fails, callers just keep their placeholder art.
class ArtCache {
public:
    using Callback = std::function<void(const std::string& local_path)>;

    explicit ArtCache(std::string cache_dir = default_cache_dir());
    ~ArtCache();

    ArtCache(const ArtCache&) = delete;
    ArtCache& operator=(const ArtCache&) = delete;

    void start();
    void stop();

    bool available() const { return available_; }

    // Callback runs on the UI thread (via pump()) with the local file path,
    // or never if the image could not be fetched.
    void fetch(const std::string& url, Callback done);
    void pump();

    static std::string default_cache_dir();

private:
    struct Request {
        std::string url;
        Callback done;
    };

    void loop();
    std::string path_for(const std::string& url) const;
    bool download(const std::string& url, const std::string& path) const;
    void prune() const;

    std::string dir_;
    bool available_{false};
    std::thread thread_;
    bool running_{false};
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Request> queue_;
    std::mutex done_mutex_;
    std::vector<std::function<void()>> completed_;
    std::unordered_map<std::string, int> failures_;
};

} // namespace spotify
