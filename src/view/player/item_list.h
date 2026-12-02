/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "models.h"
#include "ui_context.h"

#include <functional>
#include <string>
#include <vector>

namespace player {

// Keyboard-driven, virtualised list: only the visible rows exist as LVGL
// objects and are re-bound when the selection scrolls, so very long
// playlists stay cheap on the CM0.
class ItemList {
public:
    ItemList(lv_obj_t* parent, const Fonts& fonts, int x, int y, int w, int h, int row_h = 29);

    void set_items(std::vector<spotify::ListItem> items, bool keep_selection = false);
    const std::vector<spotify::ListItem>& items() const { return items_; }
    bool empty() const { return items_.empty(); }
    lv_obj_t* root() const { return root_; }
    // Rebuild the rows for a new height (key bar shown or hidden).
    void set_height(int h);

    // Message shown when the list is empty (loading, error, no results).
    void set_message(const std::string& text, bool error = false);

    // Handles up/down navigation keys; returns true if consumed.
    bool handle_key(uint32_t key);

    int selected() const { return selected_; }
    const spotify::ListItem* selected_item() const;
    void set_selected(int index);
    // Select index and scroll so it is the second visible row.
    void select_near_top(int index);

    // Marks the row whose URI is playing (green title + speaker icon).
    void set_playing_uri(const std::string& uri);

    void set_focused(bool focused);
    bool focused() const { return focused_; }

    std::function<void(int)> on_selection_changed;

private:
    struct Row {
        lv_obj_t* box{nullptr};
        lv_obj_t* icon{nullptr};
        lv_obj_t* title{nullptr};
        lv_obj_t* subtitle{nullptr};
        lv_obj_t* right{nullptr};
    };

    void refresh();
    void bind_row(Row& row, int index);
    void build_rows();

    const Fonts& fonts_;
    lv_obj_t* root_{nullptr};
    lv_obj_t* message_{nullptr};
    lv_obj_t* scrollbar_{nullptr};
    std::vector<Row> rows_;
    std::vector<spotify::ListItem> items_;
    std::string playing_uri_;
    int height_{0};
    int width_{0};
    int row_h_{29};
    int selected_{0};
    int top_{0};
    bool focused_{true};
};

const char* icon_for_kind(spotify::ItemKind kind);

} // namespace player
