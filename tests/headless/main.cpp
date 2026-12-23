// SPDX-FileCopyrightText: 2026 ZeroSpot contributors
// SPDX-License-Identifier: MIT
//
// Headless driver for the ZeroSpot UI: off-screen display, scripted keys,
// PNG frames. See CMakeLists.txt in this directory.

#include "art_cache.h"
#include "asset_manager.h"
#include "base_viewmodel.h"
#include "engine_client.h"
#include "http_client.h"
#include "json.h"
#include "lyrics.h"
#include "soloist_client.h"
#include "linux_input.h"
#include "sha256.h"
#include "shell.h"
#include "theme.h"
#include "ui_context.h"

#include "lvgl.h"

#include <png.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr int kW = 320;
constexpr int kH = 170;
std::vector<uint32_t> framebuffer(kW * kH);
std::vector<uint8_t> draw_buffer(kW * kH * 4);
int frames_flushed = 0;

uint32_t tick_cb() {
    return static_cast<uint32_t>(spotify::monotonic_ms());
}

void flush_cb(lv_display_t* display, const lv_area_t* area, uint8_t* px_map) {
    const int w = lv_area_get_width(area);
    for (int y = area->y1; y <= area->y2; ++y) {
        std::memcpy(&framebuffer[static_cast<size_t>(y * kW + area->x1)],
                    px_map + static_cast<size_t>((y - area->y1) * w * 4), static_cast<size_t>(w * 4));
    }
    ++frames_flushed;
    lv_display_flush_ready(display);
}

bool write_png(const std::string& path, int scale) {
    FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) return false;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop info = png_create_info_struct(png);
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        std::fclose(file);
        return false;
    }
    png_init_io(png, file);
    png_set_IHDR(png, info, kW * scale, kH * scale, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    std::vector<uint8_t> row(static_cast<size_t>(kW * scale * 3));
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
            const uint32_t px = framebuffer[static_cast<size_t>(y * kW + x)];
            for (int s = 0; s < scale; ++s) {
                uint8_t* out = &row[static_cast<size_t>((x * scale + s) * 3)];
                out[0] = static_cast<uint8_t>((px >> 16) & 0xFF);
                out[1] = static_cast<uint8_t>((px >> 8) & 0xFF);
                out[2] = static_cast<uint8_t>(px & 0xFF);
            }
        }
        for (int s = 0; s < scale; ++s) png_write_row(png, row.data());
    }
    png_write_end(png, nullptr);
    png_destroy_write_struct(&png, &info);
    std::fclose(file);
    return true;
}

// Scripted keypad: feeds keys through a real LVGL keypad indev with the
// template's key router attached, so routing behaves like on the device.
std::deque<std::pair<uint32_t, bool>> pending_keys;
uint32_t last_key = 0;

void keypad_read_cb(lv_indev_t*, lv_indev_data_t* data) {
    if (!pending_keys.empty()) {
        auto [key, pressed] = pending_keys.front();
        pending_keys.pop_front();
        last_key = key;
        data->key = key;
        data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        data->continue_reading = !pending_keys.empty();
        return;
    }
    data->key = last_key;
    data->state = LV_INDEV_STATE_RELEASED;
}

lv_indev_t* keypad = nullptr;

