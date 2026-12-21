/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

// Lyrics for the song playing now (L on Now Playing). Timed lyrics follow
// the song with the current line in the middle; untimed ones scroll by hand.
// Lyrics come from LRCLIB (lrclib.net) through spotify::LyricsService.

#include "engine_client.h"
#include "lyrics.h"
#include "screens.h"
#include "shell.h"
#include "ui_const.h"

#include <algorithm>
#include <array>
#include <ctime>

namespace player {
namespace {

using spotify::Lyrics;

constexpr int kSyncRows = 5;   // 2 before, current, 2 after
constexpr int kCurrentRow = 2;
constexpr int kPlainRows = 6;
constexpr int kTextX = 8;
constexpr int kTextW = kWidth - 16;
constexpr int64_t kLeadMs = 250;      // show a line a touch early: feels on time
constexpr int kManualHoldSeconds = 5; // after scrolling, follow the song again

const char* line_text(const std::string& text) {
    return text.empty() ? "\xE2\x99\xAA" : text.c_str(); // ♪ for instrumental gaps
}

class LyricsScreen final : public Screen {
public:
    explicit LyricsScreen(UiContext& ctx) : Screen(ctx) {}

    std::string title() const override { return "Lyrics"; }

    std::vector<KeyTip> screen_keys() const override {
        return {{"Enter", "Play / pause."},
                {"P", "Follow the song again after scrolling."},
                {"\xE2\x96\xB2 \xE2\x96\xBC", "Scroll (the page follows the song again after a few seconds)."},
                {"\xE2\x97\x80 \xE2\x96\xB6", "Seek 5 s back / ahead (hold to keep going)."},
                {"L / Esc", "Close the lyrics."}};
    }

    bool repeats_when_held(uint32_t key) const override {
        return is_left_key(key) || is_right_key(key) || is_up_key(key) || is_down_key(key);
    }

    std::string hints() const override {
        const bool loaded = state_ == State::Loaded;
        const bool synced = loaded && lyrics_.kind == Lyrics::Kind::Synced;
        const bool text = synced || (loaded && lyrics_.kind == Lyrics::Kind::Plain);
        const bool error = loaded && lyrics_.kind == Lyrics::Kind::Error;
        return hint_bar({key_hint("Enter", "Play"), synced ? key_hint("P", "Follow") : "",
                         text ? key_hint(LV_SYMBOL_UP LV_SYMBOL_DOWN, "Scroll") : "",
                         text ? key_hint(LV_SYMBOL_LEFT LV_SYMBOL_RIGHT, "Seek") : "",
                         error ? key_hint("R", "Retry") : "", key_hint("Esc", "Back")});
    }

    bool handle_key(uint32_t key) override {
        if ((key == 'l' || key == 'L') && ctx_.shell) {
            ctx_.shell->pop_soon(); // L opens and closes Lyrics
            return true;
        }
        // Enter: play / pause (Esc goes back, P follows the song).
        if (is_enter_key(key)) {
            if (ctx_.engine.status().has_track) ctx_.engine.play_pause();
            return true;
        }
        // Left/right: scrub 1 s (works for any lyrics, like on Now Playing).
        if ((is_left_key(key) || is_right_key(key)) && ctx_.engine.status().has_track) {
            ctx_.engine.seek(is_left_key(key) ? -kSeekStepMs : kSeekStepMs, true);
            manual_ = false; // follow the song to the new spot
            shown_ = -2;
            on_tick();
            return true;
        }
        if (state_ != State::Loaded) return false;
        if (lyrics_.kind == Lyrics::Kind::Error && (key == 'r' || key == 'R')) {
            requested_uri_.clear();
            on_status();
            return true;
        }
        const bool up = is_up_key(key);
        const bool down = is_down_key(key);
        if (lyrics_.kind == Lyrics::Kind::Synced) {
            const int last = static_cast<int>(lyrics_.lines.size()) - 1;
            if (up || down) {
                const int from = manual_ ? view_ : std::max(0, shown_);
                view_ = std::clamp(from + (up ? -1 : 1), 0, last);
                manual_ = true;
                manual_until_ = std::time(nullptr) + kManualHoldSeconds;
                render_synced(view_);
                return true;
            }
            if (key == 'p' || key == 'P') {
                manual_ = false; // follow the song again
                shown_ = -2;
                on_tick();
                return true;
            }
            return false;
        }
        if (lyrics_.kind == Lyrics::Kind::Plain && (up || down)) {
            const int max_offset = std::max(0, static_cast<int>(lyrics_.lines.size()) - kPlainRows);
            offset_ = std::clamp(offset_ + (up ? -1 : 1), 0, max_offset);
            render_plain();
            return true;
        }
        return false;
    }

