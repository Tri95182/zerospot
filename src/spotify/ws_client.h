/*
 * SPDX-FileCopyrightText: 2026 ZeroTune contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <mutex>
#include <string>

namespace spotify {

// Minimal RFC 6455 WebSocket client for a local, plain ws:// server (the
// Spotify Soloist control API on 127.0.0.1). Text frames only; handles
// fragmentation, ping/pong and close. One thread reads, any thread may send.
class WsClient {
public:
    WsClient() = default;
    ~WsClient();

    WsClient(const WsClient&) = delete;
    WsClient& operator=(const WsClient&) = delete;

    bool connect(const std::string& host, uint16_t port, const std::string& path, int timeout_ms,
                 std::string& error);
    void close();
    // Wakes a blocked read_message() from another thread (it then returns
    // Closed); the reading thread still owns close().
    void interrupt();
    bool connected() const { return fd_ >= 0; }

    // Sends one text message. Thread-safe.
    bool send_text(const std::string& text);

    enum class ReadResult { Message, Timeout, Closed };
    // Waits up to timeout_ms for a complete text message.
    ReadResult read_message(std::string& message, int timeout_ms);

private:
    bool send_frame(uint8_t opcode, const std::string& payload);
    bool read_exact(uint8_t* out, size_t size, int timeout_ms);

    int fd_{-1};
    std::mutex send_mutex_;
    std::string partial_;
};

} // namespace spotify
