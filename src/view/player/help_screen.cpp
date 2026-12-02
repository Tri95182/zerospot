/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

// "Keys & tips" (Y on Library): everything the key bar doesn't explain.

#include "screens.h"
#include "shell.h"
#include "linux_input.h"
#include "ui_const.h"

namespace player {
namespace {

struct Tip {
    const char* keys;
    const char* text;
};

constexpr Tip kTips[] = {
    {"Z F X C", "Arrow keys: \xE2\x97\x80 \xE2\x96\xB2 \xE2\x96\xBC \xE2\x96\xB6 as printed on them. ; . , / work too."},
    {"4 Shuffle", "Works while a whole playlist or album plays. A song picked from the middle of a list plays on its own with the rest queued, so Spotify can't shuffle it: press 4 twice to shuffle-play its playlist (dimmed icon = not available)."},
    {"Tab", "Switch between Library and Search (the two dots at the top)."},
    {"1", "Now Playing. Press 1 again for Up Next."},
    {"H / Fn+H", "Show / hide this help: H on Your Library, Fn+H from anywhere."},
    {"Space", "Play / pause, on any screen."},
    {"- / = +", "Volume down / up."},
    {"4 \xE2\x80\x93 9", "Playback buttons everywhere except Search: 4 shuffle, 5 previous, 6 play/pause, "
                     "7 next, 8 repeat, 9 like."},
    {"0 / 2", "Album / artist of the selected song, or of the one playing. Opens it to browse; "
              "nothing starts playing."},
    {"3", "Add the song to a playlist, or a new one. If it's already there, Enter again removes it."},
    {"U / I", "Screen brightness down / up. The lowest step turns the screen off; music keeps "
              "playing and I turns it back on."},
    {"Alt + Tab", "Hide / show the key bar at the bottom. Screens use the extra space."},
    {"Esc", "Back. On Now Playing: Esc twice exits and the music keeps playing; hold Esc to "
            "stop the music and exit."},
    {"Fn + Q W E", "Media keys: play/pause, previous, next."},
    {"Fn + A S D", "Mute, volume down, volume up. Media keys also work while typing."},
    {"Fn + Z F X C", "In the search box: type z, f, x, c (on their own they are arrows)."},
    {"O / L / A", "On Now Playing: full-screen cover, lyrics, open the album."},
    {"P", "On Now Playing and Up Next: open the playlist you're playing from (only when it's a playlist)."},
    {"Up Next", "Scroll up to see songs that already played. Backspace takes a song out "
                "(Spotify Soloist can't remove it, so ZeroSpot skips it when it comes up, "
                "while ZeroSpot is running)."},
    {"K", "From Library: Soloist API key page (scan the QR with your phone), K again for the "
          "Spotify account page, K again to close."},
    {"N", "Library, Playlists: make a new playlist."},
    {"R", "In your playlist: R, R removes a song. In Liked Songs: R, R unsaves it."},
    {"Fn + J", "PrtSc: save a screenshot."},
};

class HelpScreen final : public Screen {
public:
    explicit HelpScreen(UiContext& ctx) : Screen(ctx) {}

    std::string title() const override { return "Keys & tips"; }

    std::string hints() const override {
        return key_hint(LV_SYMBOL_UP LV_SYMBOL_DOWN, "Scroll") + "  " + key_hint("H", "Close") + "  " +
               key_hint("Esc", "Back");
    }

    bool captures_key(uint32_t key) const override {
        return key == 'h' || key == 'H' || key == platform::kKeyHelp;
    }

    bool handle_key(uint32_t key) override {
        if (key == 'h' || key == 'H' || key == platform::kKeyHelp) {
            ctx_.shell->pop_soon();
            return true;
        }
        if (is_up_key(key) || is_down_key(key)) {
            lv_obj_scroll_by_bounded(page_, 0, is_up_key(key) ? 36 : -36, LV_ANIM_ON);
            return true;
        }
        return false;
    }

protected:
    void on_relayout(int h, int) override { lv_obj_set_height(page_, h); }

    void build(lv_obj_t* root) override {
        const Fonts& f = ctx_.fonts;
        page_ = lv_obj_create(root);
        lv_obj_remove_style_all(page_);
        lv_obj_set_size(page_, kWidth, kContentH);
        lv_obj_set_flex_flow(page_, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_all(page_, 8, 0);
        lv_obj_set_style_pad_row(page_, 6, 0);
        lv_obj_set_scrollbar_mode(page_, LV_SCROLLBAR_MODE_ACTIVE);
        lv_obj_set_scroll_dir(page_, LV_DIR_VER);
        for (const Tip& tip : kTips) {
            lv_obj_t* label = make_label(page_, f.small, colors::kTextDim, "", LV_LABEL_LONG_WRAP);
            lv_label_set_recolor(label, true);
            lv_obj_set_width(label, kWidth - 16);
            const std::string text = std::string("#1ed760 ") + tip.keys + "#  " + tip.text;
            lv_label_set_text(label, text.c_str());
        }
    }

private:
    lv_obj_t* page_{nullptr};
};

} // namespace

std::unique_ptr<Screen> make_help_screen(UiContext& ctx) {
    return std::make_unique<HelpScreen>(ctx);
}

} // namespace player
