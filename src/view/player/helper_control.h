/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <string>

namespace player {

// What the app's helper programs are doing (the library engine, Spotify
// Soloist, Up Next and the phone setup page all run as ZeroSpot's children
// while it is open).
struct HelperStatus {
    bool has_key{false};              // a Soloist API key is stored
    bool soloist_downloading{false};  // fetching Soloist from Spotify
    std::string soloist_problem;      // why Soloist can't start (empty: fine)
    std::string login_error;          // Soloist's last failed sign-in
    std::string engine_problem;       // why the library engine can't start
    bool no_sound_server{false};      // no PulseAudio/PipeWire answered
    bool key_in_keyring{false};       // the key is in the keyring (else a 0600 file)
};

// Lets screens drive the helpers (app::Helpers implements it).
class HelperControl {
public:
    virtual ~HelperControl() = default;
    virtual HelperStatus helper_status() const = 0;
    // Starts Soloist again with the stored key (e.g. after a phone save).
    virtual void restart_soloist() = 0;
    // Forgets the library engine's saved login; the sign-in QR code follows.
    virtual void sign_out_engine() = 0;
    // The phone setup page runs only while the key page is open.
    virtual void open_setup_page() = 0;
    virtual void close_setup_page() = 0;
    // Soloist's volume levelling (off | quiet | normal | loud | auto): starts
    // Soloist again with it (music pauses for a few seconds).
    virtual void set_volume_normalization(const std::string& level) = 0;
    // Who goes on after the end of Up Next (spotify | upnext), for the next
    // time the Up Next helper starts; EngineClient::set_autoplay tells the
    // running one. Nothing restarts.
    virtual void set_autoplay(const std::string& mode) = 0;
    // "Soloist 2.1.1.4", from its start-up line; empty until it started.
    virtual std::string soloist_version() const = 0;
};

} // namespace player
