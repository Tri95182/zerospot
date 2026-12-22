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

#include <algorithm>
#include <random>
#include <vector>

namespace player {
namespace {

using spotify::ItemKind;
using spotify::ListItem;
using spotify::Page;

constexpr int kHeaderH = 20;
constexpr int kMaxPolls = 80; // ~60 s of enumeration for huge playlists

class TrackListScreen final : public Screen {
public:
    TrackListScreen(UiContext& ctx,
                    std::string list_uri,
                    std::string play_uri,
                    std::string name,
                    ItemKind kind,
                    bool editable,
                    std::string focus_uri,
                    std::string focus_title)
        : Screen(ctx),
          list_uri_(std::move(list_uri)),
          play_uri_(std::move(play_uri)),
          name_(std::move(name)),
          kind_(kind),
          editable_(editable),
          focus_uri_(std::move(focus_uri)),
          focus_title_(std::move(focus_title)) {}

    ~TrackListScreen() override {
        if (poll_timer_) lv_timer_delete(poll_timer_);
    }

    std::string title() const override {
        switch (kind_) {
            case ItemKind::Album: return "Album";
            case ItemKind::Artist: return "Artist";
            case ItemKind::Liked: return "Liked Songs";
            case ItemKind::Show: return "Podcast";
            default: return "Playlist";
        }
    }

    std::string hints() const override {
        const bool removable = (kind_ == ItemKind::Playlist && editable_) || kind_ == ItemKind::Liked;
        return hint_bar({song_key_hints(), removable ? key_hint("Del", kind_ == ItemKind::Liked ? "Unsave" : "Remove") : "",
                         key_hint("0", "Go to"), key_hint("R", "Refresh")});
    }

    std::vector<KeyTip> screen_keys() const override {
        return {{"Enter", "Play the song, then the rest of the list (on the one playing: from the start). Play / Shuffle play rows: the whole list."},
                {"Space", "Play the song next (on Play / Shuffle play: the whole list)."},
                {"P", "Add the song to the end of Up Next (on Play / Shuffle play: the whole list)."},
                {"Del", "Twice: remove the song from your playlist / unsave it from Liked Songs."},
                {"0 / 3", "Go to menu / Add To for the selected song."},
                {"R", "Refresh."}};
    }

    // Space plays the selected song next, or the whole list on the Play /
    // Shuffle play rows (not play / pause).
    bool captures_key(uint32_t key) const override {
        if (key != ' ' || !list_) return false;
        const ListItem* item = list_->selected_item();
        return item && (is_song(item) || item->kind == ItemKind::PlayAll || item->kind == ItemKind::Shuffle);
    }

    const ListItem* selected_item() const override { return list_ ? list_->selected_item() : nullptr; }

    const ListItem* selected_song() const override {
        const ListItem* item = list_ ? list_->selected_item() : nullptr;
        return item && (item->kind == ItemKind::Track || item->kind == ItemKind::Episode) ? item : nullptr;
    }

    bool handle_key(uint32_t key) override {
        if (list_->handle_key(key)) {
            remove_armed_ = -1; // moved: Del has to be pressed twice again
            return true;
        }
        // R only does safe things: reload the list.
        if (key == 'r' || key == 'R') {
            remove_armed_ = -1;
            polls_ = 0;
            request();
            ctx_.shell->toast("Refreshing\xE2\x80\xA6", false, 800);
            return true;
        }
        const ListItem* item = list_->selected_item();
        if (!item) return false;
        // Del (Backspace): remove from your playlist / unsave from Liked Songs,
        // after a second press.
        if (key == LV_KEY_BACKSPACE || key == LV_KEY_DEL) {
            remove_key(*item);
            return true;
        }
        remove_armed_ = -1;
        // Enter on the song that is playing: from the start.
        if (is_enter_key(key) && restart_if_playing(ctx_, *item)) return true;
        const bool song = is_song(item);
        // Space: play next. P: add to the queue (on Play / Shuffle play: the whole list).
        if (song && (key == ' ' || key == 'p' || key == 'P')) {
            queue_item(ctx_, *item, key == ' ');
            return true;
        }
        if ((key == ' ' || key == 'p' || key == 'P') &&
            (item->kind == ItemKind::PlayAll || item->kind == ItemKind::Shuffle)) {
            ListItem list;
            list.kind = kind_ == ItemKind::Liked ? ItemKind::Liked : ItemKind::Playlist;
            list.uri = play_uri_;
            list.title = name_;
            queue_item(ctx_, list, key == ' '); // Space: the whole list next
            return true;
        }
        if (is_enter_key(key)) {
            activate(*item);
            return true;
        }
        return false;
    }

