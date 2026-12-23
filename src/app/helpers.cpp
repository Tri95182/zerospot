/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "helpers.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

extern char** environ;

namespace app {
namespace {

constexpr uint64_t kNever = UINT64_MAX;
constexpr uint64_t kQuickExitMs = 20000;   // an exit this soon after starting counts as a failure
constexpr uint64_t kFetchRetryMs = 5 * 60 * 1000;
constexpr int kStopGraceMs = 1500;          // Gh0st OS kills the app 3 s after SIGTERM
constexpr size_t kMaxLine = 400;

// Exit codes of zerospot-soloist-launch (20, 21: its own; Soloist itself
// exits with 10 when its build has expired).
constexpr int kExitSoloistExpired = 10;
constexpr int kExitNotDownloaded = 20;
constexpr int kExitNoKey = 21;

uint64_t now_ms() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000u + static_cast<uint64_t>(ts.tv_nsec) / 1000000u;
}

std::string absolute_env(const char* name) {
    const char* value = std::getenv(name);
    return value && value[0] == '/' ? std::string(value) : std::string();
}

bool make_private_dir(const std::string& path) {
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    if (!std::filesystem::is_directory(path, ec)) return false;
    ::chmod(path.c_str(), 0700);
    return true;
}

bool exists(const std::string& path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0;
}

int pidfd_open(pid_t pid) {
#ifdef SYS_pidfd_open
    return static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
#else
    (void)pid;
    errno = ENOSYS;
    return -1;
#endif
}

void close_fd(int& fd) {
    if (fd >= 0) ::close(fd);
    fd = -1;
}

// What Spotify issues: printable ASCII without spaces or quotes.
bool plausible_key(const std::string& key) {
    if (key.size() < 16 || key.size() > 512) return false;
    for (char c : key) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x21 || u > 0x7e || c == '"' || c == '\'' || c == '\\' || c == '`' || c == '$') return false;
    }
    return true;
}

void wipe(std::string& secret) {
    std::fill(secret.begin(), secret.end(), '\0');
    secret.clear();
}

// Runs a short program (secret-tool) with `input` on stdin; returns its exit
// code (-1: couldn't run or took longer than timeout_ms) and its stdout.
int run_short(const std::vector<std::string>& argv, const std::string& input, std::string& output,
              int timeout_ms) {
    output.clear();
    int in_pipe[2], out_pipe[2];
    if (::pipe2(in_pipe, O_CLOEXEC) != 0) return -1;
    if (::pipe2(out_pipe, O_CLOEXEC) != 0) {
        ::close(in_pipe[0]);
        ::close(in_pipe[1]);
        return -1;
    }
    std::vector<char*> args;
    for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    const pid_t pid = ::fork();
    if (pid == 0) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        ::signal(SIGPIPE, SIG_DFL);
        ::dup2(in_pipe[0], 0);
        ::dup2(out_pipe[1], 1);
        const int devnull = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (devnull >= 0) ::dup2(devnull, 2); // never echo anything about the secret
        ::execve(args[0], args.data(), environ);
        _exit(127);
    }
    ::close(in_pipe[0]);
    ::close(out_pipe[1]);
    if (pid < 0) {
        ::close(in_pipe[1]);
        ::close(out_pipe[0]);
        return -1;
    }
    if (!input.empty()) {
        const ssize_t ignored = ::write(in_pipe[1], input.data(), input.size());
        (void)ignored;
    }
    ::close(in_pipe[1]);
    const uint64_t deadline = now_ms() + static_cast<uint64_t>(timeout_ms);
    bool open = true;
    while (open) {
        const uint64_t now = now_ms();
        if (now >= deadline) break;
        pollfd pfd{out_pipe[0], POLLIN, 0};
        if (::poll(&pfd, 1, static_cast<int>(deadline - now)) <= 0) continue;
        char buf[1024];
        const ssize_t got = ::read(out_pipe[0], buf, sizeof buf);
        if (got > 0 && output.size() < 4096) output.append(buf, static_cast<size_t>(got));
        if (got == 0 || (got < 0 && errno != EINTR && errno != EAGAIN)) open = false;
    }
    ::close(out_pipe[0]);
    int status = 0;
    for (;;) {
        const pid_t done = ::waitpid(pid, &status, WNOHANG);
        if (done == pid) break;
        if (done < 0 && errno != EINTR) return -1;
        if (now_ms() >= deadline + 200) {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, &status, 0);
            wipe(output);
            return -1;
        }
        struct timespec ts{0, 20 * 1000000L};
        nanosleep(&ts, nullptr);
    }
    if (!WIFEXITED(status)) {
        wipe(output);
        return -1;
    }
    while (!output.empty() && (output.back() == '\n' || output.back() == '\r')) output.pop_back();
    return WEXITSTATUS(status);
}

} // namespace

