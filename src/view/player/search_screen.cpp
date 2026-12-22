/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "engine_client.h"
#include "json.h"
#include "http_client.h"
#include "item_list.h"
#include "screens.h"
#include "shell.h"
#include "ui_const.h"

namespace player {
namespace {

using spotify::ListItem;
using spotify::Page;
using spotify::SearchType;

constexpr int kInputH = 24;
constexpr int kMaxQuery = 120;


class SearchScreen final : public Screen {
public:
    explicit SearchScreen(UiContext& ctx) : Screen(ctx) {}

    std::string title() const override { return "Search"; }

    std::string hints() const override {
        if (editing_) {
            // Every letter types (z f x c too); Fn + Z/C/X are the arrows here.
            return hint_bar({key_hint("Enter", "Search"), key_hint("Fn+" LV_SYMBOL_DOWN, "Results"),
                             key_hint("Fn+" LV_SYMBOL_LEFT LV_SYMBOL_RIGHT, "Type")});
        }
        const ListItem* item = list_ ? list_->selected_item() : nullptr;
        if (is_song(item)) {
            return hint_bar({song_key_hints(), key_hint(LV_SYMBOL_LEFT LV_SYMBOL_RIGHT, "Type"),
                             key_hint("Esc", "Edit")});
        }
        return hint_bar({key_hint("Enter", "Open"), key_hint("Space", "Play next"), key_hint("P", "Queue"),
                         key_hint(LV_SYMBOL_LEFT LV_SYMBOL_RIGHT, "Type"), key_hint("Esc", "Edit")});
    }

    std::vector<KeyTip> screen_keys() const override {
        return {{"Typing", "Every letter types, z f x c too. Enter searches."},
                {"Fn + \xE2\x97\x80 \xE2\x96\xB6", "While typing: Songs / Albums / Artists / Playlists."},
                {"Fn + \xE2\x96\xBC", "While typing: go to the results (then Esc types again)."},
                {"Enter", "Results: play the song on its own (on the one playing: from the start), or open the album / artist / playlist."},
                {"Space", "Results: play the song, or the whole album / artist / playlist, next."},
                {"P", "Results: add the song, or the whole album / artist / playlist, to the end of Up Next."}};
    }

    // Results: Space plays the selected song or list next (typing: a space).
    bool captures_key(uint32_t key) const override {
        return key == ' ' && !editing_ && list_ && list_->selected_item();
    }

    bool wants_text_input() const override { return editing_; }

    const ListItem* selected_item() const override { return editing_ || !list_ ? nullptr : list_->selected_item(); }

    const ListItem* selected_song() const override {
        if (editing_ || !list_) return nullptr;
        const ListItem* item = list_->selected_item();
        return item && (item->kind == spotify::ItemKind::Track || item->kind == spotify::ItemKind::Episode) ? item
                                                                                                            : nullptr;
    }

    bool handle_key(uint32_t key) override {
        blink_start_ms_ = lv_tick_get(); // typing: the cursor shows at once
        cursor_on_ = true;
        // Arrow keys switch the result type in both modes (while typing, the
        // arrows are Fn + Z / C: plain Z F X C type letters). The other
        // legends (, /) do so only while browsing results.
        const bool real_left_right = key == LV_KEY_LEFT || key == LV_KEY_RIGHT;
        if (real_left_right || (!editing_ && is_left_key(key)) || (!editing_ && is_right_key(key))) {
            const int delta = is_left_key(key) ? 3 : 1;
            type_ = static_cast<SearchType>((static_cast<int>(type_) + delta) % 4);
            refresh_type();
            if (!last_query_.empty()) run_search();
            return true;
        }
        return editing_ ? handle_editing_key(key) : handle_browsing_key(key);
    }

    void on_show() override { refresh_input(); }

    void on_status() override {
        list_->set_playing_uri(ctx_.engine.status().track.uri);
    }

