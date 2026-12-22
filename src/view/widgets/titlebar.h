/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "base_widget.h"
#include "base_viewmodel.h"

namespace app {
class AssetManager;
}

namespace view::widgets {

class TitleBar : public BaseWidgets {
public:
    TitleBar(lv_obj_t* parent, viewmodel::BaseViewModel& view_model, app::AssetManager& assets);
    ~TitleBar() override;

    void build() override;
    // A small green note after the title (Now Playing: the stream's quality).
    // Empty hides it.
    void set_badge(const char* text);

private:
    void refresh_time();
    void refresh_device_status();
    static void refresh_timer_cb(lv_timer_t* timer);
    static uint32_t ms_to_next_minute();

    viewmodel::BaseViewModel& view_model_;
    app::AssetManager& assets_;
    lv_obj_t* time_label_{nullptr};
    lv_obj_t* wifi_label_{nullptr};
    lv_obj_t* ethernet_label_{nullptr};
    lv_obj_t* battery_icon_label_{nullptr};
    lv_obj_t* battery_percent_label_{nullptr};
    lv_timer_t* refresh_timer_{nullptr};
    lv_obj_t* title_label_{nullptr};
    lv_obj_t* badge_label_{nullptr};
};

} // namespace view::widgets
