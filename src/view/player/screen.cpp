/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "screen.h"

#include <vector>

#include "engine_client.h"
#include "screens.h"
#include "shell.h"

namespace player {

Screen::~Screen() {
    alive_.reset();
    if (root_ && lv_obj_is_valid(root_)) {
        lv_obj_delete(root_);
    }
    root_ = nullptr;
}

namespace {
int g_content_h = kContentH;
}

int Screen::content_height() {
    return g_content_h;
}

void Screen::set_content_height(int h) {
    g_content_h = h;
}

void Screen::relayout(int h) {
    if (!root_) return;
    lv_obj_set_height(root_, h);
    on_relayout(h, h - kContentH);
}

void Screen::create(lv_obj_t* parent) {
    if (root_) return;
    root_ = make_box(parent, 0, 0, kWidth, kContentH);
    lv_obj_set_style_bg_color(root_, lv_color_hex(colors::kBackground), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    build(root_);
    if (g_content_h != kContentH) relayout(g_content_h);
}

void Screen::set_visible(bool visible) {
    set_hidden(root_, !visible);
}

std::string key_hint(const char* key, const char* action) {
    std::string out = "#1ed760 ";
    out += key;
    out += "# ";
    out += action;
    return out;
}

void open_item(UiContext& ctx, const spotify::ListItem& item, const std::string& focus_uri,
               const std::string& focus_title) {
    using spotify::ItemKind;
    switch (item.kind) {
        case ItemKind::Track:
        case ItemKind::Episode:
            play_item(ctx, item);
            return;
        case ItemKind::Liked: {
            const std::string user = ctx.engine.status().username;
            const std::string play_uri =
                user.empty() ? "spotify:collection:tracks" : "spotify:user:" + user + ":collection";
            ctx.shell->push(make_track_list_screen(ctx, "spotify:collection:tracks", play_uri,
                                                   "Liked Songs", item.kind, false, focus_uri, focus_title));
            return;
        }
        default:
            ctx.shell->push(make_track_list_screen(ctx, item.uri, item.uri, item.title, item.kind, item.editable,
                                                   focus_uri, focus_title));
            return;
    }
}

void play_item(UiContext& ctx, const spotify::ListItem& item) {
    if (item.uri.empty()) return;
    if (item.kind == spotify::ItemKind::Liked && ctx.engine.soloist_mode() && !ctx.engine.queue_state().reachable) {
        // Soloist alone can't play Liked Songs: pick from the list.
        open_item(ctx, item);
        return;
    }
    std::string uri = item.uri;
    if (item.kind == spotify::ItemKind::Liked && !ctx.engine.soloist_mode()) {
        const std::string user = ctx.engine.status().username;
        uri = user.empty() ? "spotify:collection:tracks" : "spotify:user:" + user + ":collection";
    }
    Shell* shell = ctx.shell;
    const std::string title = item.title;
    auto report = [shell](const spotify::HttpResponse& response) {
        if (!response.ok()) {
            shell->toast(response.status == 0 ? "Playback isn't connected"
                                              : "Could not play: HTTP " + std::to_string(response.status),
                         true);
        }
    };
    if (item.kind == spotify::ItemKind::Track || item.kind == spotify::ItemKind::Episode) {
        ctx.engine.play_track(item, report);
    } else {
        ctx.engine.play_list(uri, title, nullptr, -1, -1, report);
    }
    shell->toast("Playing " + title);
}

std::string hint_bar(std::initializer_list<std::string> parts) {
    std::vector<std::string> shown;
    size_t visible = 0;
    for (const auto& part : parts) {
        if (part.empty()) continue;
        shown.push_back(part);
        // Count what's drawn: no recolor markup, one per UTF-8 character.
        for (size_t i = 0; i < part.size(); ++i) {
            if (part[i] == '#') {
                if (i + 7 < part.size() && part[i + 7] == ' ' && part.compare(i + 1, 6, "1ed760") == 0) i += 7;
                continue;
            }
            if ((static_cast<unsigned char>(part[i]) & 0xC0) != 0x80) ++visible;
        }
    }
    const std::string gap = visible + shown.size() * 2 <= 56 ? "  " : " ";
    std::string out;
    for (const auto& part : shown) out += (out.empty() ? "" : gap) + part;
    return out;
}

std::string song_key_hints() {
    return key_hint("Enter", "Play") + " " + key_hint("Space", "Play next") + " " + key_hint("P", "Queue");
}

bool restart_if_playing(UiContext& ctx, const spotify::ListItem& item) {
    const auto& status = ctx.engine.status();
    if (!is_song(&item) || !status.has_track || item.uri.empty() || item.uri != status.track.uri) return false;
    ctx.engine.restart_song();
    ctx.shell->toast("From the start: " + item.title, false, 1200);
    return true;
}

bool is_song(const spotify::ListItem* item) {
    return item && (item->kind == spotify::ItemKind::Track || item->kind == spotify::ItemKind::Episode);
}

void queue_item(UiContext& ctx, const spotify::ListItem& item, bool next) {
    using spotify::ItemKind;
    Shell* shell = ctx.shell;
    if (item.kind == ItemKind::Playlist || item.kind == ItemKind::Album || item.kind == ItemKind::Liked ||
        item.kind == ItemKind::Artist) {
        // A whole list: its songs go to the end of Up Next, or next (Space),
        // or it plays, if nothing is playing.
        const std::string title = item.title;
        const bool queues = ctx.engine.queue_available();
        // Spotify playing its own list (the phone's, or its autoplay): the
        // list starts after the current song, then Up Next takes over.
        const bool after_song = queues && !ctx.engine.queue_driving() && ctx.engine.status().has_track;
        ctx.engine.add_list_to_queue(item.uri, title, next,
                                     [shell, title, queues, next, after_song](const spotify::HttpResponse& response) {
            if (response.ok()) {
                shell->toast(!queues     ? "Playing " + title
                             : after_song ? "Plays after this song: " + title
                             : next       ? "Plays next: all of " + title
                                          : "Queued all of " + title);
            } else {
                shell->toast("Could not queue (HTTP " + std::to_string(response.status) + ")", true);
            }
        });
        return;
    }
    if (item.kind != ItemKind::Track && item.kind != ItemKind::Episode) {
        ctx.shell->toast("Only songs and lists can be queued");
        return;
    }
    const std::string title = item.title;
    ctx.engine.add_to_queue(item, next, [shell, title, next](const spotify::HttpResponse& response) {
        if (response.ok()) {
            shell->toast((next ? "Plays next: " : "Queued: ") + title);
        } else {
            shell->toast("Could not queue (HTTP " + std::to_string(response.status) + ")", true);
        }
    });
}

} // namespace player
