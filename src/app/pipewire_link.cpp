#include "pipewire_link.h"

#include "http_client.h"
#include "logger.h"

#include <signal.h>
#include <sys/stat.h>
#include <cerrno>
#include <cctype>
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

// Starts a program in its own session (it outlives the app) and reaps it.
pid_t spawn_detached(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
    pid_t pid = 0;
    const int rc = posix_spawn(&pid, argv[0], nullptr, &attr, argv.data(), environ);
    posix_spawnattr_destroy(&attr);
    return rc == 0 ? pid : -1;
}

// Relays of this user whose program file was replaced (package update).
std::vector<pid_t> outdated_relays(const std::string& relay, uid_t uid) {
    namespace fs = std::filesystem;
    std::vector<pid_t> found;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator("/proc", ec)) {
        const std::string name = entry.path().filename().string();
        if (name.empty() || name.find_first_not_of("0123456789") != std::string::npos) continue;
        struct stat st {};
        if (::stat(entry.path().c_str(), &st) != 0 || st.st_uid != uid) continue;
        char exe[512];
        const ssize_t n = ::readlink((entry.path() / "exe").c_str(), exe, sizeof exe - 1);
        if (n <= 0) continue;
        const std::string target(exe, static_cast<size_t>(n));
        if (target == relay + " (deleted)") found.push_back(static_cast<pid_t>(std::stol(name)));
    }
    return found;
}

bool outdated_relay_running(const std::string& relay, uid_t uid) {
    return !outdated_relays(relay, uid).empty();
}

void stop_outdated_relays(const std::string& relay, uid_t uid) {
    for (pid_t pid : outdated_relays(relay, uid)) {
        LOG_INFO("PipeWire: stopping the sound relay from before the update (pid {})", pid);
        ::kill(pid, SIGTERM);
    }
}

