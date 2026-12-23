/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace player::audio {

// Where sound can go, as Settings names it.
enum class OutputKind { Auto = 0, Usb, BuiltIn, Hdmi, Other };

const char* output_kind_name(OutputKind kind);   // "Auto", "USB-C", ...
const char* output_kind_key(OutputKind kind);    // "auto", "usb", ... (config)
OutputKind output_kind_from_key(const std::string& key);

// One output of the sound server (PipeWire or PulseAudio).
struct Sink {
    uint32_t index{0};
    std::string name;        // alsa_output.usb-Apple__Inc._EarPods-00.analog-stereo
    std::string description; // "EarPods Analog Stereo"
    std::string format;      // "s24le", from the sample specification
    OutputKind kind{OutputKind::Other};
    bool available{true};    // its active port isn't "not available" (HDMI unplugged)
};

// A sound stream (sink input) and the output it plays to.
struct Stream {
    uint32_t index{0};
    uint32_t sink{0};
    std::string app_name;
    std::string binary;
};

// From `pactl -f json list sinks` / `list sink-inputs` (pactl 16+).
std::vector<Sink> parse_sinks(const std::string& json);
std::vector<Stream> parse_streams(const std::string& json);
OutputKind classify_sink(const std::string& name);
// Soloist's stream: its binary is "soloist", or its name says ZeroSpot.
bool is_our_stream(const Stream& stream);
// "s24le" -> 24, "s16le" -> 16, "s32le"/"float32le" -> 32, else 0.
int format_bits(const std::string& format);

// The USB sample format rule for WirePlumber, in the user's own config:
// ~/.config/wireplumber/wireplumber.conf.d/zerospot-usb-format.conf.
// 16 or 24 bits for every USB output; 0 (Auto) removes the file. WirePlumber
// reads it when it starts: after the next restart of the Cardputer.
std::string usb_format_path();
std::string usb_format_conf(int bits);
int read_usb_format(const std::string& path); // 0 when there is no rule
bool write_usb_format(const std::string& path, int bits, std::string& error);

struct Snapshot {
    bool known{false};          // pactl answered at least once
    bool no_pactl{false};       // pulseaudio-utils is missing
    bool no_server{false};      // no sound server answered
    std::vector<Sink> sinks;
    std::string default_sink;
    bool playing{false};        // Soloist has a stream
    std::string our_sink;       // the output it plays to now
    // The result of the last move_to(), for a toast (id changes each time).
    uint64_t message_id{0};
    bool message_ok{true};
    std::string message;
    uint64_t generation{0};
};

// Asks the sound server about outputs and moves Soloist's stream, with pactl,
// on a worker thread (each call returns at once). Only Soloist's own stream
// is moved; "Auto" moves it back to the default output, which Gh0st OS
// changes when something is plugged in.
class SystemAudio {
public:
    explicit SystemAudio(std::string pactl = "/usr/bin/pactl");
    ~SystemAudio();
    SystemAudio(const SystemAudio&) = delete;
    SystemAudio& operator=(const SystemAudio&) = delete;

    void refresh();
    // Moves Soloist's stream to the first available output of that kind.
    // done(ok, message) runs on the worker thread: post it to the UI.
    void move_to(OutputKind kind, std::function<void(bool, std::string)> done = {});
    Snapshot snapshot() const;

    // Runs a program and returns its output (testing hook: replaces pactl).
    using Runner = std::function<bool(const std::vector<std::string>& argv, std::string& out)>;
    void set_runner(Runner runner);

private:
    void loop();
    void post(std::function<void()> job);
    bool run(const std::vector<std::string>& argv, std::string& out);
    void do_refresh();

    std::string pactl_;
    Runner runner_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> jobs_;
    Snapshot snap_;
    std::vector<Stream> streams_;
    uint64_t message_id_{0};
    bool stop_{false};
    std::thread thread_;
};

} // namespace player::audio
