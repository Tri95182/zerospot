/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "screen.h"
#include "sudo_prompt.h"
#include "ui_context.h"

#include <array>
#include <functional>
#include <optional>
#include <memory>
#include <string>
#include <vector>

namespace view::widgets {
class TitleBar;
class Toast;
enum class ToastTone;
} // namespace view::widgets

namespace player {

enum class Tab { NowPlaying = 0, Library = 1, Search = 2, Queue = 3 };
constexpr int kTabCount = 4;

// The root of the UI: title bar, content area, hint bar and toasts. Owns the
// four section tabs, a stack of pushed screens (track lists) and the pairing
// overlay that covers everything until the engine is signed in.
class Shell {
public:
    explicit Shell(UiContext& ctx);
    ~Shell();

    Shell(const Shell&) = delete;
    Shell& operator=(const Shell&) = delete;

    void build();
    lv_obj_t* root() const { return root_; }

    void switch_tab(Tab tab);
    // 1 / 2 / Tab: open Up Next / Library / Search, or close it again.
    void toggle_section(Tab target);
    Tab current_tab() const { return tab_; }
    void push(std::unique_ptr<Screen> screen);
    void pop();
    // Closes the top screen on the next UI tick: for a screen closing itself
    // from its own key handler.
    void pop_soon();
    // Tells Now Playing a song's Liked state changed (from Add To).
    void liked_changed(const std::string& uri, bool liked) { tab_screen(Tab::NowPlaying).on_liked_changed(uri, liked); }
    // Closes the top screen, then runs `then` (e.g. open what a menu picked).
    void pop_then(std::function<void()> then);
    void toggle_hints();
    void apply_content_height();
    void open_playlist_add(Screen* screen = nullptr);
    void open_playing_context(); // Q on Now Playing: the playlist you're playing from
    void open_album_or_artist(bool album, Screen* screen); // A (album), Go to menu
    // Same, for a copy of the selected song (nullopt: the song playing).
    void open_album_or_artist_for(bool album, std::optional<spotify::ListItem> song);
    // One artist's page; without a uri (Soloist sometimes leaves it out),
    // found by searching artists for the name.
    void open_artist(const spotify::ArtistRef& artist);
    void find_album_or_artist(bool album, const spotify::Track& track);
    void change_brightness(int direction); // U / I // 0 / + : add the song playing now to a playlist
    // Full-screen album cover (O on Now Playing; O or Esc close it).
    void show_cover(const std::string& image_src, uint32_t placeholder_color);
    void update_cover(const std::string& image_src, uint32_t placeholder_color, bool force = false);
    void hide_cover();
    bool cover_open() const;
    bool has_pushed() const { return !stack_.empty(); }

    void toast(const std::string& message, bool error = false, uint32_t duration_ms = 1800);

    // The phone setup screen (Soloist API key). It opens on its own while
    // playback needs a key; K opens it any time to change the key.
    void open_setup(bool account_page = false);
    // K anywhere: Settings (Soloist API key, Spotify account, key bar).
    void open_setup_menu();
    // 0: the "Go to" menu for the selected song (or the one playing).
    void open_goto_menu(Screen* screen);
    // close_menu: also close K's setup menu under it.
    void close_setup(bool close_menu = false);
    // Runs a root-only action (see zerospot-privileged) via sudo, asking for
    // the user's Linux password first if sudo needs it.
    void run_privileged(const std::string& action, const std::string& reason, std::function<void(bool)> done);
    bool setup_requested() const { return setup_requested_; }
    // The title shown in the title bar now (for tests).
    std::string title_text();
    // Which setup page K's menu asked for: the Spotify account page, else the API key page.
    bool setup_account_page() const { return setup_account_; }
    void refresh_chrome();

    // Key entry point (from the platform key router). Returns true if used.
    bool handle_key(uint32_t key, bool long_pressed);
    void handle_key_release(uint32_t key);

private:
    Screen* visible_screen() const;
    Screen& tab_screen(Tab tab);
    void show_visible();
    void update_overlay();
    void on_timer();
    void sync_text_entry(); // lets Fn + Z/F/X/C type letters in Search
    bool handle_global_key(uint32_t key, Screen* screen);
    bool route_key(uint32_t key, bool long_pressed);
    static void timer_cb(lv_timer_t* timer);

    UiContext& ctx_;
    lv_obj_t* root_{nullptr};
    lv_obj_t* content_{nullptr};
    lv_obj_t* hint_label_{nullptr};
    lv_obj_t* hint_bar_{nullptr};
    bool hints_hidden_{false};
    lv_obj_t* cover_{nullptr};
    lv_obj_t* cover_box_{nullptr};
    lv_obj_t* cover_image_{nullptr};
    lv_obj_t* cover_icon_{nullptr};
    std::string cover_src_;
    int last_brightness_{0};
    bool screen_turned_off_{false};
    // Where 1 / 2 / Tab go back to when they close their section.
    std::array<Tab, kTabCount> return_to_{Tab::NowPlaying, Tab::NowPlaying, Tab::NowPlaying, Tab::NowPlaying};
    std::unique_ptr<view::widgets::TitleBar> title_bar_;
    std::unique_ptr<view::widgets::Toast> toast_;
    std::unique_ptr<SudoPrompt> sudo_;
    std::array<std::unique_ptr<Screen>, kTabCount> tabs_;
    std::vector<std::unique_ptr<Screen>> stack_;
    std::unique_ptr<Screen> overlay_;
    Tab tab_{Tab::NowPlaying};
    lv_timer_t* timer_{nullptr};
    uint64_t seen_generation_{0};
    uint32_t tick_count_{0};
    bool overlay_active_{true};
    bool setup_requested_{false};
    bool setup_account_{false};
    Screen* setup_menu_{nullptr}; // K's Settings menu, while open
    bool was_ready_{false};
    bool exit_armed_{false};
    uint64_t exit_armed_at_ms_{0};
    bool quitting_{false};
    // Esc at the top level: twice quickly exits (music keeps playing),
    // holding it stops the music and exits.
    bool esc_at_top();
    void stop_and_quit();
    int volume_before_mute_{-1};
    uint64_t seen_soloist_errors_{0};
    std::string last_title_;
    std::string last_hints_;
    // A key held down that the visible screen repeats (seek, volume).
    uint32_t held_key_{0};
    uint64_t held_since_ms_{0};
    uint64_t held_repeat_ms_{0};
};

} // namespace player
