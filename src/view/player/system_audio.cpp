/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "system_audio.h"

#include "json.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

extern char** environ;

namespace player::audio {
namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool contains(const std::string& haystack, const char* needle) {
    return haystack.find(needle) != std::string::npos;
}

int64_t now_ms() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

constexpr int kRunTimeoutMs = 3000;
constexpr size_t kMaxOutput = 512 * 1024;

} // namespace

const char* output_kind_name(OutputKind kind) {
    switch (kind) {
        case OutputKind::Auto: return "Auto";
        case OutputKind::Usb: return "USB-C";
        case OutputKind::BuiltIn: return "Speaker / 3.5 mm";
        case OutputKind::Hdmi: return "HDMI";
        default: return "Other";
    }
}

const char* output_kind_key(OutputKind kind) {
    switch (kind) {
        case OutputKind::Usb: return "usb";
        case OutputKind::BuiltIn: return "builtin";
        case OutputKind::Hdmi: return "hdmi";
        default: return "auto";
    }
}

OutputKind output_kind_from_key(const std::string& key) {
    const std::string k = lower(key);
    if (k == "usb") return OutputKind::Usb;
    if (k == "builtin") return OutputKind::BuiltIn;
    if (k == "hdmi") return OutputKind::Hdmi;
    return OutputKind::Auto;
}

OutputKind classify_sink(const std::string& name) {
    const std::string n = lower(name);
    if (contains(n, "usb")) return OutputKind::Usb;
    if (contains(n, "hdmi")) return OutputKind::Hdmi;
    if (contains(n, "platform-sound") || contains(n, "es8389") || contains(n, "stereo-fallback")) {
        return OutputKind::BuiltIn;
    }
    return OutputKind::Other;
}

int format_bits(const std::string& format) {
    const std::string f = lower(format);
    if (f.rfind("s16", 0) == 0) return 16;
    if (f.rfind("s24", 0) == 0) return 24;
    if (f.rfind("s32", 0) == 0 || f.rfind("float32", 0) == 0) return 32;
    return 0;
}

std::vector<Sink> parse_sinks(const std::string& text) {
    std::vector<Sink> sinks;
    const auto root = spotify::json::parse(text);
    if (!root.is_array()) return sinks;
    for (const auto& entry : root.items()) {
        Sink sink;
        sink.index = static_cast<uint32_t>(entry["index"].i64());
        sink.name = entry["name"].str();
        if (sink.name.empty()) continue;
        sink.description = entry["description"].str(sink.name);
        const std::string spec = entry["sample_specification"].str();
        sink.format = spec.substr(0, spec.find(' '));
        sink.kind = classify_sink(sink.name);
        // HDMI (and some USB) outputs list ports with an availability.
        const std::string active = entry["active_port"].str();
        for (const auto& port : entry["ports"].items()) {
            if (port["name"].str() == active) {
                sink.available = port["availability"].str() != "not available";
            }
        }
        sinks.push_back(std::move(sink));
    }
    return sinks;
}

std::vector<Stream> parse_streams(const std::string& text) {
    std::vector<Stream> streams;
    const auto root = spotify::json::parse(text);
    if (!root.is_array()) return streams;
    for (const auto& entry : root.items()) {
        Stream stream;
        stream.index = static_cast<uint32_t>(entry["index"].i64());
        stream.sink = static_cast<uint32_t>(entry["sink"].i64());
        const auto& props = entry["properties"];
        stream.app_name = props["application.name"].str();
        stream.binary = props["application.process.binary"].str();
        streams.push_back(std::move(stream));
    }
    return streams;
}

bool is_our_stream(const Stream& stream) {
    return lower(stream.binary) == "soloist" || contains(stream.app_name, "ZeroSpot");
}

// --- WirePlumber's USB format rule -------------------------------------------

std::string usb_format_path() {
    const char* config = std::getenv("XDG_CONFIG_HOME");
    const char* home = std::getenv("HOME");
    std::string dir = config && config[0] == '/' ? std::string(config)
                      : home && home[0] == '/'   ? std::string(home) + "/.config"
                                                 : std::string();
    return dir.empty() ? std::string() : dir + "/wireplumber/wireplumber.conf.d/zerospot-usb-format.conf";
}

std::string usb_format_conf(int bits) {
    const char* format = bits == 16 ? "S16LE" : "S24LE";
    std::string out;
    out += "# Written by ZeroSpot (Settings > USB bit depth). Delete this file, or pick\n";
    out += "# Auto in ZeroSpot, to go back to the default. Read when WirePlumber starts.\n";
    out += "monitor.alsa.rules = [\n";
    out += "  {\n";
    out += "    matches = [ { node.name = \"~alsa_output.usb-.*\" } ]\n";
    out += "    actions = { update-props = { audio.format = \"";
    out += format;
    out += "\" } }\n";
    out += "  }\n";
    out += "]\n";
    return out;
}

int read_usb_format(const std::string& path) {
    if (path.empty()) return 0;
    std::ifstream in(path);
    if (!in) return 0;
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    if (contains(text, "\"S16LE\"")) return 16;
    if (contains(text, "\"S24LE\"")) return 24;
    return 0;
}