    void on_show() override { on_status(); }

    void on_status() override {
        const auto& status = ctx_.engine.status();
        if (!status.has_track) {
            requested_uri_.clear();
            state_ = State::Idle;
            show_message(view::ICON_MUSIC_NOTES, "Nothing playing", "Play a song, then open Lyrics.");
            lv_label_set_text(header_, "");
            refresh_hints();
            return;
        }
        const auto& track = status.track;
        if (track.uri == requested_uri_) return;
        requested_uri_ = track.uri;
        const std::string header = track.name + "  \xC2\xB7  " + track.artists;
        lv_label_set_text(header_, header.c_str());
        state_ = State::Loading;
        manual_ = false;
        offset_ = 0;
        shown_ = -2;
        show_message(view::ICON_MUSIC_NOTES, "Finding lyrics\xE2\x80\xA6", "");
        refresh_hints();
        if (!ctx_.lyrics) {
            Lyrics none;
            none.kind = Lyrics::Kind::Error;
            none.track_uri = track.uri;
            apply(none);
            return;
        }
        ctx_.lyrics->fetch(track, guarded(alive_, [this](const Lyrics& lyrics) {
            if (lyrics.track_uri == requested_uri_) apply(lyrics);
        }));
    }

    void on_tick() override {
        if (state_ != State::Loaded || lyrics_.kind != Lyrics::Kind::Synced) return;
        if (manual_) {
            if (std::time(nullptr) < manual_until_) return;
            manual_ = false;
            shown_ = -2;
        }
        const int index = spotify::current_line(lyrics_.lines, ctx_.engine.estimated_position_ms() + kLeadMs);
        if (index != shown_) render_synced(index);
    }

protected:
    void on_relayout(int, int extra) override {
        extra_ = extra;
        for (int i = 0; i < kPlainRows; ++i) {
            place_baseline(plain_rows_[i], kTextX, 32 + extra / 2 + i * 19);
        }
        lv_obj_align(msg_icon_, LV_ALIGN_TOP_MID, 0, 26 + extra / 2);
        lv_obj_align(msg_title_, LV_ALIGN_TOP_MID, 0, 64 + extra / 2);
        lv_obj_align(msg_detail_, LV_ALIGN_TOP_MID, 0, 88 + extra / 2);
        if (state_ == State::Loaded && lyrics_.kind == Lyrics::Kind::Synced) layout_synced();
    }

