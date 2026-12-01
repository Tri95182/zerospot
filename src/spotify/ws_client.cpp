/*
 * SPDX-FileCopyrightText: 2026 ZeroTune contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "ws_client.h"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <random>

#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace spotify {
namespace {

constexpr size_t kMaxMessage = 4U * 1024U * 1024U;

std::string base64(const uint8_t* data, size_t size) {
    static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < size; i += 3) {
        uint32_t chunk = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < size) chunk |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < size) chunk |= data[i + 2];
        out.push_back(table[(chunk >> 18) & 63]);
        out.push_back(table[(chunk >> 12) & 63]);
        out.push_back(i + 1 < size ? table[(chunk >> 6) & 63] : '=');
        out.push_back(i + 2 < size ? table[chunk & 63] : '=');
    }
    return out;
}

uint32_t random_u32() {
    static thread_local std::mt19937 rng(static_cast<uint32_t>(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    return rng();
}

bool wait_fd(int fd, short events, int timeout_ms) {
    pollfd pfd{fd, events, 0};
    for (;;) {
        const int rc = ::poll(&pfd, 1, timeout_ms);
        if (rc > 0) return true;
        if (rc == 0) return false;
        if (errno != EINTR) return false;
    }
}

} // namespace

WsClient::~WsClient() {
    close();
}

void WsClient::close() {
    if (fd_ >= 0) {
        ::shutdown(fd_, SHUT_RDWR);
        ::close(fd_);
        fd_ = -1;
    }
    partial_.clear();
}

void WsClient::interrupt() {
    std::lock_guard<std::mutex> lock(send_mutex_);
    if (fd_ >= 0) {
        ::shutdown(fd_, SHUT_RDWR);
    }
}

bool WsClient::connect(const std::string& host, uint16_t port, const std::string& path,
                       int timeout_ms, std::string& error) {
    close();
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* results = nullptr;
    if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &results) != 0 || !results) {
        error = "resolve failed";
        return false;
    }
    int fd = -1;
    for (addrinfo* ai = results; ai; ai = ai->ai_next) {
        fd = ::socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) continue;
        if (::connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        error = std::strerror(errno);
        ::close(fd);
        fd = -1;
    }
    ::freeaddrinfo(results);
    if (fd < 0) {
        if (error.empty()) error = "connect failed";
        return false;
    }
    const int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    fd_ = fd;

    uint8_t key_bytes[16];
    for (int i = 0; i < 16; i += 4) {
        const uint32_t r = random_u32();
        std::memcpy(key_bytes + i, &r, 4);
    }
    const std::string request = "GET " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                                "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " +
                                base64(key_bytes, sizeof(key_bytes)) +
                                "\r\nSec-WebSocket-Version: 13\r\n\r\n";
    if (::send(fd_, request.data(), request.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(request.size())) {
        error = "handshake send failed";
        close();
        return false;
    }

    // Read the HTTP response headers byte by byte (they are short) so no
    // frame bytes that follow are consumed.
    std::string headers;
    while (headers.find("\r\n\r\n") == std::string::npos) {
        uint8_t c = 0;
        if (!read_exact(&c, 1, timeout_ms)) {
            error = "handshake timeout";
            close();
            return false;
        }
        headers.push_back(static_cast<char>(c));
        if (headers.size() > 8192) {
            error = "handshake too long";
            close();
            return false;
        }
    }
    if (headers.compare(0, 12, "HTTP/1.1 101") != 0) {
        error = "handshake refused: " + headers.substr(0, headers.find("\r\n"));
        close();
        return false;
    }
    return true;
}

bool WsClient::read_exact(uint8_t* out, size_t size, int timeout_ms) {
    size_t got = 0;
    while (got < size) {
        if (!wait_fd(fd_, POLLIN, timeout_ms)) return false;
        const ssize_t n = ::recv(fd_, out + got, size - got, 0);
        if (n > 0) {
            got += static_cast<size_t>(n);
        } else if (n == 0) {
            return false;
        } else if (errno != EINTR && errno != EAGAIN) {
            return false;
        }
    }
    return true;
}

bool WsClient::send_frame(uint8_t opcode, const std::string& payload) {
    std::lock_guard<std::mutex> lock(send_mutex_);
    if (fd_ < 0) return false;
    std::string frame;
    frame.push_back(static_cast<char>(0x80 | opcode));
    const size_t size = payload.size();
    if (size < 126) {
        frame.push_back(static_cast<char>(0x80 | size));
    } else if (size <= 0xFFFF) {
        frame.push_back(static_cast<char>(0x80 | 126));
        frame.push_back(static_cast<char>((size >> 8) & 0xFF));
        frame.push_back(static_cast<char>(size & 0xFF));
    } else {
        frame.push_back(static_cast<char>(0x80 | 127));
        for (int shift = 56; shift >= 0; shift -= 8) {
            frame.push_back(static_cast<char>((static_cast<uint64_t>(size) >> shift) & 0xFF));
        }
    }
    const uint32_t mask_value = random_u32();
    uint8_t mask[4];
    std::memcpy(mask, &mask_value, 4);
    frame.append(reinterpret_cast<const char*>(mask), 4);
    for (size_t i = 0; i < size; ++i) {
        frame.push_back(static_cast<char>(payload[i] ^ static_cast<char>(mask[i % 4])));
    }
    size_t sent = 0;
    while (sent < frame.size()) {
        const ssize_t n = ::send(fd_, frame.data() + sent, frame.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool WsClient::send_text(const std::string& text) {
    return send_frame(0x1, text);
}

WsClient::ReadResult WsClient::read_message(std::string& message, int timeout_ms) {
    if (fd_ < 0) return ReadResult::Closed;
    for (;;) {
        if (!wait_fd(fd_, POLLIN, timeout_ms)) {
            return ReadResult::Timeout;
        }
        uint8_t header[2];
        // Once a frame starts, read it to the end with a generous timeout.
        if (!read_exact(header, 2, 5000)) {
            close();
            return ReadResult::Closed;
        }
        const bool fin = (header[0] & 0x80) != 0;
        const uint8_t opcode = header[0] & 0x0F;
        const bool masked = (header[1] & 0x80) != 0;
        uint64_t length = header[1] & 0x7F;
        if (length == 126) {
            uint8_t ext[2];
            if (!read_exact(ext, 2, 5000)) { close(); return ReadResult::Closed; }
            length = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
        } else if (length == 127) {
            uint8_t ext[8];
            if (!read_exact(ext, 8, 5000)) { close(); return ReadResult::Closed; }
            length = 0;
            for (uint8_t b : ext) length = (length << 8) | b;
        }
        if (length > kMaxMessage) {
            close();
            return ReadResult::Closed;
        }
        uint8_t mask[4] = {0, 0, 0, 0};
        if (masked && !read_exact(mask, 4, 5000)) { close(); return ReadResult::Closed; }
        std::string payload(static_cast<size_t>(length), '\0');
        if (length > 0 && !read_exact(reinterpret_cast<uint8_t*>(&payload[0]), payload.size(), 5000)) {
            close();
            return ReadResult::Closed;
        }
        if (masked) {
            for (size_t i = 0; i < payload.size(); ++i) payload[i] ^= static_cast<char>(mask[i % 4]);
        }

        switch (opcode) {
            case 0x8: // close
                send_frame(0x8, "");
                close();
                return ReadResult::Closed;
            case 0x9: // ping
                send_frame(0xA, payload);
                continue;
            case 0xA: // pong
                continue;
            case 0x1: // text
            case 0x2: // binary (treated as text)
                partial_ = payload;
                break;
            case 0x0: // continuation
                partial_ += payload;
                break;
            default:
                continue;
        }
        if (partial_.size() > kMaxMessage) {
            close();
            return ReadResult::Closed;
        }
        if (fin) {
            message.swap(partial_);
            partial_.clear();
            return ReadResult::Message;
        }
    }
}

} // namespace spotify