bool HelperPaths::from_environment(HelperPaths& paths) {
    const std::string home = absolute_env("HOME");
    auto pick = [&](const char* xdg, const char* fallback) {
        std::string base = absolute_env(xdg);
        if (base.empty() && !home.empty()) base = home + fallback;
        return base.empty() ? std::string() : base + "/zerospot";
    };
    paths.data = pick("XDG_DATA_HOME", "/.local/share");
    paths.config = pick("XDG_CONFIG_HOME", "/.config");
    paths.cache = pick("XDG_CACHE_HOME", "/.cache");
    return !paths.data.empty() && !paths.config.empty() && !paths.cache.empty();
}

Helpers::Helpers(HelperOptions options) : options_(std::move(options)) {
    children_[kEngine].name = "engine";
    children_[kSoloist].name = "soloist";
    children_[kQueue].name = "up-next";
    children_[kSetup].name = "setup";
    children_[kFetch].name = "soloist-download";
    children_[kFetch].own_group = true; // curl and tar go with it
}

Helpers::~Helpers() { stop(); }

bool Helpers::start() {
    if (thread_.joinable()) return true;
    const HelperPaths& p = options_.paths;
    if (!make_private_dir(p.data) || !make_private_dir(p.config) || !make_private_dir(p.cache) ||
        !make_private_dir(p.data + "/engine")) {
        std::fprintf(stderr, "zerospot: can't create %s, %s or %s\n", p.data.c_str(), p.config.c_str(),
                     p.cache.c_str());
        std::lock_guard<std::mutex> lock(mutex_);
        status_.engine_problem = "Can't create ZeroSpot's folders in your home folder.";
        status_.soloist_problem = status_.engine_problem;
        return false;
    }
    wake_fd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wake_fd_ < 0) return false;
    self_ = ::getpid();
    children_[kEngine].wanted = true;
    children_[kSoloist].wanted = true;
    children_[kQueue].wanted = true;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.has_key = key_file_present() || exists(p.data + "/key-in-keyring");
        status_.key_in_keyring = exists(p.data + "/key-in-keyring") && !key_file_present();
    }
    stopping_ = false;
    thread_ = std::thread([this] { run(); });
    return true;
}

void Helpers::stop() {
    if (!thread_.joinable()) return;
    stopping_ = true;
    wake();
    thread_.join();
    close_fd(wake_fd_);
}

void Helpers::wake() {
    if (wake_fd_ < 0) return;
    const uint64_t one = 1;
    const ssize_t ignored = ::write(wake_fd_, &one, sizeof one);
    (void)ignored;
}

player::HelperStatus Helpers::helper_status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

void Helpers::restart_soloist() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cmd_restart_soloist_ = true;
    }
    wake();
}

void Helpers::set_volume_normalization(const std::string& level) {
    if (level != "off" && level != "quiet" && level != "normal" && level != "loud" && level != "auto") return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (options_.volume_normalization == level) return;
        options_.volume_normalization = level;
        cmd_restart_soloist_ = true;
    }
    wake();
}

void Helpers::set_autoplay(const std::string& mode) {
    if (mode != "spotify" && mode != "upnext") return;
    std::lock_guard<std::mutex> lock(mutex_);
    options_.autoplay = mode; // read when Up Next is started (again)
}

