/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 *
 * zerospot-pulse-relay: lets Spotify Soloist play into PipeWire, and nothing
 * else in.
 *
 * Soloist runs as its own system user (zerospot-soloist.service), which
 * can't reach the login user's PipeWire socket ($XDG_RUNTIME_DIR/pulse/
 * native). Opening PipeWire's PulseAudio server on TCP would let every local
 * account record the microphone and control the sound, so instead this relay
 * (started by the ZeroSpot app, as the login user) listens on 127.0.0.1:4713,
 * accepts a connection only when the kernel says it comes from Soloist's
 * account, and copies bytes to and from the user's own PipeWire socket.
 *
 *   zerospot-pulse-relay [--upstream SOCKET] [--port 4713]
 *       [--allow-uid-file /run/zerospot-soloist/uid]
 *       [--allow-user zerospot-soloist] [--allow-uid N]...
 *
 * Soloist's account is a systemd DynamicUser: its number can change at each
 * start, and many images can't look it up by name (no nss-systemd in
 * /etc/nsswitch.conf). So Soloist's launcher writes it to
 * /run/zerospot-soloist/uid, and the relay trusts that file only when the
 * file and its folder belong to that same account and no one else can
 * write them. The name lookup stays as a second way.
 *
 * SOCKET defaults to $XDG_RUNTIME_DIR/pulse/native (or /run/user/UID/...).
 *
 * Exits quietly if the port is taken (another relay already runs).
 */

#include "loopback_peer.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

struct Options {
    unsigned port = 4713;
    std::string upstream;
    std::string allow_user = "zerospot-soloist";
    std::string allow_uid_file = "/run/zerospot-soloist/uid";
    std::vector<uid_t> allow_uids;
};

constexpr int kMaxClients = 8;
std::atomic<int> g_clients{0};

void log_line(const std::string& text) {
    std::fprintf(stderr, "zerospot-pulse-relay: %s\n", text.c_str());
    std::fflush(stderr);
}

// The uid in the file, if the file and its folder are owned by that uid
// (not root) and writable by no one else. Read for every connection.
bool uid_from_file(const std::string& path, uid_t& out) {
    if (path.empty()) return false;
    struct stat file {}, dir {};
    const std::string folder = path.substr(0, path.find_last_of('/') == std::string::npos ? 0 : path.find_last_of('/'));
    if (::lstat(path.c_str(), &file) != 0 || !S_ISREG(file.st_mode)) return false;
    if (folder.empty() || ::lstat(folder.c_str(), &dir) != 0 || !S_ISDIR(dir.st_mode)) return false;
    if ((file.st_mode & 022) != 0 || (dir.st_mode & 022) != 0) return false;
    std::ifstream in(path);
    unsigned long value = 0;
    if (!(in >> value) || value == 0) return false;
    const uid_t uid = static_cast<uid_t>(value);
    if (file.st_uid != uid || dir.st_uid != uid) return false;
    out = uid;
    return true;
}

bool allowed(uid_t uid, const Options& o) {
    if (uid == 0) return false;
    for (uid_t a : o.allow_uids) {
        if (a == uid) return true;
    }
    uid_t from_file = 0;
    if (uid_from_file(o.allow_uid_file, from_file) && from_file == uid) return true;
    // Soloist's account is a systemd DynamicUser: its uid can change between
    // restarts, so look it up for every connection (nss-systemd knows it
    // while the service runs).
    if (o.allow_user.empty()) return false;
    struct passwd pw {};
    struct passwd* found = nullptr;
    std::vector<char> buf(4096);
    if (::getpwnam_r(o.allow_user.c_str(), &pw, buf.data(), buf.size(), &found) != 0 || !found) return false;
    return found->pw_uid == uid && uid != 0;
}

int connect_upstream(const std::string& path) {
    sockaddr_un addr{};
    if (path.size() >= sizeof addr.sun_path) return -1;
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

// Copies both ways until either side closes.
void pump(int a, int b) {
    std::vector<char> buf(64 * 1024);
    pollfd fds[2] = {{a, POLLIN, 0}, {b, POLLIN, 0}};
    for (;;) {
        if (::poll(fds, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        bool done = false;
        for (int i = 0; i < 2 && !done; ++i) {
            if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const int from = fds[i].fd, to = fds[1 - i].fd;
            const ssize_t n = ::recv(from, buf.data(), buf.size(), 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                done = true;
                break;
            }
            size_t sent = 0;
            while (sent < static_cast<size_t>(n)) {
                const ssize_t w = ::send(to, buf.data() + sent, static_cast<size_t>(n) - sent, MSG_NOSIGNAL);
                if (w < 0 && errno == EINTR) continue;
                if (w <= 0) {
                    done = true;
                    break;
                }
                sent += static_cast<size_t>(w);
            }
        }
        if (done) break;
    }
    ::close(a);
    ::close(b);
    --g_clients;
}

int usage() {
    std::fprintf(stderr,
                 "usage: zerospot-pulse-relay [--upstream SOCKET] [--port N] [--allow-uid-file PATH]\n"
                 "                            [--allow-user NAME] [--allow-uid N]...\n");
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (i + 1 >= argc) return usage();
        const char* value = argv[++i];
        if (arg == "--upstream") {
            o.upstream = value;
        } else if (arg == "--port") {
            o.port = static_cast<unsigned>(std::strtoul(value, nullptr, 10));
        } else if (arg == "--allow-uid-file") {
            o.allow_uid_file = value;
        } else if (arg == "--allow-user") {
            o.allow_user = value;
        } else if (arg == "--allow-uid") {
            o.allow_uids.push_back(static_cast<uid_t>(std::strtoul(value, nullptr, 10)));
        } else {
            return usage();
        }
    }
    if (o.upstream.empty()) {
        const char* runtime = std::getenv("XDG_RUNTIME_DIR");
        o.upstream = (runtime && *runtime ? std::string(runtime) : "/run/user/" + std::to_string(::getuid())) +
                     "/pulse/native";
    }
    if (o.port == 0 || o.port > 65535) return usage();
    if (::geteuid() == 0) {
        log_line("not as root: run as the user whose PipeWire Soloist should play into");
        return 2;
    }
    ::signal(SIGPIPE, SIG_IGN);

    const int listener = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listener < 0) return 1;
    int one = 1;
    ::setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(o.port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
        if (errno == EADDRINUSE) return 0; // a relay already runs
        log_line(std::string("bind: ") + std::strerror(errno));
        return 1;
    }
    if (::listen(listener, 8) != 0) return 1;
    log_line("listening on 127.0.0.1:" + std::to_string(o.port) + " for " +
             (o.allow_user.empty() ? std::string("the allowed uids") : o.allow_user));

    for (;;) {
        sockaddr_in peer{};
        socklen_t len = sizeof peer;
        const int fd = ::accept4(listener, reinterpret_cast<sockaddr*>(&peer), &len, SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno != EINTR) ::usleep(100000);
            continue;
        }
        uid_t uid = 0;
        const bool known = loopback_peer::peer_uid(ntohs(peer.sin_port), o.port, uid);
        if (!known || !allowed(uid, o)) {
            log_line(known ? "refused a connection from uid " + std::to_string(uid)
                           : std::string("refused a connection (owner unknown)"));
            ::close(fd);
            continue;
        }
        if (g_clients >= kMaxClients) {
            ::close(fd);
            continue;
        }
        const int up = connect_upstream(o.upstream);
        if (up < 0) {
            log_line("PipeWire isn't reachable at " + o.upstream);
            ::close(fd);
            continue;
        }
        ++g_clients;
        std::thread(pump, fd, up).detach();
    }
}