void run_for(int ms) {
    const uint64_t end = spotify::monotonic_ms() + static_cast<uint64_t>(ms);
    while (spotify::monotonic_ms() < end) {
        lv_timer_handler();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

void press(uint32_t key, int hold_ms = 0) {
    pending_keys.emplace_back(key, true);
    lv_indev_read(keypad);
    if (hold_ms > 0) run_for(hold_ms);
    pending_keys.emplace_back(key, false);
    lv_indev_read(keypad);
    run_for(60);
}

void type(const std::string& text) {
    for (const char c : text) press(static_cast<uint32_t>(static_cast<unsigned char>(c)));
}

std::string out_dir = "frames";
int shot_index = 0;
void shot(const std::string& name) {
    run_for(250);
    char file[256];
    std::snprintf(file, sizeof(file), "%s/%02d_%s.png", out_dir.c_str(), ++shot_index, name.c_str());
    write_png(file, 2);
    std::printf("  frame %s\n", file);
}

class FakeHelpers final : public player::HelperControl {
public:
    player::HelperStatus status;
    player::HelperStatus helper_status() const override { return status; }
    void restart_soloist() override {
        status.has_key = true;
        std::printf("helpers: restart Soloist\n");
    }
    void sign_out_engine() override { std::printf("helpers: sign the engine out\n"); }
    void open_setup_page() override { std::printf("helpers: start the phone setup page\n"); }
    void close_setup_page() override { std::printf("helpers: stop the phone setup page\n"); }
    void set_volume_normalization(const std::string& level) override {
        std::printf("helpers: volume levelling %s\n", level.c_str());
    }
    void set_autoplay(const std::string& mode) override { std::printf("helpers: autoplay %s\n", mode.c_str()); }
    std::string soloist_version() const override { return "Soloist 2.1.1.4"; }
};

void mock_post(int port, const char* path, const char* body) {
    spotify::HttpClient http("127.0.0.1", static_cast<uint16_t>(port));
    http.post(path, body);
}

} // namespace

int main(int argc, char** argv) {
    int port = 3999;
    int soloist_port = 0;
    std::string scenario = "tour";
    int setup_port = 8088;
    int queue_port = 0;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--port") && i + 1 < argc) port = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--out") && i + 1 < argc) out_dir = argv[++i];
        else if (!std::strcmp(argv[i], "--scenario") && i + 1 < argc) scenario = argv[++i];
        else if (!std::strcmp(argv[i], "--soloist-port") && i + 1 < argc) soloist_port = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--setup-port") && i + 1 < argc) setup_port = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--queue-port") && i + 1 < argc) queue_port = std::atoi(argv[++i]);
    }
    std::filesystem::create_directories(out_dir);

    lv_init();
    lv_tick_set_cb(tick_cb);
    lv_display_t* display = lv_display_create(kW, kH);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(display, draw_buffer.data(), nullptr, static_cast<uint32_t>(draw_buffer.size()),
                           LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(display, flush_cb);

    keypad = lv_indev_create();
    lv_indev_set_type(keypad, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(keypad, keypad_read_cb);
    lv_indev_set_mode(keypad, LV_INDEV_MODE_EVENT);
    platform::attach_key_router(keypad);

    app::AssetManager assets;
    viewmodel::BaseViewModel view_model;
    view_model.set_dark_mode(true);
    auto* standard_font = assets.load_standard_font(14);
    view::apply_lvgl_theme(display, true, standard_font ? standard_font : LV_FONT_DEFAULT);
    std::printf("device fonts: %s\n", standard_font ? "Noto Sans CJK (FreeType)" : "Montserrat fallback");

    spotify::EngineClient engine("127.0.0.1", static_cast<uint16_t>(port));
    spotify::SoloistClient soloist("127.0.0.1", static_cast<uint16_t>(soloist_port));
    // No queue service unless --queue-port (port 1 answers nothing).
    engine.set_queue_port(static_cast<uint16_t>(queue_port ? queue_port : 1));
    if (soloist_port) {
        engine.use_soloist(&soloist);
        soloist.start();
    }
    engine.start();
    spotify::ArtCache art(out_dir + "/art");
    player::UiContext context{engine, art, assets, view_model, player::Fonts::load(assets)};
    // Covers only with ZEROSPOT_HEADLESS_ART=1 (store screenshots: the art
    // cache under --out is seeded, nothing is downloaded).
    context.album_art = std::getenv("ZEROSPOT_HEADLESS_ART") != nullptr;
    if (context.album_art) art.start();
    context.setup_port = setup_port;
    // The app's helpers (engine, Soloist, setup page) are started by the
    // test scripts here; this records what the screens ask of them.
    FakeHelpers fake_helpers;
    fake_helpers.status.has_key = scenario != "setup";
    context.helpers = &fake_helpers;
    context.gh0st = std::getenv("ZEROSPOT_HEADLESS_GH0ST") != nullptr;
    context.close_hint = [] { std::printf("gh0st link: close-hint\n"); };
    // Key-bar preference goes to the output dir, not the real ~/.config.
    ::setenv("XDG_CONFIG_HOME", (out_dir + "/config").c_str(), 1);
    // Lyrics from the mock LRCLIB in mock_engine.py (made-up lyrics).
    ::setenv("ZEROSPOT_LYRICS_URL", ("http://127.0.0.1:" + std::to_string(port)).c_str(), 1);
    std::filesystem::remove_all(out_dir + "/lyrics");
    spotify::LyricsService lyrics(out_dir + "/lyrics");
    lyrics.start();
    context.lyrics = &lyrics;
    player::Shell shell(context);
    shell.build();

    struct Router {
        static bool on_key(uint32_t key, const char*, bool long_pressed, void* user) {
            return static_cast<player::Shell*>(user)->handle_key(key, long_pressed);
        }
        static void on_release(uint32_t key, const char*, void* user) {
            static_cast<player::Shell*>(user)->handle_key_release(key);
        }
    };
    platform::set_global_key_listener(Router::on_key, &shell);
    platform::set_key_release_listener(Router::on_release, &shell);

    bool quit = false;
    lv_subject_add_observer(view_model.quit_requested_subject(),
                            [](lv_observer_t* observer, lv_subject_t* subject) {
                                *static_cast<bool*>(lv_observer_get_user_data(observer)) =
                                    lv_subject_get_int(subject) != 0;
                            },
                            &quit);

    const uint64_t started = spotify::monotonic_ms();
    std::printf("scenario: %s\n", scenario.c_str());

    if (scenario == "soloist") {
        mock_post(port, "/mock/approve", "{}");
        run_for(1500);
        shot("soloist_needs_connect");
        mock_post(port, "/mock/soloist", "{\"logged_in\": true}");
        run_for(1500);
        shot("soloist_library");
        // N on Playlists: make a new playlist.
        press('n');
        run_for(300);
        for (const char c : std::string("Gym")) press(static_cast<uint32_t>(c));
        shot("library_new_playlist_name");
        press(LV_KEY_ENTER);
        run_for(1500);
        shot("library_new_playlist_created");
        // H: keys & tips.
        press('h');
        run_for(400);
        shot("help_page");
        for (int i = 0; i < 6; ++i) press(LV_KEY_DOWN);
        run_for(600);
        shot("help_page_scrolled");
        press('h');
        run_for(300);
        press(LV_KEY_DOWN); press(LV_KEY_DOWN); press(LV_KEY_DOWN);
        press(LV_KEY_ENTER);
        run_for(1800);
        for (int i = 0; i < 4; ++i) press(LV_KEY_DOWN);
        press(LV_KEY_ENTER);
        run_for(1200);
        shot("soloist_track_list_playing");
        // Enter on the song that's playing pauses it, Enter again resumes.
        press(LV_KEY_ENTER);
        run_for(500);
        std::printf("enter on playing song: paused=%s\n", engine.status().paused ? "yes" : "no");
        shot("track_list_enter_pauses");
        press(LV_KEY_ENTER);
        run_for(500);
        std::printf("enter again: paused=%s\n", engine.status().paused ? "yes" : "no");
        // Del once warns, Del again removes (Road Trip is the user's playlist).
        press(LV_KEY_DOWN);
        press(LV_KEY_BACKSPACE);
        run_for(300);
        shot("track_list_remove_warning");
        press(LV_KEY_BACKSPACE);
        run_for(800);
        shot("track_list_removed");
        // 3 on a list adds the selected song (not the playing one).
        press('3');
        run_for(1000);
        shot("track_list_3_add_selected");
        press('3');
        run_for(300);
        // Go to (0): the selected song's album (A), its artist (menu row 2);
        // nothing starts playing.
        const std::string playing_before = engine.status().track.uri;
        press('0');
        press('a');
        run_for(1500);
        shot("album_from_song");
        press(LV_KEY_ESC);
        press('0');
        press(LV_KEY_DOWN);
        press(LV_KEY_ENTER);
        run_for(1500);
        shot("artist_from_song");
        std::printf("go to kept playing the same song: %s\n",
                    engine.status().track.uri == playing_before ? "yes" : "no");
        press(LV_KEY_ESC);
        run_for(300);
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(2200);
        shot("soloist_now_playing");
        // A / Go to artist on Now Playing: Soloist gave no URIs -> looked up.
        press('a');
        run_for(1800);
        shot("now_playing_a_album");
        press(LV_KEY_ESC);
        press('0');
        press(LV_KEY_DOWN);
        press(LV_KEY_ENTER);
        run_for(1800);
        shot("now_playing_goto_artist");
        press(LV_KEY_ESC);
        run_for(300);
        // Q: the playlist the song plays from (also Go to > Playlist).
        press('q');
        run_for(1500);
        shot("now_playing_goto_playlist");
        press(LV_KEY_ESC);
        run_for(300);
        // 1 opens Up Next and closes it again; 2 does the same for Your Library.
        press('1');
        run_for(800);
        shot("key_1_up_next");
        press('1');
        run_for(300);
        std::printf("1 again closes Up Next: %s\n", shell.title_text().c_str());
        press('2');
        run_for(800);
        shot("key_2_library");
        press('2');
        run_for(300);
        std::printf("2 again closes Library: %s\n", shell.title_text().c_str());
        press('l');
        run_for(1500);
        shot("lyrics_synced");
        run_for(4200);
        shot("lyrics_synced_later");
        press(LV_KEY_UP);
        press(LV_KEY_UP);
        run_for(300);
        shot("lyrics_scrolled_by_hand");
        press(LV_KEY_RIGHT);
        press(LV_KEY_RIGHT);
        press(LV_KEY_RIGHT);
        run_for(400);
        shot("lyrics_seek_forward");
        press('l'); // L closes Lyrics again
        run_for(300);
        // 3: Add To (Liked Songs on top; then again -> "Already in Liked Songs").
        press('3');
        run_for(1200);
        shot("playlist_add_list");
        press(LV_KEY_ENTER); // Liked Songs, on top
        run_for(900);
        shot("playlist_added_toast");
        press('3');
        run_for(1200);
        press(LV_KEY_ENTER); // Liked Songs again
        run_for(900);
        shot("playlist_already_in");
        press(LV_KEY_BACKSPACE); // Del twice removes it
        run_for(300);
        shot("playlist_remove_ask");
        press(LV_KEY_BACKSPACE);
        run_for(900);
        shot("playlist_removed_toast");
        press('3');
        run_for(1200);
        // New playlist with a name (second row).
        press(LV_KEY_DOWN);
        press(LV_KEY_ENTER);
        for (const char c : std::string("Road Mix")) press(static_cast<uint32_t>(c));
        run_for(300);
        shot("playlist_new_name");
        press(LV_KEY_ENTER);
        run_for(1200);
        shot("playlist_created_toast");
        // I: full-screen cover; I closes it.
        press('o');
        run_for(400);
        shot("cover_full_screen");
        press('o');
        run_for(400);
        shot("cover_closed");
        run_for(400);
        press(' ');
        run_for(800);
        shot("soloist_paused");
        press(' ');
        press('7'); // play on, so there is a played song
        run_for(1200);
        // Tab opens Search; Tab again closes it.
        press(LV_KEY_NEXT);
        run_for(300);
        shot("tab_search");
        press(platform::kKeyHelp); // Fn + H opens the help from anywhere
        run_for(300);
        shot("fn_h_help");
        press(platform::kKeyHelp); // and closes it
        run_for(300);
        shot("fn_h_closed");
        press(LV_KEY_NEXT); // Tab closes Search (1 would type in the box)
        std::printf("Tab again closes Search: %s\n", shell.title_text().c_str());
        press('s'); // S opens Search too (Gh0st OS keeps Tab)
        run_for(300);
        std::printf("S opens: %s\n", shell.title_text().c_str());
        press(LV_KEY_NEXT);
        run_for(300);
        press('1');
        run_for(1200);
        shot("soloist_queue");
        // Played songs sit above the current one: scroll up to see them.
        press(LV_KEY_UP);
        run_for(300);
        shot("queue_history");
        press(LV_KEY_DOWN);
        press(LV_KEY_DOWN); // the next song
        {
            const auto& up = engine.queue_state().upcoming;
            const auto* st = engine.soloist_state();
            std::string removed, after;
            if (engine.queue_driving() && up.size() > 1) {
                removed = up[0].item.title;
                after = up[1].item.title;
            } else if (st && st->upcoming.size() > 1) {
                removed = st->upcoming[0].title;
                after = st->upcoming[1].title;
            }
            press(LV_KEY_BACKSPACE); // Del twice takes it out of Up Next
            run_for(300);
            shot("queue_remove_ask");
            press(LV_KEY_BACKSPACE);
            run_for(800);
            shot("queue_removed_toast");
            // It's out of Up Next: 7 (next) lands on the one after.
            press('7');
            run_for(1500);
            std::printf("queue: removed %s, now playing %s (expected %s)\n", removed.c_str(),
                        engine.status().track.name.c_str(), after.c_str());
        }
        run_for(800);
        press(LV_KEY_DOWN);
        press(' '); // Space: play this one next
        run_for(800);
        shot("queue_next_toast");
        press(LV_KEY_DOWN);
        press('p'); // P: to the end of Up Next
        run_for(800);
        shot("queue_to_end_toast");
        std::printf("Up Next after Space / P: next=%s, playing=%s\n",
                    engine.queue_state().upcoming.empty() ? "" : engine.queue_state().upcoming[0].item.title.c_str(),
                    engine.status().paused ? "paused" : "playing");
        shell.switch_tab(player::Tab::Library);
        press(LV_KEY_HOME);
        press(LV_KEY_ENTER); // Liked Songs: open the list
        run_for(1500);
        shot("soloist_liked_list");
        // Liked Songs: Del warns, Del again unsaves.
        press(LV_KEY_DOWN); press(LV_KEY_DOWN);
        press(LV_KEY_BACKSPACE);
        run_for(300);
        shot("liked_unsave_warning");
        press(LV_KEY_BACKSPACE);
        run_for(800);
        shot("liked_unsaved");
        press(LV_KEY_UP); press(LV_KEY_UP);
        // Number buttons work outside Now Playing...
        press('6');
        run_for(500);
        shot("digits_pause_from_list");
        press('4');
        run_for(300);
        shot("digits_shuffle_from_list");
        press('6');
        // ...but type digits on the Search screen.
        shell.switch_tab(player::Tab::Search); // 0 is "album" now
        run_for(300);
        press('4');
        press('5');
        run_for(300);
        shot("digits_typed_in_search");
        press(LV_KEY_BACKSPACE);
        press(LV_KEY_BACKSPACE);
        press(LV_KEY_DOWN); // out of the search box
        run_for(300);
        shell.switch_tab(player::Tab::Library); // K pairs from the Library page
        run_for(300);
        shot("library_k_pair");
        press('k'); // 1st K: Soloist API key page
        run_for(1200);
        shot("soloist_key_setup");
        press(LV_KEY_ENTER); // new code
        run_for(600);
        shot("soloist_key_setup_new_code");
        press('k'); // 2nd K: Spotify account page
        run_for(600);
        shot("soloist_k_account_page");
        press('k'); // 3rd K: closed, back on Library
        run_for(600);
        shot("soloist_key_setup_closed");
        press(platform::kKeyToggleHints); // Ctrl + H hides the key bar
        run_for(300);
        shot("key_bar_hidden");
        shell.switch_tab(player::Tab::Library);
        run_for(300);
        shot("key_bar_hidden_library");
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(600);
        shot("key_bar_hidden_now_playing");
        press('l');
        run_for(1200);
        shot("key_bar_hidden_lyrics");
        press('l');
        run_for(300);
        press(platform::kKeyToggleHints);
        run_for(300);
        // Pair menu from Library: K, K to the account page, sign out (Enter twice).
        shell.switch_tab(player::Tab::Library);
        press('k');
        run_for(600);
        press('k');
        run_for(400);
        shot("soloist_account");
        press(LV_KEY_ENTER);
        run_for(300);
        shot("soloist_account_confirm");
        press(LV_KEY_ENTER);
        run_for(500);
        shot("soloist_signing_out");
        // The real path unit restarts the engine signed out; the mock does
        // the same by going back to the pairing state.
        mock_post(port, "/mock/state", "{\"state\": \"pairing\"}");
        run_for(2500);
        shot("soloist_signed_out_qr");
    } else if (scenario == "esc_twice") {
        mock_post(port, "/mock/approve", "{}");
        run_for(2500);
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(300);
        shell.switch_tab(player::Tab::Library);
        run_for(1500);
        press(LV_KEY_DOWN); press(LV_KEY_DOWN); press(LV_KEY_DOWN);
        press(LV_KEY_ENTER);
        run_for(1800);
        for (int i = 0; i < 4; ++i) press(LV_KEY_DOWN);
        press(LV_KEY_ENTER);
        run_for(1500);
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(500);
        // Esc twice no longer closes; holding Esc 3 s does.
        press(LV_KEY_ESC);
        run_for(150);
        press(LV_KEY_ESC);
        run_for(300);
        shot("esc_hold_hint");
        std::printf("esc twice: quit=%s\n", quit ? "yes" : "no");
        pending_keys.emplace_back(LV_KEY_ESC, true);
        lv_indev_read(keypad);
        run_for(1000);
        shot("esc_keep_holding");
        std::printf("esc held 1 s: quit=%s\n", quit ? "yes" : "no");
        run_for(2300);
        pending_keys.emplace_back(LV_KEY_ESC, false);
        lv_indev_read(keypad);
        run_for(400);
        std::printf("esc held 3.3 s: quit=%s\n", quit ? "yes" : "no");
    } else if (scenario == "cover_scale") {
        // A 300x300 cover must be scaled down to fit, not cropped to a corner.
        mock_post(port, "/mock/approve", "{}");
        run_for(1500);
        shell.show_cover("A:" + out_dir + (std::getenv("COVER_JPG") ? "/test_cover.jpg" : "/test_cover.png"), 0x333333);
        run_for(600);
        shot("cover_scaled");
    } else if (scenario == "p_playlist_only") {
        // Go to > Playlist opens the playlist being played, but not an album (library-engine mode: no --soloist-port).
        mock_post(port, "/mock/approve", "{}");
        run_for(2000);
        shell.switch_tab(player::Tab::Library);
        press(LV_KEY_RIGHT); // Albums shelf
        run_for(1500);
        press(LV_KEY_ENTER); // open the first album
        run_for(1500);
        press(LV_KEY_ENTER); // "Play"
        run_for(1200);
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(800);
        press('0'); // Go to: an album is no playlist, so no Playlist row
        run_for(400);
        shot("goto_on_album_no_playlist");
        std::printf("album: context=%s\n", engine.status().context_uri.c_str());
        press(LV_KEY_ESC);
        shell.switch_tab(player::Tab::Library);
        press(LV_KEY_LEFT); // Playlists shelf
        run_for(1500);
        press(LV_KEY_DOWN); press(LV_KEY_DOWN); press(LV_KEY_DOWN); // Road Trip
        press(LV_KEY_ENTER);
        run_for(1500);
        press(LV_KEY_ENTER); // "Play"
        run_for(1200);
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(800);
        press('0');
        press(LV_KEY_UP); // Playlist, the last row
        press(LV_KEY_ENTER);
        run_for(1500);
        shot("p_on_playlist_opens");
        std::printf("Go to > Playlist: %s\n", shell.title_text().c_str());
    } else if (scenario == "store") {
        // Store screenshots (tools/make_store_screens.sh): run with
        // ZEROSPOT_MOCK_COVERS=1 and the art cache seeded with covers.
        run_for(2500);
        shot("store_pairing"); // first run: sign in from the phone
        mock_post(port, "/mock/approve", "{}");
        run_for(1500);
        mock_post(port, "/mock/soloist", "{\"logged_in\": true}");
        run_for(2000);
        shell.switch_tab(player::Tab::Library);
        run_for(1500);
        shot("store_library");
        press(LV_KEY_DOWN); press(LV_KEY_DOWN); press(LV_KEY_DOWN); // Road Trip
        press(LV_KEY_ENTER);
        run_for(2000);
        for (int i = 0; i < 6; ++i) press(LV_KEY_DOWN);
        press(LV_KEY_ENTER); // play from this song: the rest of the list follows
        run_for(3000);
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(2500);
        press(LV_KEY_RIGHT); press(LV_KEY_RIGHT); press(LV_KEY_RIGHT); press(LV_KEY_RIGHT); // into the song
        run_for(1500);
        shot("store_now_playing");
        press('1');
        run_for(1500);
        press(LV_KEY_DOWN);
        run_for(300);
        shot("store_up_next");
        press('1');
        run_for(300);
        press('l');
        run_for(2500);
        shot("store_lyrics");
        press('l');
        run_for(300);
        press(LV_KEY_NEXT); // Tab: Search
        run_for(300);
        for (const char c : std::string("night")) press(static_cast<uint32_t>(c));
        press(LV_KEY_ENTER);
        run_for(2500);
        shot("store_search");
        press(LV_KEY_NEXT);
        run_for(300);
        press('3'); // Add To
        run_for(1500);
        shot("store_add_to");
    } else if (scenario == "fixes") {
        // Fixes A-H of the December review.
        // A: Soloist's last sign-in failure shows on the Connect screen.
        const std::string error_file = out_dir + "/login-error";
        {
            FILE* f = std::fopen(error_file.c_str(), "w");
            if (f) {
                std::fputs("make sure the API key is valid\n", f);
                std::fclose(f);
            }
        }
        setenv("ZEROSPOT_SOLOIST_LOGIN_ERROR", error_file.c_str(), 1);
        mock_post(port, "/mock/approve", "{}");
        run_for(1500);
        mock_post(port, "/mock/soloist", "{\"logged_in\": false}");
        run_for(3000);
        shot("a_api_key_rejected");
        std::remove(error_file.c_str());
        mock_post(port, "/mock/soloist", "{\"logged_in\": true}");
        run_for(2000);
        // B: P on a playlist in Your Library plays it when nothing plays...
        shell.switch_tab(player::Tab::Library);
        run_for(1500);
        press(LV_KEY_DOWN); press(LV_KEY_DOWN); press(LV_KEY_DOWN);
        press('p');
        run_for(2500);
        std::printf("B: P with nothing playing -> %s, playing from %s\n",
                    engine.status().has_track ? engine.status().track.name.c_str() : "-",
                    engine.status().context_name.c_str());
        // ...and adds all its songs to Up Next while something plays.
        const int before = engine.queue_state().upcoming_total;
        press(LV_KEY_UP);
        press('p');
        run_for(2500);
        shot("b_p_queues_playlist");
        std::printf("B: P while playing: up next %d -> %d\n", before, engine.queue_state().upcoming_total);
        // F: Playing from names the list.
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(800);
        shot("f_playing_from");
        // C: seek 5 s a press; holding keeps seeking.
        const int64_t p0 = engine.status().track.position_ms;
        press(LV_KEY_RIGHT);
        run_for(300);
        const int64_t p1 = engine.status().track.position_ms;
        press(LV_KEY_RIGHT, 1300);
        run_for(300);
        const int64_t p2 = engine.status().track.position_ms;
        std::printf("C: one press %+lld ms, held 1.3 s %+lld ms\n", static_cast<long long>(p1 - p0),
                    static_cast<long long>(p2 - p1));
        // G: help opened on Now Playing lists Now Playing's keys first.
        press('h');
        run_for(500);
        shot("g_help_now_playing");
        press('h');
        run_for(300);
        // D: K opens Settings from Now Playing.
        press('k');
        run_for(500);
        shot("d_settings_from_now_playing");
        std::printf("D: K on Now Playing -> %s\n", shell.title_text().c_str());
        press('k');
        run_for(300);
        // H / clear: Up Next, Del twice removes; Del five times clears.
        press('1');
        run_for(1200);
        press(LV_KEY_DOWN);
        press(LV_KEY_DOWN);
        const int up0 = engine.queue_state().upcoming_total;
        press(LV_KEY_BACKSPACE);
        run_for(200);
        shot("h_up_next_del_once");
        const int up1 = engine.queue_state().upcoming_total;
        press(LV_KEY_BACKSPACE);
        run_for(800);
        const int up2 = engine.queue_state().upcoming_total;
        std::printf("H: Del once %d -> %d, twice -> %d\n", up0, up1, up2);
        press(LV_KEY_BACKSPACE);  // Del once, then hold Del 3 s: let go early, Up Next kept
        run_for(300);
        press(LV_KEY_BACKSPACE, 3000);
        run_for(300);
        std::printf("clear: let go after 3 s -> up next %d\n", engine.queue_state().upcoming_total);
        press(LV_KEY_BACKSPACE);  // Del once...
        run_for(300);
        pending_keys.emplace_back(LV_KEY_BACKSPACE, true); // ...then hold Del 10 s
        lv_indev_read(keypad);
        run_for(5000);
        shot("clear_up_next_countdown");
        run_for(5500);
        pending_keys.emplace_back(LV_KEY_BACKSPACE, false);
        lv_indev_read(keypad);
        run_for(1000);
        shot("clear_up_next");
        std::printf("clear: Del, hold Del 10 s -> up next %d, playing %s\n", engine.queue_state().upcoming_total,
                    engine.status().has_track ? "yes" : "no");
        // Esc held 3 s closes ZeroSpot.
        press('1');
        run_for(300);
        press('p'); // nothing selected-specific: queue something back first
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(500);
        pending_keys.emplace_back(LV_KEY_ESC, true);
        lv_indev_read(keypad);
        run_for(3300);
        pending_keys.emplace_back(LV_KEY_ESC, false);
        lv_indev_read(keypad);
        run_for(300);
        std::printf("hold Esc: quit=%s\n", quit ? "yes" : "no");
    } else if (scenario == "q_playlist") {
        // A playlist played with P from Your Library, on a Soloist that
        // leaves the context out of its events: Q still opens it.
        mock_post(port, "/mock/approve", "{}");
        run_for(1500);
        mock_post(port, "/mock/soloist", "{\"logged_in\": true, \"hide_context\": true}");
        run_for(1500);
        shell.switch_tab(player::Tab::Library);
        run_for(1500);
        press(LV_KEY_DOWN); press(LV_KEY_DOWN); press(LV_KEY_DOWN);
        press(LV_KEY_ENTER); // open the playlist
        run_for(1500);
        press(LV_KEY_ENTER); // Play
        run_for(1500);
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(800);
        shot("q_now_playing_from");
        press('0');
        run_for(400);
        shot("q_goto_has_playlist");
        press(LV_KEY_ESC);
        run_for(300);
        press('q');
        run_for(1500);
        shot("q_opens_playlist");
        std::printf("Q opens: %s (context %s)\n", shell.title_text().c_str(),
                    engine.status().context_uri.c_str());
    } else if (scenario == "keys") {
        // The key layout: 0 Go to menu, A album, 1 Up Next, 2 Library, H help anywhere,
        // K's Spotify setup menu, R refresh and Del Del in a playlist.
        mock_post(port, "/mock/approve", "{}");
        run_for(1500);
        mock_post(port, "/mock/soloist", "{\"logged_in\": true}");
        run_for(1500);
        mock_post(port, "/mock/soloist/demo", "{}");
        run_for(1500);
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(800);
        press('0');
        run_for(500);
        shot("goto_menu");
        std::printf("goto: %s\n", shell.title_text().c_str());
        press('a'); // the menu's Album shortcut
        run_for(1500);
        std::printf("after a: %s\n", shell.title_text().c_str());
        shot("goto_album");
        press(LV_KEY_ESC); // straight back to Now Playing (the menu closed)
        run_for(500);
        std::printf("after esc: %s\n", shell.title_text().c_str());
        press('2'); // Your Library; 2 again closes it
        run_for(1500);
        std::printf("after 2: %s\n", shell.title_text().c_str());
        shot("key_2_library_open");
        press('2');
        run_for(400);
        std::printf("after 2 again: %s\n", shell.title_text().c_str());
        // Every artist has a row: the second one (Kaito Mori) opens its page.
        press('0');
        press(LV_KEY_DOWN); press(LV_KEY_DOWN);
        run_for(300);
        shot("goto_second_artist_selected");
        press(LV_KEY_ENTER);
        run_for(1800);
        std::printf("second artist: %s\n", shell.title_text().c_str());
        shot("goto_second_artist");
        press(LV_KEY_ESC);
        run_for(400);
        // Up from the first row wraps to the last (Playlist): it scrolls into view.
        press('0');
        press(LV_KEY_UP);
        run_for(300);
        shot("goto_scrolled_to_playlist");
        press(LV_KEY_ESC);
        run_for(300);
        press('h');
        run_for(400);
        std::printf("h: %s\n", shell.title_text().c_str());
        press('h');
        run_for(400);
        shell.switch_tab(player::Tab::Library);
        run_for(800);
        press('k');
        run_for(600);
        std::printf("k: %s\n", shell.title_text().c_str());
        shot("setup_menu");
        press(LV_KEY_DOWN);
        press(LV_KEY_ENTER);
        run_for(1200);
        std::printf("account: %s\n", shell.title_text().c_str());
        shot("setup_account");
        press(LV_KEY_ESC); // back to the menu
        run_for(600);
        std::printf("esc: %s\n", shell.title_text().c_str());
        press(LV_KEY_ENTER); // Spotify account again
        run_for(800);
        press('k'); // closes the page and the menu
        run_for(600);
        std::printf("k close: %s\n", shell.title_text().c_str());
        // Road Trip (yours): R refreshes, Del Del removes a song.
        press(LV_KEY_DOWN); press(LV_KEY_DOWN); press(LV_KEY_DOWN);
        press(LV_KEY_ENTER);
        run_for(1500);
        press(LV_KEY_DOWN); press(LV_KEY_DOWN); press(LV_KEY_DOWN);
        press('r');
        run_for(800);
        press(LV_KEY_BACKSPACE);
        run_for(300);
        shot("del_warn");
        press(LV_KEY_BACKSPACE);
        run_for(1200);
        shot("del_done");
    } else if (scenario == "relayout_early") {
        // Key bar hidden before the first layout pass (as at start-up when
        // the hidden key bar is remembered): Now Playing must keep its rows.
        press(platform::kKeyToggleHints);
        mock_post(port, "/mock/approve", "{}");
        run_for(1500);
        mock_post(port, "/mock/soloist", "{\"logged_in\": true}");
        run_for(1500);
        mock_post(port, "/mock/soloist/demo", "{}");
        run_for(1500);
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(1500);
        shot("now_playing_hidden_bar_from_start");
        press(platform::kKeyToggleHints);
        run_for(600);
        shot("now_playing_bar_back");
    } else if (scenario == "shuffle") {
        // Shuffle/repeat with Soloist: works when a playlist plays; a song
        // started with a queue can't shuffle (offer: 4 again shuffles the list).
        mock_post(port, "/mock/approve", "{}");
        run_for(1500);
        mock_post(port, "/mock/soloist", "{\"logged_in\": true}");
        run_for(1500);
        auto open_road_trip = [&]() {
            shell.switch_tab(player::Tab::Library);
            run_for(1200);
            press(LV_KEY_DOWN); press(LV_KEY_DOWN); press(LV_KEY_DOWN); // Road Trip
            press(LV_KEY_ENTER);
            run_for(1500);
        };
        open_road_trip();
        press(LV_KEY_ENTER); // "Play": the whole playlist
        run_for(1200);
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(600);
        press('4');
        run_for(1200);
        shot("shuffle_on_playlist");
        std::printf("playlist: shuffle=%d can_shuffle=%d\n", engine.status().shuffle ? 1 : 0,
                    engine.status().can_shuffle ? 1 : 0);
        press('4');
        run_for(800);
        press('8');
        run_for(1000);
        std::printf("playlist: repeat_context=%d\n", engine.status().repeat_context ? 1 : 0);
        press('8'); press('8'); // back to off
        run_for(800);
        open_road_trip();
        press(LV_KEY_DOWN); press(LV_KEY_DOWN); press(LV_KEY_DOWN); // the third song
        press(LV_KEY_ENTER);
        run_for(1500);
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(600);
        press('4');
        run_for(800);
        shot("shuffle_single_offer");
        std::printf("single: shuffle=%d can_shuffle=%d context=%s\n", engine.status().shuffle ? 1 : 0,
                    engine.status().can_shuffle ? 1 : 0, engine.status().context_uri.c_str());
        press('8');
        run_for(1000);
        std::printf("single: repeat_track=%d repeat_context=%d\n", engine.status().repeat_track ? 1 : 0,
                    engine.status().repeat_context ? 1 : 0);
        press('8');
        run_for(5200); // let the first offer lapse
        press('4');
        run_for(600);
        press('4'); // shuffle-play the whole playlist
        run_for(2000);
        shot("shuffle_whole_list");
        std::printf("whole: shuffle=%d can_shuffle=%d context=%s\n", engine.status().shuffle ? 1 : 0,
                    engine.status().can_shuffle ? 1 : 0, engine.status().context_uri.c_str());
    } else if (scenario == "setup") {
        // Soloist is not running (no key): after a few seconds the key panel
        // appears; a "phone" then posts the key, encrypted with the setup code.
        mock_post(port, "/mock/approve", "{}");
        run_for(2500);
        shot("setup_starting");
        run_for(3000);
        shell.switch_tab(player::Tab::Library);
        press('k'); // K on Your Library opens the Soloist key page
        run_for(1500);
        shot("setup_key_qr");
        spotify::HttpClient setup("127.0.0.1", static_cast<uint16_t>(setup_port));
        const auto info = spotify::json::parse(setup.get("/local/info").body);
        const std::string code = info["code"].str();
        std::printf("setup window open=%d code_len=%zu url_set=%d\n", info["open"].boolean() ? 1 : 0, code.size(),
                    info["url"].str().empty() ? 0 : 1);
        // What the phone page does (see kScript in setup_server.cpp).
        auto seal = [](const std::string& c, const std::string& text) {
            using setup_crypto::hmac_sha256;
            using setup_crypto::to_string;
            const std::string nonce = "0123456789abcdef";
            const std::string k_enc = to_string(hmac_sha256(c, "zerospot-setup-v1 enc"));
            const std::string k_mac = to_string(hmac_sha256(c, "zerospot-setup-v1 mac"));
            std::string ct;
            for (size_t i = 0; i * 32 < text.size(); ++i) {
                const std::string counter{'\0', '\0', '\0', static_cast<char>(i)};
                const auto ks = hmac_sha256(k_enc, nonce + counter);
                for (size_t j = 0; j < 32 && i * 32 + j < text.size(); ++j) ct += static_cast<char>(text[i * 32 + j] ^ ks[j]);
            }
            auto hex = [](const std::string& b) {
                std::string out;
                char two[3];
                for (unsigned char ch : b) { std::snprintf(two, sizeof two, "%02x", ch); out += two; }
                return out;
            };
            return "{\"nonce\":\"" + hex(nonce) + "\",\"ct\":\"" + hex(ct) + "\",\"tag\":\"" +
                   hex(to_string(hmac_sha256(k_mac, "v1" + nonce + ct))) + "\"}";
        };
        const std::string key = "abcdefghijklmnopqrstuvwxyz012345";
        auto wrong = setup.post("/api/key", seal("00000000000000000000", key));
        std::printf("wrong code -> %d\n", wrong.status);
        auto saved = setup.post("/api/key", seal(code, key));
        std::printf("right code -> %d\n", saved.status);
        // zerospot-setup asks systemd to restart Soloist itself (marker in
        // its --runtime-dir); the app only shows that Soloist is starting.
        run_for(2600);
        shot("setup_saved");
        std::printf("after save: title=%s\n", shell.title_text().c_str());
    } else if (scenario == "signout") {
        // Settings (K) > Spotify account > Sign out, Enter twice: no password;
        // zerospot-setup touches its sign-out marker.
        mock_post(port, "/mock/approve", "{}");
        run_for(1500);
        mock_post(port, "/mock/soloist", "{\"logged_in\": true}");
        run_for(1500);
        press('k');
        run_for(600);
        shot("settings_menu");
        press(LV_KEY_DOWN);
        press(LV_KEY_ENTER);
        run_for(800);
        shot("account_page");
        press(LV_KEY_ENTER);
        run_for(300);
        shot("sign_out_armed");
        press(LV_KEY_ENTER);
        run_for(800);
        shot("signed_out");
        std::printf("after sign out: title=%s\n", shell.title_text().c_str());
    } else if (scenario == "autoplay") {
        // The phone's list ended and Spotify's autoplay songs fill Up Next
        // (Soloist's list, Up Next service not driving): Enter plays one.
        mock_post(port, "/mock/approve", "{}");
        run_for(1500);
        mock_post(port, "/mock/soloist", "{\"logged_in\": true, \"autoplay\": true}");
        run_for(1000);
        mock_post(port, "/mock/soloist/demo", "{}");
        run_for(2500);
        press('1');
        run_for(1500);
        shot("up_next_autoplay");
        std::printf("before: %s\n", engine.status().has_track ? engine.status().track.name.c_str() : "-");
        press(LV_KEY_DOWN);
        press(LV_KEY_DOWN);
        run_for(300);
        shot("autoplay_selected");
        press(LV_KEY_ENTER);
        run_for(3000);
        shot("after_enter");
        std::printf("after enter: %s\n", engine.status().has_track ? engine.status().track.name.c_str() : "-");
        // Nothing taken over (Enter skips to it in Spotify's autoplay);
        // repeat one still works there (Up Next does it).
        std::printf("driving after enter: %d\n", engine.queue_driving() ? 1 : 0);
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(800);
        press('8');
        run_for(2000);
        shot("repeat_in_spotify_autoplay");
        std::printf("repeat in Spotify's autoplay: track=%d context=%d can_repeat=%d\n",
                    engine.status().repeat_track ? 1 : 0, engine.status().repeat_context ? 1 : 0,
                    engine.status().can_repeat ? 1 : 0);
    } else if (scenario == "spotify_autoplay_modes") {
        // Spotify's own autoplay (Up Next not in charge; Spotify ignores
        // shuffle and repeat there): 8 turns on repeat one, which Up Next
        // does itself near the song's end; nothing is taken over. 4 says
        // shuffle isn't available.
        mock_post(port, "/mock/approve", "{}");
        run_for(1500);
        mock_post(port, "/mock/soloist", "{\"logged_in\": true, \"autoplay\": true, \"ignore_modes\": true}");
        run_for(1000);
        mock_post(port, "/mock/soloist/demo", "{}");
        run_for(1500);
        shell.switch_tab(player::Tab::NowPlaying);
        press('7'); // on into an autoplay song
        run_for(2000);
        const std::string song = engine.status().track.uri;
        std::printf("autoplay modes: in_autoplay=%d driving=%d\n", engine.status().in_autoplay ? 1 : 0,
                    engine.queue_driving() ? 1 : 0);
        press('8');
        run_for(3500);
        shot("autoplay_repeat_one");
        std::printf("autoplay repeat: driving=%d repeat_track=%d same_song=%d\n", engine.queue_driving() ? 1 : 0,
                    engine.status().repeat_track ? 1 : 0, engine.status().track.uri == song ? 1 : 0);
        mock_post(port, "/mock/soloist/seek_end", "{\"left_ms\": 1200}");
        run_for(2500);
        std::printf("autoplay repeat at end: same_song=%d position=%lld driving=%d\n",
                    engine.status().track.uri == song ? 1 : 0, static_cast<long long>(engine.estimated_position_ms()),
                    engine.queue_driving() ? 1 : 0);
        press('4');
        run_for(300);
        shot("autoplay_shuffle_message");
        run_for(2500);
        std::printf("autoplay shuffle: shuffle=%d\n", engine.status().shuffle ? 1 : 0);
        press('8'); // repeat one -> off
        run_for(1500);
        std::printf("autoplay repeat off: repeat_track=%d\n", engine.status().repeat_track ? 1 : 0);
    } else if (scenario == "list_after_spotify") {
        // Spotify plays its own list (the phone's): Space on a playlist plays
        // it after the current song, then Up Next takes over.
        mock_post(port, "/mock/approve", "{}");
        run_for(1500);
        mock_post(port, "/mock/soloist", "{\"logged_in\": true}");
        run_for(1000);
        mock_post(port, "/mock/soloist/demo", "{}");
        run_for(1500);
        const std::string phone_song = engine.status().track.uri;
        shell.switch_tab(player::Tab::Library);
        run_for(1500);
        press(LV_KEY_DOWN);
        run_for(200);
        press(' ');
        run_for(400);
        shot("space_plays_after_this_song");
        run_for(2500);
        std::printf("list after spotify: driving=%d same_song=%d\n", engine.queue_driving() ? 1 : 0,
                    engine.status().track.uri == phone_song ? 1 : 0);
        mock_post(port, "/mock/soloist/next", "{}"); // the song ends
        run_for(3000);
        std::printf("list after spotify, song ended: driving=%d context=%s\n", engine.queue_driving() ? 1 : 0,
                    engine.status().context_name.c_str());
    } else if (scenario == "held_seek") {
        // Holding seek: Soloist answers late and sends other updates
        // meanwhile (as in Spotify's autoplay); every step must still move on.
        mock_post(port, "/mock/approve", "{}");
        run_for(1500);
        mock_post(port, "/mock/soloist", "{\"logged_in\": true, \"seek_lag_ms\": 700}");
        run_for(1000);
        mock_post(port, "/mock/soloist/demo", "{}");
        run_for(1500);
        shell.switch_tab(player::Tab::NowPlaying);
        run_for(500);
        const int64_t start = engine.estimated_position_ms();
        for (int i = 0; i < 8; ++i) {
            press(LV_KEY_RIGHT);
            run_for(200);
        }
        run_for(2500);
        const int64_t moved = engine.estimated_position_ms() - start;
        std::printf("held seek: 8 steps moved %lld ms (want about 40000 + 4100)\n", static_cast<long long>(moved));
    } else if (scenario == "enter_space_p") {
        // The same Enter / Space / P everywhere.
        mock_post(port, "/mock/approve", "{}");
        run_for(1500);
        mock_post(port, "/mock/soloist", "{\"logged_in\": true}");
        run_for(1500);
        shell.switch_tab(player::Tab::Library);
        run_for(2500);
        press(' '); // Space on Liked Songs, nothing playing: it plays
        run_for(3000);
        std::printf("space on Liked Songs (idle): playing=%s\n",
                    engine.status().has_track ? engine.status().track.name.c_str() : "-");
        press(LV_KEY_DOWN);
        press(LV_KEY_DOWN);
        press(LV_KEY_DOWN); // Road Trip
        run_for(300);
        shot("library_space_hint");
        press(' '); // Space on a playlist: all its songs next
        run_for(3000);
        shot("library_space_toast");
        std::printf("space on Road Trip: up next total=%d first=%s\n", engine.queue_state().upcoming_total,
                    engine.queue_state().upcoming.empty() ? "-" : engine.queue_state().upcoming[0].item.title.c_str());
        press(LV_KEY_ENTER); // open Road Trip
        run_for(2000);
        for (int k = 0; k < 4; ++k) press(LV_KEY_DOWN); // Play, Shuffle, song 1, song 2, song 3
        press(LV_KEY_ENTER); // play from song 3: the rest of the list follows
        run_for(3000);
        press('1'); // Up Next, on the song playing
        run_for(4000);
        const int64_t before = engine.estimated_position_ms();
        press(LV_KEY_ENTER); // the song playing: from the start
        run_for(600);
        std::printf("enter on the playing song: position %lld -> %lld ms\n", static_cast<long long>(before),
                    static_cast<long long>(engine.estimated_position_ms()));
        press('7'); // next
        run_for(2000);
        press('7'); // next
        run_for(2500);
        const int total_before = engine.queue_state().upcoming_total;
        const std::string playing_before = engine.status().track.name;
        press(LV_KEY_UP); // the song that played just before
        run_for(300);
        shot("up_next_played_selected");
        press(LV_KEY_ENTER); // plays again; Up Next goes on
        run_for(3000);
        shot("up_next_after_replay");
        std::printf("enter on a played song: playing %s -> %s, up next %d -> %d\n", playing_before.c_str(),
                    engine.status().track.name.c_str(), total_before, engine.queue_state().upcoming_total);
    } else if (scenario == "edge") {
        mock_post(port, "/mock/approve", "{}");
        run_for(1800);
        // Open/close track lists faster than they load (callbacks must be dropped safely).
        for (int i = 0; i < 6; ++i) {
            press(LV_KEY_DOWN);
            press(LV_KEY_ENTER);
            press(LV_KEY_ESC);
        }
        // Spam section switches and play/pause with nothing playing.
        for (int i = 0; i < 12; ++i) press(LV_KEY_NEXT);
        press(' ');
        press('2'); // Your Library
        press(LV_KEY_HOME);
        press(LV_KEY_ENTER); // Liked Songs
        run_for(1500);
        press('>'); press('>'); press('>');
        shot("liked_songs_paged");
        press(LV_KEY_END);
        press(LV_KEY_DOWN); // wraps to the top
        shot("liked_songs_wrapped");
        press(LV_KEY_ENTER); // "Play"
        run_for(800);
        // Session drops while a track list is open, then comes back.
        mock_post(port, "/mock/state", "{\"state\": \"logging_in\"}");
        run_for(1800);
        shot("session_lost_connecting");
        mock_post(port, "/mock/state", "{\"state\": \"ready\"}");
        run_for(1800);
        shot("session_restored");
        // Search with search disabled in the engine.
        mock_post(port, "/mock/search", "{\"enabled\": false}");
        shell.switch_tab(player::Tab::Search); // 0 is "album" now
        type("abba");
        press(LV_KEY_ENTER);
        run_for(800);
        shot("search_disabled");
        // Unicode in a query (desktop delivers UTF-8 packed in the key code).
        press(LV_KEY_ESC);
        press(LV_KEY_ESC);
        press(0xA9C3); // U+00E9 'é' as packed UTF-8 bytes C3 A9
        press(LV_KEY_BACKSPACE);
        press(LV_KEY_BACKSPACE);
        shot("search_after_edit");
    } else if (scenario == "offline") {
        run_for(900);
        shot("engine_unreachable");
    } else {
        run_for(900);
        shot("pairing");

        mock_post(port, "/mock/approve", "{}");
        run_for(2200);
        shot("library_playlists");

        press(LV_KEY_DOWN); press(LV_KEY_DOWN); press(LV_KEY_DOWN);
        shot("library_selection");

        press(LV_KEY_ENTER);
        run_for(1800);
        shot("track_list");

        press(LV_KEY_DOWN); press(LV_KEY_DOWN); press(LV_KEY_DOWN); press(LV_KEY_DOWN);
        press(LV_KEY_ENTER);
        run_for(900);
        shot("track_list_playing");

        shell.switch_tab(player::Tab::NowPlaying);
        run_for(2600);
        shot("now_playing");

        press('9'); press('4'); press('8');
        press(LV_KEY_UP); press(LV_KEY_UP);
        run_for(1500);
        shot("now_playing_liked_shuffle_repeat");

        press(' ');
        run_for(1200);
        shot("now_playing_paused");
        press(' ');

        shell.switch_tab(player::Tab::Search); // 0 is "album" now
        type("midnight");
        shot("search_typing");
        press(LV_KEY_ENTER);
        run_for(1500);
        shot("search_results");

        press(LV_KEY_DOWN);
        press('p'); // P: add the song to the queue
        run_for(500);
        shot("search_queued_toast");
        press(' '); // Space: play it next
        run_for(500);
        shot("search_play_next_toast");

        press(LV_KEY_RIGHT);
        run_for(1500);
        shot("search_albums");

        shell.switch_tab(player::Tab::NowPlaying);
        press('1'); // Up Next
        run_for(1500);
        shot("queue");

        shell.switch_tab(player::Tab::Library);
        press(LV_KEY_RIGHT);
        run_for(1500);
        shot("library_albums");

        shell.switch_tab(player::Tab::NowPlaying);
        press(LV_KEY_ESC);
        run_for(200);
        shot("esc_once_popup");
        run_for(1700);
        std::printf("single Esc kept running: %s\n", quit ? "no" : "yes");
        pending_keys.emplace_back(LV_KEY_ESC, true);
        lv_indev_read(keypad);
        run_for(3300); // Esc held 3 s
        pending_keys.emplace_back(LV_KEY_ESC, false);
        lv_indev_read(keypad);
        run_for(400);
        std::printf("hold Esc: quit=%s\n", quit ? "yes" : "no");
    }

    std::printf("frames flushed: %d in %.1fs\n", frames_flushed,
                static_cast<double>(spotify::monotonic_ms() - started) / 1000.0);
    platform::clear_global_key_listener(Router::on_key, &shell);
    platform::clear_key_release_listener(Router::on_release, &shell);
    engine.stop();
    soloist.stop();
    return 0;
}
