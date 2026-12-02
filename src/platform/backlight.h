/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

namespace platform::backlight {

// The LCD backlight in sysfs (/sys/class/backlight/backlight, the same file
// the CardputerZero launcher uses; ZEROSPOT_BACKLIGHT_DIR overrides it for
// tests). Brightness 0 turns the screen off.
bool read(int& value, int& max);
bool write(int value);

} // namespace platform::backlight