std::string Helpers::soloist_version() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return soloist_version_;
}

void Helpers::sign_out_engine() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cmd_sign_out_ = true;
    }
    wake();
}

void Helpers::open_setup_page() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        setup_wanted_ = true;
        cmd_setup_ = true;
    }
    wake();
}

void Helpers::close_setup_page() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        setup_wanted_ = false;
        cmd_setup_ = true;
    }
    wake();
}

// --- Paths -------------------------------------------------------------------

std::string Helpers::soloist_dir() const { return options_.paths.data + "/soloist"; }
std::string Helpers::soloist_bin() const { return soloist_dir() + "/soloist"; }

bool Helpers::soloist_installed() const { return ::access(soloist_bin().c_str(), X_OK) == 0; }

int64_t Helpers::soloist_mtime() const {
    struct stat st {};
    if (::stat(soloist_bin().c_str(), &st) != 0) return -1;
    return static_cast<int64_t>(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
}

// Soloist builds expire after 90 days: look for a newer one once a day,
// when the app opens.
bool Helpers::soloist_check_due() const {
    struct stat st {};
    if (::stat((soloist_dir() + "/checked").c_str(), &st) != 0) return true;
    return std::time(nullptr) - st.st_mtime > 24 * 3600;
}

bool Helpers::key_file_present() const {
    std::ifstream in(options_.paths.config + "/soloist.env");
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("API_KEY=", 0) == 0 && line.size() > 8) return true;
    }
    return false;
}

