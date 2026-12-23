/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <string>

namespace app {

struct ApplicationConfig {
    bool dark_mode = true;

    // [engine] where the go-librespot daemon API listens.
    std::string engine_host = "127.0.0.1";
    int engine_port = 3678;
    // Who plays the audio: "soloist" (Spotify Soloist, official) or
    // "librespot" (go-librespot plays too). go-librespot always provides
    // login, library and search.
    std::string playback = "soloist";
    int soloist_port = 9878;
    int setup_port = 8088;
    bool lyrics = true;

    // [ui]
    bool album_art = true; // download covers with the system curl binary

    // [playback] autoplay: who goes on after the end of Up Next: "spotify"
    // (its autoplay, in Soloist) or "upnext" (songs from the library engine,
    // listed in Up Next).
    std::string autoplay = "spotify";

    // [audio] Soloist's volume levelling: off | quiet | normal | loud | auto
    // (empty: leave Soloist's own saved choice). output: auto | usb | builtin |
    // hdmi (where ZeroSpot's sound goes; auto follows the system).
    std::string volume_normalization;
    std::string output = "auto";
};

bool load_application_config(const std::string& path,
                             ApplicationConfig& config,
                             std::string& error);
bool save_application_config(const std::string& path,
                             const ApplicationConfig& config,
                             std::string& error);

// Sets one `key=value` in `[section]` of the config file, keeping the rest
// of the file as it is (Settings saves each change this way).
bool save_config_value(const std::string& path, const std::string& section, const std::string& key,
                       const std::string& value, std::string& error);

} // namespace app
