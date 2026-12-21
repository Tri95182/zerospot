/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "gh0st_link.h"

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>

namespace app {

bool Gh0stLink::open_from_environment() {
    const char* value = std::getenv("GH0ST_SHELL_FD");
    if (!value || !*value) return false;
    char* end = nullptr;
    const long fd = std::strtol(value, &end, 10);
    ::unsetenv("GH0ST_SHELL_FD");
    if (!end || *end || fd < 3 || fd > 65535) return false;
    if (::fcntl(static_cast<int>(fd), F_GETFD) < 0) return false;
    ::fcntl(static_cast<int>(fd), F_SETFD, FD_CLOEXEC);
    ::fcntl(static_cast<int>(fd), F_SETFL, ::fcntl(static_cast<int>(fd), F_GETFL) | O_NONBLOCK);
    fd_ = static_cast<int>(fd);
    return true;
}

void Gh0stLink::send(const std::vector<std::string>& fields) {
    if (fd_ < 0 || fields.empty()) return;
    std::string packet;
    for (size_t i = 0; i < fields.size(); ++i) {
        if (i) packet += '\t';
        // No tabs or line breaks inside a field.
        for (char c : fields[i]) packet += (c == '\t' || c == '\n' || c == '\r') ? ' ' : c;
    }
    if (packet.size() > 8000) packet.resize(8000);
    const ssize_t ignored = ::send(fd_, packet.data(), packet.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
    (void)ignored;
}

std::vector<std::vector<std::string>> Gh0stLink::receive(bool& closed) {
    closed = false;
    std::vector<std::vector<std::string>> messages;
    if (fd_ < 0) return messages;
    char buf[8192];
    for (int i = 0; i < 64; ++i) {
        const ssize_t got = ::recv(fd_, buf, sizeof buf, MSG_DONTWAIT);
        if (got > 0) {
            std::vector<std::string> fields(1);
            for (ssize_t j = 0; j < got; ++j) {
                if (buf[j] == '\t') {
                    fields.emplace_back();
                } else {
                    fields.back() += buf[j];
                }
            }
            messages.push_back(std::move(fields));
            continue;
        }
        if (got == 0) {
            closed = true;
        } else if (errno == EINTR) {
            continue;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
            closed = true;
        }
        break;
    }
    return messages;
}

void Gh0stLink::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

} // namespace app
