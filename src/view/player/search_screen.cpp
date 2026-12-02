/*
 * SPDX-FileCopyrightText: 2026 ZeroTune contributors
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
            std::string text = key_hint("Enter", "Search") + " " + key_hint(LV_SYMBOL_LEFT LV_SYMBOL_RIGHT, "Type") +
                               " " + key_hint(LV_SYMBOL_DOWN, "Results") + " " + key_hint("Tab", "Next");
            return text;
        }
        std::string text = key_hint("Enter", "Open") + " " + key_hint("P", "Play") + " " + key_hint("Q", "Queue") +
                           " " + key_hint(LV_SYMBOL_LEFT LV_SYMBOL_RIGHT, "Type") + " " + key_hint("Esc", "Edit");
        return text;
    }

    bool wants_text_input() const override { return editing_; }

    const ListItem* selected_song() const override {
        if (editing_ || !list_) return nullptr;
        const ListItem* item = list_->selected_item();
        return item && (item->kind == spotify::ItemKind::Track || item->kind == spotify::ItemKind::Episode) ? item
                                                                                                            : nullptr;
    }

    bool handle_key(uint32_t key) override {
        // Real arrow keys switch the result type in both modes. The
        // Cardputer arrow legends (, /) do so only while browsing results,
        // since they are ordinary characters while typing.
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
        cursor_on_ = !cursor_on_;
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
            open_item(ctx_, *item);
            return true;
        }
        if (item && (key == 'p' || key == 'P')) {
            play_item(ctx_, *item);
            return true;
        }
        if (item && (key == 'q' || key == 'Q')) {
            queue_item(ctx_, *item);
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
                                       ? "Search is turned off in the engine.\nSet search.enabled: true in /etc/zerotune/engine.yml"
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
};

class QueueScreen final : public Screen {
public:
    explicit QueueScreen(UiContext& ctx) : Screen(ctx) {}
    ~QueueScreen() override = default;

    std::string title() const override { return "Up Next"; }

    std::string hints() const override {
        return key_hint("Enter", "Play") + " " + key_hint("Q", "Queue next") + " " + key_hint("Del", "Remove") +
               " " + key_hint("R", "Refresh") + " " + key_hint("Esc", "Back");
    }

    const ListItem* selected_song() const override {
        const ListItem* item = list_ ? list_->selected_item() : nullptr;
        return item && (item->kind == spotify::ItemKind::Track || item->kind == spotify::ItemKind::Episode) ? item
                                                                                                            : nullptr;
    }

    bool handle_key(uint32_t key) override {
        if (list_->handle_key(key)) return true;
        if (key == 'r' || key == 'R') {
            reload();
            return true;
        }
        // P: open the playlist / album the music plays from.
        if (key == 'p' || key == 'P') {
            ctx_.shell->open_playing_context();
            return true;
        }
        const ListItem* item = list_->selected_item();
        const int row = list_->selected();
        // Backspace / Del: take an upcoming song out of Up Next.
        if (item && (key == LV_KEY_BACKSPACE || key == LV_KEY_DEL)) {
            if (row == current_) {
                ctx_.shell->toast("That's playing now");
            } else if (row < current_) {
                ctx_.shell->toast("Already played");
            } else {
                // The queue guard (zerotune-setup) skips it even with the app
                // closed; without it, the app does while it's open.
                const bool guard = ctx_.engine.soloist_mode() && guard_hide(*item);
                ctx_.engine.hide_from_queue(*item, !guard);
                ctx_.shell->toast(!ctx_.engine.soloist_mode() || guard
                                      ? "Removed \xE2\x80\x9C" + item->title + "\xE2\x80\x9D from Up Next"
                                      : "Removed \xE2\x80\x9C" + item->title +
                                            "\xE2\x80\x9D.\nIt's skipped when it comes up (while ZeroTune is open).",
                                  false, 2500);
                reload();
            }
            return true;
        }
        // Q: put this song in the queue, so it plays after the current one
        // (and after songs already queued).
        if (item && (key == 'q' || key == 'Q')) {
            if (row == current_) {
                ctx_.shell->toast("That's playing now");
                return true;
            }
            const std::string title = item->title;
            ctx_.engine.add_to_queue(item->uri, guarded(alive_, [this, title](const spotify::HttpResponse& r) {
                ctx_.shell->toast(r.ok() ? "Queued next: " + title : "Couldn't queue " + title, !r.ok(), 1500);
                reload();
            }));
            return true;
        }
        if (item && is_enter_key(key)) {
            if (row == current_) {
                ctx_.shell->switch_tab(Tab::NowPlaying);
                return true;
            }
            if (row < current_) { // a played song: play it again
                play_item(ctx_, *item);
                return true;
            }
            ctx_.engine.next(item->uri);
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
    // zerotune-setup's queue guard, on this device only.
    bool guard_hide(const ListItem& item) {
        spotify::HttpClient http("127.0.0.1", static_cast<uint16_t>(ctx_.setup_port));
        http.set_timeout_ms(700);
        spotify::json::Value body = spotify::json::Value::make_object();
        body.set("uid", spotify::json::Value::make_string(item.uid));
        body.set("uri", spotify::json::Value::make_string(item.uri));
        const auto response = http.post("/local/queue/hide", body.dump());
        return response.ok() && spotify::json::parse(response.body)["guard"].boolean();
    }

    void load_guard_hidden() {
        if (!ctx_.engine.soloist_mode()) return;
        spotify::HttpClient http("127.0.0.1", static_cast<uint16_t>(ctx_.setup_port));
        http.set_timeout_ms(700);
        const auto response = http.get("/local/queue/hidden");
        if (!response.ok()) return;
        std::vector<std::pair<std::string, std::string>> entries;
        const spotify::json::Value root = spotify::json::parse(response.body); // keep alive while iterating
        for (const auto& e : root["items"].items()) {
            entries.emplace_back(e["uid"].str(), e["uri"].str());
        }
        ctx_.engine.set_guard_hidden(entries);
    }

    void reload() {
        load_guard_hidden(); // songs removed earlier, maybe in another session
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
                list_->set_message("The queue is empty.\nPress Q on a song to add it.");
            }
            list_->set_playing_uri(ctx_.engine.status().track.uri);
        }));
    }

    int current_{-1}; // row of the song playing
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