// The key from the phone page lands in ~/.config/zerospot/soloist.env (0600).
// Where a keyring answers (Gh0st OS has one), it moves there and the file
// goes; otherwise the file stays, readable only by you.
std::string Helpers::load_key() {
    const std::string file = options_.paths.config + "/soloist.env";
    const std::string no_keyring = options_.paths.data + "/no-keyring";
    const std::string in_keyring = options_.paths.data + "/key-in-keyring";
    const std::string& tool = options_.secret_tool;
    const bool keyring_ok = options_.use_keyring && ::access(tool.c_str(), X_OK) == 0 && !exists(no_keyring);
    const std::vector<std::string> lookup{tool, "lookup", "application", "zerospot", "secret", "soloist-api-key"};

    std::string key;
    {
        std::ifstream in(file);
        std::string line;
        while (std::getline(in, line)) {
            if (line.rfind("API_KEY=", 0) == 0) {
                key = line.substr(8);
                while (!key.empty() && (key.back() == '\r' || key.back() == ' ')) key.pop_back();
            }
            wipe(line);
        }
    }
    bool from_keyring = false;
    if (!key.empty() && keyring_ok) {
        std::string out;
        const int stored = run_short({tool, "store", "--label=ZeroSpot: Spotify Soloist API key",
                                      "application", "zerospot", "secret", "soloist-api-key"},
                                     key, out, 4000);
        std::string check;
        if (stored == 0 && run_short(lookup, "", check, 4000) == 0 && check == key) {
            ::unlink(file.c_str());
            std::ofstream(in_keyring).put('\n');
            from_keyring = true;
            std::fprintf(stderr, "zerospot: Soloist API key moved into the keyring\n");
        } else {
            // No keyring here (or it is locked): keep the 0600 file and stop
            // asking on every start.
            std::ofstream(no_keyring).put('\n');
            std::fprintf(stderr, "zerospot: no keyring answered; the Soloist key stays in %s (only you can read it)\n",
                         file.c_str());
        }
        wipe(check);
    } else if (key.empty() && keyring_ok && exists(in_keyring)) {
        if (run_short(lookup, "", key, 4000) != 0) wipe(key);
        from_keyring = !key.empty();
    }
    if (!key.empty() && !plausible_key(key)) {
        std::fprintf(stderr, "zerospot: the stored Soloist key looks damaged (%zu characters); add it again\n",
                     key.size());
        wipe(key);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    status_.has_key = !key.empty();
    status_.key_in_keyring = from_keyring;
    return key;
}

// --- Spawning ----------------------------------------------------------------

std::vector<std::string> Helpers::argv_for(Kind kind) const {
    const std::string& lib = options_.libexec;
    switch (kind) {
        case kEngine: return {lib + "/zerospot-engine-launch"};
        case kSoloist: return {lib + "/zerospot-soloist-launch"};
        case kQueue:
            return {lib + "/zerospot-queue", "--port", std::to_string(options_.queue_port), "--engine-port",
                    std::to_string(options_.engine_port), "--soloist-port", std::to_string(options_.soloist_port),
                    "--autoplay", options_.autoplay};
        case kSetup:
            return {lib + "/zerospot-setup", "--port", std::to_string(options_.setup_port), "--state-dir",
                    options_.paths.config};
        case kFetch: return {lib + "/zerospot-soloist-fetch", soloist_dir()};
        default: return {};
    }
}

std::vector<std::string> Helpers::env_for(Kind kind, const std::string& key) const {
    std::vector<std::string> env;
    for (char** e = environ; e && *e; ++e) {
        const std::string entry = *e;
        const std::string name = entry.substr(0, entry.find('='));
        // The shell link is the app's own; the loader variables and a key
        // in the environment are never passed on.
        if (name == "GH0ST_SHELL_FD" || name == "LD_PRELOAD" || name == "LD_LIBRARY_PATH" || name == "LD_AUDIT" ||
            name == "API_KEY" || name == "GLIBC_TUNABLES" || name.rfind("ZEROSPOT_", 0) == 0) {
            continue;
        }
        env.push_back(entry);
    }
    const HelperPaths& p = options_.paths;
    // glibc malloc in the C++ helpers (and Soloist, if it uses it): fewer
    // per-thread heaps and freed memory returned sooner, for a little CPU.
    if (kind == kQueue || kind == kSetup) {
        env.push_back("GLIBC_TUNABLES=glibc.malloc.arena_max=1:glibc.malloc.trim_threshold=65536:"
                      "glibc.malloc.mmap_threshold=65536");
    } else if (kind == kSoloist) {
        env.push_back("GLIBC_TUNABLES=glibc.malloc.arena_max=2:glibc.malloc.trim_threshold=131072");
    }
    switch (kind) {
        case kEngine:
            env.push_back("ZEROSPOT_ENGINE_STATE=" + p.data + "/engine");
            env.push_back("ZEROSPOT_ENGINE_USER_CONFIG=" + p.config + "/engine.yml");
            // go-librespot's audio cache: ~/.cache/zerospot/go-librespot
            env.push_back("XDG_CACHE_HOME=" + p.cache);
            break;
        case kSoloist:
            env.push_back("ZEROSPOT_SOLOIST_BIN=" + soloist_bin());
            env.push_back("ZEROSPOT_SOLOIST_DATA=" + p.data + "/soloist-data");
            env.push_back("ZEROSPOT_SOLOIST_CACHE=" + p.cache + "/soloist");
            env.push_back("ZEROSPOT_HIDE_KEY=" + options_.libexec + "/libzerospot-hide-key.so");
            env.push_back("SOLOIST_WS_PORT=" + std::to_string(options_.soloist_port));
            env.push_back("DEVICE_NAME=" + options_.device_name);
            env.push_back("INITIAL_VOLUME=" + std::to_string(options_.initial_volume));
            env.push_back("CACHE_SIZE=" + std::to_string(options_.soloist_cache_mb));
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!options_.volume_normalization.empty()) {
                    env.push_back("VOLUME_NORMALIZATION=" + options_.volume_normalization);
                }
            }
            if (!key.empty()) env.push_back("API_KEY=" + key);
            break;
        default:
            break;
    }
    return env;
}

