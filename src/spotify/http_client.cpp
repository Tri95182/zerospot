/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "http_client.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

namespace spotify {
namespace {

constexpr size_t kMaxResponseBytes = 8U * 1024U * 1024U;

class Socket {
public:
    Socket() = default;
    ~Socket() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;

    int fd() const { return fd_; }
    void reset(int fd) {
        if (fd_ >= 0) ::close(fd_);
        fd_ = fd;
    }

private:
    int fd_{-1};
};

// The calling request's cancel fd (HttpClient::set_cancel_fd), -1 for none.
thread_local int t_cancel_fd = -1;

bool wait_fd(int fd, short events, int timeout_ms) {
    pollfd pfd[2]{};
    pfd[0].fd = fd;
    pfd[0].events = events;
    pfd[1].fd = t_cancel_fd;
    pfd[1].events = POLLIN;
    const nfds_t count = t_cancel_fd >= 0 ? 2 : 1;
    for (;;) {
        const int rc = ::poll(pfd, count, timeout_ms);
        if (rc > 0 && count == 2 && pfd[1].revents) return false; // cancelled
        if (rc > 0) return true;
        if (rc == 0) return false;
        if (errno != EINTR) return false;
    }
}

bool connect_with_timeout(Socket& socket,
                          const std::string& host,
                          uint16_t port,
                          int timeout_ms,
                          std::string& error) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* results = nullptr;
    const std::string port_text = std::to_string(port);
    const int gai = ::getaddrinfo(host.c_str(), port_text.c_str(), &hints, &results);
    if (gai != 0 || !results) {
        error = std::string("resolve failed: ") + ::gai_strerror(gai);
        return false;
    }

    bool connected = false;
    for (addrinfo* ai = results; ai && !connected; ai = ai->ai_next) {
        const int fd = ::socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC | SOCK_NONBLOCK,
                                ai->ai_protocol);
        if (fd < 0) {
            error = std::strerror(errno);
            continue;
        }
        socket.reset(fd);
        const int rc = ::connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc == 0) {
            connected = true;
            break;
        }
        if (errno != EINPROGRESS) {
            error = std::strerror(errno);
            continue;
        }
        if (!wait_fd(fd, POLLOUT, timeout_ms)) {
            error = "connect timeout";
            continue;
        }
        int so_error = 0;
        socklen_t len = sizeof(so_error);
        ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &len);
        if (so_error != 0) {
            error = std::strerror(so_error);
            continue;
        }
        connected = true;
    }
    ::freeaddrinfo(results);
    if (connected) {
        const int one = 1;
        ::setsockopt(socket.fd(), IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    }
    return connected;
}

bool send_all(int fd, const std::string& data, int timeout_ms, std::string& error) {
    size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (!wait_fd(fd, POLLOUT, timeout_ms)) {
                error = "send timeout";
                return false;
            }
            continue;
        }
        error = std::string("send failed: ") + std::strerror(errno);
        return false;
    }
    return true;
}

bool recv_all(int fd, std::string& out, int timeout_ms, std::string& error) {
    char buffer[16384];
    for (;;) {
        const ssize_t n = ::recv(fd, buffer, sizeof(buffer), 0);
        if (n > 0) {
            out.append(buffer, static_cast<size_t>(n));
            if (out.size() > kMaxResponseBytes) {
                error = "response too large";
                return false;
            }
            continue;
        }
        if (n == 0) return true; // peer closed: response complete
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (!wait_fd(fd, POLLIN, timeout_ms)) {
                error = "read timeout";
                return false;
            }
            continue;
        }
        error = std::string("recv failed: ") + std::strerror(errno);
        return false;
    }
}

std::string lower(std::string text) {
    for (auto& c : text) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return text;
}