void link(PipeWireLinkOptions o) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::exists(o.pipewire_pulse, ec)) return; // no PipeWire on this system
    const uid_t uid = getuid();
    if (uid == 0) return; // not a login user's session
    const char* xdg_runtime = std::getenv("XDG_RUNTIME_DIR");
    const std::string runtime = xdg_runtime && *xdg_runtime ? xdg_runtime : "/run/user/" + std::to_string(uid);
    if (!fs::exists(runtime + "/pulse/native", ec)) {
        LOG_INFO("PipeWire installed but not running for this user: Soloist plays to the sound card");
        return;
    }
    if (!fs::exists(o.relay, ec)) {
        LOG_WARN("PipeWire: {} is missing (broken package?)", o.relay);
        return;
    }
    const char* xdg_config = std::getenv("XDG_CONFIG_HOME");
    const char* home = std::getenv("HOME");
    const fs::path config =
        xdg_config && *xdg_config ? fs::path(xdg_config) : fs::path(home && *home ? home : "") / ".config";

    // ci88 had PipeWire's PulseAudio server listen on 127.0.0.1:4713 for
    // every local account. Remove that drop-in and restart pipewire-pulse
    // so the port closes (other apps' sound pauses for a moment, once).
    const fs::path old_dropin = config / "pipewire" / "pipewire-pulse.conf.d" / "90-zerospot.conf";
    if (is_zerospot_dropin(read_file(old_dropin.string()))) {
        fs::remove(old_dropin, ec);
        LOG_INFO("PipeWire: removed {} (PipeWire no longer listens on TCP)", old_dropin.string());
        const bool ok = run({"systemctl", "--user", "restart", "pipewire-pulse.service"},
                            {"XDG_RUNTIME_DIR=" + runtime, "DBUS_SESSION_BUS_ADDRESS=unix:path=" + runtime + "/bus"});
        if (!ok) LOG_WARN("PipeWire: restarting pipewire-pulse failed");
        for (int i = 0; i < 30; ++i) {
            uid_t owner = 0;
            if (!pulse_port_listening(o.net_tcp, o.pulse_port, &owner)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    }

    // Start the relay again at the next login (TryExec: skipped once ZeroSpot
    // is uninstalled).
    const fs::path autostart = config / "autostart" / "zerospot-pulse-relay.desktop";
    const std::string entry = pipewire_relay_autostart_text(o.relay);
    if (read_file(autostart.string()) != entry) {
        fs::create_directories(autostart.parent_path(), ec);
        std::ofstream out(autostart, std::ios::trunc);
        out << entry;
        out.close();
        if (out) LOG_INFO("PipeWire: wrote {}", autostart.string());
    }

    // A relay from before an update keeps running the old program (its file
    // shows as "(deleted)"): stop it so the new one takes the port.
    stop_outdated_relays(o.relay, uid);
    for (int i = 0; i < 20; ++i) {
        uid_t owner = 0;
        if (!pulse_port_listening(o.net_tcp, o.pulse_port, &owner) || owner != uid) break;
        if (!outdated_relay_running(o.relay, uid)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    // Start it now (it exits at once if one already runs).
    const pid_t pid = spawn_detached({o.relay, "--port", std::to_string(o.pulse_port)});
    if (pid < 0) {
        LOG_WARN("PipeWire: couldn't start {}", o.relay);
        return;
    }
    uid_t owner = 0;
    for (int i = 0; i < 30 && !pulse_port_listening(o.net_tcp, o.pulse_port, &owner); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (!pulse_port_listening(o.net_tcp, o.pulse_port, &owner) || owner != uid) {
        LOG_WARN("PipeWire: the sound relay isn't listening on 127.0.0.1:{}", o.pulse_port);
    } else {
        // Soloist still on the sound card (started before the relay ran):
        // restart it so it plays into PipeWire.
        std::string audio = read_file(o.soloist_audio);
        while (!audio.empty() && (audio.back() == '\n' || audio.back() == ' ')) audio.pop_back();
        if (audio == "alsa") {
            spotify::HttpClient http("127.0.0.1", static_cast<uint16_t>(o.setup_port));
            http.set_timeout_ms(1500);
            const auto response = http.post("/local/restart-soloist");
            LOG_INFO("PipeWire relay on: restarting Soloist to play through it ({})",
                     response.ok() ? "asked" : "failed");
        } else {
            LOG_INFO("PipeWire relay on (Soloist: {})", audio.empty() ? "not running" : audio);
        }
    }
    // Reap the relay when it exits (this thread then ends).
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
}

} // namespace

bool pulse_port_listening(const std::string& net_tcp, int port, uid_t* owner) {
    char local[24];
    std::snprintf(local, sizeof local, "0100007F:%04X", port);
    std::ifstream in(net_tcp);
    std::string line;
    std::getline(in, line); // header
    while (std::getline(in, line)) {
        std::istringstream fields(line);
        std::string sl, loc, rem, state, queues, timer, retransmits;
        unsigned long uid = 0;
        if (!(fields >> sl >> loc >> rem >> state >> queues >> timer >> retransmits >> uid)) continue;
        for (auto& c : loc) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (loc == local && state == "0A") {
            if (owner) *owner = static_cast<uid_t>(uid);
            return true;
        }
    }
    return false;
}

std::string pipewire_relay_autostart_text(const std::string& relay) {
    return "[Desktop Entry]\n"
           "# Written by ZeroSpot: lets Spotify Soloist (and only Soloist) play\n"
           "# through PipeWire. Delete this file to undo.\n"
           "Type=Application\n"
           "Name=ZeroSpot sound relay\n"
           "Exec=" + relay + "\n"
           "TryExec=" + relay + "\n"
           "NoDisplay=true\n"
           "Terminal=false\n";
}

bool is_zerospot_dropin(const std::string& text) {
    return text.rfind("# Written by ZeroSpot.", 0) == 0;
}

void start_pipewire_link(const PipeWireLinkOptions& options) {
    std::thread([options] { link(options); }).detach();
}

} // namespace app
