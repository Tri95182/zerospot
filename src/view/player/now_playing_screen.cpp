/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "art_cache.h"
#include "engine_client.h"
#include "screens.h"
#include "shell.h"
#include "ui_const.h"

#include <algorithm>
#include <map>
#include <vector>

namespace player {
namespace {

using spotify::PlayerStatus;

constexpr int kArt = 84;
// Controls sit right above the keys that press them: 4 shuffle, 5 previous,
// 6 play/pause, 7 next, 8 repeat (centres from the CardputerZero key spec).
constexpr int kKeyX[5] = {49, 105, 161, 217, 273};
constexpr int kTextX = 8 + kArt + 10; // 102
constexpr int kVolW = 4;                                 // vertical volume bar
constexpr int kVolX = kWidth - 8 - kVolW;
constexpr int kTextW = kVolX - 8 - kTextX;

class NowPlayingScreen final : public Screen {
public:
    explicit NowPlayingScreen(UiContext& ctx) : Screen(ctx) {}

    std::string title() const override { return "Now Playing"; }

    std::vector<KeyTip> screen_keys() const override {
        return {{"\xE2\x96\xB2 \xE2\x96\xBC", "Volume (hold to keep going)."},
                {"\xE2\x97\x80 \xE2\x96\xB6", "Seek 5 s back / ahead (hold to keep going)."},
                {"Enter / 6 / Space", "Play / pause."},
                {"L / O", "Lyrics / full-screen cover (the same key closes them)."},
                {"Q", "Open the playlist, album or artist you're playing from."},
                {"3 / 9", "Add To (Liked Songs or a playlist) / like."}};
    }

    // Held ◀ ▶ keep seeking, held ▲ ▼ keep changing the volume.
    bool repeats_when_held(uint32_t key) const override {
        return ctx_.engine.status().has_track &&
               (is_left_key(key) || is_right_key(key) || is_up_key(key) || is_down_key(key));
    }

    std::string hints() const override {
        if (!ctx_.engine.status().has_track) {
            return hint_bar({key_hint("1", "Up Next"), key_hint("2", "Library"), key_hint("Tab", "Search"),
                             key_hint("H", "Help")});
        }
        // The controls carry their keys (3-9) on screen; the bar lists what
        // has no icon. Q opens what the song plays from.
        const auto& status = ctx_.engine.status();
        const auto kind = status.context_uri.empty() ? spotify::ItemKind::Track
                                                     : spotify::kind_from_uri(status.context_uri);
        const char* from = kind == spotify::ItemKind::Album    ? "Album"
                           : kind == spotify::ItemKind::Artist ? "Artist"
                                                               : "Playlist";
        return hint_bar({key_hint("L", "Lyrics"), key_hint("0", "Go to"), key_hint("Q", from),
                         key_hint("1", "Up Next"), key_hint("2", "Library"), key_hint("Tab", "Search"),
                         key_hint("H", "Help")});
    }