bool decode_chunked(const std::string& raw, std::string& out) {
    size_t pos = 0;
    for (;;) {
        const size_t line_end = raw.find("\r\n", pos);
        if (line_end == std::string::npos) return false;
        const std::string size_text = raw.substr(pos, line_end - pos);
        char* end = nullptr;
        const unsigned long size = std::strtoul(size_text.c_str(), &end, 16);
        if (end == size_text.c_str()) return false;
        pos = line_end + 2;
        if (size == 0) return true;
        if (pos + size > raw.size()) return false;
        out.append(raw, pos, size);
        pos += size + 2; // skip chunk data and its CRLF
    }
}

} // namespace

HttpClient::HttpClient(std::string host, uint16_t port) : host_(std::move(host)), port_(port) {}

HttpResponse HttpClient::get(const std::string& path) const {
    return request("GET", path, "");
}

HttpResponse HttpClient::post(const std::string& path, const std::string& json_body) const {
    return request("POST", path, json_body);
}

HttpResponse HttpClient::request(const char* method,
                                 const std::string& path,
                                 const std::string& body) const {
    HttpResponse response;
    Socket socket;
    struct CancelScope {
        explicit CancelScope(int fd) { t_cancel_fd = fd; }
        ~CancelScope() { t_cancel_fd = -1; }
    } cancel_scope(cancel_fd_);
    if (!connect_with_timeout(socket, host_, port_, timeout_ms_, response.error)) {
        return response;
    }

    std::string request;
    request.reserve(256 + body.size());
    request += method;
    request += ' ';
    request += path;
    request += " HTTP/1.1\r\nHost: ";
    request += host_;
    request += "\r\nUser-Agent: ZeroSpot/1.0\r\nAccept: application/json\r\nConnection: close\r\n";
    if (std::strcmp(method, "POST") == 0) {
        request += "Content-Type: application/json\r\nContent-Length: ";
        request += std::to_string(body.size());
        request += "\r\n";
    }
    request += "\r\n";
    request += body;

    if (!send_all(socket.fd(), request, timeout_ms_, response.error)) {
        return response;
    }

    std::string raw;
    if (!recv_all(socket.fd(), raw, timeout_ms_, response.error)) {
        return response;
    }

    const size_t header_end = raw.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        response.error = "malformed response";
        return response;
    }

    // Status line: HTTP/1.1 200 OK
    const size_t first_space = raw.find(' ');
    if (first_space == std::string::npos || first_space > header_end) {
        response.error = "malformed status line";
        return response;
    }
    const int status = std::atoi(raw.c_str() + first_space + 1);

    bool chunked = false;
    long content_length = -1;
    size_t line_start = raw.find("\r\n") + 2;
    while (line_start < header_end) {
        const size_t line_end = raw.find("\r\n", line_start);
        const std::string line = raw.substr(line_start, line_end - line_start);
        const size_t colon = line.find(':');
        if (colon != std::string::npos) {
            const std::string name = lower(line.substr(0, colon));
            size_t value_start = colon + 1;
            while (value_start < line.size() && line[value_start] == ' ') ++value_start;
            const std::string value = line.substr(value_start);
            if (name == "transfer-encoding" && lower(value).find("chunked") != std::string::npos) {
                chunked = true;
            } else if (name == "content-length") {
                content_length = std::atol(value.c_str());
            } else if (name == "retry-after") {
                response.retry_after_seconds = std::atoi(value.c_str());
            }
        }
        line_start = line_end + 2;
    }

    const std::string payload = raw.substr(header_end + 4);
    if (chunked) {
        if (!decode_chunked(payload, response.body)) {
            response.error = "bad chunked body";
            return response;
        }
    } else if (content_length >= 0 && static_cast<size_t>(content_length) <= payload.size()) {
        response.body = payload.substr(0, static_cast<size_t>(content_length));
    } else {
        response.body = payload;
    }
    response.status = status;
    return response;
}

std::string HttpClient::url_encode(const std::string& value) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3);
    for (const unsigned char c : value) {
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
                                c == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

} // namespace spotify
