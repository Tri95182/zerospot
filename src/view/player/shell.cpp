/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "shell.h"

#include "art_cache.h"
#include "base_viewmodel.h"
#include "engine_client.h"
#include "lyrics.h"
#include "ui_const.h"
#include <cstdlib>
#include <cstdio>

#include <filesystem>
#include "linux_input.h"
#include "logger.h"
#include "screens.h"
#include "screenshot_service.h"
#include "system_audio.h"
#include "titlebar.h"
#include "toast.h"

#include <algorithm>
#include <cctype>
#include <chrono>

namespace player {

using view::widgets::ToastTone;

Shell::Shell(UiContext& ctx) : ctx_(ctx) {
    ctx_.shell = this;
}

Shell::~Shell() {
    if (timer_) {
        lv_timer_delete(timer_);
        timer_ = nullptr;
    }
    if (cover_ && lv_obj_is_valid(cover_)) lv_obj_delete(cover_); // on the top layer
    cover_ = nullptr;
    // Screens own LVGL objects under root_: destroy them before the root.
    overlay_.reset();
    stack_.clear();
    setup_menu_ = nullptr;
    for (auto& tab : tabs_) tab.reset();
    toast_.reset();
    title_bar_.reset();
    if (root_ && lv_obj_is_valid(root_)) {
        lv_obj_delete(root_);
    }
    ctx_.shell = nullptr;
}

namespace {
int64_t epoch_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// Remembered between runs: an empty marker file in the user's config dir.
std::string hints_hidden_marker() {
    const char* config = std::getenv("XDG_CONFIG_HOME");
    const char* home = std::getenv("HOME");
    std::string dir = config && config[0] == '/' ? std::string(config)
                      : home && home[0] == '/'   ? std::string(home) + "/.config"
                                                 : std::string();
    return dir.empty() ? std::string() : dir + "/zerospot/hide-key-bar";
}
} // namespace

void Shell::build() {
    root_ = lv_obj_create(nullptr);
    lv_obj_remove_style_all(root_);
    lv_obj_clear_flag(root_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(root_, kWidth, 170);
    lv_obj_set_style_bg_color(root_, lv_color_hex(colors::kBackground), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);

    title_bar_ = std::make_unique<view::widgets::TitleBar>(root_, ctx_.view_model, ctx_.assets);
    title_bar_->build();

    content_ = make_box(root_, 0, kContentY, kWidth, kContentH);

    // Hint bar: key legend for the visible screen.
    lv_obj_t* hint_bar = make_box(root_, 0, 170 - kHintH, kWidth, kHintH);
    hint_bar_ = hint_bar;
    lv_obj_set_style_bg_color(hint_bar, lv_color_hex(colors::kHintBar), 0);
    lv_obj_set_style_bg_opa(hint_bar, LV_OPA_COVER, 0);
    hint_label_ = make_label(hint_bar, ctx_.fonts.tiny, colors::kTextDim, "", LV_LABEL_LONG_CLIP);
    lv_label_set_recolor(hint_label_, true);
    lv_obj_set_width(hint_label_, kWidth - 10);
    lv_obj_align(hint_label_, LV_ALIGN_LEFT_MID, 5, 0);

    view::widgets::ToastConfig toast_config;
    toast_config.bottom_offset = kHintH + 4;
    toast_config.min_height = 26;
    toast_config.vertical_padding = 5;
    toast_ = std::make_unique<view::widgets::Toast>(lv_layer_top(), ctx_.view_model, ctx_.assets,
                                                    toast_config);
    toast_->build();

    {
        const std::string marker = hints_hidden_marker();
        std::error_code ec;
        hints_hidden_ = !marker.empty() && std::filesystem::exists(marker, ec);
        set_hidden(hint_bar_, hints_hidden_);
        Screen::set_content_height(kContentH + (hints_hidden_ ? kHintH : 0));
        lv_obj_set_height(content_, Screen::content_height());
    }

    overlay_ = make_pairing_screen(ctx_);
    overlay_->create(content_);

    lv_screen_load(root_);
    update_overlay();
    refresh_chrome();

    timer_ = lv_timer_create(timer_cb, 100, this);
}

Screen& Shell::tab_screen(Tab tab) {
    auto& slot = tabs_[static_cast<size_t>(tab)];
    if (!slot) {
        switch (tab) {
            case Tab::NowPlaying: slot = make_now_playing_screen(ctx_); break;
            case Tab::Library: slot = make_library_screen(ctx_); break;
            case Tab::Search: slot = make_search_screen(ctx_); break;
            case Tab::Queue: slot = make_queue_screen(ctx_); break;
        }
        slot->create(content_);
        slot->set_visible(false);
    }
    return *slot;
}

Screen* Shell::visible_screen() const {
    if (!stack_.empty()) return stack_.back().get();
    return tabs_[static_cast<size_t>(tab_)].get();
}

void Shell::show_visible() {
    if (overlay_active_) {
        for (auto& tab : tabs_) if (tab) tab->set_visible(false);
        for (auto& screen : stack_) screen->set_visible(false);
        overlay_->set_visible(true);
        refresh_chrome();
        return;
    }
    overlay_->set_visible(false);
    Screen* target = stack_.empty() ? &tab_screen(tab_) : stack_.back().get();
    for (auto& tab : tabs_) {
        if (tab && tab.get() != target) tab->set_visible(false);
    }
    for (auto& screen : stack_) {
        if (screen.get() != target) screen->set_visible(false);
    }
    target->set_visible(true);
    target->on_show();
    target->on_status();
    refresh_chrome();
}

// Up Next (1), Library (2) and Search (Tab) open over the section you're in;
// the same key again goes back there (Now Playing if there's nowhere to go).
// From a screen opened inside the section (an album reached from Up Next),
// the key shows the section itself first.
void Shell::toggle_section(Tab target) {
    const auto at = static_cast<size_t>(target);
    if (tab_ == target && !stack_.empty()) {
        stack_.clear();
        setup_menu_ = nullptr;
        show_visible();
        return;
    }
    if (tab_ == target) {
        Tab back = return_to_[at];
        return_to_[at] = Tab::NowPlaying; // one step back only: no ping-pong
        if (back == target) back = Tab::NowPlaying;
        switch_tab(back);
        return;
    }
    return_to_[at] = tab_;
    switch_tab(target);
}

void Shell::switch_tab(Tab tab) {
    stack_.clear();
    setup_menu_ = nullptr;
    tab_ = tab;
    show_visible();
}

void Shell::push(std::unique_ptr<Screen> screen) {
    if (!screen) return;
    screen->create(content_);
    stack_.push_back(std::move(screen));
    show_visible();
}

void Shell::pop() {
    if (stack_.empty()) return;
    if (stack_.back().get() == setup_menu_) setup_menu_ = nullptr;
    stack_.pop_back();
    show_visible();
}

void Shell::open_album_or_artist(bool album, Screen* screen) {
    const spotify::ListItem* song = screen ? screen->selected_song() : nullptr;
    open_album_or_artist_for(album, song ? std::optional<spotify::ListItem>(*song) : std::nullopt);
}

void Shell::open_album_or_artist_for(bool album, std::optional<spotify::ListItem> song) {
    spotify::ListItem target;
    target.kind = album ? spotify::ItemKind::Album : spotify::ItemKind::Artist;
    if (song) {
        target.uri = album ? song->album_uri : song->artist_uri;
        target.title = album ? song->album_name : song->artist_name;
    } else if (ctx_.engine.status().has_track) {
        const auto& track = ctx_.engine.status().track;
        target.uri = album ? track.album_uri : track.artist_uri;
        target.title = album ? track.album : track.artists.substr(0, track.artists.find(", "));
        if (target.uri.empty()) {
            find_album_or_artist(album, track); // Soloist didn't say: ask the library
            return;
        }
    } else {
        toast("Nothing playing");
        return;
    }
    if (target.uri.empty()) {
        toast(album ? "No album for this song" : "No artist for this song");
        return;
    }
    if (target.title.empty()) target.title = album ? "Album" : "Artist";
    if (!album) {
        open_item(ctx_, target);
        return;
    }
    const auto& track = ctx_.engine.status().track;
    open_item(ctx_, target, song ? song->uri : track.uri, song ? song->title : track.name);
}

// Spotify Soloist may leave out the album / artist URIs of the song playing;
// search the library engine for the song and take them from the match.
void Shell::find_album_or_artist(bool album, const spotify::Track& track) {
    const std::string artist = track.artists.substr(0, track.artists.find(", "));
    if (track.name.empty()) {
        toast(album ? "No album for this song" : "No artist for this song");
        return;
    }
    toast(album ? "Finding the album\xE2\x80\xA6" : "Finding the artist\xE2\x80\xA6", false, 1000);
    const std::string want_uri = track.uri;
    const std::string want_name = track.name;
    ctx_.engine.search(spotify::SearchType::Tracks, track.name + " " + artist, 0, 10,
                       [this, album, want_uri, want_name](const spotify::Page& page) {
        const spotify::ListItem* match = nullptr;
        for (const auto& item : page.items) {
            if (item.uri == want_uri) {
                match = &item;
                break;
            }
            if (!match && item.title == want_name) match = &item;
        }
        spotify::ListItem target;
        target.kind = album ? spotify::ItemKind::Album : spotify::ItemKind::Artist;
        if (match) {
            target.uri = album ? match->album_uri : match->artist_uri;
            target.title = album ? match->album_name : match->artist_name;
        }
        if (target.uri.empty()) {
            toast(album ? "Couldn't find this song's album" : "Couldn't find this song's artist", true);
            return;
        }
        if (target.title.empty()) target.title = album ? "Album" : "Artist";
        if (album) {
            open_item(ctx_, target, match ? match->uri : want_uri, want_name);
        } else {
            open_item(ctx_, target);
        }
    });
}

void Shell::open_playing_context() {
    const auto& status = ctx_.engine.status();
    if (!status.has_track) {
        toast("Nothing playing");
        return;
    }
    // The playlist, Liked Songs, album or artist the song plays from; not a
    // song played on its own.
    spotify::ListItem context;
    context.uri = status.context_uri;
    context.kind = spotify::kind_from_uri(status.context_uri);
    using spotify::ItemKind;
    if (status.context_uri.empty() ||
        (context.kind != ItemKind::Playlist && context.kind != ItemKind::Liked && context.kind != ItemKind::Album &&
         context.kind != ItemKind::Artist)) {
        toast("Not playing from a playlist or album");
        return;
    }
    context.title = status.context_name.empty() ? "Playing from" : status.context_name;
    if (context.kind == ItemKind::Artist) {
        open_item(ctx_, context);
        return;
    }
    open_item(ctx_, context, status.track.uri, status.track.name);
}

void Shell::open_playlist_add(Screen* screen) {
    // The song selected in a list, else the one playing.
    if (const spotify::ListItem* song = screen ? screen->selected_song() : nullptr) {
        spotify::Track track;
        track.uri = song->uri;
        track.name = song->title;
        track.artists = song->artist_name.empty() ? song->subtitle : song->artist_name;
        push(make_playlist_add_screen(ctx_, track));
        return;
    }
    const auto& status = ctx_.engine.status();
    if (!status.has_track || status.track.uri.empty()) {
        toast("Nothing playing to add");
        return;
    }
    const auto kind = spotify::kind_from_uri(status.track.uri);
    if (kind != spotify::ItemKind::Track && kind != spotify::ItemKind::Episode) {
        toast("Only songs can go in playlists");
        return;
    }
    push(make_playlist_add_screen(ctx_, status.track));
}

// --- Full-screen album cover (I on Now Playing) -------------------------------

void Shell::show_cover(const std::string& image_src, uint32_t placeholder_color) {
    if (!cover_) {
        // On the top layer, above the title bar, the key bar and toasts.
        cover_ = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(cover_);
        lv_obj_set_size(cover_, kWidth, 170);
        lv_obj_set_style_bg_color(cover_, lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(cover_, LV_OPA_COVER, 0);
        lv_obj_clear_flag(cover_, LV_OBJ_FLAG_SCROLLABLE);
        cover_box_ = make_box(cover_, (kWidth - 170) / 2, 0, 170, 170);
        lv_obj_set_style_bg_opa(cover_box_, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_grad_dir(cover_box_, LV_GRAD_DIR_VER, 0);
        lv_obj_set_style_bg_grad_color(cover_box_, lv_color_hex(0x181818), 0);
        cover_icon_ = make_label(cover_box_, ctx_.fonts.icon_huge, 0xffffff, view::ICON_MUSIC_NOTES);
        lv_obj_set_style_text_opa(cover_icon_, LV_OPA_70, 0);
        lv_obj_center(cover_icon_);
        cover_image_ = lv_image_create(cover_box_);
        lv_obj_set_size(cover_image_, 174, 174); // a bit larger: see the Now Playing art
        lv_image_set_inner_align(cover_image_, LV_IMAGE_ALIGN_STRETCH);
        lv_obj_center(cover_image_);
    }
    set_hidden(cover_, false);
    lv_obj_move_foreground(cover_);
    update_cover(image_src, placeholder_color, true);
}

void Shell::update_cover(const std::string& image_src, uint32_t placeholder_color, bool force) {
    if (!cover_ || (!force && !cover_open())) return;
    lv_obj_set_style_bg_color(cover_box_, lv_color_hex(placeholder_color), 0);
    cover_src_ = image_src;
    set_hidden(cover_image_, cover_src_.empty());
    set_hidden(cover_icon_, !cover_src_.empty());
    if (!cover_src_.empty()) lv_image_set_src(cover_image_, cover_src_.c_str());
}

void Shell::hide_cover() {
    if (cover_) set_hidden(cover_, true);
}

bool Shell::cover_open() const {
    return cover_ && !lv_obj_has_flag(cover_, LV_OBJ_FLAG_HIDDEN);
}

std::string Shell::title_text() {
    Screen* screen = overlay_active_ ? overlay_.get() : visible_screen();
    return screen ? screen->title() : std::string();
}

void Shell::pop_soon() {
    lv_async_call([](void* user) { static_cast<Shell*>(user)->pop(); }, this);
}

void Shell::pop_then(std::function<void()> then) {
    struct Job {
        Shell* shell;
        std::function<void()> then;
    };
    lv_async_call(
        [](void* user) {
            std::unique_ptr<Job> job(static_cast<Job*>(user));
            job->shell->pop();
            if (job->then) job->then();
        },
        new Job{this, std::move(then)});
}


void Shell::apply_content_height() {
    const int h = kContentH + (hints_hidden_ ? kHintH : 0);
    Screen::set_content_height(h);
    lv_obj_set_height(content_, h);
    for (auto& tab : tabs_) {
        if (tab) tab->relayout(h);
    }
    for (auto& screen : stack_) screen->relayout(h);
    if (overlay_) overlay_->relayout(h);
}

void Shell::toggle_hints() {
    hints_hidden_ = !hints_hidden_;
    set_hidden(hint_bar_, hints_hidden_);
    apply_content_height();
    const std::string marker = hints_hidden_marker();
    if (marker.empty()) return;
    std::error_code ec;
    if (hints_hidden_) {
        std::filesystem::create_directories(std::filesystem::path(marker).parent_path(), ec);
        std::FILE* f = std::fopen(marker.c_str(), "w");
        if (f) std::fclose(f);
    } else {
        std::filesystem::remove(marker, ec);
    }
}

void Shell::toast(const std::string& message, bool error, uint32_t duration_ms) {
    if (!toast_) return;
    toast_->show(message, error ? ToastTone::Error : ToastTone::Default, duration_ms);
}

void Shell::refresh_chrome() {
    Screen* screen = overlay_active_ ? overlay_.get() : visible_screen();
    if (!screen) return;
    const std::string title = screen->title();
    const bool title_changed = title != last_title_;
    if (title_changed) {
        last_title_ = title;
        ctx_.view_model.set_title(title.c_str());
    }
    // Now Playing: the stream's quality after the title ("Lossless · 24-bit").
    const bool now_playing = !overlay_active_ && screen == tabs_[static_cast<size_t>(Tab::NowPlaying)].get();
    const std::string badge = now_playing ? ctx_.engine.status().quality : std::string();
    if (title_bar_ && (badge != last_badge_ || (title_changed && !badge.empty()))) {
        last_badge_ = badge;
        title_bar_->set_badge(badge.c_str());
    }
    const std::string hints = screen->hints();
    if (hints != last_hints_) {
        last_hints_ = hints;
        lv_label_set_text(hint_label_, hints.c_str());
    }
}

void Shell::open_setup_menu() {
    auto settings = make_settings_screen(ctx_);
    setup_menu_ = settings.get();
    push(std::move(settings));
}

void Shell::open_goto_menu(Screen* screen) {
    std::optional<spotify::ListItem> song;
    if (const spotify::ListItem* selected = screen ? screen->selected_song() : nullptr) song = *selected;
    const auto& status = ctx_.engine.status();
    if (!song && !status.has_track) {
        toast("Nothing playing");
        return;
    }
    // Every artist on the song, in order. Older data may only have the names.
    std::vector<spotify::ArtistRef> artists = song ? song->artists : status.track.artist_list;
    if (artists.empty()) {
        const std::string names = song ? (song->artist_name.empty() ? song->subtitle : song->artist_name)
                                       : status.track.artists;
        size_t start = 0;
        while (start < names.size()) {
            const size_t comma = names.find(", ", start);
            const std::string name = names.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
            if (!name.empty()) artists.push_back({artists.empty() ? (song ? song->artist_uri : status.track.artist_uri) : "", name});
            if (comma == std::string::npos) break;
            start = comma + 2;
        }
    }
    const std::string album = song ? song->album_name : status.track.album;
    std::vector<MenuItem> items;
    items.push_back({"Album", album.empty() ? "The song's album" : album,
                     [this, song] { open_album_or_artist_for(true, song); }, 'a'});
    for (const auto& artist : artists) {
        items.push_back({"Artist", artist.name, [this, artist] { open_artist(artist); }, 0});
    }
    // The playlist you're playing from: only about the song that's playing,
    // and only playlists and Liked Songs.
    const bool playing_song = !song || (status.has_track && song->uri == status.track.uri);
    const auto kind = spotify::kind_from_uri(status.context_uri);
    if (playing_song && status.has_track && !status.context_uri.empty() &&
        (kind == spotify::ItemKind::Playlist || kind == spotify::ItemKind::Liked)) {
        items.push_back({"Playlist", status.context_name.empty() ? "Playing from" : status.context_name,
                         [this] { open_playing_context(); }, 'q'});
    }
    push(make_menu_screen(ctx_, "Go to", std::move(items), '0'));
}

// M: what you can do with the selected row (or the song playing), each with
// the key that does it directly, so the menu also teaches the keys.
void Shell::open_actions_menu(Screen* screen) {
    using spotify::ItemKind;
    const spotify::ListItem* selected = screen ? screen->selected_item() : nullptr;
    const auto& status = ctx_.engine.status();
    std::vector<MenuItem> items;
    if (selected && !is_song(selected) && !selected->uri.empty()) {
        // An album, playlist, artist or Liked Songs.
        const spotify::ListItem item = *selected;
        items.push_back({"Play", item.title, [this, item] { play_item(ctx_, item); }, 0, false, "Enter"});
        if (ctx_.engine.queue_available() && item.kind != ItemKind::Artist) {
            items.push_back({"Shuffle play", "In a random order",
                             [this, item] {
                                 ctx_.engine.play_list(item.uri, item.title, nullptr, -1, 1);
                             },
                             0});
        }
        items.push_back({"Play next", "Before the rest of Up Next", [this, item] { queue_item(ctx_, item, true); }, 0,
                         false, "Space"});
        items.push_back({"Add to queue", "At the end of Up Next", [this, item] { queue_item(ctx_, item, false); }, 0,
                         false, "P"});
        items.push_back({"Open", "Its songs", [this, item] { open_item(ctx_, item); }, 0});
        push(make_menu_screen(ctx_, item.title.empty() ? "More" : item.title, std::move(items), 'm'));
        return;
    }
    const bool playing = !selected;
    if (playing && !status.has_track) {
        items.push_back({"Sleep timer", sleep_timer_text(), [this] { open_sleep_menu(); }, 0});
        push(make_menu_screen(ctx_, "More", std::move(items), 'm'));
        return;
    }
    const std::string uri = selected ? selected->uri : status.track.uri;
    const std::string name = selected ? selected->title : status.track.name;
    if (spotify::kind_from_uri(uri) == ItemKind::Track) {
        items.push_back({"Like / unlike", "Liked Songs",
                         [this, uri, playing] {
                             if (playing) {
                                 tab_screen(Tab::NowPlaying).handle_key('9');
                                 return;
                             }
                             Shell* shell = this;
                             ctx_.engine.is_liked(uri, [this, shell, uri](bool ok, bool liked) {
                                 if (!ok) {
                                     shell->toast("Could not check Liked Songs", true);
                                     return;
                                 }
                                 ctx_.engine.set_liked(uri, !liked, [shell, uri](bool saved, bool value) {
                                     if (!saved) {
                                         shell->toast("Could not update Liked Songs", true);
                                         return;
                                     }
                                     shell->liked_changed(uri, value);
                                     shell->toast(value ? "Added to Liked Songs" : "Removed from Liked Songs", false,
                                                  1200);
                                 });
                             });
                         },
                         0, false, "9"});
        items.push_back({"Add to playlist\xE2\x80\xA6", "Or Liked Songs", [this, screen] { open_playlist_add(screen); },
                         0, false, "3"});
    }
    if (selected) {
        const spotify::ListItem item = *selected;
        items.push_back({"Play next", "Before the rest of Up Next", [this, item] { queue_item(ctx_, item, true); }, 0,
                         false, "Space"});
        items.push_back({"Add to queue", "At the end of Up Next", [this, item] { queue_item(ctx_, item, false); }, 0,
                         false, "P"});
    }
    items.push_back({"Go to album / artist\xE2\x80\xA6", name, [this, screen] { open_goto_menu(screen); }, 0, false, "0"});
    if (playing) {
        if (ctx_.lyrics) {
            items.push_back({"Lyrics", "For the song playing", [this] { push(make_lyrics_screen(ctx_)); }, 0, false,
                             "L"});
        }
        if (!status.context_uri.empty()) {
            items.push_back({"Playing from", status.context_name.empty() ? "The list it plays from" : status.context_name,
                             [this] { open_playing_context(); }, 0, false, "Q"});
        }
        items.push_back({"Sleep timer", sleep_timer_text(), [this] { open_sleep_menu(); }, 0});
    }
    push(make_menu_screen(ctx_, name.empty() ? "More" : name, std::move(items), 'm'));
}

std::string Shell::sleep_timer_text() const {
    const auto& q = ctx_.engine.queue_state();
    if (q.sleep_end_of_song) return "On: pauses at the end of this song";
    const int64_t left = q.sleep_at_epoch_ms > 0 ? q.sleep_at_epoch_ms - epoch_now_ms() : 0;
    if (left > 0) return "On: pauses in " + std::to_string((left + 59999) / 60000) + " min";
    return ctx_.engine.queue_available() ? "Off" : "Needs Up Next";
}

void Shell::open_sleep_menu() {
    if (!ctx_.engine.queue_available()) {
        toast("The sleep timer needs Up Next running", true);
        return;
    }
    Shell* shell = this;
    auto set = [this, shell](int minutes, bool end_of_song, std::string done_text) {
        return [this, shell, minutes, end_of_song, done_text] {
            ctx_.engine.set_sleep_timer(minutes, end_of_song, [shell, done_text](const spotify::HttpResponse& r) {
                shell->toast(r.ok() ? done_text : std::string("Could not set the sleep timer"), !r.ok());
            });
        };
    };
    std::vector<MenuItem> items;
    items.push_back({"Off", "Keep playing", set(0, false, "Sleep timer off"), 0});
    items.push_back({"End of this song", "Pause when it ends", set(0, true, "Pauses at the end of this song"), 0});
    for (int minutes : {15, 30, 60}) {
        items.push_back({std::to_string(minutes) + " minutes", "Then pause",
                         set(minutes, false, "Pauses in " + std::to_string(minutes) + " min"), 0});
    }
    push(make_menu_screen(ctx_, "Sleep timer", std::move(items)));
}

void Shell::open_artist(const spotify::ArtistRef& artist) {
    if (!artist.uri.empty()) {
        spotify::ListItem target;
        target.kind = spotify::ItemKind::Artist;
        target.uri = artist.uri;
        target.title = artist.name.empty() ? "Artist" : artist.name;
        open_item(ctx_, target);
        return;
    }
    if (artist.name.empty()) {
        toast("No artist for this song");
        return;
    }
    toast("Finding " + artist.name + "\xE2\x80\xA6", false, 1000);
    const std::string name = artist.name;
    ctx_.engine.search(spotify::SearchType::Artists, name, 0, 10, [this, name](const spotify::Page& page) {
        auto lower = [](std::string text) {
            for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return text;
        };
        // Only an artist with exactly this name: opening a different one is
        // worse than saying it wasn't found.
        const spotify::ListItem* match = nullptr;
        for (const auto& item : page.items) {
            if (lower(item.title) == lower(name)) {
                match = &item;
                break;
            }
        }
        if (!match || match->uri.empty()) {
            toast("Couldn't find " + name, true);
            return;
        }
        open_item(ctx_, *match);
    });
}

void Shell::open_setup(bool account_page) {
    setup_account_ = account_page;
    if (setup_requested_) {
        overlay_->on_status();
        refresh_chrome();
        return;
    }
    setup_requested_ = true;
    update_overlay();
    overlay_->on_status();
    refresh_chrome();
}

void Shell::close_setup(bool close_menu) {
    if (close_menu && setup_menu_ && !stack_.empty() && stack_.back().get() == setup_menu_) {
        pop();
    }
    if (!setup_requested_) return;
    setup_requested_ = false;
    update_overlay();
    overlay_->on_status();
    refresh_chrome();
}

void Shell::update_overlay() {
    const bool ready = ctx_.engine.state() == spotify::EngineState::Ready;
    const bool want_overlay = !ready || setup_requested_;
    if (want_overlay != overlay_active_) {
        overlay_active_ = want_overlay;
        if (ready && !was_ready_) {
            const auto& status = ctx_.engine.status();
            if (!status.username.empty()) {
                toast("Signed in as " + status.username, false, 2200);
            }
            // Nothing playing yet: start in the library rather than an empty player.
            if (!status.has_track) {
                stack_.clear();
                setup_menu_ = nullptr;
                tab_ = Tab::Library;
            }
        }
        show_visible();
    }
    if (ready) was_ready_ = true;
}

void Shell::sync_text_entry() {
    Screen* screen = overlay_active_ ? nullptr : visible_screen();
    platform::set_text_entry_active(screen && screen->wants_text_input());
}

void Shell::on_timer() {
    if (held_key_) {
        // Held seek / volume: again every 200 ms after the first 400 ms.
        const uint64_t now = spotify::monotonic_ms();
        Screen* screen = overlay_active_ ? nullptr : visible_screen();
        if (!screen || !screen->repeats_when_held(held_key_)) {
            held_key_ = 0;
        } else if (now - held_since_ms_ >= 400 && now - held_repeat_ms_ >= 200) {
            held_repeat_ms_ = now;
            screen->handle_key(held_key_);
        }
    }
    sync_text_entry();
    ctx_.engine.pump();
    ctx_.art.pump();
    if (ctx_.lyrics) ctx_.lyrics->pump();

    const uint64_t generation = ctx_.engine.status_generation();
    const bool status_changed = generation != seen_generation_;
    seen_generation_ = generation;
    if (status_changed) {
        update_overlay();
        if (overlay_active_) {
            overlay_->on_status();
        } else if (Screen* screen = visible_screen()) {
            screen->on_status();
        }
        // Library and playback on different Spotify accounts: say so once.
        const std::string other = ctx_.engine.soloist_other_account();
        if (!other.empty() && other != warned_account_) {
            toast("Soloist plays on another Spotify account than the library. K: sign in again", true, 6000);
        }
        warned_account_ = other;
        refresh_chrome();
    }

    // Surface errors Spotify Soloist reports for our commands.
    if (const spotify::SoloistState* soloist = ctx_.engine.soloist_state()) {
        if (soloist->error_count != seen_soloist_errors_) {
            if (soloist->error_count > seen_soloist_errors_ && !soloist->last_error.empty()) {
                toast("Soloist: " + soloist->last_error, true, 2500);
            }
            seen_soloist_errors_ = soloist->error_count;
        }
    }

    // An output picked in Settings (not Auto): keep ZeroSpot's sound there, e.g.
    // after Soloist restarts or the system moves it. Every 10 s while playing.
    if (ctx_.audio && ctx_.output != "auto" && !ctx_.engine.status().paused && ctx_.engine.status().has_track) {
        const uint64_t now = spotify::monotonic_ms();
        if (now - output_checked_ms_ >= 10000) {
            output_checked_ms_ = now;
            const auto snap = ctx_.audio->snapshot();
            const auto want = audio::output_kind_from_key(ctx_.output);
            bool there = false, available = false;
            for (const auto& sink : snap.sinks) {
                if (sink.kind == want && sink.available) available = true;
                if (sink.name == snap.our_sink && sink.kind == want) there = true;
            }
            if (snap.known && snap.playing && available && !there) {
                ctx_.audio->move_to(want);
            } else {
                ctx_.audio->refresh();
            }
        }
    }

    if (++tick_count_ % 2 == 0) {
        Screen* screen = overlay_active_ ? overlay_.get() : visible_screen();
        if (screen) screen->on_tick();
    }
}

void Shell::timer_cb(lv_timer_t* timer) {
    auto* shell = static_cast<Shell*>(lv_timer_get_user_data(timer));
    if (shell) shell->on_timer();
}

bool Shell::handle_global_key(uint32_t key, Screen* screen) {
    const bool typing = screen && screen->wants_text_input();
    // Tab opens Search and closes it again, also while typing (on Gh0st OS
    // a quick press is ours; holding Tab is the system's).
    if (key == LV_KEY_NEXT || key == LV_KEY_PREV || key == '\t') {
        toggle_section(Tab::Search);
        return true;
    }
    // Fn + H: show / hide the help (Keys & tips), as the CardputerZero key spec asks.
    if (key == platform::kKeyHelp) {
        if (screen && screen->captures_key(key)) return false; // the help page closes itself
        push(make_help_screen(ctx_, screen));
        return true;
    }
    // Hardware media keys work everywhere, even while typing a search.
    if (key == platform::kKeyMediaPrev || key == platform::kKeyMediaNext) {
        if (ctx_.engine.status().has_track) {
            key == platform::kKeyMediaNext ? ctx_.engine.next() : ctx_.engine.prev();
        }
        return true;
    }
    if (key == platform::kKeyMediaMute) {
        auto& engine = ctx_.engine;
        if (volume_before_mute_ >= 0 && engine.status().volume == 0) {
            engine.set_volume(volume_before_mute_, false);
            toast("Volume " + std::to_string(engine.status().volume_percent()) + "%", false, 900);
            volume_before_mute_ = -1;
        } else {
            volume_before_mute_ = engine.status().volume;
            engine.set_volume(0, false);
            toast("Muted", false, 900);
        }
        if (Screen* visible = visible_screen()) visible->on_status();
        return true;
    }
    if (typing) {
        return false;
    }
    // 1 opens Up Next, 2 Your Library; the same key again closes it.
    if (key == '1') {
        toggle_section(Tab::Queue);
        return true;
    }
    if (key == '2') {
        toggle_section(Tab::Library);
        return true;
    }
    const bool captured = screen && screen->captures_key(key);
    // H: Keys & tips, from any screen (Fn + H works while typing too).
    if ((key == 'h' || key == 'H') && !captured) {
        push(make_help_screen(ctx_, screen));
        return true;
    }
    // Go to (nothing starts playing): 0 the menu (album / artists / playlist),
    // A the album of the selected song (or the one playing).
    if (key == '0' && !captured) {
        open_goto_menu(screen);
        return true;
    }
    if ((key == 'a' || key == 'A') && !captured) {
        open_album_or_artist(true, screen);
        return true;
    }
    // 3 adds the song playing now to a playlist (not on Search).
    if (key == '3' && !(tab_ == Tab::Search && stack_.empty()) &&
        !(screen && screen->captures_key(key))) {
        open_playlist_add(screen);
        return true;
    }
    // 4-9 are the playback buttons everywhere except on the Search screen
    // (4 shuffle, 5 previous, 6 play/pause, 7 next, 8 repeat, 9 like). Now
    // Playing owns them; bring it up to date first, it may be hidden.
    const bool on_search = tab_ == Tab::Search && stack_.empty();
    if (key >= '4' && key <= '9' && !on_search) {
        Screen& now_playing = tab_screen(Tab::NowPlaying);
        if (&now_playing != screen) now_playing.on_status();
        if (!now_playing.handle_key(key)) toast("Nothing playing");
        if (Screen* visible = visible_screen()) visible->on_status();
        return true;
    }
    // M: what you can do with the selected row or the song playing.
    if ((key == 'm' || key == 'M') && !captured) {
        open_actions_menu(screen);
        return true;
    }
    // K: Settings (Soloist API key, Spotify account, key bar), from any screen.
    if ((key == 'k' || key == 'K') && !captured) {
        open_setup_menu();
        return true;
    }
    auto& engine = ctx_.engine;
    if (key == ' ' && !captured) {
        if (!engine.status().has_track) {
            toast("Nothing to play yet");
        } else {
            engine.play_pause();
            if (Screen* visible = visible_screen()) visible->on_status();
        }
        return true;
    }
    if (key == '-' || key == '=' || key == '+') {
        const int steps = std::max(1, engine.status().volume_steps / 20); // 5%
        engine.set_volume(key == '-' ? -steps : steps, true);
        toast("Volume " + std::to_string(engine.status().volume_percent()) + "%", false, 900);
        if (Screen* visible = visible_screen()) visible->on_status();
        return true;
    }
    return false;
}

bool Shell::handle_key(uint32_t key, bool long_pressed) {
    if (!long_pressed) {
        Screen* screen = overlay_active_ ? nullptr : visible_screen();
        const bool repeats = screen && screen->repeats_when_held(key);
        if (repeats && held_key_ == key) return true; // the keyboard's own repeat: the timer paces it
        held_key_ = repeats ? key : 0;
        held_since_ms_ = held_repeat_ms_ = spotify::monotonic_ms();
    }
    const bool handled = route_key(key, long_pressed);
    sync_text_entry();
    return handled;
}

bool Shell::route_key(uint32_t key, bool long_pressed) {
    // Esc held 3 s closes ZeroSpot. On Gh0st OS the OS does that itself.
    if (key == platform::kKeyCloseHold) {
        if (!ctx_.gh0st) close_app();
        return true;
    }
    // Full-screen cover: O or Esc close it; playback keys still work.
    if (cover_open()) {
        if (key == 'o' || key == 'O' || key == LV_KEY_ESC) {
            if (!long_pressed) hide_cover();
            return true;
        }
        const bool playback = (key >= '4' && key <= '9') || key == ' ' || key == '-' || key == '=' ||
                              key == '+' || key == platform::kKeyMediaPrev || key == platform::kKeyMediaNext ||
                              key == platform::kKeyMediaMute;
        if (!playback || long_pressed) return true;
    }
    if (key == platform::kKeyToggleHints) {
        if (!long_pressed) toggle_hints();
        return true;
    }
    if (key == platform::kKeyPrintScreen) {
        if (!long_pressed) {
            const auto result = platform::screenshot::capture_active_screen();
            if (result.success) {
                toast("Saved " + result.path, false, 3000);
            } else {
                toast("Screenshot failed: " + result.error, true);
            }
        }
        return true;
    }

    if (long_pressed) {
        if (key == LV_KEY_ESC) {
            // Gh0st OS shows its own "closing" strip while Esc is held.
            if (!ctx_.gh0st && !quitting_) {
                toast_->show("Keep holding Esc to close ZeroSpot\nThe music stops.", ToastTone::Warning, 2600);
            }
        } else if (!overlay_active_) {
            if (Screen* screen = visible_screen()) screen->handle_long_press(key);
        }
        return true;
    }

    if (overlay_active_) {
        if (overlay_->handle_key(key)) return true;
        if (key == LV_KEY_ESC) return esc_at_top();
        return false;
    }

    Screen* screen = visible_screen();
    if (handle_global_key(key, screen)) {
        return true;
    }
    if (screen && screen->handle_key(key)) {
        refresh_chrome();
        return true;
    }
    if (key == LV_KEY_ESC) {
        if (!stack_.empty()) {
            pop();
            return true;
        }
        if (tab_ != Tab::NowPlaying) {
            switch_tab(Tab::NowPlaying);
            return true;
        }
        return esc_at_top();
    }
    return false;
}

// Esc on the first page: say how to close (hold Esc). Gh0st OS shows its
// own hint for that.
bool Shell::esc_at_top() {
    if (ctx_.gh0st) {
        if (ctx_.close_hint) ctx_.close_hint();
        return true;
    }
    toast_->show("Hold Esc to close ZeroSpot", ToastTone::Default, 1500);
    return true;
}

// Closing ZeroSpot stops its helpers, and with them the music.
void Shell::close_app() {
    if (quitting_) return;
    quitting_ = true;
    toast_->show("Closing ZeroSpot\xE2\x80\xA6", ToastTone::Default, 2000);
    lv_timer_t* timer = lv_timer_create(
        [](lv_timer_t* t) {
            // repeat count 1: LVGL deletes the timer after this call
            static_cast<Shell*>(lv_timer_get_user_data(t))->ctx_.view_model.request_quit();
        },
        150, this);
    lv_timer_set_repeat_count(timer, 1);
}

void Shell::handle_key_release(uint32_t key) {
    if (key == held_key_) held_key_ = 0;
    if (!overlay_active_) {
        if (Screen* screen = visible_screen()) screen->handle_key_release(key);
    }
}

} // namespace player
