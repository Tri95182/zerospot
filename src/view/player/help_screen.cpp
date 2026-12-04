/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

// "Keys & tips" (H): everything the key bar doesn't explain.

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
    {"Typing", "In the search box every letter types, z f x c too. Fn + Z F X C are the arrows there: "
               "Fn + \xE2\x97\x80 \xE2\x96\xB6 switch Songs / Albums / Artists / Playlists, Fn + \xE2\x96\xBC goes to the results. "
               "Enter searches, Esc goes back to typing."},
    {"Tab", "Open Search; Tab again closes it (works while typing too)."},
    {"1", "Open Up Next; 1 again closes it."},
    {"2", "Open Your Library; 2 again closes it."},
    {"H", "Show / hide this help, from any screen (Fn + H while typing)."},
    {"3 \xE2\x80\x93 9", "The playback row, left to right: 3 Add To (Liked Songs or a playlist), 4 shuffle, 5 previous, "
                     "6 play/pause, 7 next, 8 repeat, 9 like. The small digits on Now Playing show which "
                     "is which; they work on every screen except Search."},
    {"4 Shuffle", "Shuffles the rest of the playlist or album playing (not a song played on its own)."},
    {"Songs", "In every list of songs (playlists, albums, Liked Songs, search, Up Next): Enter plays it, "
              "Space plays it next, P adds it to the queue, Del removes it (from your playlist, Liked "
              "Songs or Up Next)."},
    {"P", "On an album or playlist: play it. On Now Playing: play / pause."},
    {"0 Go to", "A menu for the selected song (or the one playing): its album, each of its artists, and the "
                "playlist you're playing it from (if any). Nothing starts playing."},
    {"A", "Shortcut: go to the album of the selected song (or the one playing)."},
    {"Q", "On Now Playing: open the playlist you're playing from."},
    {"L / O", "On Now Playing: lyrics / full-screen cover (the same key closes them)."},
    {"Space", "Play / pause (on a song in a list: play it next)."},
    {"- / = +", "Volume down / up. On Now Playing \xE2\x96\xB2 \xE2\x96\xBC change the volume and "
                "\xE2\x97\x80 \xE2\x96\xB6 seek."},
    {"R", "Refresh or retry. It never deletes anything."},
    {"Del", "In your playlist: Del, Del removes the song. In Liked Songs: Del, Del unsaves it. "
            "In Up Next: takes a song out."},
    {"U / I", "Screen brightness down / up. The lowest step turns the screen off; music keeps "
              "playing and I turns it back on."},
    {"Ctrl + H", "Hide / show the key bar at the bottom. Screens use the extra space."},
    {"Esc", "Back. On Now Playing: Esc twice closes ZeroSpot and the music and Up Next go on; "
            "hold Esc to stop the music, clear Up Next and exit."},
    {"Fn + Q W E", "Media keys: play/pause, previous, next."},
    {"Fn + A S D", "Mute, volume down, volume up. Media keys also work while typing."},
    {"L / O", "On Now Playing: lyrics, full-screen cover."},
    {"Up Next", "Scroll up to see songs that already played. Enter plays a song now, Space plays it next, "
                "P puts it at the end, Del takes it out. Up Next keeps going when ZeroSpot is closed (Esc twice)."},
    {"K", "From Library: Spotify setup. Pick Soloist API key (scan the QR with your phone) or "
          "Spotify account (sign out / switch). Esc goes back, K closes."},
    {"N", "Library, Playlists: make a new playlist."},
    {"Fn + J", "PrtSc: save a screenshot."},
};

class HelpScreen final : public Screen {
public:
    explicit HelpScreen(UiContext& ctx) : Screen(ctx) {}

    std::string title() const override { return "Keys & tips"; }

    std::string hints() const override {
        return hint_bar({key_hint(LV_SYMBOL_UP LV_SYMBOL_DOWN, "Scroll"), key_hint("H", "Close"),
                         key_hint("Esc", "Back")});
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
