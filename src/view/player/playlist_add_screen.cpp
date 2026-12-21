/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

// "Add To" (3 anywhere but Search): the song (selected, or playing now)
// goes into Liked Songs (first), a new playlist named here, or one of the
// user's own playlists.

#include "engine_client.h"
#include "item_list.h"
#include "screens.h"
#include "shell.h"
#include "ui_const.h"

#include <algorithm>

namespace player {
namespace {

using spotify::ItemKind;
using spotify::ListItem;

constexpr int kHeaderH = 16;
constexpr size_t kMaxName = 100;
constexpr const char* kLikedUri = "spotify:collection:tracks";

class PlaylistAddScreen final : public Screen {
public:
    PlaylistAddScreen(UiContext& ctx, spotify::Track track) : Screen(ctx), track_(std::move(track)) {}

    std::string title() const override { return naming_ ? "New playlist" : "Add To"; }

    std::string hints() const override {
        if (naming_) {
            return hint_bar({key_hint("Enter", create_only() ? "Create" : "Create and add"), key_hint("Esc", "Cancel")});
        }
        return hint_bar({key_hint("Enter", "Add here"), key_hint("Del", "Remove"), key_hint("3", "Close"),
                         key_hint("Esc", "Back")});
    }

    bool wants_text_input() const override { return naming_; }
    // 3 closes this screen again (it opens it from everywhere else).
    bool captures_key(uint32_t key) const override { return !naming_ && key == '3'; }

    std::vector<KeyTip> screen_keys() const override {
        return {{"Enter", "Add the song here (Liked Songs, a new playlist or one of yours)."},
                {"Del", "Twice: take the song out of Liked Songs / that playlist."},
                {"3 / Esc", "Close."}};
    }

    bool handle_key(uint32_t key) override {
        if (busy_) return true;
        if (naming_) return handle_naming_key(key);
        if (key == '3') {
            ctx_.shell->pop_soon();
            return true;
        }
        if (list_->handle_key(key)) {
            remove_armed_uri_.clear(); // moved to another playlist
            return true;
        }
        // Del twice: take the song out of Liked Songs / that playlist (as in every list).
        if (key == LV_KEY_BACKSPACE || key == LV_KEY_DEL) {
            const ListItem* item = list_->selected_item();
            if (!item || item->kind == ItemKind::NewPlaylist) return true;
            if (remove_armed_uri_ != item->uri) {
                remove_armed_uri_ = item->uri;
                ctx_.shell->toast("Remove this song from \xE2\x80\x9C" + item->title +
                                      "\xE2\x80\x9D?\nPress Del again to remove it.",
                                  true, 2500);
            } else if (item->kind == ItemKind::Liked) {
                set_liked(false);
            } else {
                remove_from(item->uri, item->title);
            }
            return true;
        }
        remove_armed_uri_.clear();
        if (is_enter_key(key)) {
            const ListItem* item = list_->selected_item();
            if (!item) return true;
            if (item->kind == ItemKind::NewPlaylist) {
                start_naming();
            } else if (item->kind == ItemKind::Liked) {
                add_to_liked();
            } else {
                add_to(item->uri, item->title);
            }
            return true;
        }
        return false;
    }

protected:
    void on_relayout(int h, int) override { list_->set_height(h - kHeaderH); }

