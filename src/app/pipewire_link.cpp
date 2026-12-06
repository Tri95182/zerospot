#include "pipewire_link.h"

#include "http_client.h"
#include "logger.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace app {
namespace {

std::string read_file(const std::string& path) {
    std::ifstream in(path);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// Runs a command (no shell) and waits; true if it exited 0.
bool run(const std::vector<std::string>& args, const std::vector<std::string>& extra_env) {
    std::vector<std::string> env_strings;
    for (char** e = environ; e && *e; ++e) env_strings.emplace_back(*e);
    for (const auto& kv : extra_env) env_strings.push_back(kv);
    std::vector<char*> argv, envp;
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    for (const auto& e : env_strings) envp.push_back(const_cast<char*>(e.c_str()));
    envp.push_back(nullptr);
    pid_t pid = 0;
    if (posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), envp.data()) != 0) return false;
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return false;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

void link(PipeWireLinkOptions o) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::exists(o.pipewire_pulse, ec)) return; // no PipeWire on this system
    const uid_t uid = getuid();
    if (uid == 0) return; // not a login user's session
    const char* xdg_runtime = std::getenv("XDG_RUNTIME_DIR");
    const std::string runtime = xdg_runtime && *xdg_runtime ? xdg_runtime : "/run/user/" + std::to_string(uid);
    if (!fs::exists(runtime + "/pulse/native", ec) && !fs::exists(runtime + "/pipewire-0", ec)) {
        LOG_INFO("PipeWire installed but not running for this user: Soloist plays to the sound card");
        return;
    }

    // The drop-in: PipeWire's PulseAudio server also listens on loopback TCP,
    // which Soloist's system user can reach (it can't reach this user's
    // runtime folder).
    const char* xdg_config = std::getenv("XDG_CONFIG_HOME");
    const char* home = std::getenv("HOME");
    const std::string config =
        xdg_config && *xdg_config ? xdg_config : std::string(home && *home ? home : "") + "/.config";
    const fs::path dir = fs::path(config) / "pipewire" / "pipewire-pulse.conf.d";
    const fs::path dropin = dir / "90-zerospot.conf";
    const std::string text = pipewire_link_dropin_text(o.pulse_port);
    bool wrote = false;
    if (read_file(dropin.string()) != text) {
        fs::create_directories(dir, ec);
        std::ofstream out(dropin, std::ios::trunc);
        out << text;
        out.close();
        wrote = static_cast<bool>(out);
        if (!wrote) {
            LOG_WARN("PipeWire: couldn't write {}", dropin.string());
            return;
        }
        LOG_INFO("PipeWire: wrote {}", dropin.string());
    }
    if (wrote || !pulse_port_listening(o.net_tcp, o.pulse_port)) {
        // Apply it: restart this user's pipewire-pulse (other apps' sound
        // pauses for a moment, once).
        const bool ok = run({"systemctl", "--user", "restart", "pipewire-pulse.service"},
                            {"XDG_RUNTIME_DIR=" + runtime, "DBUS_SESSION_BUS_ADDRESS=unix:path=" + runtime + "/bus"});
        if (!ok) LOG_WARN("PipeWire: restarting pipewire-pulse failed");
        for (int i = 0; i < 30 && !pulse_port_listening(o.net_tcp, o.pulse_port); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    }
    if (!pulse_port_listening(o.net_tcp, o.pulse_port)) {
        LOG_WARN("PipeWire: its PulseAudio server doesn't listen on 127.0.0.1:{}", o.pulse_port);
        return;
    }
    // Soloist still on the sound card (started before the link was on):
    // restart it so it plays into PipeWire.
    std::string audio = read_file(o.soloist_audio);
    while (!audio.empty() && (audio.back() == '\n' || audio.back() == ' ')) audio.pop_back();
    if (audio == "alsa") {
        spotify::HttpClient http("127.0.0.1", static_cast<uint16_t>(o.setup_port));
        http.set_timeout_ms(1500);
        const auto response = http.post("/local/restart-soloist");
        LOG_INFO("PipeWire link on: restarting Soloist to play through it ({})", response.ok() ? "asked" : "failed");
    } else {
        LOG_INFO("PipeWire link on (Soloist: {})", audio.empty() ? "not running" : audio);
    }
}

} // namespace

bool pulse_port_listening(const std::string& net_tcp, int port) {
    char needle[40];
    std::snprintf(needle, sizeof needle, "0100007F:%04X 00000000:0000 0A", port);
    std::ifstream in(net_tcp);
    std::string line;
    while (std::getline(in, line)) {
        for (auto& c : line) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (line.find(needle) != std::string::npos) return true;
    }
    return false;
}

std::string pipewire_link_dropin_text(int port) {
    return "# Written by ZeroSpot. PipeWire's PulseAudio server also listens on\n"
           "# 127.0.0.1:" + std::to_string(port) + " so Spotify Soloist (running as its own system\n"
           "# user, which can't reach this user's sockets) can play into PipeWire\n"
           "# next to other apps. Delete this file to undo.\n"
           "pulse.properties = {\n"
           "    server.address = [ \"unix:native\" \"tcp:127.0.0.1:" + std::to_string(port) + "\" ]\n"
           "}\n";
}

void start_pipewire_link(const PipeWireLinkOptions& options) {
    std::thread([options] { link(options); }).detach();
}

} // namespace app
