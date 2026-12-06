#pragma once

#include <string>

namespace app {

// Some CardputerZero images run PipeWire as the logged-in user. It keeps
// the speaker open, so Spotify Soloist (its own system user) can't play
// straight into the sound card. This turns on PipeWire's PulseAudio
// listener on 127.0.0.1 for this user (a drop-in in
// ~/.config/pipewire/pipewire-pulse.conf.d) and, once it is up, has
// Soloist restart so it plays into PipeWire (zerospot-soloist-launch
// picks that when the port listens). Does nothing without PipeWire.
// Runs in the background; returns at once.
struct PipeWireLinkOptions {
    int setup_port = 8088;           // zerospot-setup: POST /local/restart-soloist
    int pulse_port = 4713;
    std::string pipewire_pulse = "/usr/bin/pipewire-pulse";
    std::string net_tcp = "/proc/net/tcp";
    std::string soloist_audio = "/run/zerospot-soloist/audio"; // "alsa" or "pipewire"
};

void start_pipewire_link(const PipeWireLinkOptions& options);

// Exposed for tests.
bool pulse_port_listening(const std::string& net_tcp, int port);
std::string pipewire_link_dropin_text(int port);

} // namespace app