bool write_usb_format(const std::string& path, int bits, std::string& error) {
    error.clear();
    if (path.empty()) {
        error = "no home folder";
        return false;
    }
    std::error_code ec;
    if (bits != 16 && bits != 24) {
        std::filesystem::remove(path, ec);
        if (ec) error = ec.message();
        return !ec;
    }
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    if (ec) {
        error = ec.message();
        return false;
    }
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        out << usb_format_conf(bits);
        if (!out) {
            error = "could not write the file";
            return false;
        }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        error = "could not save the file";
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

// --- SystemAudio -------------------------------------------------------------

SystemAudio::SystemAudio(std::string pactl) : pactl_(std::move(pactl)) {
    thread_ = std::thread([this] { loop(); });
}

SystemAudio::~SystemAudio() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
        jobs_.clear();
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void SystemAudio::set_runner(Runner runner) {
    std::lock_guard<std::mutex> lock(mutex_);
    runner_ = std::move(runner);
}

Snapshot SystemAudio::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return snap_;
}

void SystemAudio::post(std::function<void()> job) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_) return;
        jobs_.push_back(std::move(job));
    }
    cv_.notify_one();
}

void SystemAudio::loop() {
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return stop_ || !jobs_.empty(); });
            if (stop_) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        job();
    }
}

void SystemAudio::refresh() {
    {
        // One refresh waiting is enough.
        std::lock_guard<std::mutex> lock(mutex_);
        if (jobs_.size() > 2) return;
    }
    post([this] { do_refresh(); });
}

bool SystemAudio::run(const std::vector<std::string>& argv, std::string& out) {
    Runner runner;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        runner = runner_;
    }
    if (runner) return runner(argv, out);
    out.clear();
    if (argv.empty() || ::access(argv[0].c_str(), X_OK) != 0) return false;
    int fds[2];
    if (::pipe2(fds, O_CLOEXEC) != 0) return false;
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    std::vector<char*> args;
    for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    pid_t pid = -1;
    const int rc = ::posix_spawn(&pid, args[0], &actions, nullptr, args.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    ::close(fds[1]);
    if (rc != 0) {
        ::close(fds[0]);
        return false;
    }
    const int64_t deadline = now_ms() + kRunTimeoutMs;
    bool timed_out = false;
    char buf[4096];
    for (;;) {
        const int64_t left = deadline - now_ms();
        if (left <= 0) {
            timed_out = true;
            break;
        }
        pollfd p{fds[0], POLLIN, 0};
        const int n = ::poll(&p, 1, static_cast<int>(left));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            timed_out = n == 0;
            break;
        }
        const ssize_t got = ::read(fds[0], buf, sizeof buf);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        if (out.size() < kMaxOutput) out.append(buf, static_cast<size_t>(got));
    }
    ::close(fds[0]);
    if (timed_out) ::kill(pid, SIGKILL);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return !timed_out && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

void SystemAudio::do_refresh() {
    Snapshot next;
    std::string sinks_json, streams_json, default_sink;
    bool has_runner = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        has_runner = static_cast<bool>(runner_);
    }
    if (!has_runner && ::access(pactl_.c_str(), X_OK) != 0) {
        next.no_pactl = true;
    } else if (!run({pactl_, "-f", "json", "list", "sinks"}, sinks_json)) {
        next.no_server = true;
    } else {
        next.known = true;
        next.sinks = parse_sinks(sinks_json);
        if (run({pactl_, "get-default-sink"}, default_sink)) {
            while (!default_sink.empty() && std::isspace(static_cast<unsigned char>(default_sink.back()))) {
                default_sink.pop_back();
            }
            next.default_sink = default_sink;
        }
    }
    std::vector<Stream> streams;
    if (next.known && run({pactl_, "-f", "json", "list", "sink-inputs"}, streams_json)) {
        streams = parse_streams(streams_json);
        for (const auto& s : streams) {
            if (!is_our_stream(s)) continue;
            next.playing = true;
            for (const auto& sink : next.sinks) {
                if (sink.index == s.sink) next.our_sink = sink.name;
            }
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    next.generation = snap_.generation + 1;
    next.message_id = snap_.message_id;
    next.message_ok = snap_.message_ok;
    next.message = snap_.message;
    snap_ = std::move(next);
    streams_ = std::move(streams);
}

void SystemAudio::move_to(OutputKind kind, std::function<void(bool, std::string)> done) {
    post([this, kind, done = std::move(done)] {
        do_refresh();
        Snapshot snap;
        std::vector<Stream> streams;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            snap = snap_;
            streams = streams_;
        }
        auto finish = [&](bool ok, std::string message) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                ++message_id_;
                snap_.message_id = message_id_;
                snap_.message_ok = ok;
                snap_.message = message;
            }
            if (done) done(ok, std::move(message));
        };
        if (snap.no_pactl) return finish(false, "Needs pulseaudio-utils (pactl)");
        if (!snap.known) return finish(false, "No sound server answered");
        std::string target;
        if (kind == OutputKind::Auto) {
            target = snap.default_sink.empty() ? "@DEFAULT_SINK@" : snap.default_sink;
        } else {
            for (const auto& sink : snap.sinks) {
                if (sink.kind == kind && sink.available) {
                    target = sink.name;
                    break;
                }
            }
            if (target.empty()) return finish(false, std::string(output_kind_name(kind)) + " isn't connected");
        }
        bool moved = false, any = false;
        for (const auto& s : streams) {
            if (!is_our_stream(s)) continue;
            any = true;
            std::string ignored;
            moved = run({pactl_, "move-sink-input", std::to_string(s.index), target}, ignored) || moved;
        }
        do_refresh();
        if (!any) return finish(true, "Used when the music plays");
        finish(moved, moved ? std::string("Playing on ") + output_kind_name(kind) : "Could not move the sound");
    });
}

} // namespace player::audio
