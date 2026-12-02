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
std::unique_ptr<Screen> make_help_screen(UiContext& ctx);
std::unique_ptr<Screen> make_playlist_add_screen(UiContext& ctx, const spotify::Track& track);

// A short menu (Go to, Spotify setup). Enter runs the selected item's action,
// after closing the menu unless keep_menu; `shortcut` (a key) runs it directly.
// close_key (if set) closes the menu, like Esc.
struct MenuItem {
    std::string title;
    std::string subtitle;
    std::function<void()> action;
    uint32_t shortcut{0};
    bool keep_menu{false};
};
std::unique_ptr<Screen> make_menu_screen(UiContext& ctx, std::string title, std::vector<MenuItem> items,
                                         uint32_t close_key = 0);

// A context's songs. list_uri is what /context/tracks enumerates, play_uri
// what /player/play starts (they differ only for Liked Songs).
std::unique_ptr<Screen> make_track_list_screen(UiContext& ctx,
                                               std::string list_uri,
                                               std::string play_uri,
                                               std::string title,
                                               spotify::ItemKind kind,
                                               bool editable = false);

// Opens the right screen for a container item (album, playlist, artist,
// Liked Songs) or plays a track directly. Shared by library and search.
void open_item(UiContext& ctx, const spotify::ListItem& item);
// Plays an item immediately (containers start from their first track).
void play_item(UiContext& ctx, const spotify::ListItem& item);
void queue_item(UiContext& ctx, const spotify::ListItem& item);

} // namespace player
