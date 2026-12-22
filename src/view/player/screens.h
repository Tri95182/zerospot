/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "models.h"
#include "screen.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace player {

std::unique_ptr<Screen> make_now_playing_screen(UiContext& ctx);
std::unique_ptr<Screen> make_library_screen(UiContext& ctx);
std::unique_ptr<Screen> make_search_screen(UiContext& ctx);
std::unique_ptr<Screen> make_queue_screen(UiContext& ctx);
std::unique_ptr<Screen> make_pairing_screen(UiContext& ctx);
std::unique_ptr<Screen> make_lyrics_screen(UiContext& ctx);
// Keys & tips: the keys of the screen it was opened from (`from`) first,
// then the keys that work everywhere, then tips.
std::unique_ptr<Screen> make_help_screen(UiContext& ctx, const Screen* from = nullptr);
std::unique_ptr<Screen> make_playlist_add_screen(UiContext& ctx, const spotify::Track& track);

// A short menu (Go to, Settings). Enter runs the selected item's action,
// after closing the menu unless keep_menu; `shortcut` (a key) runs it directly.
// close_key (if set) closes the menu, like Esc.
struct MenuItem {
    std::string title;
    std::string subtitle;
    std::function<void()> action;
    uint32_t shortcut{0};
    bool keep_menu{false};
    // Shown at the right of the row instead of the shortcut (e.g. "Space":
    // the key that does it elsewhere; the menu itself doesn't take it).
    std::string key_label;
};
// K: Settings (volume levelling, sleep timer, output, USB bit depth, album
// art, lyrics, key bar, account, storage, versions).
std::unique_ptr<Screen> make_settings_screen(UiContext& ctx);
std::unique_ptr<Screen> make_menu_screen(UiContext& ctx, std::string title, std::vector<MenuItem> items,
                                         uint32_t close_key = 0);

// A context's songs. list_uri is what /context/tracks enumerates, play_uri
// what /player/play starts (they differ only for Liked Songs).
std::unique_ptr<Screen> make_track_list_screen(UiContext& ctx,
                                               std::string list_uri,
                                               std::string play_uri,
                                               std::string title,
                                               spotify::ItemKind kind,
                                               bool editable = false,
                                               std::string focus_uri = "",
                                               std::string focus_title = "");

// Opens the right screen for a container item (album, playlist, artist,
// Liked Songs) or plays a track directly. Shared by library and search.
// focus_uri / focus_title: the song to highlight in the list that opens
// (the uri first, else a song with that title).
void open_item(UiContext& ctx, const spotify::ListItem& item, const std::string& focus_uri = "",
               const std::string& focus_title = "");
// Plays an item immediately (containers start from their first track).
void play_item(UiContext& ctx, const spotify::ListItem& item);
// Adds a song to Up Next: at the end of your queued songs, or (next) first.
void queue_item(UiContext& ctx, const spotify::ListItem& item, bool next = false);
// The song keys, the same in every list of songs (Up Next included):
// Enter play, Space play next, P add to the queue, Del remove.
std::string song_key_hints();
// ◀ ▶ on Now Playing and Lyrics; held, they repeat.
constexpr int kSeekStepMs = 5000;
bool is_song(const spotify::ListItem* item);
// Enter on the song playing: from the start. True if it was that song.
bool restart_if_playing(UiContext& ctx, const spotify::ListItem& item);

} // namespace player