    void on_status() override {
        const auto& status = ctx_.engine.status();
        // Soloist plays a list as "track + queued followers", without a
        // context, so mark any song of this list that is playing.
        const bool from_here = status.context_uri == play_uri_ || ctx_.engine.soloist_mode();
        list_->set_playing_uri(status.has_track && from_here ? status.track.uri : std::string());
    }

protected:
    void on_relayout(int h, int) override { list_->set_height(h - kHeaderH); }

    void build(lv_obj_t* root) override {
        const Fonts& f = ctx_.fonts;
        lv_obj_t* header = make_box(root, 0, 0, kWidth, kHeaderH);
        lv_obj_t* icon = make_label(header, f.icon_small,
                                    kind_ == ItemKind::Liked ? colors::kAccent : colors::kTextDim,
                                    icon_for_kind(kind_), LV_LABEL_LONG_CLIP);
        lv_obj_align(icon, LV_ALIGN_LEFT_MID, 10, 0);
        name_label_ = make_label(header, f.body, colors::kText, name_.c_str());
        lv_obj_set_width(name_label_, kWidth - 110);
        set_single_line(name_label_);
        lv_obj_align(name_label_, LV_ALIGN_LEFT_MID, 30, 0);
        count_label_ = make_label(header, f.tiny, colors::kTextDim, "", LV_LABEL_LONG_CLIP);
        lv_obj_set_width(count_label_, 70);
        lv_obj_set_style_text_align(count_label_, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(count_label_, LV_ALIGN_RIGHT_MID, -10, 0);

        list_ = std::make_unique<ItemList>(root, f, 0, kHeaderH, kWidth, kContentH - kHeaderH, 28);
        list_->set_message("Loading songs\xE2\x80\xA6");
        request();
    }

private:
    void request() {
        ctx_.engine.context_tracks(list_uri_, guarded(alive_, [this](const Page& page) { on_page(page); }));
    }

    void schedule_poll() {
        if (++polls_ > kMaxPolls) return;
        if (!poll_timer_) {
            poll_timer_ = lv_timer_create(poll_cb, 700, this);
            lv_timer_set_repeat_count(poll_timer_, 1);
            lv_timer_set_auto_delete(poll_timer_, false);
        } else {
            lv_timer_set_repeat_count(poll_timer_, 1);
            lv_timer_reset(poll_timer_);
            lv_timer_resume(poll_timer_);
        }
    }

    static void poll_cb(lv_timer_t* timer) {
        auto* self = static_cast<TrackListScreen*>(lv_timer_get_user_data(timer));
        if (self) self->request();
    }

    void on_page(const Page& page) {
        if (!page.ok()) {
            list_->set_message(page.error, true);
            lv_label_set_text(count_label_, "");
            return;
        }
        if (!page.ready) {
            list_->set_message("Loading songs\xE2\x80\xA6");
            schedule_poll();
            return;
        }
        std::vector<ListItem> rows;
        rows.reserve(page.items.size() + 2);
        if (!page.items.empty()) {
            ListItem play;
            play.kind = ItemKind::PlayAll;
            play.uri = play_uri_;
            play.title = "Play";
            rows.push_back(play);
            ListItem shuffle;
            shuffle.kind = ItemKind::Shuffle;
            shuffle.uri = play_uri_;
            shuffle.title = "Shuffle play";
            rows.push_back(shuffle);
        }
        rows.insert(rows.end(), page.items.begin(), page.items.end());
        const bool first_fill = list_->empty();
        list_->set_items(std::move(rows), !first_fill);
        if (page.items.empty()) {
            list_->set_message("No songs here");
        } else if (first_fill) {
            list_->set_selected(0);
            // Opened for a song (Go to, A, Q): highlight it.
            int focus = -1;
            for (size_t i = 0; i < page.items.size() && !focus_uri_.empty(); ++i) {
                if (page.items[i].uri == focus_uri_) {
                    focus = static_cast<int>(i);
                    break;
                }
            }
            for (size_t i = 0; i < page.items.size() && focus < 0 && !focus_title_.empty(); ++i) {
                if (page.items[i].title == focus_title_) focus = static_cast<int>(i);
            }
            if (focus >= 0) list_->select_near_top(focus + 2); // after Play / Shuffle play
            focus_uri_.clear();
            focus_title_.clear();
        }
        const int count = page.total > 0 ? page.total : static_cast<int>(page.items.size());
        lv_label_set_text_fmt(count_label_, "%d %s", count, count == 1 ? "song" : "songs");
        on_status();
        // Metadata still streaming in: refresh until every row has a title.
        if (page.cached < page.total) {
            schedule_poll();
        }
    }

    // Del once warns, Del again removes the song from this playlist.
    void remove_key(const ListItem& item) {
        if (kind_ == ItemKind::Liked) {
            unsave_key(item);
            return;
        }
        if (kind_ != ItemKind::Playlist) {
            ctx_.shell->toast("Songs can only be removed from playlists");
            return;
        }
        if (!editable_) {
            ctx_.shell->toast("You can't edit this playlist", true);
            return;
        }
        if (item.kind != ItemKind::Track && item.kind != ItemKind::Episode) return;
        const int row = list_->selected();
        if (remove_armed_ != row) {
            remove_armed_ = row;
            ctx_.shell->toast("Remove \xE2\x80\x9C" + item.title + "\xE2\x80\x9D from this playlist?\nPress Del again to remove it.",
                              true, 2500);
            return;
        }
        remove_armed_ = -1;
        // Position among the songs, as /context/tracks lists them.
        int position = 0;
        for (int i = 0; i < row; ++i) {
            const auto kind = list_->items()[static_cast<size_t>(i)].kind;
            if (kind == ItemKind::Track || kind == ItemKind::Episode) ++position;
        }
        const std::string uri = item.uri;
        const std::string title = item.title;
        ctx_.engine.remove_from_playlist(list_uri_, uri,
                                         guarded(alive_, [this, row, uri, title](const spotify::HttpResponse& r) {
            if (!r.ok()) {
                ctx_.shell->toast(r.status == 409 ? "The playlist changed: refresh and try again"
                                                  : "Couldn't remove " + title,
                                  true, 2500);
                return;
            }
            // Drop the row here; the next load reflects Spotify.
            std::vector<ListItem> rows = list_->items();
            if (row < static_cast<int>(rows.size()) && rows[static_cast<size_t>(row)].uri == uri) {
                rows.erase(rows.begin() + row);
                list_->set_items(std::move(rows), true);
            }
            ctx_.shell->toast("Removed \xE2\x80\x9C" + title + "\xE2\x80\x9D", false, 1500);
        }),
                                         position);
    }

    // Liked Songs: Del once warns, Del again removes the song from Liked Songs.
    void unsave_key(const ListItem& item) {
        if (item.kind != ItemKind::Track && item.kind != ItemKind::Episode) return;
        const int row = list_->selected();
        if (remove_armed_ != row) {
            remove_armed_ = row;
            ctx_.shell->toast("Unsave \xE2\x80\x9C" + item.title + "\xE2\x80\x9D from Liked Songs?\nPress Del again to unsave it.",
                              true, 2500);
            return;
        }
        remove_armed_ = -1;
        const std::string uri = item.uri;
        const std::string title = item.title;
        ctx_.engine.set_liked(uri, false, guarded(alive_, [this, row, uri, title](bool ok, bool) {
            if (!ok) {
                ctx_.shell->toast("Couldn't unsave " + title, true, 2500);
                return;
            }
            std::vector<ListItem> rows = list_->items();
            if (row < static_cast<int>(rows.size()) && rows[static_cast<size_t>(row)].uri == uri) {
                rows.erase(rows.begin() + row);
                list_->set_items(std::move(rows), true);
            }
            ctx_.shell->toast("Removed \xE2\x80\x9C" + title + "\xE2\x80\x9D from Liked Songs", false, 1500);
        }));
    }

    void activate(const ListItem& item) {
        auto& engine = ctx_.engine;
        Shell* shell = ctx_.shell;
        auto report = [shell](const spotify::HttpResponse& response) {
            if (!response.ok()) {
                shell->toast(response.status == 0 ? "Playback engine not connected"
                                                  : "Playback failed (HTTP " + std::to_string(response.status) + ")",
                             true);
            }
        };
        // The songs in list order (without the Play / Shuffle rows).
        std::vector<const ListItem*> songs;
        int selected_index = -1;
        for (const auto& row : list_->items()) {
            if (row.kind != ItemKind::Track && row.kind != ItemKind::Episode) continue;
            if (&row == &item || (selected_index < 0 && row.uri == item.uri)) {
                selected_index = static_cast<int>(songs.size());
            }
            songs.push_back(&row);
        }
        if (item.kind == ItemKind::PlayAll || item.kind == ItemKind::Shuffle) {
            const bool shuffle = item.kind == ItemKind::Shuffle;
            // Start right away with the first (or a random) song; the rest
            // follows from the list.
            int start = -1;
            if (!songs.empty()) {
                static std::mt19937 rng{std::random_device{}()};
                start = shuffle ? static_cast<int>(std::uniform_int_distribution<size_t>(0, songs.size() - 1)(rng)) : 0;
            }
            if (start >= 0 && songs[static_cast<size_t>(start)]->placeholder) start = shuffle ? -1 : start;
            engine.play_list(play_uri_, name_, start >= 0 ? songs[static_cast<size_t>(start)] : nullptr, start,
                             shuffle ? 1 : 0, report);
            shell->toast(shuffle ? "Shuffling " + name_ : "Playing " + name_);
            return;
        }
        if (item.placeholder) {
            shell->toast("Still loading this song");
            return;
        }
        engine.play_list(play_uri_, name_, &item, selected_index, -1, report);
        shell->toast("Playing " + item.title, false, 1200);
    }

    std::string list_uri_;
    std::string play_uri_;
    std::string name_;
    ItemKind kind_;
    bool editable_{false};
    std::string focus_uri_;
    std::string focus_title_;
    int remove_armed_{-1}; // row Del was pressed on once
    std::unique_ptr<ItemList> list_;
    lv_obj_t* name_label_{nullptr};
    lv_obj_t* count_label_{nullptr};
    lv_timer_t* poll_timer_{nullptr};
    int polls_{0};
};

} // namespace

std::unique_ptr<Screen> make_track_list_screen(UiContext& ctx,
                                               std::string list_uri,
                                               std::string play_uri,
                                               std::string title,
                                               ItemKind kind,
                                               bool editable,
                                               std::string focus_uri,
                                               std::string focus_title) {
    return std::make_unique<TrackListScreen>(ctx, std::move(list_uri), std::move(play_uri),
                                             std::move(title), kind, editable, std::move(focus_uri),
                                             std::move(focus_title));
}

} // namespace player