    void build(lv_obj_t* root) override {
        const Fonts& f = ctx_.fonts;
        header_ = make_label(root, f.tiny, colors::kTextFaint, "", LV_LABEL_LONG_DOT);
        lv_obj_set_width(header_, kTextW - 44);
        set_single_line(header_);
        place_baseline(header_, kTextX, 11);
        lv_obj_t* source = make_label(root, f.tiny, colors::kTextFaint, "LRCLIB", LV_LABEL_LONG_CLIP);
        lv_obj_set_width(source, 40);
        lv_obj_set_style_text_align(source, LV_TEXT_ALIGN_RIGHT, 0);
        place_baseline(source, kWidth - 8 - 40, 11);

        // Timed: two faint lines, the current one big and green (up to two
        // lines), two upcoming lines.
        static constexpr std::array<int, kSyncRows> baselines = {32, 51, 0, 112, 130};
        for (int i = 0; i < kSyncRows; ++i) {
            if (i == kCurrentRow) {
                sync_rows_[i] = make_label(root, f.body, colors::kAccent, "", LV_LABEL_LONG_DOT);
                lv_obj_set_size(sync_rows_[i], kTextW, 2 * lv_font_get_line_height(f.body));
                lv_obj_set_pos(sync_rows_[i], kTextX, 56);
            } else {
                sync_rows_[i] = make_label(root, f.small, i < kCurrentRow ? colors::kTextFaint : colors::kTextDim, "",
                                           LV_LABEL_LONG_DOT);
                lv_obj_set_width(sync_rows_[i], kTextW);
                set_single_line(sync_rows_[i]);
                place_baseline(sync_rows_[i], kTextX, baselines[static_cast<size_t>(i)]);
            }
        }
        for (int i = 0; i < kPlainRows; ++i) {
            plain_rows_[i] = make_label(root, f.small, colors::kText, "", LV_LABEL_LONG_DOT);
            lv_obj_set_width(plain_rows_[i], kTextW);
            set_single_line(plain_rows_[i]);
            place_baseline(plain_rows_[i], kTextX, 32 + i * 19);
        }

        msg_icon_ = make_label(root, f.icon_large, colors::kTextFaint, "", LV_LABEL_LONG_CLIP);
        lv_obj_align(msg_icon_, LV_ALIGN_TOP_MID, 0, 26);
        msg_title_ = make_label(root, f.body, colors::kText, "", LV_LABEL_LONG_DOT);
        lv_obj_set_width(msg_title_, kTextW);
        set_single_line(msg_title_);
        lv_obj_set_style_text_align(msg_title_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(msg_title_, LV_ALIGN_TOP_MID, 0, 64);
        msg_detail_ = make_label(root, f.small, colors::kTextDim, "", LV_LABEL_LONG_WRAP);
        lv_obj_set_width(msg_detail_, kTextW);
        lv_obj_set_style_text_align(msg_detail_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(msg_detail_, LV_ALIGN_TOP_MID, 0, 88);

        on_status();
    }

private:
    enum class State { Idle, Loading, Loaded };

    void refresh_hints() {
        if (ctx_.shell) ctx_.shell->refresh_chrome();
    }

    void apply(const Lyrics& lyrics) {
        lyrics_ = lyrics;
        state_ = State::Loaded;
        switch (lyrics_.kind) {
            case Lyrics::Kind::Synced:
                show_rows(true);
                shown_ = -2;
                on_tick();
                break;
            case Lyrics::Kind::Plain:
                show_rows(false);
                offset_ = 0;
                render_plain();
                break;
            case Lyrics::Kind::Instrumental:
                show_message(view::ICON_MUSIC_NOTES, "Instrumental", "No words in this one. Enjoy the music.");
                break;
            case Lyrics::Kind::NotFound:
                show_message(view::ICON_MUSIC_NOTE, "No lyrics found",
                             "LRCLIB doesn't have this song yet.");
                break;
            case Lyrics::Kind::Error:
                show_message(view::ICON_WARNING, "Couldn't load lyrics",
                             ctx_.lyrics && ctx_.lyrics->available() ? "Check the Wi-Fi, then press R to retry."
                                                                     : "Lyrics need curl, which came with ZeroSpot.\nReinstall ZeroSpot.");
                break;
        }
        refresh_hints();
    }

    void show_rows(bool synced) {
        for (auto* row : sync_rows_) set_hidden(row, !synced);
        for (auto* row : plain_rows_) set_hidden(row, synced);
        set_hidden(msg_icon_, true);
        set_hidden(msg_title_, true);
        set_hidden(msg_detail_, true);
    }

    void show_message(const char* icon, const char* title, const char* detail) {
        for (auto* row : sync_rows_) set_hidden(row, true);
        for (auto* row : plain_rows_) set_hidden(row, true);
        set_hidden(msg_icon_, false);
        set_hidden(msg_title_, false);
        set_hidden(msg_detail_, false);
        lv_label_set_text(msg_icon_, icon);
        lv_label_set_text(msg_title_, title);
        lv_label_set_text(msg_detail_, detail);
    }

    // Centre line `index` (-1 = before the first line: show the upcoming ones).
    void render_synced(int index) {
        shown_ = manual_ ? shown_ : index;
        const int count = static_cast<int>(lyrics_.lines.size());
        for (int row = 0; row < kSyncRows; ++row) {
            const int line = index + row - kCurrentRow;
            const bool valid = line >= 0 && line < count;
            if (row == kCurrentRow && !valid) {
                lv_label_set_text(sync_rows_[row], index < 0 ? "\xE2\x99\xAA" : "");
                continue;
            }
            lv_label_set_text(sync_rows_[row], valid ? line_text(lyrics_.lines[static_cast<size_t>(line)].text) : "");
        }
        layout_synced();
        // While scrolling by hand the middle line is white, not "playing".
        lv_obj_set_style_text_color(sync_rows_[kCurrentRow], lv_color_hex(manual_ ? colors::kText : colors::kAccent),
                                    0);
    }

    // The current line takes one or two lines of text; the upcoming lines
    // follow right under it, and the block is centred in the free space.
    void layout_synced() {
        const lv_font_t* body = ctx_.fonts.body;
        const lv_font_t* small = ctx_.fonts.small;
        const int body_h = lv_font_get_line_height(body);
        lv_point_t size{};
        const char* text = lv_label_get_text(sync_rows_[kCurrentRow]);
        lv_text_get_size(&size, text, body, 0, 0, kTextW, LV_TEXT_FLAG_NONE);
        const int current_h = std::clamp(static_cast<int>(size.y), body_h, 2 * body_h);
        const int row_step = 19;
        const int top = 18; // below the song name
        const int block = 2 * row_step + current_h + 2 * row_step;
        const int y0 = top + std::max(0, (kContentH + extra_ - top - block) / 2);
        const int ascent = font_ascent(small);
        place_baseline(sync_rows_[0], kTextX, y0 + ascent);
        place_baseline(sync_rows_[1], kTextX, y0 + row_step + ascent);
        lv_obj_set_pos(sync_rows_[kCurrentRow], kTextX, y0 + 2 * row_step);
        lv_obj_set_height(sync_rows_[kCurrentRow], current_h);
        const int after = y0 + 2 * row_step + current_h;
        place_baseline(sync_rows_[3], kTextX, after + ascent);
        place_baseline(sync_rows_[4], kTextX, after + row_step + ascent);
    }

    void render_plain() {
        for (int row = 0; row < kPlainRows; ++row) {
            const int line = offset_ + row;
            const bool valid = line < static_cast<int>(lyrics_.lines.size());
            lv_label_set_text(plain_rows_[row], valid ? lyrics_.lines[static_cast<size_t>(line)].text.c_str() : "");
        }
    }

    State state_{State::Idle};
    Lyrics lyrics_;
    std::string requested_uri_;
    int shown_{-2};
    int view_{0};
    int offset_{0};
    bool manual_{false};
    int extra_{0}; // key bar hidden: 14 more pixels
    time_t manual_until_{0};

    lv_obj_t* header_{nullptr};
    std::array<lv_obj_t*, kSyncRows> sync_rows_{};
    std::array<lv_obj_t*, kPlainRows> plain_rows_{};
    lv_obj_t* msg_icon_{nullptr};
    lv_obj_t* msg_title_{nullptr};
    lv_obj_t* msg_detail_{nullptr};
};

} // namespace

std::unique_ptr<Screen> make_lyrics_screen(UiContext& ctx) {
    return std::make_unique<LyricsScreen>(ctx);
}

} // namespace player
