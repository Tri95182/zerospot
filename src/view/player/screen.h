/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "models.h"

#include "ui_context.h"

#include <string>
#include <vector>

namespace player {

// One page of the UI (a section tab, a pushed track list or the pairing
// overlay). Screens are created lazily, live inside the shell's content area
// (320x134) and receive keys, status changes and a 4 Hz tick while visible.
// One line of the help page: the keys, then what they do.
struct KeyTip {
    std::string keys;
    std::string text;
};

class Screen {
public:
    explicit Screen(UiContext& ctx) : ctx_(ctx) {}
    virtual ~Screen();

    Screen(const Screen&) = delete;
    Screen& operator=(const Screen&) = delete;

    void create(lv_obj_t* parent);
    // Content height: kContentH, or kContentH + kHintH with the key bar
    // hidden. New screens are built at it; relayout() moves built ones.
    static int content_height();
    static void set_content_height(int h);
    void relayout(int h);
    lv_obj_t* root() const { return root_; }
    void set_visible(bool visible);

    virtual std::string title() const = 0;
    // Hint bar markup; keys use LVGL recolor syntax: "#1ed760 Enter# Play".
    virtual std::string hints() const = 0;
    virtual bool handle_key(uint32_t key) = 0;
    virtual void on_status() {}
    virtual void on_tick() {}
    virtual void on_show() {}
    virtual bool wants_text_input() const { return false; }
    // The song selected in this screen's list, if any (0 = its album,
    // 2 = its artist; otherwise they use the song playing now).
    virtual const spotify::ListItem* selected_song() const { return nullptr; }
    // The selected row of any kind (song, album, playlist, artist): M's menu.
    virtual const spotify::ListItem* selected_item() const { return selected_song(); }
    // Keys the shell's global shortcuts should leave to this screen.
    virtual bool captures_key(uint32_t) const { return false; }
    // This screen's own keys, listed first on the help page (H).
    virtual std::vector<KeyTip> screen_keys() const { return {}; }
    // A key held down for 0.7 s (after its press went to handle_key), and
    // a key let go. Return true if the long press did something.
    virtual bool handle_long_press(uint32_t /*key*/) { return false; }
    virtual void handle_key_release(uint32_t /*key*/) {}
    // Keys that repeat while held (seek, volume): the shell sends them again.
    virtual bool repeats_when_held(uint32_t /*key*/) const { return false; }
    // A song was liked / unliked elsewhere (Add To): update any heart shown.
    virtual void on_liked_changed(const std::string& /*uri*/, bool /*liked*/) {}

protected:
    virtual void build(lv_obj_t* root) = 0;
    // Called after the root was resized; `extra` is h - kContentH (0 or 14).
    virtual void on_relayout(int /*h*/, int /*extra*/) {}

    UiContext& ctx_;
    lv_obj_t* root_{nullptr};
    AliveToken alive_{std::make_shared<int>(0)};
};

// Hint helper: key("Enter") -> "#1ed760 Enter#".
std::string key_hint(const char* key, const char* action);
// A key bar, in the same order on every screen:
//   1. Enter (the main action), 2. other keys for the selected item,
//   3. moving within the screen (arrows), 4. going to other screens
//   (0 Go to, Q, 1, 2, S, K), 5. R Refresh / H Help, 6. Esc last.
// Empty parts are skipped; short bars get wider gaps.
std::string hint_bar(std::initializer_list<std::string> parts);

} // namespace player
