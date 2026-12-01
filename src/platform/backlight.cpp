/*
 * SPDX-FileCopyrightText: 2026 ZeroTune contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "backlight.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace platform::backlight {
namespace {

std::string dir() {
    const char* override_dir = std::getenv("ZEROTUNE_BACKLIGHT_DIR");
    return override_dir && override_dir[0] ? override_dir : "/sys/class/backlight/backlight";
}

bool read_int(const std::string& path, int& out) {
    std::FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return false;
    const bool ok = std::fscanf(f, "%d", &out) == 1;
    std::fclose(f);
    return ok;
}

} // namespace

bool read(int& value, int& max) {
    if (!read_int(dir() + "/max_brightness", max) || max <= 0) return false;
    if (!read_int(dir() + "/brightness", value)) return false;
    value = std::clamp(value, 0, max);
    return true;
}

bool write(int value) {
    int current = 0, max = 0;
    if (!read(current, max)) return false;
    std::FILE* f = std::fopen((dir() + "/brightness").c_str(), "w");
    if (!f) return false;
    const bool ok = std::fprintf(f, "%d", std::clamp(value, 0, max)) > 0;
    return std::fclose(f) == 0 && ok;
}

} // namespace platform::backlight