bool Helpers::spawn(Kind kind) {
    Child& c = children_[kind];
    std::string key;
    if (kind == kSoloist) key.swap(pending_key_);
    const std::vector<std::string> argv = argv_for(kind);
    std::vector<std::string> env = env_for(kind, key);
    wipe(key);
    std::vector<char*> args, envp;
    for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    for (auto& e : env) envp.push_back(&e[0]);
    envp.push_back(nullptr);

    int out[2];
    if (::pipe2(out, O_CLOEXEC) != 0) {
        for (auto& e : env) wipe(e);
        return false;
    }
    const pid_t parent = self_;
    const bool own_group = c.own_group;
    const pid_t pid = ::fork();
    if (pid == 0) {
        // Child: only async-signal-safe calls until execve.
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        ::signal(SIGPIPE, SIG_DFL);
        ::signal(SIGTERM, SIG_DFL);
        ::signal(SIGINT, SIG_DFL);
        ::signal(SIGHUP, SIG_DFL);
        ::prctl(PR_SET_PDEATHSIG, SIGTERM); // dies with ZeroSpot, however it ends
        if (::getppid() != parent) _exit(1);
        if (own_group) ::setpgid(0, 0);
        const int devnull = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (devnull >= 0) ::dup2(devnull, 0);
        ::dup2(out[1], 1);
        ::dup2(out[1], 2);
        ::execve(args[0], args.data(), envp.data());
        static const char msg[] = "can't run the helper program\n";
        const ssize_t ignored = ::write(2, msg, sizeof msg - 1);
        (void)ignored;
        _exit(127);
    }
    ::close(out[1]);
    for (auto& e : env) wipe(e);
    if (pid < 0) {
        ::close(out[0]);
        std::fprintf(stderr, "zerospot: can't start %s: %s\n", c.name, std::strerror(errno));
        return false;
    }
    ::fcntl(out[0], F_SETFL, ::fcntl(out[0], F_GETFL) | O_NONBLOCK);
    c.pid = pid;
    c.out = out[0];
    c.pidfd = pidfd_open(pid);
    c.partial.clear();
    c.started_ms = now_ms();
    c.restart_at_ms = 0;
    std::fprintf(stderr, "zerospot: started %s (pid %d)\n", c.name, static_cast<int>(pid));
    return true;
}

void Helpers::start_fetch() {
    Child& f = children_[kFetch];
    if (f.pid > 0) return;
    if (!make_private_dir(soloist_dir())) return;
    fetch_bin_mtime_ = soloist_mtime();
    if (spawn(kFetch)) {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.soloist_downloading = !soloist_installed();
    }
}

// --- Output ------------------------------------------------------------------

void Helpers::on_output(Kind kind) {
    Child& c = children_[kind];
    char buf[4096];
    for (;;) {
        const ssize_t got = ::read(c.out, buf, sizeof buf);
        if (got > 0) {
            c.partial.append(buf, static_cast<size_t>(got));
            size_t start = 0;
            for (size_t nl; (nl = c.partial.find('\n', start)) != std::string::npos; start = nl + 1) {
                on_line(kind, c.partial.substr(start, nl - start));
            }
            c.partial.erase(0, start);
            if (c.partial.size() > kMaxLine) {
                on_line(kind, c.partial);
                c.partial.clear();
            }
            continue;
        }
        if (got < 0 && (errno == EINTR)) continue;
        if (got < 0 && errno == EAGAIN) return;
        // End of output: the program (and anything it started) closed it.
        if (!c.partial.empty()) on_line(kind, c.partial);
        c.partial.clear();
        close_fd(c.out);
        return;
    }
}

