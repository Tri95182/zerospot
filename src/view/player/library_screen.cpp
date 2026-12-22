/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "engine_client.h"
#include "item_list.h"
#include "screens.h"
#include "shell.h"
#include "ui_const.h"

#include <array>

namespace player {
namespace {

using spotify::ItemKind;
using spotify::ListItem;
using spotify::Page;

enum class Shelf { Playlists = 0, Albums = 1, Artists = 2 };
constexpr int kShelfCount = 3;
constexpr int kTabsH = 18;
constexpr int kPageSize = 200;

class LibraryScreen final : public Screen {
public:
    explicit LibraryScreen(UiContext& ctx) : Screen(ctx) {}

    std::string title() const override { return "Your Library"; }

    std::vector<KeyTip> screen_keys() const override {
        return {{"Enter", "Open the playlist, album or artist."},
                {"Space", "Play all its songs next (plays it if nothing is playing)."},
                {"P", "Add all its songs to the end of Up Next (plays it if nothing is playing)."},
                {"\xE2\x97\x80 \xE2\x96\xB6", "Switch shelf: Playlists, Albums, Artists."},
                {"N", "New playlist (on Playlists)."},
                {"R", "Refresh."}};
    }

    std::string hints() const override {
        return hint_bar({key_hint("Enter", "Open"), key_hint("Space", "Play next"), key_hint("P", "Queue"),
                         shelf_ == Shelf::Playlists ? key_hint("N", "New") : "",
                         key_hint(LV_SYMBOL_LEFT LV_SYMBOL_RIGHT, "Shelf"),
                         key_hint("R", "Refresh")});
    }

    // Space plays the selected playlist / album / artist next (not play / pause).
    bool captures_key(uint32_t key) const override { return key == ' ' && list_ && list_->selected_item(); }
    const ListItem* selected_item() const override { return list_ ? list_->selected_item() : nullptr; }

    bool handle_key(uint32_t key) override {
        if (is_left_key(key) || is_right_key(key)) {
            const int delta = is_left_key(key) ? kShelfCount - 1 : 1;
            select_shelf(static_cast<Shelf>((static_cast<int>(shelf_) + delta) % kShelfCount));
            return true;
        }
        // N on the Playlists shelf: make a new (empty) playlist.
        if ((key == 'n' || key == 'N') && shelf_ == Shelf::Playlists) {
            loaded_[static_cast<size_t>(Shelf::Playlists)] = false; // reload on return
            ctx_.shell->push(make_playlist_add_screen(ctx_, spotify::Track{}));
            return true;
        }
        if (key == 'r' || key == 'R') {
            reload(true);
            return true;
        }
        if (list_->handle_key(key)) {
            return true;
        }
        const ListItem* item = list_->selected_item();
        if (!item) return false;
        if (is_enter_key(key)) {
            open_item(ctx_, *item);
            return true;
        }
        // Space: the playlist / album / artist's songs next. P: at the end.
        if (key == ' ' || key == 'p' || key == 'P') {
            queue_item(ctx_, *item, key == ' ');
            return true;
        }
        return false;
    }

    void on_show() override {
        if (!loaded_[static_cast<size_t>(shelf_)]) {
            reload(false);
        }
    }

    void on_status() override {
        list_->set_playing_uri(ctx_.engine.status().context_uri);
    }

protected:
    void on_relayout(int h, int) override { list_->set_height(h - kTabsH); }

