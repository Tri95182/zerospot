/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "helper_control.h"

#include <sys/types.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace app {

// Where ZeroSpot keeps its files (all in the user's home, nothing system-wide).
struct HelperPaths {
    std::string data;   // ~/.local/share/zerospot: engine login, Soloist download
    std::string config; // ~/.config/zerospot: settings, the Soloist key file
    std::string cache;  // ~/.cache/zerospot: audio cache, Soloist's cache

    // From $XDG_DATA_HOME / $XDG_CONFIG_HOME / $XDG_CACHE_HOME or $HOME.
    // False when neither is usable.
    static bool from_environment(HelperPaths& paths);
};

struct HelperOptions {
    std::string libexec = "/usr/lib/zerospot"; // the helper programs
    HelperPaths paths;
    uint16_t engine_port = 3678;
    uint16_t soloist_port = 9878;
    uint16_t queue_port = 3679;
    uint16_t setup_port = 8088;
    std::string device_name = "Cardputer Zero";
    int initial_volume = 60;
    int soloist_cache_mb = 512;
    std::string volume_normalization; // Soloist --volume-normalization (empty: its own)
    std::string autoplay = "spotify"; // Up Next --autoplay: spotify | upnext
    bool use_keyring = true; // store the Soloist key with secret-tool when a keyring answers
    std::string secret_tool = "/usr/bin/secret-tool";
};

// Runs ZeroSpot's helper programs as children of the app, only while the app
// is open: the library engine (go-librespot), Spotify Soloist, Up Next and,
// while the key page is open, the phone setup page. Each child dies with the
// app (PR_SET_PDEATHSIG) and stop() ends them all within about 1.5 s. A
// helper that exits is started again after a short wait. Their output goes
// to the app's stderr (the journal), one line at a time.
class Helpers final : public player::HelperControl {
public:
    explicit Helpers(HelperOptions options);
    ~Helpers() override;
    Helpers(const Helpers&) = delete;
    Helpers& operator=(const Helpers&) = delete;

    bool start();
    void stop();

    player::HelperStatus helper_status() const override;
    void restart_soloist() override;
    void sign_out_engine() override;
    void open_setup_page() override;
    void close_setup_page() override;
    void set_volume_normalization(const std::string& level) override;
    void set_autoplay(const std::string& mode) override;
    std::string soloist_version() const override;

private:
    enum Kind { kEngine = 0, kSoloist, kQueue, kSetup, kFetch, kKindCount };

    struct Child {
        const char* name{""};
        bool wanted{false};
        pid_t pid{-1};
        int pidfd{-1};
        int out{-1};
        std::string partial;      // output not yet ended by a newline
        uint64_t started_ms{0};
        uint64_t restart_at_ms{0}; // 0: start as soon as it is wanted
        int quick_exits{0};        // exits within 20 s of starting, in a row
        bool own_group{false};     // killed with its children (the download)
        std::string last_line;
    };

    void run();
    void handle_commands();
    void ensure_running(uint64_t now);
    bool spawn(Kind kind);
    void on_output(Kind kind);
    void on_line(Kind kind, const std::string& line);
    void on_exit(Kind kind, int status);
    void terminate(Kind kind, int grace_ms);
    void stop_all(int grace_ms);
    void wake();

    std::vector<std::string> argv_for(Kind kind) const;
    std::vector<std::string> env_for(Kind kind, const std::string& key) const;
    std::string soloist_dir() const;
    std::string soloist_bin() const;
    bool soloist_installed() const;
    int64_t soloist_mtime() const; // -1 if not there
    bool soloist_check_due() const;
    void start_fetch();
    std::string load_key();   // file first (moved into the keyring), then the keyring
    bool key_file_present() const;

    HelperOptions options_;
    Child children_[kKindCount];
    std::thread thread_;
    int wake_fd_{-1};
    std::atomic<bool> stopping_{false};
    pid_t self_{0};

    // Commands from the UI thread, and the status it reads.
    mutable std::mutex mutex_;
    bool cmd_restart_soloist_{false};
    bool cmd_sign_out_{false};
    bool cmd_setup_{false};
    bool setup_wanted_{false};
    player::HelperStatus status_;
    std::string pending_key_; // loaded for the next Soloist start only
    uint64_t fetch_retry_at_ms_{0};
    // Soloist said its build expired (exit 10): a fetch looks for a newer one.
    bool soloist_expired_{false};
    std::string soloist_version_;
    int64_t fetch_bin_mtime_{-1}; // the program's mtime when the fetch started (-1: none)
};

} // namespace app