    bool handle_key(uint32_t key) override {
        auto& engine = ctx_.engine;
        const PlayerStatus& status = engine.status();
        if (!status.has_track) {
            return false;
        }
        if (key == 'q' || key == 'Q') { // the playlist / album / artist you're playing from
            ctx_.shell->open_playing_context();
            return true;
        }
        if (is_enter_key(key) || key == '6') {
            engine.play_pause();
            on_status();
            return true;
        }
        if (key == '5') {
            engine.prev();
            return true;
        }
        if (key == '7') {
            engine.next();
            return true;
        }
        if (is_left_key(key) || is_right_key(key)) {
            engine.seek(is_left_key(key) ? -kSeekStepMs : kSeekStepMs, true);
            on_tick();
            return true;
        }
        if (is_up_key(key) || is_down_key(key)) {
            const int steps = std::max(1, status.volume_steps / 20);
            engine.set_volume(is_up_key(key) ? steps : -steps, true);
            on_status();
            return true;
        }
        if (key == '4') {
            const uint64_t now = spotify::monotonic_ms();
            // No shuffle during Spotify's autoplay.
            if (status.in_autoplay) {
                ctx_.shell->toast("Shuffle isn't available during autoplay", true, 2000);
                return true;
            }
            if (!status.can_shuffle) {
                ctx_.shell->toast(ctx_.engine.queue_driving() ? "Shuffle works while a playlist or album plays"
                                                              : "Shuffle isn't available during autoplay",
                                  true, 2000);
                return true;
            }
            const bool want = !status.shuffle;
            engine.set_shuffle(want);
            ctx_.shell->toast(want ? "Shuffle on" : "Shuffle off", false, 900);
            check_ = Check{Check::Shuffle, want, false, false, now + 2500};
            errors_seen_ = soloist_errors();
            on_status();
            return true;
        }
        if (key == '8') {
            // Where Spotify won't repeat (its autoplay), Up Next does repeat one.
            if (!status.can_repeat && !ctx_.engine.queue_available()) {
                ctx_.shell->toast("Repeat isn't available for what's playing", true, 1800);
                return true;
            }
            // off -> repeat all -> repeat one -> off. A song started with a
            // queue (no playlist playing), or Spotify's autoplay, has nothing
            // to "repeat all".
            const bool single = status.context_uri.empty() || status.in_autoplay;
            bool ctx = false, track = false;
            if (!status.repeat_context && !status.repeat_track) {
                if (single) track = true; else ctx = true;
            } else if (status.repeat_context && !status.repeat_track) {
                track = true;
            }
            engine.set_repeat(ctx || track, track);
            ctx_.shell->toast(track ? "Repeat one" : ctx ? "Repeat all" : "Repeat off", false, 900);
            check_ = Check{Check::Repeat, false, ctx, track, spotify::monotonic_ms() + 2500};
            errors_seen_ = soloist_errors();
            on_status();
            return true;
        }
        if (key == '9') {
            toggle_like();
            return true;
        }
        if ((key == 'o' || key == 'O') && ctx_.shell) {
            ctx_.shell->show_cover(art_src_, art_color_); // full-screen cover
            return true;
        }
        if ((key == 'l' || key == 'L') && ctx_.lyrics && ctx_.shell) {
            ctx_.shell->push(make_lyrics_screen(ctx_));
            return true;
        }
        return false;
    }

    void on_status() override {
        const PlayerStatus& status = ctx_.engine.status();
        set_hidden(empty_, status.has_track);
        set_hidden(player_, !status.has_track);
        if (!status.has_track) {
            return;
        }

        const auto& track = status.track;
        if (track.uri != shown_uri_) {
            shown_uri_ = track.uri;
            lv_label_set_text(title_, track.name.c_str());
            lv_label_set_text(artist_, track.artists.c_str());
            lv_label_set_text(album_, track.album.c_str());
            liked_ = false;
            like_known_ = false;
            check_like();
            refresh_like();
            update_art(track);
        }

        // "Playing from" names the real list, or isn't shown: never a bare
        // "Playlist" (Soloist often leaves the name out).
        std::string context = status.context_name;
        if (context.empty() && !status.context_uri.empty()) {
            switch (spotify::kind_from_uri(status.context_uri)) {
                case spotify::ItemKind::Album: context = track.album; break;
                case spotify::ItemKind::Artist:
                    context = track.artist_list.empty() ? track.artists : track.artist_list.front().name;
                    break;
                case spotify::ItemKind::Liked: context = "Liked Songs"; break;
                case spotify::ItemKind::Playlist: context = playlist_name(status.context_uri); break;
                default: break;
            }
        }
        const bool from = !context.empty();
        if (!from) context = status.device_name.empty() ? "Spotify" : status.device_name;
        // Section label in accent green, the playlist/album name in full
        // brightness. Two plain labels (no recolor markup), so names with '#'
        // like "#1 Hits" show as they are.
        lv_label_set_text(context_label_, status.buffering ? "BUFFERING\xE2\x80\xA6" : from ? "PLAYING FROM" : "PLAYING ON");
        lv_label_set_text(context_name_, context.c_str());

        lv_label_set_text(play_icon_, status.paused || status.stopped ? view::ICON_PLAY : view::ICON_PAUSE);
        lv_obj_set_style_text_color(shuffle_, lv_color_hex(status.shuffle       ? colors::kAccent
                                                           : status.can_shuffle ? colors::kTextDim
                                                                                : colors::kTextFaint), 0);
        lv_label_set_text(repeat_, status.repeat_track ? view::ICON_REPEAT_ONCE : view::ICON_REPEAT);
        lv_obj_set_style_text_color(repeat_, lv_color_hex(status.repeat_context || status.repeat_track ? colors::kAccent
                                                          : status.can_repeat                         ? colors::kTextDim
                                                                                                      : colors::kTextFaint), 0);

        const int volume = status.volume_percent();
        lv_bar_set_value(volume_bar_, volume, LV_ANIM_OFF);

        on_tick();
    }

