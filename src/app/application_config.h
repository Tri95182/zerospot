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
};

bool load_application_config(const std::string& path,
                             ApplicationConfig& config,
                             std::string& error);
bool save_application_config(const std::string& path,
                             const ApplicationConfig& config,
                             std::string& error);

} // namespace app