    void build(lv_obj_t* root) override {
        const Fonts& f = ctx_.fonts;
        header_ = make_label(root, f.tiny, colors::kTextFaint, "", LV_LABEL_LONG_DOT);
        lv_obj_set_width(header_, kWidth - 16);
        set_single_line(header_);
        place_baseline(header_, 8, 11);
        const std::string song =
            create_only() ? std::string("Your Library") : track_.name + "  \xC2\xB7  " + track_.artists;
        lv_label_set_text(header_, song.c_str());

        list_ = std::make_unique<ItemList>(root, f, 0, kHeaderH, kWidth, kContentH - kHeaderH, 29);
        list_->set_message("Loading your playlists\xE2\x80\xA6");

        // Name box for a new playlist (hidden until "New playlist").
        name_box_ = make_box(root, 6, kHeaderH + 10, kWidth - 12, 30);
        lv_obj_set_style_radius(name_box_, 10, 0);
        lv_obj_set_style_bg_opa(name_box_, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(name_box_, lv_color_hex(colors::kElevated), 0);
        lv_obj_set_style_border_width(name_box_, 1, 0);
        lv_obj_set_style_border_color(name_box_, lv_color_hex(colors::kAccent), 0);
        lv_obj_t* icon = make_label(name_box_, f.icon_small, colors::kAccent, view::ICON_PLUS, LV_LABEL_LONG_CLIP);
        lv_obj_align(icon, LV_ALIGN_LEFT_MID, 8, 0);
        name_label_ = make_label(name_box_, f.body_regular, colors::kText, "", LV_LABEL_LONG_CLIP);
        lv_obj_set_width(name_label_, kWidth - 12 - 40);
        lv_obj_align(name_label_, LV_ALIGN_LEFT_MID, 28, 0);
        name_hint_ = make_label(root, f.small, colors::kTextDim,
                                "Type a name for the new playlist.\nThe song goes in once it's created.",
                                LV_LABEL_LONG_WRAP);
        lv_obj_set_width(name_hint_, kWidth - 24);
        lv_obj_set_style_text_align(name_hint_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(name_hint_, LV_ALIGN_TOP_MID, 0, kHeaderH + 52);
        set_hidden(name_box_, true);
        set_hidden(name_hint_, true);

        if (create_only()) {
            lv_label_set_text(name_hint_, "Type a name for the new playlist.");
            start_naming();
            return;
        }
        load();
    }

private:
    // N on Library > Playlists: just make an empty playlist.
    bool create_only() const { return track_.uri.empty(); }

    void load() {
        ctx_.engine.library_playlists(0, 500, guarded(alive_, [this](const spotify::Page& page) {
            std::vector<ListItem> items;
            if (spotify::kind_from_uri(track_.uri) == ItemKind::Track) {
                ListItem liked;
                liked.kind = ItemKind::Liked;
                liked.uri = kLikedUri;
                liked.title = "Liked Songs";
                liked.subtitle = "Your favourites";
                items.push_back(liked);
            }
            ListItem create;
            create.kind = ItemKind::NewPlaylist;
            create.title = "New playlist";
            create.subtitle = "Create one with this song";
            items.push_back(create);
            for (const auto& item : page.items) {
                if (item.kind == ItemKind::Playlist && item.editable) items.push_back(item);
            }
            list_->set_items(std::move(items));
            if (!page.error.empty()) ctx_.shell->toast("Couldn't load playlists: " + page.error, true, 2500);
        }));
    }

    void start_naming() {
        naming_ = true;
        name_.clear();
        set_hidden(list_->root(), true);
        set_hidden(name_box_, false);
        set_hidden(name_hint_, false);
        refresh_name();
        ctx_.shell->refresh_chrome();
    }

    void stop_naming() {
        naming_ = false;
        set_hidden(list_->root(), false);
        set_hidden(name_box_, true);
        set_hidden(name_hint_, true);
        ctx_.shell->refresh_chrome();
    }

    void refresh_name() {
        const std::string shown = name_.empty() ? std::string("|") : name_ + "|";
        lv_label_set_text(name_label_, shown.c_str());
    }

    bool handle_naming_key(uint32_t key) {
        if (key == LV_KEY_ESC) {
            if (create_only()) {
                ctx_.shell->pop_soon();
            } else {
                stop_naming();
            }
            return true;
        }
        if (key == LV_KEY_BACKSPACE) {
            pop_utf8(name_);
            refresh_name();
            return true;
        }
        if (is_enter_key(key)) {
            if (name_.empty()) {
                ctx_.shell->toast("Type a name first");
                return true;
            }
            create_and_add();
            return true;
        }
        if (is_printable_key(key) && name_.size() < kMaxName) {
            append_utf8(name_, key_to_codepoint(key));
            refresh_name();
            return true;
        }
        return true; // stay in the name box
    }

    void create_and_add() {
        busy_ = true;
        const std::string name = name_;
        ctx_.shell->toast("Creating \xE2\x80\x9C" + name + "\xE2\x80\x9D\xE2\x80\xA6", false, 1500);
        ctx_.engine.create_playlist(name, guarded(alive_, [this, name](bool ok, const std::string& uri) {
            if (!ok) {
                busy_ = false;
                ctx_.shell->toast("Couldn't create the playlist", true, 2500);
                return;
            }
            if (create_only()) {
                busy_ = false;
                ctx_.shell->toast("Created \xE2\x80\x9C" + name + "\xE2\x80\x9D", false, 2000);
                ctx_.shell->pop_soon();
                return;
            }
            put_song(uri, name, true);
        }));
    }

    // Checks the playlist first so a song isn't added twice by accident.
    void add_to(const std::string& playlist_uri, const std::string& name) {
        busy_ = true;
        ctx_.engine.playlist_contains(playlist_uri, track_.uri,
                                      guarded(alive_, [this, playlist_uri, name](bool ok, bool contained) {
            if (ok && contained) {
                busy_ = false;
                ctx_.shell->toast("Already in \xE2\x80\x9C" + name +
                                      "\xE2\x80\x9D.\nDel twice removes it from the playlist.",
                                  false, 3000);
                return;
            }
            put_song(playlist_uri, name, false);
        }));
    }

    // Liked Songs: like the song (or, if it already is, offer to unlike it).
    void add_to_liked() {
        busy_ = true;
        ctx_.engine.is_liked(track_.uri, guarded(alive_, [this](bool ok, bool liked) {
            if (ok && liked) {
                busy_ = false;
                ctx_.shell->toast("Already in Liked Songs.\nDel twice removes it.", false, 3000);
                return;
            }
            set_liked(true);
        }));
    }

    void set_liked(bool liked) {
        busy_ = true;
        remove_armed_uri_.clear();
        Shell* shell = ctx_.shell;
        const std::string uri = track_.uri;
        ctx_.engine.set_liked(uri, liked, guarded(alive_, [this, shell, uri](bool ok, bool value) {
            busy_ = false;
            if (!ok) {
                shell->toast("Couldn't update Liked Songs", true, 2500);
                return;
            }
            shell->liked_changed(uri, value);
            shell->toast(value ? "Added to Liked Songs" : "Removed from Liked Songs", false, 2000);
            shell->pop_soon();
        }));
    }

    void remove_from(const std::string& playlist_uri, const std::string& name) {
        busy_ = true;
        remove_armed_uri_.clear();
        Shell* shell = ctx_.shell;
        ctx_.engine.remove_from_playlist(playlist_uri, track_.uri,
                                         guarded(alive_, [this, shell, name](const spotify::HttpResponse& r) {
            busy_ = false;
            if (!r.ok()) {
                shell->toast("Couldn't remove the song", true, 2500);
                return;
            }
            shell->toast("Removed from \xE2\x80\x9C" + name + "\xE2\x80\x9D", false, 2000);
            shell->pop_soon();
        }));
    }

    void put_song(const std::string& playlist_uri, const std::string& name, bool created) {
        Shell* shell = ctx_.shell;
        ctx_.engine.add_to_playlist(playlist_uri, track_.uri,
                                    guarded(alive_, [this, shell, name, created](const spotify::HttpResponse& r) {
            busy_ = false;
            if (!r.ok()) {
                shell->toast(r.status == 403 ? "You can't add songs to that playlist"
                                             : "Couldn't add the song",
                             true, 2500);
                return;
            }
            shell->toast((created ? "Created \xE2\x80\x9C" : "Added to \xE2\x80\x9C") + name + "\xE2\x80\x9D", false,
                         2000);
            shell->pop_soon();
        }));
    }

    spotify::Track track_;
    std::unique_ptr<ItemList> list_;
    lv_obj_t* header_{nullptr};
    lv_obj_t* name_box_{nullptr};
    lv_obj_t* name_label_{nullptr};
    lv_obj_t* name_hint_{nullptr};
    std::string name_;
    bool naming_{false};
    bool busy_{false};
    std::string remove_armed_uri_; // row Del was pressed on once
};

} // namespace

std::unique_ptr<Screen> make_playlist_add_screen(UiContext& ctx, const spotify::Track& track) {
    return std::make_unique<PlaylistAddScreen>(ctx, track);
}

} // namespace player
