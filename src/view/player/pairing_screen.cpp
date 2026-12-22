/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "engine_client.h"
#include "http_client.h"
#include "json.h"
#include "screens.h"
#include "shell.h"
#include "ui_const.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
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

// Talks to zerospot-setup on this device: the phone setup page for the
// Spotify Soloist API key. ZeroSpot runs it only while the key page is open;
// only ZeroSpot itself can open a setup window (loopback, same user).
class SetupLink {
public:
    struct Info {
        bool reachable{false};
        bool open{false};
        bool key_file{false}; // a key was saved from the phone before
        int saved{0};
        int expires_in{0};
        std::string code; // 20-character setup code (also in the QR)
        std::string url;
        std::string address; // "192.168.1.20:8088"
        std::string message;
    };

    explicit SetupLink(int port) : http_("127.0.0.1", static_cast<uint16_t>(port)) { http_.set_timeout_ms(700); }

    Info open() { return parse(http_.post("/local/open")); }
    Info info() { return parse(http_.get("/local/info")); }
    void close() { http_.post("/local/close"); }

private:
    static Info parse(const spotify::HttpResponse& response) {
        Info info;
        if (!response.ok()) return info;
        const auto v = spotify::json::parse(response.body);
        if (!v.is_object()) return info;
        info.reachable = true;
        info.open = v["open"].boolean();
        info.key_file = v["key_file"].boolean();
        info.saved = v["saved"].i32();
        info.expires_in = v["expires_in"].i32();
        info.code = v["code"].str();
        info.url = v["url"].str();
        info.message = v["message"].str();
        const auto& addresses = v["addresses"];
        if (addresses.is_array() && addresses.size() > 0) {
            info.address = addresses[0].str() + ":" + std::to_string(v["port"].i32());
        }
        return info;
    }

    spotify::HttpClient http_;
};

