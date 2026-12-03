/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "screen.h"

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
    if (item.kind == spotify::ItemKind::Liked && ctx.engine.soloist_mode()) {
        // Soloist plays Liked Songs from the song list (see TrackListScreen).
        open_item(ctx, item);
        return;
    }
    std::string uri = item.uri;
    if (item.kind == spotify::ItemKind::Liked) {
        const std::string user = ctx.engine.status().username;
        uri = user.empty() ? "spotify:collection:tracks" : "spotify:user:" + user + ":collection";
    }
    Shell* shell = ctx.shell;
    const std::string title = item.title;
    ctx.engine.play(uri, "", [shell, title](const spotify::HttpResponse& response) {
        if (!response.ok()) {
            shell->toast("Could not play: HTTP " + std::to_string(response.status), true);
        }
    });
    ctx.engine.remember_started_list(uri, title);
    shell->toast("Playing " + title);
}

void queue_item(UiContext& ctx, const spotify::ListItem& item) {
    using spotify::ItemKind;
    if (item.kind != ItemKind::Track && item.kind != ItemKind::Episode) {
        ctx.shell->toast("Only songs can be queued");
        return;
    }
    Shell* shell = ctx.shell;
    const std::string title = item.title;
    ctx.engine.add_to_queue(item.uri, [shell, title](const spotify::HttpResponse& response) {
        if (response.ok()) {
            shell->toast("Queued " + title);
        } else {
            shell->toast("Could not queue (HTTP " + std::to_string(response.status) + ")", true);
        }
    });
}

} // namespace player
