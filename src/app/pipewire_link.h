#pragma once

#include <string>
#include <sys/types.h>

namespace app {

// Some CardputerZero images run PipeWire as the logged-in user. It keeps
// the speaker open, so Spotify Soloist (its own system user) can't play
// straight into the sound card. This starts zerospot-pulse-relay as this
// user: it listens on 127.0.0.1:4713, lets only Soloist's account in, and
// forwards to this user's PipeWire socket (PipeWire itself is never opened
// to the network or to other accounts). An XDG autostart entry starts the
// relay again at the next login. Once it runs, Soloist restarts so it plays
// into PipeWire (zerospot-soloist-launch picks that when the port listens).
// It also removes ci88's drop-in, which had PipeWire listen on TCP for
// every local account. Does nothing without PipeWire. Runs in the
// background; returns at once.
struct PipeWireLinkOptions {
    int setup_port = 8088;           // zerospot-setup: POST /local/restart-soloist
    int pulse_port = 4713;
    std::string pipewire_pulse = "/usr/bin/pipewire-pulse";
    std::string relay = "/usr/lib/zerospot/zerospot-pulse-relay";
    std::string net_tcp = "/proc/net/tcp";
    std::string soloist_audio = "/run/zerospot-soloist/audio"; // "alsa" or "pipewire"
};

void start_pipewire_link(const PipeWireLinkOptions& options);

// Exposed for tests.
// True if something listens on 127.0.0.1:port; owner gets its uid.
bool pulse_port_listening(const std::string& net_tcp, int port, uid_t* owner = nullptr);
std::string pipewire_relay_autostart_text(const std::string& relay);
// ci88's drop-in (written by ZeroSpot): removed when found.
bool is_zerospot_dropin(const std::string& text);

} // namespace app