void Helpers::on_line(Kind kind, const std::string& raw) {
    std::string line = raw;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    if (line.empty()) return;
    if (line.size() > kMaxLine) line.resize(kMaxLine);
    Child& c = children_[kind];
    std::fprintf(stderr, "zerospot[%s]: %s\n", c.name, line.c_str());
    c.last_line = line;

    std::lock_guard<std::mutex> lock(mutex_);
    if (kind == kSoloist) {
        const size_t failed = line.find("login failed");
        if (failed != std::string::npos) {
            std::string why = line.substr(failed + 12);
            while (!why.empty() && (why.front() == ':' || why.front() == ' ')) why.erase(0, 1);
            if (why.size() > 120) why.resize(120);
            status_.login_error = why.empty() ? "sign-in failed" : why;
        } else if (line.find("logged in") != std::string::npos ||
                   line.find("session restored") != std::string::npos ||
                   line.find("login succeeded") != std::string::npos) {
            status_.login_error.clear();
        }
        // "zerospot-soloist: Soloist 2.1.1.4, device Cardputer Zero"
        const size_t intro = line.find("zerospot-soloist: ");
        const size_t device = line.find(", device ");
        if (intro == 0 && device != std::string::npos && device > 18) {
            soloist_version_ = line.substr(18, std::min<size_t>(device - 18, 60));
        }
        if (line.find("no sound server") != std::string::npos) status_.no_sound_server = true;
        if (line.find("sound server:") != std::string::npos) status_.no_sound_server = false;
    } else if (kind == kEngine && line.find("binary not found") != std::string::npos) {
        status_.engine_problem = "The library engine is missing. Reinstall ZeroSpot.";
    }
}

void Helpers::on_exit(Kind kind, int status) {
    Child& c = children_[kind];
    if (c.out >= 0) on_output(kind); // what it printed last
    close_fd(c.out);
    close_fd(c.pidfd);
    c.pid = -1;
    const int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (WIFSIGNALED(status)) {
        std::fprintf(stderr, "zerospot: %s ended (signal %d)\n", c.name, WTERMSIG(status));
    } else {
        std::fprintf(stderr, "zerospot: %s ended (exit %d)\n", c.name, code);
    }
    if (stopping_) return;
    const uint64_t now = now_ms();

    if (kind == kFetch) {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.soloist_downloading = false;
        if (code == 0 && soloist_installed()) {
            std::ofstream(soloist_dir() + "/checked").put('\n'); // rewritten: a new date
            const bool changed = soloist_mtime() != fetch_bin_mtime_;
            Child& s = children_[kSoloist];
            fetch_retry_at_ms_ = 0;
            if (soloist_expired_ && !changed) {
                // Spotify has nothing newer yet: try again later, not in a loop.
                status_.soloist_problem =
                    "Spotify Soloist has expired and no newer version is out yet. Trying again in 5 minutes.";
                if (s.pid < 0) s.restart_at_ms = now + kFetchRetryMs;
            } else {
                soloist_expired_ = false;
                status_.soloist_problem.clear();
                if (s.pid < 0) s.restart_at_ms = 0; // start it now
            }
        } else {
            if (!soloist_installed() || soloist_expired_) {
                status_.soloist_problem = std::string(soloist_expired_ ? "Spotify Soloist has expired and the new "
                                                                         "version couldn't be downloaded"
                                                                       : "Couldn't download Spotify Soloist") +
                                          (c.last_line.empty() ? std::string(".") : ": " + c.last_line) +
                                          (soloist_expired_ ? " Trying again in 5 minutes." : "");
            }
            fetch_retry_at_ms_ = now + kFetchRetryMs;
        }
        return;
    }
    if (!c.wanted) return;

    const bool quick = now - c.started_ms < kQuickExitMs;
    c.quick_exits = quick ? c.quick_exits + 1 : 0;
    const uint64_t delay = quick ? std::min<uint64_t>(30000, 2000ull << std::min(c.quick_exits - 1, 4)) : 1000;
    c.restart_at_ms = now + delay;

    if (kind == kSoloist) {
        if (code == kExitSoloistExpired) {
            // Soloist builds expire (about 90 days): get the new one, then
            // start again (the fetch's end does that); try again in 5 minutes
            // if the fetch can't run.
            soloist_expired_ = true;
            c.restart_at_ms = now + kFetchRetryMs;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                status_.soloist_problem = "Updating Spotify Soloist (this version has expired)...";
            }
            start_fetch();
        } else if (code == kExitNotDownloaded) {
            c.restart_at_ms = 0; // ensure_running fetches it first
        } else if (code == kExitNoKey) {
            c.restart_at_ms = kNever; // until a key is saved
            std::lock_guard<std::mutex> lock(mutex_);
            status_.has_key = false;
        } else if (c.quick_exits >= 3 && children_[kFetch].pid < 0) {
            // Keeps failing: the build may have expired; look for a new one.
            start_fetch();
        }
    }
}

