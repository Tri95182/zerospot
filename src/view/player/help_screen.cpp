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

// Keys that work on every screen (not while typing in Search, unless said).
constexpr Tip kEverywhere[] = {
    {"Z F X C", "Arrow keys: \xE2\x97\x80 \xE2\x96\xB2 \xE2\x96\xBC \xE2\x96\xB6 as printed on them. ; . , / work too."},
    {"Tab / 1 / 2", "Search / Up Next / Your Library. The same key again closes it "
                    "(Tab also while typing)."},
    {"3 \xE2\x80\x93 9", "The playback row: 3 Add To, 4 shuffle, 5 previous, 6 play/pause, 7 next, 8 repeat, "
                     "9 like. The digits on Now Playing show which is which."},
    {"Space", "Play / pause. On a song, album or playlist in a list: play it next."},
    {"P", "Add to Up Next: a song, or a whole album or playlist (plays it if nothing is playing)."},
    {"Del", "Twice: remove the song from your playlist, Liked Songs or Up Next."},
    {"0 / A", "Go to menu for the selected song (or the one playing) / its album."},
    {"- / = +", "Volume down / up."},
    {"M", "More: what you can do with the selected song or list (or the song playing), each with its key, "
          "and the sleep timer."},
    {"K", "Settings: volume levelling, sleep timer, output, USB bit depth, album art, lyrics, key bar, account, "
          "storage, versions. \xE2\x97\x80 \xE2\x96\xB6 change a value."},
    {"H", "This help (Fn + H while typing)."},
    {"Esc", "Back. Hold Esc for 3 seconds to close ZeroSpot: the music stops and Up Next is cleared. "
            "Switching to another app (Fn + Tab on Gh0st OS) keeps the music playing."},
    {"Ctrl + H", "Hide / show the key bar at the bottom."},
    {"Fn + Q W E", "Media keys: play/pause, previous, next."},
    {"Fn + A S D", "Mute, volume down, volume up. Media keys also work while typing. "
                   "On Gh0st OS these set the system volume."},
    {"Fn + J", "PrtSc: save a screenshot (on Gh0st OS the system takes it)."},
};

constexpr Tip kTips[] = {
    {"Up Next", "In Up Next, press Del once, then hold Del for 10 seconds to clear it; the song "
                "playing now finishes."},
    {"R", "Refresh or retry. It never deletes anything."},
    {"Lyrics", "From LRCLIB, a free lyrics database: newer or rare songs may have none."},
};


class HelpScreen final : public Screen {
public:
    HelpScreen(UiContext& ctx, std::string from_title, std::vector<KeyTip> from_keys)
        : Screen(ctx), from_title_(std::move(from_title)), from_keys_(std::move(from_keys)) {}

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
        auto heading = [&](const std::string& text) {
            lv_obj_t* label = make_label(page_, f.small, colors::kText, text.c_str(), LV_LABEL_LONG_WRAP);
            lv_obj_set_width(label, kWidth - 16);
        };
        auto line = [&](const std::string& keys, const std::string& text) {
            lv_obj_t* label = make_label(page_, f.small, colors::kTextDim, "", LV_LABEL_LONG_WRAP);
            lv_label_set_recolor(label, true);
            lv_obj_set_width(label, kWidth - 16);
            const std::string shown = "#1ed760 " + keys + "#  " + text;
            lv_label_set_text(label, shown.c_str());
        };
        if (!from_keys_.empty()) {
            heading(from_title_);
            for (const KeyTip& tip : from_keys_) line(tip.keys, tip.text);
        }
        heading("Everywhere");
        for (const Tip& tip : kEverywhere) line(tip.keys, tip.text);
        heading("Tips");
        for (const Tip& tip : kTips) line(tip.keys, tip.text);
    }

private:
    std::string from_title_;
    std::vector<KeyTip> from_keys_;
    lv_obj_t* page_{nullptr};
};

} // namespace

std::unique_ptr<Screen> make_help_screen(UiContext& ctx, const Screen* from) {
    return std::make_unique<HelpScreen>(ctx, from ? from->title() : std::string(),
                                        from ? from->screen_keys() : std::vector<KeyTip>{});
}

} // namespace player