    uint64_t soloist_errors() const {
        const auto* st = ctx_.engine.soloist_state();
        return st ? st->error_count : 0;
    }

    void verify_change(const PlayerStatus& status) {
        if (check_.kind == Check::None) return;
        const auto* st = ctx_.engine.soloist_state();
        // An error from Spotify about the command: show it.
        if (st && st->error_count > errors_seen_) {
            errors_seen_ = st->error_count;
            const Check::Kind kind = check_.kind;
            check_ = Check{};
            ctx_.shell->toast(std::string(kind == Check::Shuffle ? "Shuffle" : "Repeat") + " didn't change: " +
                                  st->last_error,
                              true, 2500);
            on_status();
            return;
        }
        if (spotify::monotonic_ms() < check_.at_ms) return;
        const Check check = check_;
        check_ = Check{};
        const bool refused =
            (check.kind == Check::Shuffle && status.shuffle != check.shuffle) ||
            (check.kind == Check::Repeat &&
             (status.repeat_context != check.repeat_context || status.repeat_track != check.repeat_track));
        if (refused) {
            if (check.kind == Check::Shuffle) {
                // Spotify ignores shuffle in its own autoplay.
                ctx_.shell->toast("Shuffle isn't available during autoplay", true, 1800);
            } else {
                ctx_.shell->toast("Spotify didn't change repeat for what's playing", true, 1800);
            }
        }
        on_status();
    }

    void on_show() override {
        // Back on Now Playing: the heart may have changed elsewhere (the phone).
        if (!shown_uri_.empty() && lv_tick_elaps(like_checked_at_) > kLikeRecheckOnShowMs) check_like();
    }

    void on_tick() override {
        const PlayerStatus& status = ctx_.engine.status();
        if (!status.has_track) return;
        verify_change(status);
        // Keep the heart up to date while you look at it (a like on the phone).
        if (!shown_uri_.empty() && lv_tick_elaps(like_checked_at_) > kLikeRecheckMs) check_like();
        const int64_t position = ctx_.engine.estimated_position_ms();
        const int64_t duration = std::max<int64_t>(status.track.duration_ms, 1);
        lv_label_set_text(elapsed_, spotify::format_duration(position).c_str());
        lv_label_set_text(total_, spotify::format_duration(status.track.duration_ms).c_str());
        const int32_t value = static_cast<int32_t>(std::clamp<int64_t>(position * 1000 / duration, 0, 1000));
        lv_bar_set_value(progress_, value, LV_ANIM_OFF);
    }

protected:
    // Key bar hidden: share the 14 px between the gaps, controls lowest.
    void on_relayout(int h, int extra) override {
        if (player_) lv_obj_set_height(player_, h);
        if (base_y_.empty()) {
            auto keep = [this](lv_obj_t* obj, int share) {
                // The y we set (style), not the on-screen y: that one only
                // updates on LVGL's next layout pass, and reading it before
                // then gave 0 and piled every row at the top.
                if (obj) base_y_.push_back({obj, static_cast<int>(lv_obj_get_style_y(obj, LV_PART_MAIN)), share});
            };
            for (lv_obj_t* obj : {art_box_, context_, title_, artist_, album_, volume_bar_}) keep(obj, 1);
            for (lv_obj_t* obj : {elapsed_, total_, progress_}) keep(obj, 2);
            keep(controls_, 3);
        }
        for (const auto& item : base_y_) lv_obj_set_y(item.obj, item.y + extra * item.share / 3);
        if (empty_) lv_obj_set_y(empty_, extra / 2);
    }