std::string lowercase(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

class PairingScreen final : public Screen {
public:
    explicit PairingScreen(UiContext& ctx) : Screen(ctx), setup_(ctx.setup_port) {}

    ~PairingScreen() override {
        if (window_wanted_) setup_.close();
        if (setup_running_ && ctx_.helpers) ctx_.helpers->close_setup_page();
    }

    std::string title() const override {
        if (mode_ == Mode::Key) return "Soloist API key";
        if (mode_ == Mode::Account) return "Spotify account";
        switch (ctx_.engine.state()) {
            case EngineState::NeedsPairing: return "Link Spotify";
            case EngineState::LoggingIn: return "Connecting";
            case EngineState::PlaybackOffline: return "Playback setup";
            case EngineState::PlaybackNeedsConnect: return "Connect Soloist";
            default: return "ZeroSpot";
        }
    }

    std::string hints() const override {
        if (mode_ == Mode::Pair) {
            return "Needs Spotify Premium  " + key_hint("Esc", "Hold to close");
        }
        if (mode_ == Mode::Account) {
            if (relogin_at_) return key_hint("Esc", "Back");
            return hint_bar({key_hint("Enter", relogin_armed_ ? "Confirm sign out" : "Sign out"),
                             key_hint("K", "Close"), key_hint("Esc", "Back")});
        }
        if (mode_ == Mode::Key) {
            const std::string restart = has_key() ? key_hint("R", "Restart Soloist") : "";
            if (ctx_.shell && ctx_.shell->setup_requested()) {
                return hint_bar({key_hint("Enter", "New code"), restart, key_hint("K", "Close"),
                                 key_hint("Esc", "Back")});
            }
            return hint_bar({key_hint("Enter", "New code"), restart, key_hint("Esc", "Hold to close")});
        }
        if (ctx_.engine.soloist_mode() && ctx_.engine.state() != EngineState::Unreachable) {
            return hint_bar({key_hint("K", "Pair"), key_hint("Esc", "Hold to close")});
        }
        return key_hint("Esc", "Hold to close");
    }

    bool handle_key(uint32_t key) override {
        const bool k = key == 'k' || key == 'K';
        const bool requested = ctx_.shell && ctx_.shell->setup_requested();
        // Opened from K's Settings menu: Esc goes back to the menu,
        // K closes both.
        if (k && requested && (mode_ == Mode::Key || mode_ == Mode::Account)) {
            relogin_armed_ = false;
            ctx_.shell->close_setup(true);
            return true;
        }
        if (mode_ == Mode::Account) {
            if (is_enter_key(key) && !relogin_at_) {
                if (!relogin_armed_) {
                    relogin_armed_ = true; // ask once more: this signs the library out
                } else if (ctx_.shell) {
                    relogin_armed_ = false;
                    // The engine stops, forgets its saved login and starts again.
                    if (ctx_.helpers) {
                        ctx_.helpers->sign_out_engine();
                        ctx_.engine.watch_engine(30000); // see the sign-in page come back
                        relogin_at_ = std::time(nullptr);
                    } else {
                        ctx_.shell->toast("Not signed out: ZeroSpot doesn't run the engine here", true, 2500);
                    }
                }
                render_account();
                if (ctx_.shell) ctx_.shell->refresh_chrome();
                return true;
            }
            if (key == LV_KEY_ESC && requested) {
                relogin_armed_ = false;
                ctx_.shell->close_setup();
                return true;
            }
            return false;
        }
        if (mode_ == Mode::Key) {
            if (is_enter_key(key)) {
                locked_ = false;
                setup_.close(); // the service keeps an open window's code
                start_window(); // a fresh setup code and QR code
                return true;
            }
            // R: restart Soloist with the key already saved.
            if ((key == 'r' || key == 'R') && has_key() && ctx_.shell) {
                restart_soloist(true);
                return true;
            }
            if (key == LV_KEY_ESC && ctx_.shell && ctx_.shell->setup_requested()) {
                ctx_.shell->close_setup();
                return true;
            }
            return false;
        }
        if (k && ctx_.engine.soloist_mode() && mode_ == Mode::Wait && ctx_.shell) {
            ctx_.shell->open_setup();
            return true;
        }
        return false;
    }

    void on_status() override {
        update_mode();
        const EngineState state = ctx_.engine.state();
        if (mode_ == Mode::Key) {
            render_key();
            return;
        }
        if (mode_ == Mode::Account) {
            render_account();
            return;
        }
        set_hidden(spinner_, false);
        lv_obj_set_style_text_color(wait_detail_, lv_color_hex(colors::kTextDim), 0);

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

        const HelperStatus helpers = helper_status();
        if (state == EngineState::PlaybackOffline && helpers.soloist_downloading) {
            lv_label_set_text(wait_icon_, view::ICON_LINK);
            lv_label_set_text(wait_title_, "Downloading Spotify Soloist\xE2\x80\xA6");
            lv_label_set_text(wait_detail_, "Spotify's player, about 50 MB, once.\n"
                                            "It needs Wi-Fi and takes a minute or two.");
        } else if (state == EngineState::PlaybackOffline && !helpers.soloist_problem.empty()) {
            lv_label_set_text(wait_icon_, view::ICON_WARNING);
            lv_label_set_text(wait_title_, "Spotify Soloist can't start");
            lv_obj_set_style_text_color(wait_detail_, lv_color_hex(colors::kError), 0);
            lv_label_set_text(wait_detail_, (helpers.soloist_problem + "\nCheck Wi-Fi, then press K and R to retry.").c_str());
        } else if (state == EngineState::PlaybackOffline) {
            lv_label_set_text(wait_icon_, view::ICON_LINK);
            lv_label_set_text(wait_title_, "Starting Spotify Soloist\xE2\x80\xA6");
            lv_label_set_text(wait_detail_, saved_at_ ? "API key saved. This takes a few seconds."
                                                      : "This takes a few seconds.");
        } else if (state == EngineState::PlaybackNeedsConnect && login_error_.find("API key") != std::string::npos) {
            // Soloist tried to sign in (you picked it on the phone) and
            // Spotify refused its API key: no phone tap can fix that.
            lv_label_set_text(wait_icon_, view::ICON_WARNING);
            lv_label_set_text(wait_title_, "Spotify rejected the API key");
            lv_obj_set_style_text_color(wait_detail_, lv_color_hex(colors::kError), 0);
            lv_label_set_text(wait_detail_,
                              "Make a new Soloist API key at\n"
                              "developer.spotify.com/dashboard/soloist,\n"
                              "then press K to enter it here.");
        } else if (state == EngineState::PlaybackNeedsConnect) {
            lv_label_set_text(wait_icon_, view::ICON_LINK);
            lv_label_set_text(wait_title_, "Pick this Cardputer in Spotify");
            if (!login_error_.empty()) {
                lv_obj_set_style_text_color(wait_detail_, lv_color_hex(colors::kError), 0);
                lv_label_set_text(wait_detail_, ("Last try failed: " + login_error_ +
                                                 "\nPick \"Cardputer Zero\" again, or press K.").c_str());
            } else {
                lv_label_set_text(wait_detail_,
                                  "Open Spotify on a phone on this Wi-Fi,\n"
                                  "tap the devices icon, pick \"Cardputer Zero\".\n"
                                  "Press K to pair a new API key.");
            }
        } else if (state == EngineState::Unreachable) {
            lv_label_set_text(wait_icon_, view::ICON_WARNING);
            lv_label_set_text(wait_title_, "Starting the Spotify engine\xE2\x80\xA6");
            lv_label_set_text(wait_detail_, !helpers.engine_problem.empty()
                                                ? helpers.engine_problem.c_str()
                                                : "If this stays here, close ZeroSpot\n(hold Esc) and open it again.");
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
        const Mode before = mode_;
        update_mode();
        if (mode_ != before) {
            on_status();
            return;
        }
        if (mode_ == Mode::Key) {
            tick_key();
            return;
        }
        if (mode_ == Mode::Account) {
            tick_account();
            return;
        }
        if (mode_ != Mode::Pair) {
            // Soloist's last sign-in error (its launcher writes it down).
            const uint64_t now = spotify::monotonic_ms();
            if (now - login_error_checked_ms_ >= 2000) {
                login_error_checked_ms_ = now;
                const std::string error =
                    ctx_.engine.state() == EngineState::PlaybackNeedsConnect ? read_login_error() : std::string();
                if (error != login_error_) {
                    login_error_ = error;
                    on_status();
                }
            }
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

private:
    HelperStatus helper_status() const { return ctx_.helpers ? ctx_.helpers->helper_status() : HelperStatus{}; }
    bool has_key() const { return ctx_.helpers ? ctx_.helpers->helper_status().has_key : info_.key_file; }

    // Soloist's last failed sign-in (ZeroSpot reads Soloist's output).
    std::string read_login_error() const {
        if (ctx_.helpers) return ctx_.helpers->helper_status().login_error;
        const char* path = std::getenv("ZEROSPOT_SOLOIST_LOGIN_ERROR"); // tests
        if (!path || !*path) return {};
        std::ifstream in(path);
        std::string line;
        if (!in || !std::getline(in, line)) return {};
        if (line.size() > 120) line.resize(120);
        return line;
    }

    std::string login_error_;
    uint64_t login_error_checked_ms_{0};

protected:
    void on_relayout(int, int extra) override {
        for (lv_obj_t* box : {pair_box_, key_box_, wait_box_}) {
            if (box) lv_obj_set_y(box, extra / 2);
        }
    }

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

        // --- Soloist API key from a phone --------------------------------------
        key_box_ = make_box(root, 0, 0, kWidth, kContentH);
        lv_obj_t* key_frame = make_box(key_box_, 8, (kContentH - kQrSize - 8) / 2, kQrSize + 8, kQrSize + 8);
        lv_obj_set_style_bg_color(key_frame, lv_color_hex(0xffffff), 0);
        lv_obj_set_style_bg_opa(key_frame, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(key_frame, 6, 0);
#if LV_USE_QRCODE
        key_qr_ = lv_qrcode_create(key_frame);
        lv_qrcode_set_size(key_qr_, kQrSize);
        lv_qrcode_set_dark_color(key_qr_, lv_color_hex(0x000000));
        lv_qrcode_set_light_color(key_qr_, lv_color_hex(0xffffff));
        lv_obj_center(key_qr_);
#endif
        key_qr_cover_ = make_label(key_frame, f.icon_huge, colors::kTextFaint, view::ICON_WARNING, LV_LABEL_LONG_CLIP);
        lv_obj_center(key_qr_cover_);

        key_heading_ = make_label(key_box_, f.body, colors::kText, "", LV_LABEL_LONG_DOT);
        lv_obj_set_width(key_heading_, text_w);
        set_single_line(key_heading_);
        lv_obj_set_pos(key_heading_, text_x, 6);

        key_step_ = make_label(key_box_, f.small, colors::kTextDim, "", LV_LABEL_LONG_WRAP);
        lv_obj_set_width(key_step_, text_w);
        lv_obj_set_pos(key_step_, text_x, 26);

        key_address_ = make_label(key_box_, f.body, colors::kAccent, "", LV_LABEL_LONG_DOT);
        lv_obj_set_width(key_address_, text_w);
        set_single_line(key_address_);
        lv_obj_set_pos(key_address_, text_x, 56);

        key_pin_caption_ = make_label(key_box_, f.small, colors::kTextDim, "CODE", LV_LABEL_LONG_DOT);
        lv_obj_set_width(key_pin_caption_, text_w);
        set_single_line(key_pin_caption_);
        lv_obj_set_pos(key_pin_caption_, text_x, 72);

        // Two lines of two 5-character groups.
        key_pin_ = make_label(key_box_, f.body, colors::kText, "", LV_LABEL_LONG_CLIP);
        lv_obj_set_width(key_pin_, text_w);
        lv_obj_set_style_text_letter_space(key_pin_, 1, 0);
        lv_obj_set_style_text_line_space(key_pin_, -1, 0);
        lv_obj_set_pos(key_pin_, text_x, 86);

        key_status_ = make_label(key_box_, f.tiny, colors::kTextFaint, "", LV_LABEL_LONG_DOT);
        lv_obj_set_width(key_status_, text_w);
        set_single_line(key_status_);
        lv_obj_set_pos(key_status_, text_x, 121);

        // --- Waiting -------------------------------------------------------------
        wait_box_ = make_box(root, 0, 0, kWidth, kContentH);
        // Spinner ring with the state icon in the middle.
        lv_obj_t* spinner = lv_spinner_create(wait_box_);
        spinner_ = spinner;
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
    enum class Mode { None, Pair, Key, Account, Wait };

    // Soloist keeps failing to start or Spotify rejected the key.
    bool key_rejected() const {
        const spotify::SoloistState* soloist = ctx_.engine.soloist_state();
        if (!soloist) return false;
        const std::string error = lowercase(soloist->last_error);
        return error.find("api key") != std::string::npos || error.find("login failed") != std::string::npos;
    }

    Mode wanted_mode() {
        const EngineState state = ctx_.engine.state();
        if (state == EngineState::NeedsPairing) return Mode::Pair;
        const time_t now = std::time(nullptr);
        const bool requested = ctx_.shell && ctx_.shell->setup_requested();
        if (state == EngineState::PlaybackOffline) {
            if (!offline_since_) offline_since_ = now;
        } else {
            offline_since_ = 0;
        }
        // While signing out, keep the account page until the engine drops the
        // login; then the sign-in QR (Pair) takes over.
        if (requested) return ctx_.shell->setup_account_page() || relogin_at_ ? Mode::Account : Mode::Key;
        if (!ctx_.engine.soloist_mode()) return Mode::Wait;
        // Give Soloist time to start with a key that was just saved.
        if (saved_at_ && now - saved_at_ < 25) return Mode::Wait;
        if (ctx_.helpers && state == EngineState::PlaybackOffline) {
            const HelperStatus helpers = ctx_.helpers->helper_status();
            if (helpers.soloist_downloading || !helpers.soloist_problem.empty()) return Mode::Wait;
            if (!helpers.has_key) return Mode::Key; // nothing to wait for
        }
        if (state == EngineState::PlaybackOffline && now - offline_since_ >= 8) return Mode::Key;
        if (state == EngineState::PlaybackNeedsConnect && key_rejected()) return Mode::Key;
        return Mode::Wait;
    }

    void update_mode() {
        const Mode mode = wanted_mode();
        if (mode == mode_) return;
        const Mode old = mode_;
        mode_ = mode;
        if (old == Mode::Key && window_wanted_) {
            setup_.close();
            window_wanted_ = false;
        }
        if (old == Mode::Key && setup_running_ && ctx_.helpers) {
            ctx_.helpers->close_setup_page(); // the phone page only runs while this is open
            setup_running_ = false;
        }
        set_hidden(pair_box_, mode_ != Mode::Pair);
        set_hidden(key_box_, mode_ != Mode::Key);
        set_hidden(wait_box_, mode_ != Mode::Wait && mode_ != Mode::Account);
        set_hidden(spinner_, mode_ == Mode::Account && !relogin_at_);
        if (mode_ == Mode::Key) {
            locked_ = false;
            if (ctx_.helpers && !setup_running_) {
                ctx_.helpers->open_setup_page();
                setup_running_ = true;
            }
            start_window();
        }
        if (ctx_.shell) ctx_.shell->refresh_chrome();
    }

    void start_window() {
        info_ = setup_.open();
        window_wanted_ = true;
        if (info_.reachable && saved_seen_ < 0) saved_seen_ = info_.saved;
        key_expires_at_ = std::time(nullptr) + info_.expires_in;
        next_poll_ = std::time(nullptr) + 2;
        render_key();
    }

    // Soloist reads the key only when it starts: start it again after a
    // phone save, or when R asks (asked = true).
    void restart_soloist(bool asked) {
        if (!ctx_.shell) return;
        if (ctx_.helpers) {
            ctx_.helpers->restart_soloist();
        } else if (asked) {
            ctx_.shell->toast("Couldn't restart Soloist here", true, 3000);
            return;
        }
        saved_at_ = std::time(nullptr); // give Soloist time to start
        ctx_.shell->toast("Starting Spotify Soloist\xE2\x80\xA6", false, 3000);
        ctx_.shell->close_setup();
        on_status();
    }

    void tick_key() {
        const time_t now = std::time(nullptr);
        if (now >= next_poll_) {
            next_poll_ = now + 2;
            const SetupLink::Info info = setup_.info();
            if (!info.reachable) {
                info_ = info;
            } else if (!info_.reachable && !info.open && !locked_) {
                start_window(); // the setup page just started: open a window
                return;
            } else {
                if (saved_seen_ < 0) saved_seen_ = info.saved;
                if (info.saved > saved_seen_) {
                    saved_seen_ = info.saved;
                    window_wanted_ = false;
                    info_.key_file = true;
                    restart_soloist(false);
                    return;
                }
                if (!info.open && !locked_) {
                    if (info.message.find("Too many") != std::string::npos) {
                        locked_ = true;
                        info_ = info;
                    } else {
                        start_window(); // timed out: fresh code, keep going
                        return;
                    }
                } else if (info.open) {
                    info_ = info;
                    key_expires_at_ = now + info.expires_in;
                }
            }
            render_key();
            return;
        }
        render_status();
    }

    void render_key() {
        if (!key_box_) return;
        const bool rejected = key_rejected();
        lv_label_set_text(key_heading_, rejected           ? "Spotify rejected the key"
                                        : info_.key_file   ? "Change your Soloist key"
                                                           : "Add your Soloist API key");
        lv_obj_set_style_text_color(key_heading_, lv_color_hex(rejected ? colors::kError : colors::kText), 0);

        const bool usable = info_.reachable && info_.open && !locked_ && !info_.url.empty();
        set_hidden(key_qr_cover_, usable);
#if LV_USE_QRCODE
        set_hidden(key_qr_, !usable);
        if (usable && info_.url != shown_key_url_) {
            shown_key_url_ = info_.url;
            lv_qrcode_update(key_qr_, info_.url.data(), static_cast<uint32_t>(info_.url.size()));
        }
#endif
        set_hidden(key_pin_caption_, !usable);
        if (!info_.reachable) {
            lv_label_set_text(key_step_, "Starting the setup page\xE2\x80\xA6");
            lv_label_set_text(key_address_, "");
            lv_label_set_text(key_pin_, "");
        } else if (locked_) {
            lv_label_set_text(key_step_, "Too many wrong codes, so setup closed.");
            lv_label_set_text(key_address_, "Press Enter for a new code");
            lv_label_set_text(key_pin_, "");
        } else if (info_.address.empty()) {
            lv_label_set_text(key_step_, "Connect the Cardputer to Wi-Fi first.");
            lv_label_set_text(key_address_, "");
            lv_label_set_text(key_pin_, "");
        } else {
            lv_label_set_text(key_step_, "Scan with a phone on this Wi-Fi, or open this and type the code:");
            lv_label_set_text(key_address_, info_.address.c_str());
            std::string code = info_.code;
            if (code.size() == 20) {
                code = code.substr(0, 5) + " " + code.substr(5, 5) + "\n" + code.substr(10, 5) + " " + code.substr(15, 5);
            }
            lv_label_set_text(key_pin_, code.c_str());
        }
        render_status();
    }

    // The account page reuses the waiting panel: icon, title, detail.
    void render_account() {
        if (!wait_box_) return;
        set_hidden(spinner_, !relogin_at_);
        if (relogin_at_) {
            lv_label_set_text(wait_icon_, view::ICON_LINK);
            lv_label_set_text(wait_title_, "Signing out\xE2\x80\xA6");
            lv_label_set_text(wait_detail_, "The sign-in QR code appears in a moment.");
            return;
        }
        const std::string& user = ctx_.engine.status().username;
        const std::string title = user.empty() ? std::string("Spotify account") : "Signed in as " + user;
        lv_label_set_text(wait_icon_, view::ICON_LINK);
        lv_label_set_text(wait_title_, title.c_str());
        lv_label_set_text(wait_detail_, relogin_armed_
                                            ? "Press Enter again to sign out.\nThen scan the QR code to sign in."
                                            : "Sign out to sign in again or use another\naccount. You'll scan a new QR code.");
        lv_obj_set_style_text_color(wait_detail_, lv_color_hex(relogin_armed_ ? colors::kError : colors::kTextDim), 0);
    }

    void tick_account() {
        if (!relogin_at_) return;
        const EngineState state = ctx_.engine.state();
        if (state != EngineState::Ready) {
            // The engine let go of the login: hand over to the sign-in QR.
            relogin_at_ = 0;
            lv_obj_set_style_text_color(wait_detail_, lv_color_hex(colors::kTextDim), 0);
            if (ctx_.shell) ctx_.shell->close_setup(true); // and K's menu: the sign-in QR is next
            return;
        }
        if (std::time(nullptr) - relogin_at_ > 30) {
            relogin_at_ = 0;
            if (ctx_.shell) ctx_.shell->toast("Sign-out didn't happen. Update ZeroSpot and try again.", true, 3000);
            render_account();
            if (ctx_.shell) ctx_.shell->refresh_chrome();
        }
    }

    void render_status() {
        if (!key_status_) return;
        if (!info_.reachable || locked_ || !info_.open) {
            lv_label_set_text(key_status_, "");
            return;
        }
        const long remaining = std::max<long>(0, static_cast<long>(key_expires_at_ - std::time(nullptr)));
        lv_label_set_text_fmt(key_status_, "Code works for %ld:%02ld", remaining / 60, remaining % 60);
    }

    SetupLink setup_;
    SetupLink::Info info_;
    Mode mode_{Mode::None}; // None until the first update shows a panel
    bool window_wanted_{false};
    bool setup_running_{false}; // we asked the helpers to run the phone page
    bool relogin_armed_{false};
    time_t relogin_at_{0};
    lv_obj_t* spinner_{nullptr};
    bool locked_{false};
    int saved_seen_{-1};
    time_t saved_at_{0};
    time_t offline_since_{0};
    time_t next_poll_{0};
    time_t key_expires_at_{0};
    std::string shown_key_url_;

    lv_obj_t* key_box_{nullptr};
    lv_obj_t* key_qr_{nullptr};
    lv_obj_t* key_qr_cover_{nullptr};
    lv_obj_t* key_heading_{nullptr};
    lv_obj_t* key_step_{nullptr};
    lv_obj_t* key_address_{nullptr};
    lv_obj_t* key_pin_caption_{nullptr};
    lv_obj_t* key_pin_{nullptr};
    lv_obj_t* key_status_{nullptr};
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
