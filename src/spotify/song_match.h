/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

// Is the song Soloist plays the same as one from a list? By Spotify id.
// Spotify can play a song under another id than the list's (the same
// recording "relinked" for this market); only then do we compare details,
// and never the name alone: the name, the first artist and the length
// (within 3 s) must all agree where both sides know them, and at least one
// of artist and length must be known. Two different songs called "Intro"
// don't match.

#include "models.h"

#include <cstdint>
#include <cstdlib>
#include <string>

namespace spotify {

inline std::string first_artist_of(const ListItem& item) {
    if (!item.artists.empty() && !item.artists.front().name.empty()) return item.artists.front().name;
    return item.artist_name;
}

inline std::string first_artist_of(const Track& track) {
    if (!track.artist_list.empty() && !track.artist_list.front().name.empty()) return track.artist_list.front().name;
    const size_t comma = track.artists.find(", ");
    return comma == std::string::npos ? track.artists : track.artists.substr(0, comma);
}

// The same recording under another id (relinked): details agree.
inline bool same_recording(const ListItem& ours, const Track& played) {
    if (ours.title.empty() || played.name.empty() || ours.title != played.name) return false;
    const std::string a = first_artist_of(ours);
    const std::string b = first_artist_of(played);
    const bool artist_known = !a.empty() && !b.empty();
    const bool length_known = ours.duration_ms > 0 && played.duration_ms > 0;
    if (!artist_known && !length_known) return false; // the name alone isn't enough
    if (artist_known && a != b) return false;
    if (length_known && std::llabs(ours.duration_ms - played.duration_ms) > 3000) return false;
    return true;
}

// Two list entries (e.g. a song started before its list loaded, found in
// the list): id, or the same recording by details.
inline bool same_song(const ListItem& a, const ListItem& b) {
    if (a.uri.empty() || b.uri.empty()) return false;
    if (a.uri == b.uri) return true;
    Track t;
    t.uri = b.uri;
    t.name = b.title;
    t.duration_ms = b.duration_ms;
    t.artists = first_artist_of(b);
    return same_recording(a, t);
}

inline bool same_song(const ListItem& ours, const Track& played) {
    if (ours.uri.empty() || played.uri.empty()) return false;
    return ours.uri == played.uri || same_recording(ours, played);
}

} // namespace spotify
