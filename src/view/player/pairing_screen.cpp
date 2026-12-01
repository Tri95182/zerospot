/*
 * SPDX-FileCopyrightText: 2026 ZeroTune contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "engine_client.h"
#include "screens.h"
#include "shell.h"
#include "ui_const.h"

#include <cstdio>
#include <ctime>

namespace player {
namespace {

using spotify::EngineState;

constexpr int kQrSize = 104;

// Parses "2026-12-01T05:12:00Z" (or with fractional seconds / offset) to UTC
// epoch seconds. Returns 0 on failure.
time_t parse_rfc3339(const std::string& text) {
    int year = 0, month = 0, day = 0, hour = 0, minute = 0;
    double second = 0;
    if (std::sscanf(text.c_str(), "%d-%d-%dT%d:%d:%lf", &year, &month, &day, &hour, &minute, &second) < 6) {
        return 0;
    }
    std::tm tm{};
    tm.tm_year = year - 1900;
    tm.tm_mon = month - 1;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = minute;
    tm.tm_sec = static_cast<int>(second);
    time_t value = timegm(&tm);
    // Apply a numeric offset if present (e.g. +02:00).
    const size_t t = text.find('T');
    const size_t sign = text.find_first_of("+-", t == std::string::npos ? 0 : t);
    if (sign != std::string::npos) {
        int off_h = 0, off_m = 0;
        if (std::sscanf(text.c_str() + sign + 1, "%d:%d", &off_h, &off_m) >= 1) {
            const int offset = (off_h * 3600 + off_m * 60) * (text[sign] == '-' ? -1 : 1);
            value -= offset;
        }
    }
    return value;
}

class PairingScreen final : public Screen {
public:
    explicit PairingScreen(UiContext& ctx) : Screen(ctx) {}

    std::string title() const override {
        switch (ctx_.engine.state()) {
            case EngineState::NeedsPairing: return "Link Spotify";
            case EngineState::LoggingIn: return "Connecting";
            case EngineState::PlaybackOffline: return "Playback setup";
            case EngineState::PlaybackNeedsConnect: return "Connect Soloist";
            default: return "ZeroTune";
        }
    }

    std::string hints() const override {
        if (ctx_.engine.state() == EngineState::NeedsPairing) {
            return "Needs Spotify Premium  " + key_hint("Esc", "Hold to exit");
        }
        return key_hint("Esc", "Hold to exit");
    }

    bool handle_key(uint32_t) override { return false; }

    void on_status() override {
        const EngineState state = ctx_.engine.state();
        set_hidden(pair_box_, state != EngineState::NeedsPairing);
        set_hidden(wait_box_, state == EngineState::NeedsPairing);

        if (state == EngineState::NeedsPairing) {
            const auto& pairing = ctx_.engine.pairing();
            if (pairing.url != shown_url_) {
                shown_url_ = pairing.url;
#if LV_USE_QRCODE
                if (qr_ && !pairing.url.empty()) {
                    lv_qrcode_update(qr_, pairing.url.data(), static_cast<uint32_t>(pairing.url.size()));
                }
#endif
            }
            lv_label_set_text(code_label_, pairing.code.empty() ? "\xE2\x80\xA6" : pairing.code.c_str());
            expires_at_ = parse_rfc3339(pairing.expires_at);
            on_tick();
            return;
        }

        if (state == EngineState::PlaybackOffline) {
            lv_label_set_text(wait_icon_, view::ICON_WARNING);
            lv_label_set_text(wait_title_, "Starting Spotify Soloist\xE2\x80\xA6");
            lv_label_set_text(wait_detail_,
                              "First time? Add your Soloist API key:\n"
                              "sudo zerotune-soloist set-key");
        } else if (state == EngineState::PlaybackNeedsConnect) {
            lv_label_set_text(wait_icon_, view::ICON_LINK);
            lv_label_set_text(wait_title_, "Pick this Cardputer in Spotify");
            lv_label_set_text(wait_detail_,
                              "Open Spotify on a phone on this Wi-Fi,\n"
                              "tap the devices icon, pick \"Cardputer Zero\".\n"
                              "Only needed once.");
        } else if (state == EngineState::Unreachable) {
            lv_label_set_text(wait_icon_, view::ICON_WARNING);
            lv_label_set_text(wait_title_, "Starting the Spotify engine\xE2\x80\xA6");
            lv_label_set_text(wait_detail_,
                              "If this stays here, check the service:\n"
                              "systemctl status zerotune-engine");
        } else {
            lv_label_set_text(wait_icon_, view::ICON_LINK);
            lv_label_set_text(wait_title_, "Connecting to Spotify\xE2\x80\xA6");
            const std::string& error = ctx_.engine.last_error();
            lv_label_set_text(wait_detail_, error.empty() ? "Signing in with the saved account.\n"
                                                            "Check Wi-Fi if this takes long."
                                                          : error.c_str());
        }
    }

    void on_tick() override {
        if (ctx_.engine.state() != EngineState::NeedsPairing) {
            return;
        }
        if (expires_at_ > 0) {
            const long remaining = static_cast<long>(expires_at_ - std::time(nullptr));
            if (remaining > 0) {
                lv_label_set_text_fmt(expiry_label_, "Code expires in %ld:%02ld", remaining / 60, remaining % 60);
            } else {
                lv_label_set_text(expiry_label_, "Getting a new code\xE2\x80\xA6");
            }
        } else {
            lv_label_set_text(expiry_label_, "");
        }
    }

protected:
    void build(lv_obj_t* root) override {
        const Fonts& f = ctx_.fonts;

        // --- Pairing ----------------------------------------------------------
        pair_box_ = make_box(root, 0, 0, kWidth, kContentH);
        lv_obj_t* qr_frame = make_box(pair_box_, 8, (kContentH - kQrSize - 8) / 2, kQrSize + 8, kQrSize + 8);
        lv_obj_set_style_bg_color(qr_frame, lv_color_hex(0xffffff), 0);
        lv_obj_set_style_bg_opa(qr_frame, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(qr_frame, 6, 0);
#if LV_USE_QRCODE
        qr_ = lv_qrcode_create(qr_frame);
        lv_qrcode_set_size(qr_, kQrSize);
        lv_qrcode_set_dark_color(qr_, lv_color_hex(0x000000));
        lv_qrcode_set_light_color(qr_, lv_color_hex(0xffffff));
        lv_obj_center(qr_);
#else
        lv_obj_t* no_qr = make_label(qr_frame, f.small, 0x000000, "Open the\nlink on\nthe right", LV_LABEL_LONG_WRAP);
        lv_obj_center(no_qr);
#endif
        constexpr int text_x = kQrSize + 8 + 8 + 10;
        constexpr int text_w = kWidth - text_x - 6;
        lv_obj_t* heading = make_label(pair_box_, f.body, colors::kText, "Link your Spotify account");
        lv_obj_set_width(heading, text_w);
        lv_obj_set_pos(heading, text_x, 6);

        lv_obj_t* step = make_label(pair_box_, f.small, colors::kTextDim,
                                    "Scan the code with your phone, or go to", LV_LABEL_LONG_WRAP);
        lv_obj_set_width(step, text_w);
        lv_obj_set_pos(step, text_x, 26);

        lv_obj_t* link = make_label(pair_box_, f.body, colors::kAccent, "spotify.com/pair");
        lv_obj_set_width(link, text_w);
        lv_obj_set_pos(link, text_x, 56);

        lv_obj_t* enter = make_label(pair_box_, f.small, colors::kTextDim, "and enter this code:");
        lv_obj_set_width(enter, text_w);
        lv_obj_set_pos(enter, text_x, 74);

        code_label_ = make_label(pair_box_, f.big, colors::kText, "", LV_LABEL_LONG_CLIP);
        lv_obj_set_width(code_label_, text_w);
        lv_obj_set_style_text_letter_space(code_label_, 1, 0);
        lv_obj_set_pos(code_label_, text_x, 90);

        expiry_label_ = make_label(pair_box_, f.tiny, colors::kTextFaint, "");
        lv_obj_set_width(expiry_label_, text_w);
        lv_obj_set_pos(expiry_label_, text_x, 118);

        // --- Waiting -------------------------------------------------------------
        wait_box_ = make_box(root, 0, 0, kWidth, kContentH);
        // Spinner ring with the state icon in the middle.
        lv_obj_t* spinner = lv_spinner_create(wait_box_);
        lv_obj_set_size(spinner, 44, 44);
        lv_spinner_set_anim_params(spinner, 1400, 240);
        lv_obj_set_style_arc_width(spinner, 3, LV_PART_MAIN);
        lv_obj_set_style_arc_width(spinner, 3, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(spinner, lv_color_hex(colors::kElevated), LV_PART_MAIN);
        lv_obj_set_style_arc_color(spinner, lv_color_hex(colors::kAccent), LV_PART_INDICATOR);
        lv_obj_align(spinner, LV_ALIGN_TOP_MID, 0, 4);
        wait_icon_ = make_label(wait_box_, f.icon, colors::kAccent, view::ICON_LINK, LV_LABEL_LONG_CLIP);
        lv_obj_align_to(wait_icon_, spinner, LV_ALIGN_CENTER, 0, 0);
        wait_title_ = make_label(wait_box_, f.body, colors::kText, "", LV_LABEL_LONG_CLIP);
        lv_obj_set_width(wait_title_, kWidth - 20);
        lv_obj_set_style_text_align(wait_title_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(wait_title_, LV_ALIGN_TOP_MID, 0, 54);
        wait_detail_ = make_label(wait_box_, f.small, colors::kTextDim, "", LV_LABEL_LONG_WRAP);
        lv_obj_set_width(wait_detail_, kWidth - 30);
        lv_obj_set_style_text_align(wait_detail_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(wait_detail_, LV_ALIGN_TOP_MID, 0, 76);

        on_status();
    }

private:
    lv_obj_t* pair_box_{nullptr};
    lv_obj_t* wait_box_{nullptr};
    lv_obj_t* qr_{nullptr};
    lv_obj_t* code_label_{nullptr};
    lv_obj_t* expiry_label_{nullptr};
    lv_obj_t* wait_icon_{nullptr};
    lv_obj_t* wait_title_{nullptr};
    lv_obj_t* wait_detail_{nullptr};
    std::string shown_url_;
    time_t expires_at_{0};
};

} // namespace

std::unique_ptr<Screen> make_pairing_screen(UiContext& ctx) {
    return std::make_unique<PairingScreen>(ctx);
}

} // namespace player
