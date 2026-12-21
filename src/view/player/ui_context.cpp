/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "ui_context.h"

#include "asset_manager.h"

namespace player {
namespace {

const lv_font_t* standard_or(app::AssetManager& assets,
                             uint32_t size,
                             app::StandardFontWeight weight,
                             const lv_font_t* fallback) {
    const lv_font_t* font = assets.load_standard_font(size, weight);
    return font ? font : fallback;
}

const lv_font_t* icon_or(app::AssetManager& assets, uint32_t size, const lv_font_t* fallback) {
    const lv_font_t* font = assets.load_font("Phosphor-Fill.ttf", size);
    return font ? font : fallback;
}

} // namespace

Fonts Fonts::load(app::AssetManager& assets) {
    using app::StandardFontWeight;
    Fonts fonts;
    fonts.big = standard_or(assets, 22, StandardFontWeight::Bold, &lv_font_montserrat_24);
    fonts.title = standard_or(assets, 18, StandardFontWeight::Bold, &lv_font_montserrat_18);
    fonts.body = standard_or(assets, 14, StandardFontWeight::Bold, &lv_font_montserrat_14);
    fonts.body_regular = standard_or(assets, 14, StandardFontWeight::Regular, &lv_font_montserrat_14);
    fonts.small = standard_or(assets, 12, StandardFontWeight::Regular, &lv_font_montserrat_12);
    fonts.tiny = standard_or(assets, 10, StandardFontWeight::Regular, &lv_font_montserrat_10);
    fonts.icon_small = icon_or(assets, 14, &lv_font_montserrat_14);
    fonts.icon = icon_or(assets, 18, &lv_font_montserrat_18);
    fonts.icon_large = icon_or(assets, 26, &lv_font_montserrat_24);
    fonts.icon_huge = icon_or(assets, 40, &lv_font_montserrat_28);
    return fonts;
}

lv_obj_t* make_box(lv_obj_t* parent, int x, int y, int w, int h) {
    lv_obj_t* box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_size(box, w, h);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
    return box;
}

lv_obj_t* make_label(lv_obj_t* parent,
                     const lv_font_t* font,
                     uint32_t color,
                     const char* text,
                     lv_label_long_mode_t mode) {
    lv_obj_t* label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_label_set_long_mode(label, mode);
    lv_label_set_text(label, text ? text : "");
    return label;
}

void set_single_line(lv_obj_t* label) {
    if (!label) return;
    const lv_font_t* font = lv_obj_get_style_text_font(label, LV_PART_MAIN);
    lv_obj_set_height(label, lv_font_get_line_height(font));
}

void set_hidden(lv_obj_t* obj, bool hidden) {
    if (!obj) return;
    if (hidden) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

int font_ascent(const lv_font_t* font) {
    if (!font) return 0;
    return lv_font_get_line_height(font) - font->base_line;
}

void place_baseline(lv_obj_t* label, int x, int baseline_y) {
    const lv_font_t* font = lv_obj_get_style_text_font(label, LV_PART_MAIN);
    lv_obj_set_pos(label, x, baseline_y - font_ascent(font));
}

uint32_t color_from_text(const std::string& text) {
    // Muted, readable album placeholder colours.
    static const uint32_t palette[] = {0x5038a0, 0x1e3264, 0x8d67ab, 0x27856a, 0xe8115b,
                                       0x148a08, 0xba5d07, 0x509bf5, 0xaf2896, 0x477d95};
    uint32_t hash = 2166136261U;
    for (const unsigned char c : text) {
        hash ^= c;
        hash *= 16777619U;
    }
    return palette[hash % (sizeof(palette) / sizeof(palette[0]))];
}

bool is_up_key(uint32_t key) {
    return key == LV_KEY_UP || key == ';';
}

bool is_down_key(uint32_t key) {
    return key == LV_KEY_DOWN || key == '.';
}

bool is_left_key(uint32_t key) {
    return key == LV_KEY_LEFT || key == ',';
}

bool is_right_key(uint32_t key) {
    return key == LV_KEY_RIGHT || key == '/';
}

bool is_enter_key(uint32_t key) {
    return key == LV_KEY_ENTER || key == '\r' || key == '\n';
}

bool is_printable_key(uint32_t key) {
    return key >= 32 && key != 127 && key < 0x110000 && key != LV_KEY_UP &&
           key != LV_KEY_DOWN && key != LV_KEY_LEFT && key != LV_KEY_RIGHT &&
           key != LV_KEY_ESC && key != LV_KEY_DEL && key != LV_KEY_BACKSPACE &&
           key != LV_KEY_ENTER && key != LV_KEY_NEXT && key != LV_KEY_PREV &&
           key != LV_KEY_HOME && key != LV_KEY_END;
}

// Removes the last UTF-8 code point of text.
void pop_utf8(std::string& text) {
    if (text.empty()) return;
    size_t i = text.size() - 1;
    while (i > 0 && (static_cast<unsigned char>(text[i]) & 0xC0) == 0x80) --i;
    text.erase(i);
}

void append_utf8(std::string& text, uint32_t cp) {
    if (cp < 0x80) {
        text.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        text.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        text.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        text.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        text.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        text.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

// The desktop simulator delivers non-ASCII keys as raw UTF-8 bytes packed in
// the key code (little endian); decode those back into a code point.
uint32_t key_to_codepoint(uint32_t key) {
    if (key < 0x80) return key;
    const uint8_t lead = static_cast<uint8_t>(key & 0xFF);
    if ((lead & 0xE0) == 0xC0) return ((lead & 0x1Fu) << 6) | ((key >> 8) & 0x3F);
    if ((lead & 0xF0) == 0xE0) return ((lead & 0x0Fu) << 12) | (((key >> 8) & 0x3F) << 6) | ((key >> 16) & 0x3F);
    return key;
}

} // namespace player
