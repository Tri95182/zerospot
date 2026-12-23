/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "lvgl.h"

#include "helper_control.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace app {
class AssetManager;
}
namespace spotify {
class EngineClient;
class ArtCache;
class LyricsService;
}
namespace viewmodel {
class BaseViewModel;
}

namespace player {

// Layout of the 320x170 screen.
constexpr int kTitleH = 22;
constexpr int kHintH = 14;
constexpr int kContentY = kTitleH;
constexpr int kContentH = 170 - kTitleH - kHintH; // 134
constexpr int kWidth = 320;

// Colours (dark Spotify-like palette).
namespace colors {
constexpr uint32_t kBackground = 0x121212;
constexpr uint32_t kElevated = 0x1f1f1f;
constexpr uint32_t kSelected = 0x2a2a2a;
constexpr uint32_t kText = 0xf2f2f2;
constexpr uint32_t kTextDim = 0xa7a7a7;
constexpr uint32_t kTextFaint = 0x6a6a6a;
constexpr uint32_t kAccent = 0x1ed760;
constexpr uint32_t kAccentDark = 0x169c46;
constexpr uint32_t kError = 0xf15e6c;
constexpr uint32_t kHintBar = 0x000000;
} // namespace colors

struct Fonts {
    const lv_font_t* big{nullptr};     // 22 bold, pairing code
    const lv_font_t* title{nullptr};   // 18 bold, track title
    const lv_font_t* body{nullptr};    // 14 bold, list titles
    const lv_font_t* body_regular{nullptr}; // 14 regular
    const lv_font_t* small{nullptr};   // 12 regular, subtitles
    const lv_font_t* tiny{nullptr};    // 10 regular, hint bar
    const lv_font_t* icon_small{nullptr}; // Phosphor 14
    const lv_font_t* icon{nullptr};    // Phosphor 18
    const lv_font_t* icon_large{nullptr}; // Phosphor 26
    const lv_font_t* icon_huge{nullptr};  // Phosphor 40

    static Fonts load(app::AssetManager& assets);
};

namespace audio {
class SystemAudio;
}

class Shell; // owns navigation, toasts and the hint bar

struct UiContext {
    spotify::EngineClient& engine;
    spotify::ArtCache& art;
    app::AssetManager& assets;
    viewmodel::BaseViewModel& view_model;
    Fonts fonts;
    Shell* shell{nullptr};
    bool album_art{true};
    int setup_port{8088}; // the phone setup page (zerospot-setup)
    spotify::LyricsService* lyrics{nullptr}; // null when lyrics are off
    HelperControl* helpers{nullptr};         // null in tests: nothing to start
    // Gh0st OS: the OS owns the volume, mute and screenshot keys and closes
    // apps on a held Esc. Called for a short Esc on the first page.
    bool gh0st{false};
    std::function<void()> close_hint{};
    // Settings (K): the config file each change is saved to, and the
    // values it started with.
    std::string config_path;
    std::string volume_normalization; // empty: Soloist's own
    std::string autoplay{"spotify"}; // spotify | upnext
    std::string output{"auto"};       // auto | usb | builtin | hdmi
    bool lyrics_on{true};
    // Turn lyrics / album art on or off now (null in tests).
    std::function<void(bool)> set_lyrics{};
    std::function<void(bool)> set_album_art{};
    audio::SystemAudio* audio{nullptr}; // outputs and Soloist's stream (pactl)
};

// Weak "is the screen still alive" token for async callbacks: screens hold
// the shared_ptr, callbacks capture a weak_ptr and drop results for screens
// that were closed while the request was in flight.
using AliveToken = std::shared_ptr<int>;
using WeakAlive = std::weak_ptr<int>;

template <typename Fn>
auto guarded(const AliveToken& token, Fn fn) {
    WeakAlive weak = token;
    return [weak, fn = std::move(fn)](auto&&... args) {
        if (weak.lock()) {
            fn(std::forward<decltype(args)>(args)...);
        }
    };
}

// Small LVGL helpers shared by the screens.
lv_obj_t* make_box(lv_obj_t* parent, int x, int y, int w, int h);
lv_obj_t* make_label(lv_obj_t* parent,
                     const lv_font_t* font,
                     uint32_t color,
                     const char* text = "",
                     lv_label_long_mode_t mode = LV_LABEL_LONG_DOT);
// Makes a fixed-width label exactly one line tall. LVGL only cuts with "…"
// (LV_LABEL_LONG_DOT) when the text overflows the label's height; with the
// default content height a long title wraps onto the line below instead.
// Same height as one line of content, so short text doesn't move.
void set_single_line(lv_obj_t* label);
void set_hidden(lv_obj_t* obj, bool hidden);
// Positions a label so its text baseline sits at `baseline_y` in the parent.
// Font line heights differ a lot (Noto CJK ~1.45em vs Montserrat ~1.15em),
// so layouts are expressed in baselines rather than label tops.
void place_baseline(lv_obj_t* label, int x, int baseline_y);
int font_ascent(const lv_font_t* font);
uint32_t color_from_text(const std::string& text);

// Key helpers: the Cardputer keyboard has no dedicated arrow keys on the base
// layer, so ; . , / (the arrow legends) also navigate lists.
bool is_up_key(uint32_t key);
bool is_down_key(uint32_t key);
bool is_left_key(uint32_t key);
bool is_right_key(uint32_t key);
bool is_enter_key(uint32_t key);
bool is_printable_key(uint32_t key);
// Text entry helpers (search box, new playlist name).
void pop_utf8(std::string& text);              // remove the last code point
void append_utf8(std::string& text, uint32_t cp);
uint32_t key_to_codepoint(uint32_t key);

} // namespace player
