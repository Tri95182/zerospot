/*
 * SPDX-FileCopyrightText: 2026 ZeroTune contributors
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
                    ItemKind kind)
        : Screen(ctx),
          list_uri_(std::move(list_uri)),
          play_uri_(std::move(play_uri)),
          name_(std::move(name)),
          kind_(kind) {}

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
        return key_hint("Enter", "Play") + "  " + key_hint("Q", "Queue") + "  " +
               key_hint("<>", "Page") + "  " + key_hint("Esc", "Back");
    }

    bool handle_key(uint32_t key) override {
        if (list_->handle_key(key)) return true;
        const ListItem* item = list_->selected_item();
        if (!item) return false;
        if (is_enter_key(key) || key == 'p' || key == 'P') {
            activate(*item);
            return true;
        }
        if (key == 'q' || key == 'Q') {
            queue_item(ctx_, *item);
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
        }
        const int count = page.total > 0 ? page.total : static_cast<int>(page.items.size());
        lv_label_set_text_fmt(count_label_, "%d %s", count, count == 1 ? "song" : "songs");
        on_status();
        // Metadata still streaming in: refresh until every row has a title.
        if (page.cached < page.total) {
            schedule_poll();
        }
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
        // Song URIs in list order (without the Play / Shuffle rows).
        std::vector<std::string> uris;
        size_t selected_index = 0;
        for (const auto& row : list_->items()) {
            if (row.kind != ItemKind::Track && row.kind != ItemKind::Episode) continue;
            if (row.uri == item.uri) selected_index = uris.size();
            uris.push_back(row.uri);
        }
        if (item.kind == ItemKind::PlayAll || item.kind == ItemKind::Shuffle) {
            const bool shuffle = item.kind == ItemKind::Shuffle;
            // Shuffle must be set before play so the context starts on a random track.
            engine.set_shuffle(shuffle);
            if (shuffle && engine.soloist_mode() && kind_ == ItemKind::Liked && !uris.empty()) {
                // Soloist can't play Liked Songs as a context: queue a shuffled run.
                std::vector<std::string> shuffled = uris;
                std::shuffle(shuffled.begin(), shuffled.end(), std::mt19937(std::random_device{}()));
                engine.play_from_list(play_uri_, shuffled, 0, report, name_);
            } else if (shuffle) {
                engine.play(play_uri_, "", report);
            } else {
                engine.play_from_list(play_uri_, uris, 0, report, name_);
            }
            shell->toast(shuffle ? "Shuffling " + name_ : "Playing " + name_);
            return;
        }
        if (item.placeholder) {
            shell->toast("Still loading this song");
            return;
        }
        engine.play_from_list(play_uri_, uris, selected_index, report, name_);
        shell->toast("Playing " + item.title, false, 1200);
    }

    std::string list_uri_;
    std::string play_uri_;
    std::string name_;
    ItemKind kind_;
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
                                               ItemKind kind) {
    return std::make_unique<TrackListScreen>(ctx, std::move(list_uri), std::move(play_uri),
                                             std::move(title), kind);
}

} // namespace player
