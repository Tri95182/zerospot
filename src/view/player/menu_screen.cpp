/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

// A short menu of choices (Go to: album / artist / playlist; Settings:
// API key / account). Up/down pick, Enter runs, Esc (or the key that opened
// it) closes. Choices that don't apply are left out by the caller.

#include "screens.h"
#include "shell.h"
#include "ui_const.h"

#include <cctype>

namespace player {
namespace {

constexpr int kRowH = 34;
constexpr int kTop = 6;

class MenuScreen final : public Screen {
public:
    MenuScreen(UiContext& ctx, std::string title, std::vector<MenuItem> items, uint32_t close_key)
        : Screen(ctx), title_(std::move(title)), items_(std::move(items)), close_key_(close_key) {}

    std::string title() const override { return title_; }

    std::string hints() const override {
        const char k[2] = {static_cast<char>(std::toupper(static_cast<int>(close_key_))), '\0'};
        return hint_bar({key_hint("Enter", "Open"), key_hint(LV_SYMBOL_UP LV_SYMBOL_DOWN, "Pick"),
                         close_key_ ? key_hint(k, "Close") : "", key_hint("Esc", "Back")});
    }

    std::vector<KeyTip> screen_keys() const override {
        return {{"Enter", "Open the selected row (or press the letter next to it)."},
                {"\xE2\x96\xB2 \xE2\x96\xBC", "Pick a row."},
                {"Esc", "Back."}};
    }

    bool captures_key(uint32_t key) const override {
        if (close_key_ && is_close_key(key)) return true;
        for (const MenuItem& item : items_) {
            if (item.shortcut && (key == item.shortcut ||
                                  key == static_cast<uint32_t>(std::toupper(static_cast<int>(item.shortcut))))) {
                return true;
            }
        }
        return false;
    }

    bool handle_key(uint32_t key) override {
        if (close_key_ && is_close_key(key)) {
            ctx_.shell->pop_soon();
            return true;
        }
        if (is_up_key(key) || is_down_key(key)) {
            const int n = static_cast<int>(items_.size());
            selected_ = (selected_ + (is_up_key(key) ? n - 1 : 1)) % n;
            render();
            return true;
        }
        if (is_enter_key(key) && !items_.empty()) {
            const MenuItem& item = items_[static_cast<size_t>(selected_)];
            if (item.keep_menu) {
                if (item.action) item.action();
            } else {
                ctx_.shell->pop_then(item.action); // close the menu, then go
            }
            return true;
        }
        // A choice's own shortcut letter/digit (shown at the right of its row).
        for (const MenuItem& item : items_) {
            if (item.shortcut && (key == item.shortcut ||
                                  key == static_cast<uint32_t>(std::toupper(static_cast<int>(item.shortcut))))) {
                if (item.keep_menu) {
                    if (item.action) item.action();
                } else {
                    ctx_.shell->pop_then(item.action);
                }
                return true;
            }
        }
        return false;
    }

    void on_show() override { render(); }

protected:
    void build(lv_obj_t* root) override {
        const Fonts& f = ctx_.fonts;
        // Scrolls when there are more rows than fit (a song with many artists).
        list_ = make_box(root, 0, 0, kWidth, LV_PCT(100));
        lv_obj_add_flag(list_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(list_, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(list_, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_style_pad_bottom(list_, kTop, 0);
        for (size_t i = 0; i < items_.size(); ++i) {
            Row row;
            row.box = make_box(list_, 6, kTop + static_cast<int>(i) * (kRowH + 4), kWidth - 12, kRowH);
            lv_obj_remove_flag(row.box, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_style_radius(row.box, 6, 0);
            lv_obj_set_style_bg_opa(row.box, LV_OPA_COVER, 0);
            row.title = make_label(row.box, f.body, colors::kText, items_[i].title.c_str(), LV_LABEL_LONG_DOT);
            lv_obj_set_width(row.title, kWidth - 60);
            set_single_line(row.title);
            lv_obj_set_pos(row.title, 10, 1);
            row.subtitle = make_label(row.box, f.small, colors::kTextDim, items_[i].subtitle.c_str(), LV_LABEL_LONG_DOT);
            lv_obj_set_width(row.subtitle, kWidth - 60);
            set_single_line(row.subtitle);
            lv_obj_set_pos(row.subtitle, 10, 18);
            if (items_[i].shortcut || !items_[i].key_label.empty()) {
                const char k[2] = {static_cast<char>(std::toupper(static_cast<int>(items_[i].shortcut))), '\0'};
                lv_obj_t* key = make_label(row.box, f.small, colors::kAccent,
                                           items_[i].key_label.empty() ? k : items_[i].key_label.c_str());
                lv_obj_align(key, LV_ALIGN_RIGHT_MID, -10, 0);
            }
            rows_.push_back(row);
        }
        render();
    }

private:
    struct Row {
        lv_obj_t* box{nullptr};
        lv_obj_t* title{nullptr};
        lv_obj_t* subtitle{nullptr};
    };

    bool is_close_key(uint32_t key) const {
        return key == close_key_ || key == static_cast<uint32_t>(std::toupper(static_cast<int>(close_key_)));
    }

    void render() {
        for (size_t i = 0; i < rows_.size(); ++i) {
            const bool on = static_cast<int>(i) == selected_;
            lv_obj_set_style_bg_color(rows_[i].box, lv_color_hex(on ? colors::kSelected : colors::kElevated), 0);
            lv_obj_set_style_border_width(rows_[i].box, on ? 1 : 0, 0);
            lv_obj_set_style_border_color(rows_[i].box, lv_color_hex(colors::kAccent), 0);
        }
        if (list_ && selected_ < static_cast<int>(rows_.size())) {
            // Coordinates must be laid out before scrolling to a row.
            lv_obj_update_layout(list_);
            lv_obj_scroll_to_view(rows_[static_cast<size_t>(selected_)].box, LV_ANIM_OFF);
        }
    }

    std::string title_;
    std::vector<MenuItem> items_;
    uint32_t close_key_;
    int selected_{0};
    lv_obj_t* list_{nullptr};
    std::vector<Row> rows_;
};

} // namespace

std::unique_ptr<Screen> make_menu_screen(UiContext& ctx, std::string title, std::vector<MenuItem> items,
                                         uint32_t close_key) {
    return std::make_unique<MenuScreen>(ctx, std::move(title), std::move(items), close_key);
}

} // namespace player