// --- Stopping ----------------------------------------------------------------

void Helpers::terminate(Kind kind, int grace_ms) {
    Child& c = children_[kind];
    if (c.pid <= 0) return;
    ::kill(c.own_group ? -c.pid : c.pid, SIGTERM);
    const uint64_t deadline = now_ms() + static_cast<uint64_t>(grace_ms);
    int status = 0;
    for (;;) {
        const pid_t done = ::waitpid(c.pid, &status, WNOHANG);
        if (done == c.pid) break;
        if (done < 0 && errno != EINTR) {
            status = 0;
            break;
        }
        if (now_ms() >= deadline) {
            ::kill(c.own_group ? -c.pid : c.pid, SIGKILL);
            ::waitpid(c.pid, &status, 0);
            break;
        }
        if (c.out >= 0) on_output(kind);
        struct timespec ts{0, 20 * 1000000L};
        nanosleep(&ts, nullptr);
    }
    const bool wanted = c.wanted;
    c.wanted = false; // no restart from on_exit
    on_exit(kind, status);
    c.wanted = wanted;
}

void Helpers::stop_all(int grace_ms) {
    for (Child& c : children_) {
        if (c.pid > 0) ::kill(c.own_group ? -c.pid : c.pid, SIGTERM);
    }
    const uint64_t deadline = now_ms() + static_cast<uint64_t>(grace_ms);
    for (;;) {
        bool any = false;
        for (int k = 0; k < kKindCount; ++k) {
            Child& c = children_[k];
            if (c.pid <= 0) continue;
            int status = 0;
            const pid_t done = ::waitpid(c.pid, &status, WNOHANG);
            if (done == c.pid || (done < 0 && errno == ECHILD)) {
                on_exit(static_cast<Kind>(k), status);
            } else {
                any = true;
                if (c.out >= 0) on_output(static_cast<Kind>(k));
            }
        }
        if (!any) return;
        if (now_ms() >= deadline) break;
        struct timespec ts{0, 20 * 1000000L};
        nanosleep(&ts, nullptr);
    }
    for (int k = 0; k < kKindCount; ++k) {
        Child& c = children_[k];
        if (c.pid <= 0) continue;
        std::fprintf(stderr, "zerospot: %s didn't stop in time; killing it\n", c.name);
        ::kill(c.own_group ? -c.pid : c.pid, SIGKILL);
        int status = 0;
        ::waitpid(c.pid, &status, 0);
        on_exit(static_cast<Kind>(k), status);
    }
}

// --- The supervisor thread ----------------------------------------------------

void Helpers::handle_commands() {
    bool restart = false, sign_out = false, setup = false, setup_wanted = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::swap(restart, cmd_restart_soloist_);
        std::swap(sign_out, cmd_sign_out_);
        std::swap(setup, cmd_setup_);
        setup_wanted = setup_wanted_;
    }
    if (restart) {
        Child& s = children_[kSoloist];
        terminate(kSoloist, kStopGraceMs);
        s.wanted = true;
        s.quick_exits = 0;
        s.restart_at_ms = 0;
        std::lock_guard<std::mutex> lock(mutex_);
        status_.login_error.clear();
        status_.soloist_problem.clear();
        fetch_retry_at_ms_ = 0;
    }
    if (sign_out) {
        // Stop the engine, forget its saved login (settings and cache stay),
        // start it again: it then shows the sign-in QR code.
        terminate(kEngine, 2000);
        const std::string dir = options_.paths.data + "/engine";
        ::unlink((dir + "/state.json").c_str());
        ::unlink((dir + "/credentials.json").c_str());
        std::fprintf(stderr, "zerospot: signed the library engine out\n");
        Child& e = children_[kEngine];
        e.quick_exits = 0;
        e.restart_at_ms = 0;
    }
    if (setup) {
        Child& s = children_[kSetup];
        s.wanted = setup_wanted;
        if (!setup_wanted) {
            terminate(kSetup, 500);
        } else {
            s.quick_exits = 0;
            if (s.pid < 0) s.restart_at_ms = 0;
        }
    }
}

