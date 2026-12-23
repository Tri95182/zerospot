/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

// Settings pieces that run without a screen: the stream quality label, the
// config writer, pactl's JSON, the USB format rule and the sleep timer
// fields of Up Next's state.

#include "application_config.h"
#include "queue_api.h"
#include "soloist_client.h"
#include "system_audio.h"

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++failures;
}

std::string read_file(const std::string& path) {
    std::ifstream in(path);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

const char* kSinks = R"json([
 {"index":56,"state":"RUNNING","name":"alsa_output.usb-Apple__Inc._EarPods_DP9-00.analog-stereo",
  "description":"EarPods Analog Stereo","sample_specification":"s24le 2ch 48000Hz",
  "active_port":"analog-output","ports":[{"name":"analog-output","availability":"availability unknown"}]},
 {"index":57,"state":"SUSPENDED","name":"alsa_output.platform-sound.stereo-fallback",
  "description":"Built-in Audio Stereo","sample_specification":"s32le 2ch 48000Hz","ports":[]},
 {"index":58,"state":"SUSPENDED","name":"alsa_output.platform-fef00700.hdmi.hdmi-stereo",
  "description":"HDMI","sample_specification":"s16le 2ch 44100Hz",
  "active_port":"hdmi-output-0","ports":[{"name":"hdmi-output-0","availability":"not available"}]}
])json";

const char* kStreams = R"json([
 {"index":90,"sink":57,"properties":{"application.name":"Firefox","application.process.binary":"firefox"}},
 {"index":91,"sink":56,"properties":{"application.name":"Spotify (ZeroSpot)","application.process.binary":"soloist"}}
])json";

void test_quality_label() {
    check(spotify::quality_label("lossless", 24) == "Lossless \xC2\xB7 24-bit", "lossless 24-bit label");
    check(spotify::quality_label("lossless", 0) == "Lossless", "lossless without a bit depth");
    check(spotify::quality_label("very_high", 0) == "Very high", "very high");
    check(spotify::quality_label("high", 0) == "High", "high");
    check(spotify::quality_label("unknown", 0).empty() && spotify::quality_label("", 0).empty(), "unknown: no label");
}

void test_config_writer(const std::string& dir) {
    const std::string path = dir + "/zerospot.conf";
    {
        std::ofstream out(path);
        out << "# my settings\n[engine]\nport=3678\n\n[ui]\nlyrics=yes\n";
    }
    std::string error;
    check(app::save_config_value(path, "ui", "lyrics", "no", error), "save ui.lyrics");
    check(app::save_config_value(path, "ui", "album_art", "no", error), "add ui.album_art");
    check(app::save_config_value(path, "audio", "output", "usb", error), "add [audio] output");
    check(app::save_config_value(path, "audio", "volume_normalization", "loud", error), "add volume levelling");
    check(app::save_config_value(path, "audio", "output", "hdmi", error), "change [audio] output");
    const std::string text = read_file(path);
    check(text.find("# my settings") == 0 && text.find("port=3678") != std::string::npos, "the rest is kept");
    check(text.find("lyrics=no") != std::string::npos && text.find("lyrics=yes") == std::string::npos, "lyrics replaced");
    check(text.find("output=usb") == std::string::npos && text.find("output=hdmi") != std::string::npos,
          "output replaced, once");
    check(text.find("album_art=no") < text.find("[audio]"), "album_art stays in [ui]");
    app::ApplicationConfig config;
    check(app::load_application_config(path, config, error), "the file still loads");
    check(!config.lyrics && !config.album_art && config.output == "hdmi" && config.volume_normalization == "loud",
          "values read back");
    check(config.autoplay == "spotify", "autoplay is Spotify's unless chosen");
    check(app::save_config_value(path, "playback", "autoplay", "upnext", error) &&
              app::load_application_config(path, config, error) && config.autoplay == "upnext",
          "autoplay=upnext saved and read back");
    check(app::save_config_value(path, "playback", "autoplay", "nonsense", error) &&
              app::load_application_config(path, config = {}, error) && config.autoplay == "spotify",
          "an unknown autoplay value is Spotify's");
    check(app::save_config_value(dir + "/new/zerospot.conf", "ui", "lyrics", "no", error), "a new file");
    check(read_file(dir + "/new/zerospot.conf") == "[ui]\nlyrics=no\n", "a new file has the section");
}

void test_pactl_json() {
    using namespace player::audio;
    const auto sinks = parse_sinks(kSinks);
    check(sinks.size() == 3, "three outputs");
    check(sinks.size() == 3 && sinks[0].kind == OutputKind::Usb && sinks[0].format == "s24le" && sinks[0].available,
          "EarPods: USB, s24le");
    check(sinks.size() == 3 && sinks[1].kind == OutputKind::BuiltIn, "the speaker is built in");
    check(sinks.size() == 3 && sinks[2].kind == OutputKind::Hdmi && !sinks[2].available, "HDMI unplugged");
    const auto streams = parse_streams(kStreams);
    check(streams.size() == 2 && !is_our_stream(streams[0]) && is_our_stream(streams[1]) && streams[1].sink == 56,
          "Soloist's stream found");
    check(format_bits("s16le") == 16 && format_bits("s24le") == 24 && format_bits("s24-3le") == 24 &&
              format_bits("float32le") == 32 && format_bits("") == 0,
          "bits from the format");
    check(output_kind_from_key("usb") == OutputKind::Usb && output_kind_from_key("nonsense") == OutputKind::Auto,
          "config keys");
    check(parse_sinks("not json").empty() && parse_streams("{}").empty(), "bad JSON: nothing");
}

