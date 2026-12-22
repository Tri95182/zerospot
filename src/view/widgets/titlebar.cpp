/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#include "titlebar.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <ctime>

#include "asset_manager.h"
#include "bindings.h"
#include "device_status.h"
#include "theme.h"
#include "ui_const.h"

namespace view::widgets {
namespace {


const char* wifi_icon(int32_t strength_percent, bool connected) {
    if (!connected || strength_percent < 0) {
        return ICON_WIFI_NONE;
    }
    if (strength_percent < 35) {
        return ICON_WIFI_LOW;
    }
    if (strength_percent < 70) {
        return ICON_WIFI_MEDIUM;
    }
    return ICON_WIFI_HIGH;
}

const char* battery_icon(int32_t capacity_percent, bool charging) {
    if (charging) {
        return ICON_BAT_CHARGING;
    }
    if (capacity_percent >= 95) {
        return ICON_BAT_FULL;
    }
    if (capacity_percent >= 70) {
        return ICON_BAT_HIGH;
    }
    if (capacity_percent >= 35) {
        return ICON_BAT_MEDIUM;
    }
    if (capacity_percent >= 10) {
        return ICON_BAT_LOW;
    }
    return ICON_BAT_EMPTY;
}

void configure_label(lv_obj_t* label,
                     lv_subject_t* dark_mode_subject,
                     const lv_font_t* font,
                     int32_t width) {
    lv_obj_set_width(label, width);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    reactive::bind_theme(label, dark_mode_subject, reactive::ThemeRole::Text);
}

void set_visible(lv_obj_t* obj, bool visible) {
    if (visible) {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
    else {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

} // namespace

TitleBar::TitleBar(lv_obj_t* parent, viewmodel::BaseViewModel& view_model, app::AssetManager& assets)
    : BaseWidgets(parent), view_model_(view_model), assets_(assets) {}

TitleBar::~TitleBar() {
    if (refresh_timer_) {
        lv_timer_delete(refresh_timer_);
        refresh_timer_ = nullptr;
    }
}

void TitleBar::set_badge(const char* text) {
    if (!badge_label_ || !title_label_) return;
    const bool show = text && text[0];
    lv_obj_remove_flag(title_label_, LV_OBJ_FLAG_HIDDEN);
    if (!show) {
        lv_obj_add_flag(badge_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_width(title_label_, 142);
        return;
    }
    // Room up to the Wi-Fi and battery icons (about x = 186).
    constexpr int kLeft = 8;
    constexpr int kRight = 186;
    constexpr int kGap = 6;
    lv_label_set_long_mode(badge_label_, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(badge_label_, LV_SIZE_CONTENT);
    lv_label_set_text(badge_label_, text);
    lv_obj_set_width(title_label_, LV_SIZE_CONTENT);
    lv_obj_update_layout(core_obj_);
    const int badge_w = lv_obj_get_width(badge_label_);
    const int title_w = lv_obj_get_width(title_label_);
    if (kLeft + title_w + kGap + badge_w <= kRight) {
        // "Now Playing  Lossless · 24-bit"
        lv_obj_align_to(badge_label_, title_label_, LV_ALIGN_OUT_RIGHT_MID, kGap, 1);
    } else {
        // Too long for both: the quality alone.
        lv_obj_add_flag(title_label_, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_long_mode(badge_label_, LV_LABEL_LONG_DOT);
        lv_obj_set_width(badge_label_, std::min(badge_w, kRight - kLeft));
        lv_obj_align(badge_label_, LV_ALIGN_LEFT_MID, kLeft, 0);
    }
    lv_obj_remove_flag(badge_label_, LV_OBJ_FLAG_HIDDEN);
}

void TitleBar::build() {
    if (core_obj_) {
        return;
    }

    core_obj_ = lv_obj_create(parent_);
    lv_obj_remove_style_all(core_obj_);
    lv_obj_set_size(core_obj_, LV_PCT(100), kTitleBarHeight);
    lv_obj_align(core_obj_, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_clear_flag(core_obj_, LV_OBJ_FLAG_SCROLLABLE);
    reactive::bind_theme(core_obj_, view_model_.dark_mode_subject(), reactive::ThemeRole::Bar);

    auto* title = lv_label_create(core_obj_);
    lv_label_bind_text(title, view_model_.title_subject(), nullptr);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(title, 142);
    const lv_font_t* title_font = assets_.load_standard_font(14);
    lv_obj_set_style_text_font(title, title_font ? title_font : &lv_font_montserrat_14, 0);
    lv_obj_align(title, LV_ALIGN_LEFT_MID, 8, 0);
    reactive::bind_theme(title, view_model_.dark_mode_subject(), reactive::ThemeRole::Text);
    title_label_ = title;

    badge_label_ = lv_label_create(core_obj_);
    const lv_font_t* badge_font = assets_.load_standard_font(12, app::StandardFontWeight::Regular);
    lv_obj_set_style_text_font(badge_label_, badge_font ? badge_font : &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(badge_label_, lv_color_hex(0x1ed760), 0);
    lv_label_set_text(badge_label_, "");
    lv_obj_add_flag(badge_label_, LV_OBJ_FLAG_HIDDEN);

    auto* status = lv_obj_create(core_obj_);
    lv_obj_remove_style_all(status);
    lv_obj_set_size(status, 160, LV_PCT(100));
    lv_obj_align(status, LV_ALIGN_RIGHT_MID, -5, 0);
    lv_obj_set_flex_flow(status, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(status, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(status, 3, 0);
    lv_obj_clear_flag(status, LV_OBJ_FLAG_SCROLLABLE);

    const lv_font_t* icon_font = assets_.load_font("Phosphor-Fill.ttf", 16);
    if (!icon_font) {
        icon_font = &lv_font_montserrat_14;
    }
    const lv_font_t* status_font =
        assets_.load_standard_font(14, app::StandardFontWeight::Regular);
    if (!status_font) {
        status_font = &lv_font_montserrat_14;
    }
    wifi_label_ = lv_label_create(status);
    configure_label(wifi_label_, view_model_.dark_mode_subject(), icon_font, 18);
    ethernet_label_ = lv_label_create(status);
    configure_label(ethernet_label_, view_model_.dark_mode_subject(), icon_font, 18);
    battery_icon_label_ = lv_label_create(status);
    configure_label(battery_icon_label_, view_model_.dark_mode_subject(), icon_font, 18);
    battery_percent_label_ = lv_label_create(status);
    configure_label(battery_percent_label_, view_model_.dark_mode_subject(), status_font, 40);
    time_label_ = lv_label_create(status);
    configure_label(time_label_, view_model_.dark_mode_subject(), status_font, 42);

    refresh_time();
    refresh_device_status();
    // Once a minute, on the minute (the clock shows hours and minutes).
    refresh_timer_ = lv_timer_create(refresh_timer_cb, ms_to_next_minute(), this);
}

uint32_t TitleBar::ms_to_next_minute() {
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    const long ms_into_minute = (now.tv_sec % 60) * 1000 + now.tv_nsec / 1000000;
    return static_cast<uint32_t>(60000 - ms_into_minute + 50);
}

void TitleBar::refresh_time() {
    const std::time_t now = std::time(nullptr);
    std::tm local_time{};
#if defined(_WIN32)
    localtime_s(&local_time, &now);
#else
    localtime_r(&now, &local_time);
#endif
    std::array<char, 6> text{};
    std::strftime(text.data(), text.size(), "%H:%M", &local_time);
    lv_label_set_text(time_label_, text.data());
}

void TitleBar::refresh_device_status() {
    const auto status = platform::read_device_status();

    lv_label_set_text(wifi_label_, wifi_icon(status.wifi_strength_percent, status.wifi_connected));
    set_visible(wifi_label_, status.wifi_connected);

    lv_label_set_text(ethernet_label_, ICON_ETHERNET);
    set_visible(ethernet_label_, status.ethernet_connected);

    lv_label_set_text(battery_icon_label_,
                      battery_icon(status.battery_percent, status.battery_charging));
    set_visible(battery_icon_label_, status.battery_present);
    set_visible(battery_percent_label_, status.battery_present);
    if (status.battery_present) {
        std::array<char, 6> percent{};
        std::snprintf(percent.data(), percent.size(), "%d%%", std::clamp(status.battery_percent, 0, 100));
        lv_label_set_text(battery_percent_label_, percent.data());
    }
}

void TitleBar::refresh_timer_cb(lv_timer_t* timer) {
    auto* title_bar = static_cast<TitleBar*>(lv_timer_get_user_data(timer));
    if (!title_bar) {
        return;
    }
    title_bar->refresh_time();
    title_bar->refresh_device_status(); // Wi-Fi and battery, also once a minute
    lv_timer_set_period(timer, ms_to_next_minute());
}

} // namespace view::widgets
