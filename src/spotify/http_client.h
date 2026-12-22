/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <string>

namespace spotify {

struct HttpResponse {
    // 0 means the request never got an HTTP answer (connection refused,
    // timeout, malformed response); see `error` for details.
    int status{0};
    std::string body;
    std::string error;
    int retry_after_seconds{0};

    bool ok() const { return status >= 200 && status < 300; }
    bool transport_failed() const { return status == 0; }
};

// Minimal blocking HTTP/1.1 client for the go-librespot API on localhost.
// Plain HTTP only (the engine binds to 127.0.0.1), one request per
// connection, supports Content-Length and chunked responses. Thread-safe:
// each call opens its own socket.
class HttpClient {
public:
    HttpClient(std::string host, uint16_t port);

    void set_timeout_ms(int timeout_ms) { timeout_ms_ = timeout_ms; }
    // A request stops early (transport error) once this fd is readable.
    void set_cancel_fd(int fd) { cancel_fd_ = fd; }

    HttpResponse get(const std::string& path) const;
    HttpResponse post(const std::string& path, const std::string& json_body = "") const;

    const std::string& host() const { return host_; }
    uint16_t port() const { return port_; }

    // Percent-encodes a query parameter value (RFC 3986 unreserved kept).
    static std::string url_encode(const std::string& value);

private:
    HttpResponse request(const char* method, const std::string& path, const std::string& body) const;

    std::string host_;
    uint16_t port_;
    int timeout_ms_{4000};
    int cancel_fd_{-1};
};

} // namespace spotify