    void build(lv_obj_t* root) override {
        const Fonts& f = ctx_.fonts;
        lv_obj_t* tabs = make_box(root, 0, 0, kWidth, kTabsH);
        static const char* names[kShelfCount] = {"Playlists", "Albums", "Artists"};
        int x = 8;
        for (int i = 0; i < kShelfCount; ++i) {
            lv_obj_t* pill = make_box(tabs, x, 2, 0, kTabsH - 3);
            lv_obj_set_width(pill, LV_SIZE_CONTENT);
            lv_obj_set_style_pad_hor(pill, 8, 0);
            lv_obj_set_style_radius(pill, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
            lv_obj_t* label = make_label(pill, f.small, colors::kText, names[i], LV_LABEL_LONG_CLIP);
            lv_obj_set_width(label, LV_SIZE_CONTENT);
            lv_obj_center(label);
            lv_obj_update_layout(pill);
            x += lv_obj_get_width(pill) + 6;
            pills_[static_cast<size_t>(i)] = pill;
            pill_labels_[static_cast<size_t>(i)] = label;
        }
        list_ = std::make_unique<ItemList>(root, f, 0, kTabsH, kWidth, kContentH - kTabsH, 29);
        refresh_pills();
    }

private:
    void refresh_pills() {
        for (int i = 0; i < kShelfCount; ++i) {
            const bool active = i == static_cast<int>(shelf_);
            lv_obj_set_style_bg_color(pills_[static_cast<size_t>(i)],
                                      lv_color_hex(active ? colors::kAccent : colors::kElevated), 0);
            lv_obj_set_style_text_color(pill_labels_[static_cast<size_t>(i)],
                                        lv_color_hex(active ? 0x000000 : colors::kText), 0);
        }
    }

    void select_shelf(Shelf shelf) {
        shelf_ = shelf;
        refresh_pills();
        const auto& cached = cache_[static_cast<size_t>(shelf_)];
        if (loaded_[static_cast<size_t>(shelf_)]) {
            list_->set_items(cached);
            if (cached.empty()) list_->set_message("Nothing here yet");
        } else {
            list_->set_items({});
            reload(false);
        }
    }

    void reload(bool user_requested) {
        const Shelf shelf = shelf_;
        if (!user_requested || list_->empty()) {
            list_->set_items({}, false);
            list_->set_message("Loading\xE2\x80\xA6");
        }
        auto done = guarded(alive_, [this, shelf, user_requested](const Page& page) {
            on_page(shelf, page, user_requested);
        });
        switch (shelf) {
            case Shelf::Playlists: ctx_.engine.library_playlists(0, kPageSize, done); break;
            case Shelf::Albums: ctx_.engine.library_albums(0, kPageSize, done); break;
            case Shelf::Artists: ctx_.engine.library_artists(0, kPageSize, done); break;
        }
    }

    void on_page(Shelf shelf, const Page& page, bool user_requested) {
        auto& cache = cache_[static_cast<size_t>(shelf)];
        if (!page.ok()) {
            if (shelf == shelf_) {
                if (shelf == Shelf::Playlists) {
                    // Liked Songs still works through /context/tracks.
                    list_->set_items({liked_row()});
                    ctx_.shell->toast(page.error, true, 3000);
                } else {
                    list_->set_items({});
                    list_->set_message(page.error, true);
                }
            }
            return;
        }
        cache.clear();
        if (shelf == Shelf::Playlists) {
            cache.push_back(liked_row());
        }
        cache.insert(cache.end(), page.items.begin(), page.items.end());
        loaded_[static_cast<size_t>(shelf)] = true;
        if (shelf == shelf_) {
            list_->set_items(cache, user_requested);
            if (cache.empty()) {
                list_->set_message(shelf == Shelf::Albums ? "No saved albums" : "You don't follow any artists yet");
            }
            list_->set_playing_uri(ctx_.engine.status().context_uri);
        }
        if (user_requested) {
            ctx_.shell->toast("Library refreshed", false, 900);
        }
    }

    static ListItem liked_row() {
        ListItem liked;
        liked.kind = ItemKind::Liked;
        liked.uri = "spotify:collection:tracks";
        liked.title = "Liked Songs";
        liked.subtitle = "Your favourites";
        return liked;
    }

    std::unique_ptr<ItemList> list_;
    std::array<lv_obj_t*, kShelfCount> pills_{};
    std::array<lv_obj_t*, kShelfCount> pill_labels_{};
    std::array<std::vector<ListItem>, kShelfCount> cache_;
    std::array<bool, kShelfCount> loaded_{};
    Shelf shelf_{Shelf::Playlists};
};

} // namespace

std::unique_ptr<Screen> make_library_screen(UiContext& ctx) {
    return std::make_unique<LibraryScreen>(ctx);
}

} // namespace player
