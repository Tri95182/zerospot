/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 *
 * Which local user is on the other end of an accepted loopback TCP
 * connection? The kernel lists every TCP socket with its owner's uid in
 * /proc/net/tcp (and tcp6 for dual-stack clients). The client's socket is the
 * one whose local port is the peer's port and whose remote port is ours.
 * Used by zerospot-setup (its /local routes) and zerospot-pulse-relay.
 */
#pragma once

#include <sys/types.h>

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

namespace loopback_peer {

// One line of /proc/net/tcp{,6}: "sl local rem st tx:rx tr:tm retr uid ...".
// Returns true and sets uid when the line is the client socket
// (local port == peer_port, remote port == server_port).
inline bool match_line(const std::string& line, unsigned peer_port, unsigned server_port, uid_t& uid) {
    std::istringstream in(line);
    std::string sl, local, remote, state, queues, timer, retransmits;
    unsigned long owner = 0;
    if (!(in >> sl >> local >> remote >> state >> queues >> timer >> retransmits >> owner)) return false;
    const size_t lc = local.rfind(':'), rc = remote.rfind(':');
    if (lc == std::string::npos || rc == std::string::npos) return false;
    char want_local[8], want_remote[8];
    std::snprintf(want_local, sizeof want_local, "%04X", peer_port & 0xffffu);
    std::snprintf(want_remote, sizeof want_remote, "%04X", server_port & 0xffffu);
    if (local.compare(lc + 1, std::string::npos, want_local) != 0) return false;
    if (remote.compare(rc + 1, std::string::npos, want_remote) != 0) return false;
    uid = static_cast<uid_t>(owner);
    return true;
}

// The uid owning the client end of a loopback connection from peer_port to
// our server_port. False if it can't be found (then refuse the client).
inline bool peer_uid(unsigned peer_port, unsigned server_port, uid_t& uid,
                     const std::string& net_tcp = "/proc/net/tcp",
                     const std::string& net_tcp6 = "/proc/net/tcp6") {
    for (const std::string* path : {&net_tcp, &net_tcp6}) {
        std::ifstream file(*path);
        std::string line;
        std::getline(file, line); // header
        while (std::getline(file, line)) {
            if (match_line(line, peer_port, server_port, uid)) return true;
        }
    }
    return false;
}

// Regular login accounts (Debian: 1000-59999) and root. Not system or
// service accounts (other packages' daemons, nobody, systemd DynamicUser).
inline bool is_login_user(uid_t uid) {
    return uid == 0 || (uid >= 1000 && uid < 60000);
}

} // namespace loopback_peer
