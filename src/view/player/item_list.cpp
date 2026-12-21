/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "item_list.h"

#include "ui_const.h"

#include <algorithm>

namespace player {

using spotify::ItemKind;
using spotify::ListItem;

const char* icon_for_kind(ItemKind kind) {
    switch (kind) {
        case ItemKind::Track: return view::ICON_MUSIC_NOTE;
        case ItemKind::Episode: return view::ICON_MUSIC_NOTES;
        case ItemKind::Album: return view::ICON_DISC;
        case ItemKind::Artist: return view::ICON_USER;
        case ItemKind::Playlist: return view::ICON_PLAYLIST;
        case ItemKind::Show: return view::ICON_BOOKS;
        case ItemKind::Liked: return view::ICON_HEART;
        case ItemKind::PlayAll: return view::ICON_PLAY;
        case ItemKind::Shuffle: return view::ICON_SHUFFLE;
        case ItemKind::NewPlaylist: return view::ICON_PLUS;
    }
    return view::ICON_MUSIC_NOTE;
}

ItemList::ItemList(lv_obj_t* parent, const Fonts& fonts, int x, int y, int w, int h, int row_h)
    : fonts_(fonts), height_(h), width_(w), row_h_(row_h) {
    root_ = make_box(parent, x, y, w, h);
    build_rows();

    scrollbar_ = make_box(root_, w - 3, 0, 2, 10);
    lv_obj_set_style_bg_color(scrollbar_, lv_color_hex(colors::kTextFaint), 0);
    lv_obj_set_style_bg_opa(scrollbar_, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(scrollbar_, 1, 0);

    message_ = make_label(root_, fonts_.body_regular, colors::kTextDim, "", LV_LABEL_LONG_WRAP);
    lv_obj_set_width(message_, w - 32);
    lv_obj_set_style_text_align(message_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(message_, LV_ALIGN_CENTER, 0, 0);

    refresh();
}

// Rows fill the height; leftover pixels are spread above and below.
void ItemList::build_rows() {
    for (auto& row : rows_) {
        if (row.box) lv_obj_delete(row.box);
    }
    rows_.clear();
    const int w = width_;
    const int visible = std::max(1, height_ / row_h_);
    const int pad_top = (height_ - visible * row_h_) / 2;
    rows_.resize(static_cast<size_t>(visible));
    for (int i = 0; i < visible; ++i) {
        Row& row = rows_[static_cast<size_t>(i)];
        row.box = make_box(root_, 4, pad_top + i * row_h_, w - 10, row_h_ - 1);
        lv_obj_set_style_radius(row.box, 5, 0);
        lv_obj_set_style_bg_color(row.box, lv_color_hex(colors::kSelected), 0);
        lv_obj_set_style_bg_opa(row.box, LV_OPA_TRANSP, 0);

        row.icon = make_label(row.box, fonts_.icon, colors::kTextDim, "", LV_LABEL_LONG_CLIP);
        lv_obj_set_width(row.icon, 20);
        lv_obj_set_style_text_align(row.icon, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(row.icon, LV_ALIGN_LEFT_MID, 3, 0);

        row.right = make_label(row.box, fonts_.small, colors::kTextFaint, "", LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(row.right, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_width(row.right, 40);
        lv_obj_align(row.right, LV_ALIGN_RIGHT_MID, -4, 0);

        // Labels overflow the row box vertically (tall CJK line boxes); the
        // glyphs themselves stay inside, so let the row clip nothing.
        lv_obj_add_flag(row.box, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
        row.title = make_label(row.box, fonts_.body, colors::kText);
        lv_obj_set_width(row.title, w - 10 - 28 - 46);
        set_single_line(row.title);

        row.subtitle = make_label(row.box, fonts_.small, colors::kTextDim);
        lv_obj_set_width(row.subtitle, w - 10 - 28 - 46);
        set_single_line(row.subtitle);
        place_baseline(row.subtitle, 28, row_h_ - 4);
    }
    // Keep the scrollbar and message above the rows.
    if (scrollbar_) lv_obj_move_foreground(scrollbar_);
    if (message_) lv_obj_move_foreground(message_);
}

void ItemList::set_height(int h) {
    if (h == height_) return;
    height_ = h;
    lv_obj_set_height(root_, h);
    build_rows();
    if (message_) lv_obj_align(message_, LV_ALIGN_CENTER, 0, 0);
    refresh();
}

void ItemList::set_items(std::vector<ListItem> items, bool keep_selection) {
    std::string previous_uri;
    if (keep_selection && selected_ >= 0 && selected_ < static_cast<int>(items_.size())) {
        previous_uri = items_[static_cast<size_t>(selected_)].uri;
    }
    const int previous_index = selected_;
    items_ = std::move(items);
    if (keep_selection) {
        int index = std::min(previous_index, static_cast<int>(items_.size()) - 1);
        if (!previous_uri.empty()) {
            for (size_t i = 0; i < items_.size(); ++i) {
                if (items_[i].uri == previous_uri) {
                    index = static_cast<int>(i);
                    break;
                }
            }
        }
        selected_ = std::max(0, index);
    } else {
        selected_ = 0;
        top_ = 0;
    }
    if (!items_.empty()) {
        lv_label_set_text(message_, "");
    }
    refresh();
}

void ItemList::set_message(const std::string& text, bool error) {
    lv_label_set_text(message_, text.c_str());
    lv_obj_set_style_text_color(message_, lv_color_hex(error ? colors::kError : colors::kTextDim), 0);
    refresh();
}

const ListItem* ItemList::selected_item() const {
    if (selected_ < 0 || selected_ >= static_cast<int>(items_.size())) {
        return nullptr;
    }
    return &items_[static_cast<size_t>(selected_)];
}

void ItemList::select_near_top(int index) {
    if (items_.empty()) return;
    selected_ = std::clamp(index, 0, static_cast<int>(items_.size()) - 1);
    top_ = std::max(0, selected_ - 1); // one row of context above
    refresh();
    if (on_selection_changed) on_selection_changed(selected_);
}

void ItemList::set_selected(int index) {
    if (items_.empty()) {
        selected_ = 0;
        return;
    }
    const int clamped = std::clamp(index, 0, static_cast<int>(items_.size()) - 1);
    if (clamped == selected_) {
        refresh();
        return;
    }
    selected_ = clamped;
    refresh();
    if (on_selection_changed) on_selection_changed(selected_);
}

void ItemList::set_playing_uri(const std::string& uri) {
    if (uri == playing_uri_) return;
    playing_uri_ = uri;
    refresh();
}

void ItemList::set_focused(bool focused) {
    focused_ = focused;
    refresh();
}

bool ItemList::handle_key(uint32_t key) {
    if (items_.empty()) return false;
    const int count = static_cast<int>(items_.size());
    const int page = static_cast<int>(rows_.size());
    if (is_up_key(key)) {
        if (selected_ == 0) return false; // let the owner move focus upwards
        set_selected(selected_ - 1);
        return true;
    }
    if (is_down_key(key)) {
        // Wrap to the top at the end of the list.
        set_selected(selected_ + 1 >= count ? 0 : selected_ + 1);
        return true;
    }
    // Tab (LV_KEY_NEXT) is reserved for switching sections; '<' / '>'
    // page through long lists.
    if (key == '<') {
        set_selected(selected_ - page);
        return true;
    }
    if (key == '>') {
        set_selected(selected_ + page);
        return true;
    }
    if (key == LV_KEY_END) {
        set_selected(count - 1);
        return true;
    }
    if (key == LV_KEY_HOME) {
        set_selected(0);
        return true;
    }
    return false;
}

void ItemList::refresh() {
    const int count = static_cast<int>(items_.size());
    const int visible = static_cast<int>(rows_.size());
    if (selected_ < top_) top_ = selected_;
    if (selected_ >= top_ + visible) top_ = selected_ - visible + 1;
    top_ = std::clamp(top_, 0, std::max(0, count - visible));

    for (int i = 0; i < visible; ++i) {
        bind_row(rows_[static_cast<size_t>(i)], top_ + i);
    }

    set_hidden(message_, count > 0);
    if (count > visible) {
        const int track_h = height_;
        const int thumb_h = std::max(10, track_h * visible / count);
        const int thumb_y = (track_h - thumb_h) * top_ / std::max(1, count - visible);
        lv_obj_set_height(scrollbar_, thumb_h);
        lv_obj_set_y(scrollbar_, thumb_y);
        set_hidden(scrollbar_, false);
    } else {
        set_hidden(scrollbar_, true);
    }
}

void ItemList::bind_row(Row& row, int index) {
    if (index < 0 || index >= static_cast<int>(items_.size())) {
        set_hidden(row.box, true);
        return;
    }
    set_hidden(row.box, false);
    const ListItem& item = items_[static_cast<size_t>(index)];
    const bool selected = focused_ && index == selected_;
    const bool playing = !playing_uri_.empty() && item.uri == playing_uri_;

    lv_obj_set_style_bg_opa(row.box, selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);

    const char* icon = playing ? view::ICON_SPEAKER_HIGH : icon_for_kind(item.kind);
    lv_label_set_text(row.icon, icon);
    uint32_t icon_color = colors::kTextDim;
    if (playing || item.kind == ItemKind::Liked || item.kind == ItemKind::PlayAll ||
        item.kind == ItemKind::Shuffle || item.kind == ItemKind::NewPlaylist) {
        icon_color = colors::kAccent;
    }
    lv_obj_set_style_text_color(row.icon, lv_color_hex(icon_color), 0);

    lv_label_set_long_mode(row.title, selected ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
    lv_label_set_text(row.title, item.title.c_str());
    lv_obj_set_style_text_color(
        row.title,
        lv_color_hex(playing ? colors::kAccent : item.placeholder ? colors::kTextFaint : colors::kText),
        0);

    const bool has_subtitle = !item.subtitle.empty();
    lv_label_set_text(row.subtitle, item.subtitle.c_str());
    set_hidden(row.subtitle, !has_subtitle);
    // Two-line rows: title baseline in the upper half; single-line rows
    // centre the title's cap height in the row.
    place_baseline(row.title, 28, has_subtitle ? row_h_ / 2 - 1 : row_h_ / 2 + 5);

    if (item.duration_ms > 0) {
        lv_label_set_text(row.right, spotify::format_duration(item.duration_ms).c_str());
    } else {
        lv_label_set_text(row.right, "");
    }
}

} // namespace player