void Helpers::ensure_running(uint64_t now) {
    for (int k = 0; k < kKindCount; ++k) {
        const Kind kind = static_cast<Kind>(k);
        Child& c = children_[k];
        if (kind == kFetch || !c.wanted || c.pid > 0 || now < c.restart_at_ms) continue;
        if (kind == kSetup && c.quick_exits >= 3) continue; // e.g. the port is taken
        if (kind == kSoloist) {
            if (children_[kFetch].pid > 0 && !soloist_installed()) continue; // downloading
            if (!soloist_installed()) {
                if (now >= fetch_retry_at_ms_) start_fetch();
                continue;
            }
            pending_key_ = load_key();
            if (pending_key_.empty()) {
                c.restart_at_ms = kNever; // the key page asks for one
                continue;
            }
        }
        if (!spawn(kind)) c.restart_at_ms = now + 5000;
        wipe(pending_key_);
    }
}

void Helpers::run() {
    // Signals are handled by the main thread (signalfd); keep them blocked here.
    sigset_t block;
    sigemptyset(&block);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGHUP);
    pthread_sigmask(SIG_BLOCK, &block, nullptr);

    if (soloist_installed() && soloist_check_due()) start_fetch(); // in the background
    while (!stopping_) {
        handle_commands();
        if (stopping_) break;
        uint64_t now = now_ms();
        ensure_running(now);

        std::vector<pollfd> fds;
        std::vector<std::pair<int, bool>> owners; // child, is pidfd
        fds.push_back({wake_fd_, POLLIN, 0});
        owners.push_back({-1, false});
        bool needs_reaping = false;
        uint64_t next = kNever;
        for (int k = 0; k < kKindCount; ++k) {
            Child& c = children_[k];
            if (c.out >= 0) {
                fds.push_back({c.out, POLLIN, 0});
                owners.push_back({k, false});
            }
            if (c.pid > 0 && c.pidfd >= 0) {
                fds.push_back({c.pidfd, POLLIN, 0});
                owners.push_back({k, true});
            } else if (c.pid > 0) {
                needs_reaping = true; // no pidfd: look now and then
            }
            if (c.pid < 0 && c.wanted && k != kFetch && c.restart_at_ms != kNever) {
                next = std::min(next, c.restart_at_ms);
            }
        }
        if (children_[kSoloist].wanted && children_[kSoloist].pid < 0 && !soloist_installed() &&
            children_[kFetch].pid < 0 && fetch_retry_at_ms_ > now) {
            next = std::min(next, fetch_retry_at_ms_);
        }
        now = now_ms();
        int timeout = next == kNever ? -1 : static_cast<int>(std::min<uint64_t>(next > now ? next - now : 0, 60000));
        if (needs_reaping && (timeout < 0 || timeout > 1000)) timeout = 1000;
        if (::poll(fds.data(), fds.size(), timeout) < 0 && errno != EINTR) {
            struct timespec ts{0, 100 * 1000000L};
            nanosleep(&ts, nullptr);
        }
        if (fds[0].revents) {
            uint64_t value = 0;
            const ssize_t ignored = ::read(wake_fd_, &value, sizeof value);
            (void)ignored;
        }
        for (size_t i = 1; i < fds.size(); ++i) {
            if (!fds[i].revents) continue;
            const int k = owners[i].first;
            if (!owners[i].second) {
                if (children_[k].out == fds[i].fd) on_output(static_cast<Kind>(k));
            }
        }
        // Reap whoever ended (pidfd readable, or polled when there is none).
        for (int k = 0; k < kKindCount; ++k) {
            Child& c = children_[k];
            if (c.pid <= 0) continue;
            int status = 0;
            const pid_t done = ::waitpid(c.pid, &status, WNOHANG);
            if (done == c.pid) on_exit(static_cast<Kind>(k), status);
        }
    }
    stop_all(kStopGraceMs);
}

} // namespace app
