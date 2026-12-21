/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <string>
#include <vector>

namespace app {

// The Gh0st OS shell link: one end of a SOCK_SEQPACKET socketpair in
// $GH0ST_SHELL_FD, one tab-separated message per packet. On stock firmware
// there is none and every call does nothing.
class Gh0stLink {
public:
    // Takes the fd from $GH0ST_SHELL_FD (close-on-exec, non-blocking) and
    // removes the variable, so helper programs never see it.
    bool open_from_environment();
    bool available() const { return fd_ >= 0; }
    int fd() const { return fd_; }

    // Sends verb<TAB>arg...; a failed send is ignored.
    void send(const std::vector<std::string>& fields);

    // Messages waiting on the link (non-blocking). Empty vector: nothing.
    // Sets `closed` when the shell went away.
    std::vector<std::vector<std::string>> receive(bool& closed);

    void close();

private:
    int fd_{-1};
};

} // namespace app
