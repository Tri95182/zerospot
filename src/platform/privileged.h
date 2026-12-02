/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 *
 * Runs ZeroSpot's few root-only actions with sudo. The only command ever
 * run is /usr/lib/zerospot/zerospot-privileged <action>, with an action
 * from a fixed list. The password the user typed goes to sudo's stdin and
 * is wiped from memory; it is never stored or logged.
 */

#pragma once

#include <string>

namespace platform::privileged {

enum class Result {
    Ok,
    WrongPassword, // sudo refused the password
    NotAllowed,    // this user may not use sudo
    Failed,        // the action itself failed (see detail)
};

// Actions the helper accepts.
bool is_known_action(const std::string& action);

// False when no password is needed: ZeroSpot runs as root, or sudo lets this
// user run the helper without one. Blocks for up to a few seconds.
bool password_needed();

// Runs the action via sudo (or directly as root). `password` is wiped before
// this returns. Blocks until the action finishes (up to about a minute).
Result run(const std::string& action, std::string& password, std::string* detail = nullptr);

// Overwrites the string's characters, then empties it.
void wipe(std::string& secret);

} // namespace platform::privileged