void test_system_audio_moves() {
    using namespace player::audio;
    SystemAudio audio("/no/pactl");
    std::vector<std::string> moved;
    std::mutex m;
    audio.set_runner([&](const std::vector<std::string>& argv, std::string& out) {
        std::string joined;
        for (size_t i = 1; i < argv.size(); ++i) joined += (i > 1 ? " " : "") + argv[i];
        if (joined == "-f json list sinks") out = kSinks;
        else if (joined == "-f json list sink-inputs") out = kStreams;
        else if (joined == "get-default-sink") out = "alsa_output.usb-Apple__Inc._EarPods_DP9-00.analog-stereo\n";
        else if (joined.rfind("move-sink-input", 0) == 0) {
            std::lock_guard<std::mutex> lock(m);
            moved.push_back(joined);
        } else {
            return false;
        }
        return true;
    });
    std::atomic<int> results{0};
    bool ok_builtin = false, ok_hdmi = true;
    audio.move_to(OutputKind::BuiltIn, [&](bool ok, std::string) {
        ok_builtin = ok;
        ++results;
    });
    audio.move_to(OutputKind::Hdmi, [&](bool ok, std::string message) {
        ok_hdmi = ok;
        check(message.find("isn't connected") != std::string::npos, "HDMI: not connected message");
        ++results;
    });
    audio.move_to(OutputKind::Auto, [&](bool, std::string) { ++results; });
    for (int i = 0; i < 200 && results < 3; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    check(results == 3, "three moves answered");
    check(ok_builtin && !ok_hdmi, "built-in moved, HDMI refused");
    std::lock_guard<std::mutex> lock(m);
    check(moved.size() == 2 && moved[0] == "move-sink-input 91 alsa_output.platform-sound.stereo-fallback",
          "only Soloist's stream moves to the speaker (" + (moved.empty() ? std::string() : moved[0]) + ")");
    check(moved.size() == 2 && moved[1] == "move-sink-input 91 alsa_output.usb-Apple__Inc._EarPods_DP9-00.analog-stereo",
          "Auto: back to the default output");
    const Snapshot snap = audio.snapshot();
    check(snap.known && snap.playing && snap.sinks.size() == 3 && snap.message_id == 3, "snapshot after the moves");
}

void test_usb_format(const std::string& dir) {
    using namespace player::audio;
    const std::string path = dir + "/wireplumber/wireplumber.conf.d/zerospot-usb-format.conf";
    std::string error;
    check(read_usb_format(path) == 0, "no rule: Auto");
    check(write_usb_format(path, 16, error), "write 16-bit");
    const std::string text = read_file(path);
    check(text.find("monitor.alsa.rules") != std::string::npos && text.find("\"S16LE\"") != std::string::npos &&
              text.find("~alsa_output.usb-.*") != std::string::npos,
          "16-bit rule for USB outputs");
    check(read_usb_format(path) == 16, "reads back 16");
    check(write_usb_format(path, 24, error) && read_usb_format(path) == 24, "24-bit");
    check(write_usb_format(path, 0, error) && !std::filesystem::exists(path), "Auto removes the file");
    check(write_usb_format(path, 0, error), "removing twice is fine");
    ::setenv("XDG_CONFIG_HOME", dir.c_str(), 1);
    check(usb_format_path() == path, "path under XDG_CONFIG_HOME");
}

void test_sleep_fields() {
    spotify::QueueSnapshot snap;
    snap.reachable = true;
    snap.sleep_at_epoch_ms = 1766400000000;
    const auto back = spotify::snapshot_from_json(spotify::json::parse(spotify::snapshot_to_json(snap).dump()));
    check(back.sleep_at_epoch_ms == 1766400000000 && !back.sleep_end_of_song, "sleep_at round trip");
    snap.sleep_at_epoch_ms = 0;
    snap.sleep_end_of_song = true;
    const auto back2 = spotify::snapshot_from_json(spotify::snapshot_to_json(snap));
    check(back2.sleep_end_of_song && back2.sleep_at_epoch_ms == 0, "end of song round trip");
}

} // namespace

int main() {
    char tmpl[] = "/tmp/zerospot-settings-XXXXXX";
    const char* dir = ::mkdtemp(tmpl);
    if (!dir) return 2;
    test_quality_label();
    test_config_writer(dir);
    test_pactl_json();
    test_system_audio_moves();
    test_usb_format(dir);
    test_sleep_fields();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::printf("%s (%d failed)\n", failures ? "FAILED" : "all passed", failures);
    return failures ? 1 : 0;
}
