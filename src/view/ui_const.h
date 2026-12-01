/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */



#pragma once

#include <cstdint>

namespace view {

// some font constants
constexpr const char* ICON_SIGN_OUT           = "\uE42A";
constexpr const char* ICON_TEXT_BOLD          = "\uE5BE";
constexpr const char* ICON_MOON               = "\uE330";
constexpr const char* ICON_SUN                = "\uE474";
constexpr const char* ICON_SQUARE_ARROW_LEFT  = "\uE074";
constexpr const char* ICON_SQUARE_ARROW_RIGHT = "\uE076";
constexpr const char* ICON_MINUS              = "\uE32A";
constexpr const char* ICON_PLUS               = "\uE3D4";
constexpr const char* ICON_INFO               = "\uE2CE";
constexpr const char* ICON_WIFI_NONE          = "\uE4F0";
constexpr const char* ICON_WIFI_LOW           = "\uE4EC";
constexpr const char* ICON_WIFI_MEDIUM        = "\uE4EE";
constexpr const char* ICON_WIFI_HIGH          = "\uE4EA";
constexpr const char* ICON_ETHERNET           = "\uEDDE";
constexpr const char* ICON_BAT_FULL           = "\uE7C4";
constexpr const char* ICON_BAT_HIGH           = "\uE7C2";
constexpr const char* ICON_BAT_MEDIUM         = "\uE7C0";
constexpr const char* ICON_BAT_LOW            = "\uE7BE";
constexpr const char* ICON_BAT_EMPTY          = "\uE7C6";
constexpr const char* ICON_BAT_CHARGING       = "\uE0BC";

// Player / library icons (Phosphor Fill codepoints)
constexpr const char* ICON_PLAY               = "\uE3D0";
constexpr const char* ICON_PAUSE              = "\uE39E";
constexpr const char* ICON_SKIP_FORWARD       = "\uE5A6";
constexpr const char* ICON_SKIP_BACK          = "\uE5A4";
constexpr const char* ICON_SHUFFLE            = "\uE422";
constexpr const char* ICON_REPEAT             = "\uE3F6";
constexpr const char* ICON_REPEAT_ONCE        = "\uE3F8";
constexpr const char* ICON_SPEAKER_HIGH       = "\uE44A";
constexpr const char* ICON_SPEAKER_LOW        = "\uE44C";
constexpr const char* ICON_SPEAKER_X          = "\uE45C";
constexpr const char* ICON_SEARCH             = "\uE30C";
constexpr const char* ICON_HEART              = "\uE2A8";
constexpr const char* ICON_MUSIC_NOTES        = "\uE340";
constexpr const char* ICON_MUSIC_NOTE         = "\uE33C";
constexpr const char* ICON_QUEUE              = "\uE6AC";
constexpr const char* ICON_PLAYLIST           = "\uE6AA";
constexpr const char* ICON_USER               = "\uE4C2";
constexpr const char* ICON_DISC               = "\uE564";
constexpr const char* ICON_BOOKS              = "\uE758";
constexpr const char* ICON_CARET_RIGHT        = "\uE13A";
constexpr const char* ICON_WARNING            = "\uE4E0";
constexpr const char* ICON_LINK               = "\uE2E2";
constexpr const char* ICON_CLOCK              = "\uE19A";

namespace color {

// Naive UI common color tokens, flattened to solid RGB values for LVGL.
namespace light {
constexpr uint32_t kPrimary      = 0x18a058;
constexpr uint32_t kInfo         = 0x2080f0;
constexpr uint32_t kSuccess      = 0x18a058;
constexpr uint32_t kWarning      = 0xf0a020;
constexpr uint32_t kError        = 0xd03050;
constexpr uint32_t kBody         = 0xffffff;
constexpr uint32_t kCard         = 0xffffff;
constexpr uint32_t kAction       = 0xfafafc;
constexpr uint32_t kButton       = 0xf5f5f5;
constexpr uint32_t kBorder       = 0xe0e0e6;
constexpr uint32_t kTextPrimary  = 0x1f2225;
constexpr uint32_t kTextDisabled = 0xc2c2c2;
} // namespace light

namespace dark {
// Spotify-style dark palette (near-black surfaces, green accent).
constexpr uint32_t kPrimary      = 0x1ed760;
constexpr uint32_t kInfo         = 0x70c0e8;
constexpr uint32_t kSuccess      = 0x1ed760;
constexpr uint32_t kWarning      = 0xf2c97d;
constexpr uint32_t kError        = 0xf15e6c;
constexpr uint32_t kBody         = 0x121212;
constexpr uint32_t kCard         = 0x121212;
constexpr uint32_t kAction       = 0x000000;
constexpr uint32_t kButton       = 0x242424;
constexpr uint32_t kBorder       = 0x242424;
constexpr uint32_t kTextPrimary  = 0xf2f2f2;
constexpr uint32_t kTextDisabled = 0x7a7a7a;
} // namespace dark

} // namespace color

} // namespace view
