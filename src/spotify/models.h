/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace spotify {

// One artist on a song (uri may be empty when the source left it out).
struct ArtistRef {
    std::string uri;
    std::string name;
};

struct Track {
    std::string uri;
    std::string name;
    std::string artists;   // joined with ", "
    std::string album;
    std::string album_uri;
    std::string artist_uri; // first artist
    std::vector<ArtistRef> artist_list; // every artist, in order
    std::string cover_url;
    int64_t position_ms{0};
    int64_t duration_ms{0};
};

enum class EngineState {
    Unreachable,  // the engine service is not answering on localhost
    NeedsPairing, // waiting for the user to approve the device code
    LoggingIn,    // credentials exist (or zeroconf), session not up yet
    PlaybackOffline,      // Soloist mode: the Soloist service is not running
    PlaybackNeedsConnect, // Soloist mode: Soloist is not linked to the account yet
    Ready,        // logged in to Spotify
};

struct PairingInfo {
    std::string url;
    std::string code;
    std::string expires_at; // RFC 3339
};

struct PlayerStatus {
    std::string username;
    std::string device_name;
    std::string context_uri;
    std::string context_name;
    bool stopped{true};
    bool paused{true};
    bool buffering{false};
    int volume{0};
    int volume_steps{100};
    bool repeat_context{false};
    bool repeat_track{false};
    bool shuffle{false};
    // What the player allows right now (Soloist's available_actions). With
    // Soloist, a single song started with a queue has no playlist to shuffle.
    bool can_shuffle{true};
    bool can_repeat{true};
    // Autoplay is playing (Spotify's own, or Up Next's): no shuffle, repeat
    // can only be "one" (Up Next does it; Spotify ignores repeat there).
    bool in_autoplay{false};
    // The stream's quality as Spotify sends it (Soloist): "Lossless · 24-bit",
    // "High"..., empty when unknown. See quality_label().
    std::string quality;
    bool has_track{false};
    Track track;
    bool has_next{false};
    Track next_track;
    uint64_t received_at_ms{0}; // monotonic time the snapshot was taken

    int volume_percent() const {
        return volume_steps > 0 ? (volume * 100 + volume_steps / 2) / volume_steps : 0;
    }
};

enum class ItemKind {
    Track,
    Episode,
    Album,
    Artist,
    Playlist,
    Show,
    Liked,    // the user's Liked Songs collection
    PlayAll,  // synthetic "play this context" row in a track list
    Shuffle,  // synthetic "shuffle this context" row in a track list
    NewPlaylist, // synthetic "new playlist" row in the add-to-playlist list
};

struct ListItem {
    ItemKind kind{ItemKind::Track};
    std::string uri;
    std::string title;
    std::string subtitle;
    std::string image_url;
    int64_t duration_ms{0};
    bool placeholder{false}; // metadata not resolved yet
    bool editable{false};    // playlists: the user may add songs to it
    // Songs: where 0 (album) and 2 (artist) go.
    std::string album_uri;
    std::string album_name;
    std::string artist_uri;
    std::string artist_name;
    std::vector<ArtistRef> artists; // songs: every artist (Go to lists them all)
    std::string uid; // queue entries: Soloist's id for this entry
    std::string source; // Soloist queue entries: queue | context | autoplay
};

struct Page {
    int http_status{0};  // 0 = engine unreachable
    std::string error;   // human readable, empty on success
    int total{0};
    int offset{0};
    bool ready{true};    // /context/tracks: enumeration finished
    int cached{0};       // /context/tracks: entries with metadata
    int current{-1};     // queue: index of the song playing (played songs above)
    std::vector<ListItem> items;

    bool ok() const { return error.empty() && http_status >= 200 && http_status < 300; }
};

enum class SearchType { Tracks, Albums, Artists, Playlists };

const char* search_type_label(SearchType type);
const char* search_type_path(SearchType type);
ItemKind kind_from_uri(const std::string& uri);
std::string format_duration(int64_t ms);

} // namespace spotify