    void build(lv_obj_t* root) override {
        const Fonts& f = ctx_.fonts;

        // --- Empty state --------------------------------------------------
        empty_ = make_box(root, 0, 0, kWidth, kContentH);
        lv_obj_t* empty_icon = make_label(empty_, f.icon_huge, colors::kTextFaint, view::ICON_MUSIC_NOTES);
        lv_obj_align(empty_icon, LV_ALIGN_TOP_MID, 0, 18);
        lv_obj_t* empty_title = make_label(empty_, f.title, colors::kText, "Nothing playing");
        lv_obj_align(empty_title, LV_ALIGN_TOP_MID, 0, 66);
        lv_obj_t* empty_hint = make_label(empty_, f.small, colors::kTextDim,
                                          "Pick something from your Library or Search.\n"
                                          "This Cardputer is a Spotify Connect speaker too.",
                                          LV_LABEL_LONG_WRAP);
        lv_obj_set_width(empty_hint, kWidth - 30);
        lv_obj_set_style_text_align(empty_hint, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(empty_hint, LV_ALIGN_TOP_MID, 0, 92);

        // --- Player ----------------------------------------------------------
        player_ = make_box(root, 0, 0, kWidth, kContentH);

        art_box_ = make_box(player_, 8, 6, kArt, kArt);
        lv_obj_set_style_radius(art_box_, 6, 0);
        lv_obj_set_style_clip_corner(art_box_, true, 0);
        lv_obj_set_style_bg_opa(art_box_, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(art_box_, lv_color_hex(0x333333), 0);
        lv_obj_set_style_bg_grad_dir(art_box_, LV_GRAD_DIR_VER, 0);
        lv_obj_set_style_bg_grad_color(art_box_, lv_color_hex(0x181818), 0);
        art_icon_ = make_label(art_box_, f.icon_huge, 0xffffff, view::ICON_MUSIC_NOTES);
        lv_obj_set_style_text_opa(art_icon_, LV_OPA_70, 0);
        lv_obj_center(art_icon_);
        art_image_ = lv_image_create(art_box_);
        // LVGL rounds the stretch scale down, leaving a 1-2 px strip of the
        // box on the right / bottom: draw a little larger, the box clips it.
        lv_obj_set_size(art_image_, kArt + 4, kArt + 4);
        lv_image_set_inner_align(art_image_, LV_IMAGE_ALIGN_STRETCH);
        lv_obj_center(art_image_);
        set_hidden(art_image_, true);

        context_ = make_box(player_, kTextX, 8, kTextW, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(context_, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(context_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(context_, 5, 0);
        context_label_ = make_label(context_, f.tiny, colors::kAccent, "", LV_LABEL_LONG_CLIP);
        context_name_ = make_label(context_, f.tiny, colors::kText, "", LV_LABEL_LONG_DOT);
        lv_obj_set_flex_grow(context_name_, 1);
        set_single_line(context_name_);

        title_ = make_label(player_, f.title, colors::kText, "", LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_width(title_, kTextW);
        lv_obj_set_pos(title_, kTextX, 24);

        artist_ = make_label(player_, f.body_regular, colors::kTextDim, "", LV_LABEL_LONG_DOT);
        lv_obj_set_width(artist_, kTextW);
        set_single_line(artist_);
        lv_obj_set_pos(artist_, kTextX, 50);

        album_ = make_label(player_, f.small, colors::kTextFaint, "", LV_LABEL_LONG_DOT);
        lv_obj_set_width(album_, kTextW);
        set_single_line(album_);
        lv_obj_set_pos(album_, kTextX, 70);

        // Volume: a vertical green bar along the right edge, as tall as the
        // cover; it fills from the bottom.
        volume_bar_ = lv_bar_create(player_);
        lv_obj_remove_style_all(volume_bar_);
        lv_obj_set_size(volume_bar_, kVolW, kArt);
        lv_obj_set_pos(volume_bar_, kVolX, 6);
        lv_bar_set_range(volume_bar_, 0, 100);
        lv_obj_set_style_bg_opa(volume_bar_, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(volume_bar_, lv_color_hex(0x4d4d4d), LV_PART_MAIN);
        lv_obj_set_style_radius(volume_bar_, 2, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(volume_bar_, LV_OPA_COVER, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(volume_bar_, lv_color_hex(colors::kAccent), LV_PART_INDICATOR);
        lv_obj_set_style_radius(volume_bar_, 2, LV_PART_INDICATOR);

        // Progress
        elapsed_ = make_label(player_, f.tiny, colors::kTextDim, "0:00", LV_LABEL_LONG_CLIP);
        lv_obj_set_width(elapsed_, 34);
        lv_obj_set_pos(elapsed_, 8, 95);
        total_ = make_label(player_, f.tiny, colors::kTextDim, "0:00", LV_LABEL_LONG_CLIP);
        lv_obj_set_width(total_, 34);
        lv_obj_set_style_text_align(total_, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_pos(total_, kWidth - 8 - 34, 95);

        progress_ = lv_bar_create(player_);
        lv_obj_remove_style_all(progress_);
        lv_obj_set_size(progress_, kWidth - 2 * 46, 4);
        lv_obj_set_pos(progress_, 46, 100);
        lv_bar_set_range(progress_, 0, 1000);
        lv_obj_set_style_bg_opa(progress_, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(progress_, lv_color_hex(0x4d4d4d), LV_PART_MAIN);
        lv_obj_set_style_radius(progress_, 2, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(progress_, LV_OPA_COVER, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(progress_, lv_color_hex(colors::kText), LV_PART_INDICATOR);
        lv_obj_set_style_radius(progress_, 2, LV_PART_INDICATOR);

        // Controls row
        constexpr int row_y = 108;
        lv_obj_t* controls = make_box(player_, 0, row_y, kWidth, 26);
        controls_ = controls;

        shuffle_ = make_label(controls, f.icon, colors::kTextDim, view::ICON_SHUFFLE);
        lv_obj_align(shuffle_, LV_ALIGN_CENTER, kKeyX[0] - kWidth / 2, 0);
        lv_obj_t* prev = make_label(controls, f.icon, colors::kText, view::ICON_SKIP_BACK);
        lv_obj_align(prev, LV_ALIGN_CENTER, kKeyX[1] - kWidth / 2, 0);

        lv_obj_t* play_button = make_box(controls, 0, 0, 26, 26);
        lv_obj_set_style_radius(play_button, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(play_button, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(play_button, lv_color_hex(colors::kText), 0);
        lv_obj_align(play_button, LV_ALIGN_CENTER, kKeyX[2] - kWidth / 2, 0);
        play_icon_ = make_label(play_button, f.icon_small, 0x000000, view::ICON_PLAY);
        lv_obj_center(play_icon_);

        lv_obj_t* next = make_label(controls, f.icon, colors::kText, view::ICON_SKIP_FORWARD);
        lv_obj_align(next, LV_ALIGN_CENTER, kKeyX[3] - kWidth / 2, 0);
        repeat_ = make_label(controls, f.icon, colors::kTextDim, view::ICON_REPEAT);
        lv_obj_align(repeat_, LV_ALIGN_CENTER, kKeyX[4] - kWidth / 2, 0);

        // Add to playlist (+) at the left end, mirroring the heart.
        lv_obj_t* add = make_label(controls, f.icon, colors::kTextDim, view::ICON_PLUS);
        lv_obj_align(add, LV_ALIGN_LEFT_MID, 1, 0); // as close to the edge as it goes

        // Like (heart) at the right end of the controls row.
        like_ = make_label(controls, f.icon, colors::kTextFaint, view::ICON_HEART);
        lv_obj_align(like_, LV_ALIGN_RIGHT_MID, -1, 0);

        // The key for each control, small at its lower right (the heart's in
        // the empty corner under its right lobe: the screen ends there).
        // Positions from the key centres, not from the icons' laid-out
        // coordinates (not known until LVGL's layout pass).
        auto digit = [&](const char* text, int x) {
            lv_obj_t* label = make_label(controls, f.tiny, colors::kTextFaint, text);
            lv_obj_set_pos(label, x, 14);
        };
        digit("3", 22);
        digit("4", kKeyX[0] + 11);
        digit("5", kKeyX[1] + 11);
        digit("6", kKeyX[2] + 14);
        digit("7", kKeyX[3] + 11);
        digit("8", kKeyX[4] + 11);
        digit("9", kWidth - 7);

        on_status();
    }

    void on_liked_changed(const std::string& uri, bool liked) override {
        if (uri != shown_uri_) return;
        liked_ = liked;
        like_known_ = true;
        refresh_like();
    }

private:
    // A playlist's name from Your Library (once per playlist), for when
    // Spotify doesn't say. Empty until known, or if it isn't yours.
    std::string playlist_name(const std::string& uri) {
        const auto known = playlist_names_.find(uri);
        if (known != playlist_names_.end()) return known->second;
        // Once per playlist not found, at most every 30 s.
        const uint64_t now = spotify::monotonic_ms();
        if (playlists_pending_ || (playlists_asked_ms_ && now - playlists_asked_ms_ < 30000)) return {};
        playlists_pending_ = true;
        playlists_asked_ms_ = now;
        ctx_.engine.library_playlists(0, 200, guarded(alive_, [this, uri](const spotify::Page& page) {
            playlists_pending_ = false;
            if (!page.ok()) return;
            for (const auto& item : page.items) playlist_names_[item.uri] = item.title;
            if (!playlist_names_.count(uri)) playlist_names_[uri] = ""; // not one of yours
            on_status();
        }));
        return {};
    }

    std::map<std::string, std::string> playlist_names_;
    bool playlists_pending_{false};
    uint64_t playlists_asked_ms_{0};

    void refresh_like() {
        lv_obj_set_style_text_color(like_, lv_color_hex(liked_ ? colors::kAccent : colors::kTextFaint), 0);
        lv_obj_set_style_text_opa(like_, like_known_ ? LV_OPA_COVER : LV_OPA_50, 0);
    }

    void toggle_like() {
        const std::string uri = shown_uri_;
        if (uri.empty() || spotify::kind_from_uri(uri) != spotify::ItemKind::Track) {
            ctx_.shell->toast("Only songs can be liked");
            return;
        }
        if (!like_known_) {
            // Still asking Spotify whether this song is liked: don't guess.
            ctx_.shell->toast("Checking Liked Songs\xE2\x80\xA6", false, 900);
            return;
        }
        const bool target = !liked_;
        liked_ = target;
        like_known_ = true;
        refresh_like();
        Shell* shell = ctx_.shell;
        ++like_saving_;
        ctx_.engine.set_liked(uri, target, guarded(alive_, [this, shell, uri](bool ok, bool value) {
            --like_saving_;
            like_checked_at_ = lv_tick_get(); // what we just saved is current
            if (!ok) {
                if (uri == shown_uri_) {
                    liked_ = !value;
                    refresh_like();
                }
                shell->toast("Could not update Liked Songs", true);
                return;
            }
            shell->toast(value ? "Added to Liked Songs" : "Removed from Liked Songs", false, 1200);
        }));
    }

    void update_art(const spotify::Track& track) {
        // Placeholder colour from the album name; real cover if it downloads.
        const uint32_t base = color_from_text(track.album.empty() ? track.name : track.album);
        lv_obj_set_style_bg_color(art_box_, lv_color_hex(base), 0);
        set_hidden(art_image_, true);
        set_hidden(art_icon_, false);
        art_url_ = track.cover_url;
        art_src_.clear();
        art_color_ = base;
        if (ctx_.shell) ctx_.shell->update_cover(art_src_, art_color_);
        if (!ctx_.album_art || art_url_.empty() || !ctx_.art.available()) {
            return;
        }
        ctx_.art.fetch(art_url_, guarded(alive_, [this, url = art_url_](const std::string& path) {
            if (url != art_url_) return;
            art_src_ = "A:" + path;
            lv_image_set_src(art_image_, art_src_.c_str());
            set_hidden(art_image_, false);
            set_hidden(art_icon_, true);
            if (ctx_.shell) ctx_.shell->update_cover(art_src_, art_color_);
        }));
    }

    lv_obj_t* empty_{nullptr};
    lv_obj_t* player_{nullptr};
    lv_obj_t* art_box_{nullptr};
    lv_obj_t* art_icon_{nullptr};
    lv_obj_t* art_image_{nullptr};
    lv_obj_t* context_{nullptr};
    lv_obj_t* context_label_{nullptr};
    lv_obj_t* context_name_{nullptr};
    lv_obj_t* title_{nullptr};
    lv_obj_t* artist_{nullptr};
    lv_obj_t* album_{nullptr};
    lv_obj_t* like_{nullptr};
    lv_obj_t* elapsed_{nullptr};
    lv_obj_t* total_{nullptr};
    lv_obj_t* progress_{nullptr};
    // Did shuffle / repeat actually change? Soloist only confirms with
    // options_changed, and ignores what it can't do right now.
    struct Check {
        enum Kind { None, Shuffle, Repeat } kind{None};
        bool shuffle{false};
        bool repeat_context{false};
        bool repeat_track{false};
        uint64_t at_ms{0};
    };
    Check check_;
    uint64_t errors_seen_{0};

    lv_obj_t* shuffle_{nullptr};
    lv_obj_t* repeat_{nullptr};
    lv_obj_t* play_icon_{nullptr};
    lv_obj_t* volume_bar_{nullptr};
    std::string shown_uri_;
    std::string art_url_;
    std::string art_src_;
    uint32_t art_color_{0x333333};
    lv_obj_t* controls_{nullptr};
    struct Placed {
        lv_obj_t* obj;
        int y;
        int share; // thirds of the extra height this object moves down
    };
    std::vector<Placed> base_y_;
    // Asks Spotify whether the shown song is liked (on a new song, every
    // 30 s while Now Playing is open, and when you come back to it). A
    // check never overrides a like you just made.
    void check_like() {
        like_checked_at_ = lv_tick_get();
        if (shown_uri_.empty() || like_checking_uri_ == shown_uri_) return;
        like_checking_uri_ = shown_uri_;
        const int saving_before = like_saving_;
        ctx_.engine.is_liked(shown_uri_, guarded(alive_, [this, uri = shown_uri_, saving_before](bool ok, bool liked) {
            if (like_checking_uri_ == uri) like_checking_uri_.clear();
            if (!ok || uri != shown_uri_ || like_saving_ > 0 || saving_before > 0) return;
            if (like_known_ && liked == liked_) return;
            liked_ = liked;
            like_known_ = true;
            refresh_like();
        }));
    }

    static constexpr uint32_t kLikeRecheckMs = 30000;
    static constexpr uint32_t kLikeRecheckOnShowMs = 3000;
    bool liked_{false};
    bool like_known_{false};
    std::string like_checking_uri_; // a check for this song is on its way
    int like_saving_{0};
    uint32_t like_checked_at_{0};
};

} // namespace

std::unique_ptr<Screen> make_now_playing_screen(UiContext& ctx) {
    return std::make_unique<NowPlayingScreen>(ctx);
}

} // namespace player