    void on_tick() override {
        if (!editing_) return; // blink the cursor only while typing
        // One blink a second (500 ms on, 500 ms off), timed by the clock, not
        // by how often ticks come; a key press shows it again from the start.
        const bool on = ((lv_tick_get() - blink_start_ms_) / 500) % 2 == 0;
        if (on == cursor_on_) return;
        cursor_on_ = on;
        refresh_input();
    }

protected:
    void on_relayout(int h, int) override { list_->set_height(h - kInputH); }

    void build(lv_obj_t* root) override {
        const Fonts& f = ctx_.fonts;
        input_box_ = make_box(root, 6, 3, kWidth - 12, kInputH - 4);
        lv_obj_set_style_radius(input_box_, 10, 0);
        lv_obj_set_style_bg_opa(input_box_, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(input_box_, lv_color_hex(colors::kElevated), 0);
        lv_obj_set_style_border_width(input_box_, 1, 0);

        lv_obj_t* icon = make_label(input_box_, f.icon_small, colors::kTextDim, view::ICON_SEARCH, LV_LABEL_LONG_CLIP);
        lv_obj_align(icon, LV_ALIGN_LEFT_MID, 8, 0);

        input_label_ = make_label(input_box_, f.body_regular, colors::kText, "", LV_LABEL_LONG_CLIP);
        lv_obj_set_width(input_label_, kWidth - 12 - 30 - 76);
        lv_obj_align(input_label_, LV_ALIGN_LEFT_MID, 28, 0);

        type_label_ = make_label(input_box_, f.tiny, colors::kAccent, "", LV_LABEL_LONG_CLIP);
        lv_obj_set_width(type_label_, 70);
        lv_obj_set_style_text_align(type_label_, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(type_label_, LV_ALIGN_RIGHT_MID, -8, 0);

        list_ = std::make_unique<ItemList>(root, f, 0, kInputH, kWidth, kContentH - kInputH, 27);
        list_->set_message("Search songs, albums, artists and playlists.\nType, then press Enter.");
        list_->set_focused(false);
        refresh_type();
        refresh_input();
    }

private:
    bool handle_editing_key(uint32_t key) {
        if (is_enter_key(key)) {
            if (query_.empty()) return true;
            run_search();
            return true;
        }
        if (key == LV_KEY_BACKSPACE || key == LV_KEY_DEL) {
            pop_utf8(query_);
            refresh_input();
            return true;
        }
        if (key == LV_KEY_DOWN) { // to the results
            set_editing(false);
            return true;
        }
        if (key == LV_KEY_ESC) {
            if (!query_.empty()) {
                query_.clear();
                refresh_input();
                return true;
            }
            return false; // shell: back to Now Playing
        }
        if (is_printable_key(key) && query_.size() < kMaxQuery) {
            append_utf8(query_, key_to_codepoint(key));
            refresh_input();
            return true;
        }
        return false;
    }

    bool handle_browsing_key(uint32_t key) {
        if (list_->handle_key(key)) return true;
        if (is_up_key(key) || key == LV_KEY_ESC) {
            set_editing(true);
            return true;
        }
        const ListItem* item = list_->selected_item();
        if (item && is_enter_key(key)) {
            if (restart_if_playing(ctx_, *item)) return true; // the song playing: from the start
            open_item(ctx_, *item);
            return true;
        }
        // Space: a song, album, playlist or artist next. P: at the end of Up Next.
        if (item && (key == 'p' || key == 'P' || key == ' ')) {
            queue_item(ctx_, *item, key == ' ');
            return true;
        }
        if (key == LV_KEY_BACKSPACE) {
            set_editing(true);
            pop_utf8(query_);
            refresh_input();
            return true;
        }
        if (is_printable_key(key) && key != ' ' && key != '-' && key != '=' && key != '+' &&
            !(key >= '1' && key <= '4')) {
            // Start typing a new query straight from the results.
            set_editing(true);
            query_.clear();
            append_utf8(query_, key_to_codepoint(key));
            refresh_input();
            return true;
        }
        return false;
    }

    void set_editing(bool editing) {
        editing_ = editing;
        list_->set_focused(!editing_);
        refresh_input();
        ctx_.shell->refresh_chrome();
    }

    void run_search() {
        last_query_ = query_;
        const SearchType type = type_;
        const std::string query = query_;
        const int generation = ++generation_;
        list_->set_items({});
        list_->set_message("Searching\xE2\x80\xA6");
        ctx_.engine.search(type, query, 0, 30, guarded(alive_, [this, generation](const Page& page) {
            if (generation != generation_) return; // a newer search replaced this one
            if (!page.ok()) {
                list_->set_items({});
                list_->set_message(page.http_status == 404
                                       ? "Search is turned off in the engine.\nSet search.enabled: true in /etc/zerospot/engine.yml"
                                       : page.error,
                                   true);
                set_editing(true); // nothing to browse: back to the text box
                return;
            }
            list_->set_items(page.items);
            if (page.items.empty()) {
                list_->set_message("No results for \"" + last_query_ + "\"");
                set_editing(true);
                return;
            }
            list_->set_playing_uri(ctx_.engine.status().track.uri);
            set_editing(false);
        }));
        set_editing(false);
        list_->set_focused(false);
    }

    void refresh_type() {
        std::string text = LV_SYMBOL_LEFT " ";
        text += spotify::search_type_label(type_);
        text += " " LV_SYMBOL_RIGHT;
        lv_label_set_text(type_label_, text.c_str());
    }

    void refresh_input() {
        if (!input_label_) return;
        std::string text = query_;
        if (editing_) {
            text += cursor_on_ ? "|" : " ";
        }
        if (query_.empty() && !editing_) {
            text = "What do you want to play?";
        }
        lv_label_set_text(input_label_, text.c_str());
        lv_obj_set_style_text_color(input_label_,
                                    lv_color_hex(query_.empty() && !editing_ ? colors::kTextFaint : colors::kText), 0);
        lv_obj_set_style_border_color(input_box_, lv_color_hex(editing_ ? colors::kAccent : colors::kElevated), 0);
    }

    std::unique_ptr<ItemList> list_;
    lv_obj_t* input_box_{nullptr};
    lv_obj_t* input_label_{nullptr};
    lv_obj_t* type_label_{nullptr};
    std::string query_;
    std::string last_query_;
    SearchType type_{SearchType::Tracks};
    int generation_{0};
    bool editing_{true};
    bool cursor_on_{true};
    uint32_t blink_start_ms_{0};
};

class QueueScreen final : public Screen {
public:
    explicit QueueScreen(UiContext& ctx) : Screen(ctx) {}
    ~QueueScreen() override = default;

    std::string title() const override { return "Up Next"; }

    std::string hints() const override {
        return hint_bar({song_key_hints(), key_hint("Del", "Remove"), key_hint("R", "Refresh")});
    }

    std::vector<KeyTip> screen_keys() const override {
        return {{"Enter", "Play the song now (the one playing: from the start; a played one plays again, then Up Next goes on)."},
                {"Space", "Play it next."},
                {"P", "Move it to the end of your queued songs."},
                {"Del", "Twice: take it out of Up Next. Del, then hold Del for 10 s: clear Up Next."},
                {"\xE2\x96\xB2", "Scroll up for songs that already played."}};
    }

    // Space plays the selected song next here (not play / pause).
    bool captures_key(uint32_t key) const override { return key == ' '; }

    const ListItem* selected_song() const override {
        const ListItem* item = list_ ? list_->selected_item() : nullptr;
        return item && (item->kind == spotify::ItemKind::Track || item->kind == spotify::ItemKind::Episode) ? item
                                                                                                            : nullptr;
    }

    void handle_key_release(uint32_t key) override {
        if (key != LV_KEY_BACKSPACE && key != LV_KEY_DEL) return;
        if (armed_row_ >= 0) arm_released_ = true;
        if (!second_down_) return;
        second_down_ = false;
        if (holding_) {
            // Let go before the 10 s: nothing changes.
            holding_ = false;
            ctx_.shell->toast("Let go: Up Next kept", false, 1500);
            return;
        }
        const int row = pending_remove_;
        pending_remove_ = -1;
        // A short second press: remove the song it was on.
        const auto& items = list_->items();
        if (row < 0 || row >= static_cast<int>(items.size())) return;
        const ListItem item = items[static_cast<size_t>(row)];
        // Not Up Next's list: Spotify's own (the phone's, or its autoplay),
        // from which Spotify lets no app remove songs.
        if (!ctx_.engine.queue_driving()) {
            ctx_.shell->toast("Spotify's own list: songs can't be removed here", true, 2000);
            return;
        }
        ctx_.engine.remove_from_queue(item, guarded(alive_, [this](const spotify::HttpResponse&) { reload(); }));
        ctx_.shell->toast("Removed \xE2\x80\x9C" + item.title + "\xE2\x80\x9D", false, 1500);
    }

    bool handle_long_press(uint32_t key) override {
        if ((key != LV_KEY_BACKSPACE && key != LV_KEY_DEL) || !second_down_) return false;
        // Del, then hold Del: after 10 s Up Next is cleared (on_tick counts
        // down). The song is no longer removed when this press is let go.
        holding_ = true;
        pending_remove_ = -1;
        shown_seconds_left_ = -1;
        on_tick();
        return true;
    }

    void on_tick() override {
        if (!holding_ || !second_down_) return;
        const uint64_t held = spotify::monotonic_ms() - second_down_at_ms_;
        if (held >= kClearHoldMs) {
            holding_ = false;
            disarm();
            ctx_.engine.clear_queue(guarded(alive_, [this](const spotify::HttpResponse& r) {
                ctx_.shell->toast(r.ok() ? "Up Next cleared" : "Couldn't clear Up Next", !r.ok(), 1800);
                reload();
            }));
            return;
        }
        const int left = static_cast<int>((kClearHoldMs - held + 999) / 1000);
        if (left != shown_seconds_left_) {
            shown_seconds_left_ = left;
            ctx_.shell->toast("Keep holding Del to clear Up Next: " + std::to_string(left) + " s\nLet go to keep it.",
                              true, 1500);
        }
    }

    bool handle_key(uint32_t key) override {
        const bool del = key == LV_KEY_BACKSPACE || key == LV_KEY_DEL;
        if (!del) disarm();
        if (list_->handle_key(key)) {
            disarm();
            return true;
        }
        if (key == 'r' || key == 'R') {
            reload();
            return true;
        }
        const ListItem* item = list_->selected_item();
        const int row = list_->selected();
        // Del, then Del again: take the song out of Up Next (when the second
        // press is let go). Del, then hold Del: clear Up Next.
        if (del && item) {
            const bool changeable = !ctx_.engine.soloist_mode() || ctx_.engine.queue_driving();
            if (!changeable) {
                ctx_.shell->toast("Spotify started this queue: it can't be changed here", true, 2200);
                return true;
            }
            if (armed_row_ == row && arm_released_) {
                second_down_ = true;
                second_down_at_ms_ = spotify::monotonic_ms();
                pending_remove_ = row > current_ ? row : -1;
                armed_row_ = -1;
                return true;
            }
            armed_row_ = row;
            arm_released_ = false;
            second_down_ = false;
            pending_remove_ = -1;
            if (row > current_) {
                ctx_.shell->toast("Del again: take \xE2\x80\x9C" + item->title +
                                      "\xE2\x80\x9D out of Up Next.\nHold Del 10 s: clear Up Next.",
                                  true, 3000);
            } else {
                ctx_.shell->toast(std::string(row == current_ ? "That's playing now." : "Already played.") +
                                      "\nHold Del 10 s: clear Up Next.",
                                  true, 3000);
            }
            return true;
        }
        // Space: play this song next. P: put it at the end of Up Next. An
        // upcoming song moves; a played (or the playing) one is queued again.
        const bool play_next = key == ' ';
        if (item && (play_next || key == 'p' || key == 'P')) {
            if (row == current_ && play_next) {
                ctx_.shell->toast("That's playing now");
                return true;
            }
            const std::string title = item->title;
            if (row > current_ && ctx_.engine.queue_driving()) ctx_.engine.remove_from_queue(*item);
            ctx_.engine.add_to_queue(*item, play_next,
                                     guarded(alive_, [this, title, play_next](const spotify::HttpResponse& r) {
                                         ctx_.shell->toast(r.ok() ? (play_next ? "Plays next: " : "Queued: ") + title
                                                                  : "Couldn't queue " + title,
                                                           !r.ok(), 1500);
                                         reload();
                                     }));
            return true;
        }
        // Enter: play this song now.
        if (item && is_enter_key(key)) {
            if (row == current_) { // the song playing: from the start
                ctx_.engine.restart_song();
                ctx_.shell->toast("From the start: " + item->title, false, 1200);
                return true;
            }
            if (row < current_) { // a played song: again now, then Up Next goes on
                const std::string title = item->title;
                ctx_.engine.play_now_keep_queue(*item, guarded(alive_, [this, title](const spotify::HttpResponse& r) {
                    if (!r.ok()) ctx_.shell->toast("Couldn't play " + title, true, 1500);
                    reload();
                }));
                ctx_.shell->toast("Playing " + title, false, 1200);
                return true;
            }
            ctx_.engine.jump_to(*item, guarded(alive_, [this](const spotify::HttpResponse&) { reload(); }));
            ctx_.shell->toast("Playing " + item->title, false, 1200);
            return true;
        }
        return false;
    }

    void on_show() override {
        last_track_uri_ = ctx_.engine.status().track.uri;
        reload();
    }

    void on_status() override {
        const auto& status = ctx_.engine.status();
        list_->set_playing_uri(status.track.uri);
        // Track changed: the order moved, refresh it.
        if (status.track.uri != last_track_uri_) {
            last_track_uri_ = status.track.uri;
            reload();
        }
    }

protected:
    void on_relayout(int h, int) override { list_->set_height(h - 2); }

    void build(lv_obj_t* root) override {
        list_ = std::make_unique<ItemList>(root, ctx_.fonts, 0, 2, kWidth, kContentH - 2, 29);
        list_->set_message("Loading\xE2\x80\xA6");
    }

private:
    void reload() {
        ctx_.engine.queue(guarded(alive_, [this](const Page& page) {
            if (!page.ok()) {
                list_->set_items({});
                list_->set_message(page.error, true);
                return;
            }
            // Start on the song playing; played songs are above it (scroll up).
            const bool moved = page.current != current_;
            current_ = page.current;
            list_->set_items(page.items, !moved);
            if (moved && current_ >= 0) list_->select_near_top(current_);
            if (page.items.empty()) {
                list_->set_message("Up Next is empty.\nPress P on a song to add it, or Space to play it next.");
            }
            list_->set_playing_uri(ctx_.engine.status().track.uri);
        }));
    }

    int current_{-1}; // row of the song playing
    // Del, Del removes; Del, hold Del clears Up Next.
    int armed_row_{-1};       // row the first Del was pressed on
    bool arm_released_{false}; // that first press was let go
    bool second_down_{false};  // the second Del is held down now
    int pending_remove_{-1};   // row to remove when the second Del is let go
    static constexpr uint64_t kClearHoldMs = 10000;
    uint64_t second_down_at_ms_{0};
    bool holding_{false};      // the second Del has been held past a tap
    int shown_seconds_left_{-1};
    void disarm() {
        holding_ = false;
        armed_row_ = -1;
        arm_released_ = false;
        second_down_ = false;
        pending_remove_ = -1;
    }
    std::unique_ptr<ItemList> list_;
    std::string last_track_uri_;
};

} // namespace

std::unique_ptr<Screen> make_search_screen(UiContext& ctx) {
    return std::make_unique<SearchScreen>(ctx);
}

std::unique_ptr<Screen> make_queue_screen(UiContext& ctx) {
    return std::make_unique<QueueScreen>(ctx);
}

} // namespace player
