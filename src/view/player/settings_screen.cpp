/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

// K: Settings. One row per setting, grouped; ◀ ▶ change a value in place
// (saved at once), Enter does the same or opens the row's page. The line at
// the bottom explains the selected row.

#include "application_config.h"
#include "engine_client.h"
#include "helper_control.h"
#include "screens.h"
#include "shell.h"
#include "system_audio.h"
#include "ui_const.h"

#include <sys/stat.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <thread>

#ifndef APP_VERSION_TEXT
#define APP_VERSION_TEXT "1.1"
#endif

namespace player {
namespace {

constexpr int kRowH = 22;
constexpr int kHeaderH = 16;
constexpr int kNoteH = 18;

int64_t epoch_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string cache_root() {
    const char* cache = std::getenv("XDG_CACHE_HOME");
    const char* home = std::getenv("HOME");
    if (cache && cache[0] == '/') return std::string(cache) + "/zerospot";
    if (home && home[0] == '/') return std::string(home) + "/.cache/zerospot";
    return "";
}

uint64_t folder_bytes(const std::string& path) {
    uint64_t total = 0;
    std::error_code ec;
    if (path.empty() || !std::filesystem::is_directory(path, ec)) return 0;
    for (auto it = std::filesystem::recursive_directory_iterator(
             path, std::filesystem::directory_options::skip_permission_denied, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        struct stat st {};
        if (::lstat(it->path().c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            total += static_cast<uint64_t>(st.st_blocks) * 512;
        }
    }
    return total;
}

std::string size_text(uint64_t bytes) {
    const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
    char buf[32];
    if (mb >= 1024.0) std::snprintf(buf, sizeof buf, "%.1f GB", mb / 1024.0);
    else if (mb >= 10.0) std::snprintf(buf, sizeof buf, "%.0f MB", mb);
    else std::snprintf(buf, sizeof buf, "%.1f MB", mb);
    return buf;
}

// The caches Settings can clear: album art and lyrics (ZeroSpot's own; the
// library engine's and Soloist's audio caches are capped and stay).
const char* const kClearable[] = {"art", "lyrics"};

// Sizes counted on a worker thread (the audio cache has many files).
struct StorageInfo {
    std::atomic<bool> done{false};
    std::atomic<uint64_t> clearable{0};
    std::atomic<uint64_t> audio{0};
};

const char* const kLevels[] = {"off", "quiet", "normal", "loud", "auto"};
const char* const kLevelNames[] = {"Off", "Quiet", "Normal", "Loud", "Auto"};

struct Row {
    std::string section;
    std::string label;
    std::function<std::string()> value;
    std::function<void(int)> change; // ◀ (-1) / ▶ (+1); null: Enter only
    std::function<void()> enter;     // null: change(+1)
    std::function<std::string()> note;
    std::function<bool()> enabled;   // null: always
    lv_obj_t* box{nullptr};
    lv_obj_t* name{nullptr};
    lv_obj_t* val{nullptr};
    std::string shown_value;
};

class SettingsScreen final : public Screen {
public:
    explicit SettingsScreen(UiContext& ctx) : Screen(ctx) {
        level_ = level_index(ctx.volume_normalization);
        usb_bits_saved_ = audio::read_usb_format(audio::usb_format_path());
        usb_bits_ = usb_bits_saved_;
        output_ = audio::output_kind_from_key(ctx.output);
        add_rows();
    }

    ~SettingsScreen() override { apply_level_now(); }

    std::string title() const override { return "Settings"; }

    std::string hints() const override {
        return hint_bar({key_hint(LV_SYMBOL_UP LV_SYMBOL_DOWN, "Pick"),
                         key_hint(LV_SYMBOL_LEFT LV_SYMBOL_RIGHT, "Change"), key_hint("Enter", "Open"),
                         key_hint("K", "Close")});
    }

    std::vector<KeyTip> screen_keys() const override {
        return {{"\xE2\x96\xB2 \xE2\x96\xBC", "Pick a setting."},
                {"\xE2\x97\x80 \xE2\x96\xB6", "Change its value (saved at once)."},
                {"Enter", "Change it, or open its page (account, storage)."},
                {"K / Esc", "Close Settings."}};
    }

    bool captures_key(uint32_t key) const override { return key == 'k' || key == 'K'; }

    bool handle_key(uint32_t key) override {
        if (key == 'k' || key == 'K') {
            ctx_.shell->pop_soon();
            return true;
        }
        const int n = static_cast<int>(rows_.size());
        if (n == 0) return false;
        if (is_up_key(key) || is_down_key(key)) {
            selected_ = (selected_ + (is_up_key(key) ? n - 1 : 1)) % n;
            render();
            return true;
        }
        Row& row = rows_[static_cast<size_t>(selected_)];
        const bool on = !row.enabled || row.enabled();
        if (is_left_key(key) || is_right_key(key)) {
            if (row.change && on) row.change(is_left_key(key) ? -1 : 1);
            render();
            return true;
        }
        if (is_enter_key(key)) {
            if (!on) {
                ctx_.shell->toast(row.note ? row.note() : "Not available now", true);
            } else if (row.enter) {
                row.enter();
            } else if (row.change) {
                row.change(1);
            }
            render();
            return true;
        }
        return false;
    }

    void on_show() override {
        if (ctx_.audio) ctx_.audio->refresh();
        count_storage();
        render();
    }

    void on_tick() override {
        ++ticks_;
        // Volume levelling restarts Soloist: wait until the value settles.
        if (level_pending_ && epoch_ms() >= level_apply_at_) apply_level_now();
        if (ctx_.audio) {
            const auto snap = ctx_.audio->snapshot();
            if (snap.message_id != seen_message_) {
                if (seen_message_ != 0 || waiting_move_) ctx_.shell->toast(snap.message, !snap.message_ok);
                seen_message_ = snap.message_id;
                waiting_move_ = false;
            }
            audio_ = snap;
            if (ticks_ % 12 == 0) ctx_.audio->refresh(); // every 3 s while open
        }
        if (ticks_ % 2 == 0) render();
    }

    void on_relayout(int h, int) override {
        if (list_) lv_obj_set_height(list_, h - kNoteH);
        if (note_) lv_obj_set_y(note_, h - kNoteH + 2);
    }

protected:
    void build(lv_obj_t* root) override {
        const Fonts& f = ctx_.fonts;
        const int h = content_height();
        list_ = make_box(root, 0, 0, kWidth, h - kNoteH);
        lv_obj_add_flag(list_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(list_, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(list_, LV_SCROLLBAR_MODE_OFF);
        int y = 2;
        std::string section;
        for (Row& row : rows_) {
            if (row.section != section) {
                section = row.section;
                lv_obj_t* header = make_label(list_, f.tiny, colors::kAccent, section.c_str());
                lv_obj_set_pos(header, 10, y + 2);
                y += kHeaderH;
            }
            row.box = make_box(list_, 4, y, kWidth - 8, kRowH);
            lv_obj_remove_flag(row.box, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_style_radius(row.box, 5, 0);
            lv_obj_set_style_bg_opa(row.box, LV_OPA_COVER, 0);
            row.name = make_label(row.box, f.small, colors::kText, row.label.c_str(), LV_LABEL_LONG_DOT);
            lv_obj_set_width(row.name, 128);
            set_single_line(row.name);
            lv_obj_align(row.name, LV_ALIGN_LEFT_MID, 8, 0);
            row.val = make_label(row.box, f.small, colors::kTextDim, "", LV_LABEL_LONG_DOT);
            lv_obj_set_width(row.val, kWidth - 8 - 144);
            set_single_line(row.val);
            lv_obj_set_style_text_align(row.val, LV_TEXT_ALIGN_RIGHT, 0);
            lv_obj_align(row.val, LV_ALIGN_RIGHT_MID, -8, 0);
            y += kRowH + 2;
        }
        lv_obj_set_style_pad_bottom(list_, 4, 0);
        note_ = make_label(root, f.tiny, colors::kTextDim, "", LV_LABEL_LONG_DOT);
        lv_obj_set_width(note_, kWidth - 16);
        set_single_line(note_);
        lv_obj_set_pos(note_, 8, h - kNoteH + 2);
        render();
    }

private:
    static int level_index(const std::string& level) {
        for (int i = 0; i < 5; ++i) {
            if (level == kLevels[i]) return i;
        }
        return -1; // Soloist's own choice
    }

    void save(const char* section, const char* key, const std::string& value) {
        if (ctx_.config_path.empty()) return;
        std::string error;
        if (!app::save_config_value(ctx_.config_path, section, key, value, error)) {
            ctx_.shell->toast("Could not save the setting: " + error, true);
        }
    }

    void apply_level_now() {
        if (!level_pending_) return;
        level_pending_ = false;
        if (level_ < 0) return;
        const std::string level = kLevels[level_];
        ctx_.volume_normalization = level;
        save("audio", "volume_normalization", level);
        if (ctx_.helpers) ctx_.helpers->set_volume_normalization(level);
        if (ctx_.shell) {
            ctx_.shell->toast(std::string("Volume levelling: ") + kLevelNames[level_] +
                                  " (Soloist restarts; the music stops for a moment)",
                              false, 2600);
        }
    }

    std::string sleep_value() const {
        const auto& q = ctx_.engine.queue_state();
        if (q.sleep_end_of_song) return "End of song";
        const int64_t left = q.sleep_at_epoch_ms > 0 ? q.sleep_at_epoch_ms - epoch_ms() : 0;
        if (left > 0) return std::to_string((left + 59999) / 60000) + " min left";
        return "Off";
    }

    void change_sleep(int dir) {
        // Off, end of song, 15, 30, 60 min.
        static const int kChoices[] = {0, -1, 15, 30, 60};
        const auto& q = ctx_.engine.queue_state();
        int at = 0;
        if (q.sleep_end_of_song) {
            at = 1;
        } else if (q.sleep_at_epoch_ms > epoch_ms()) {
            const int64_t left = (q.sleep_at_epoch_ms - epoch_ms() + 59999) / 60000;
            at = left > 30 ? 4 : left > 15 ? 3 : 2;
        }
        at = (at + (dir < 0 ? 4 : 1)) % 5;
        const int pick = kChoices[at];
        Shell* shell = ctx_.shell;
        ctx_.engine.set_sleep_timer(pick > 0 ? pick : 0, pick < 0, [shell](const spotify::HttpResponse& r) {
            if (!r.ok()) shell->toast("Could not set the sleep timer", true);
        });
    }

    const audio::Sink* sink_of(audio::OutputKind kind) const {
        for (const auto& sink : audio_.sinks) {
            if (sink.kind == kind) return &sink;
        }
        return nullptr;
    }

    bool output_available(audio::OutputKind kind) const {
        if (kind == audio::OutputKind::Auto) return true;
        const audio::Sink* sink = sink_of(kind);
        return sink && sink->available;
    }

    std::string output_value() const {
        std::string text = audio::output_kind_name(output_);
        if (output_ != audio::OutputKind::Auto && audio_.known && !output_available(output_)) {
            text += " (not connected)";
        }
        return text;
    }

    std::string output_note() const {
        if (!ctx_.audio || audio_.no_pactl) return "Needs pulseaudio-utils (pactl) to switch outputs";
        if (audio_.no_server) return "No sound server answered";
        std::string now;
        const std::string& name = audio_.playing ? audio_.our_sink : audio_.default_sink;
        for (const auto& sink : audio_.sinks) {
            if (sink.name == name) {
                now = sink.description;
                if (const int bits = audio::format_bits(sink.format)) now += ", " + std::to_string(bits) + "-bit";
            }
        }
        std::string text = output_ == audio::OutputKind::Auto ? "Follows the system. " : "Only ZeroSpot's sound. ";
        if (!output_available(audio::OutputKind::Hdmi)) text += "HDMI not connected. ";
        if (!now.empty()) text += (audio_.playing ? "Playing on " : "System output: ") + now;
        return text;
    }

    void change_output(int dir) {
        // Auto, USB-C, Speaker / 3.5 mm, HDMI; outputs that aren't connected are skipped.
        const audio::OutputKind order[] = {audio::OutputKind::Auto, audio::OutputKind::Usb,
                                           audio::OutputKind::BuiltIn, audio::OutputKind::Hdmi};
        int at = 0;
        for (int i = 0; i < 4; ++i) {
            if (order[i] == output_) at = i;
        }
        for (int step = 0; step < 4; ++step) {
            at = (at + (dir < 0 ? 3 : 1)) % 4;
            if (!audio_.known || output_available(order[at])) break;
        }
        output_ = order[at];
        ctx_.output = audio::output_kind_key(output_);
        save("audio", "output", ctx_.output);
        if (ctx_.audio) {
            waiting_move_ = true;
            ctx_.audio->move_to(output_);
        }
    }

    std::string usb_value() const {
        std::string text = usb_bits_ == 0 ? "Auto" : std::to_string(usb_bits_) + "-bit";
        if (usb_bits_ != usb_bits_saved_) text += "  (Enter saves)";
        return text;
    }

    std::string usb_note() const {
        std::string text;
        if (const audio::Sink* usb = sink_of(audio::OutputKind::Usb)) {
            const int bits = audio::format_bits(usb->format);
            if (bits) text = "USB now " + std::to_string(bits) + "-bit. ";
        } else {
            text = "No USB output plugged in. ";
        }
        return text + "Applies after you restart the Cardputer.";
    }

    void confirm_usb() {
        const int bits = usb_bits_;
        if (bits == usb_bits_saved_) {
            ctx_.shell->toast(bits == 0 ? "USB uses the default format" : "Already saved: restart to apply");
            return;
        }
        const std::string what = bits == 0 ? "Auto (remove ZeroSpot's rule)" : std::to_string(bits) + "-bit for USB";
        std::vector<MenuItem> items;
        items.push_back({"Save " + what,
                         "For every app's USB sound; after the next restart of the Cardputer",
                         [this, bits] {
                             std::string error;
                             if (!audio::write_usb_format(audio::usb_format_path(), bits, error)) {
                                 ctx_.shell->toast("Could not save: " + error, true);
                                 return;
                             }
                             usb_bits_saved_ = bits;
                             ctx_.shell->toast(bits == 0 ? "Removed: USB goes back to the default after a restart"
                                                         : "Saved: restart the Cardputer to use " +
                                                               std::to_string(bits) + "-bit",
                                               false, 3000);
                         },
                         0});
        items.push_back({"Cancel", "Keep it as it is", [this] { usb_bits_ = usb_bits_saved_; }, 0});
        ctx_.shell->push(make_menu_screen(ctx_, "USB bit depth", std::move(items)));
    }

    void count_storage() {
        auto info = std::make_shared<StorageInfo>();
        storage_ = info;
        const std::string root = cache_root();
        std::thread([info, root] {
            uint64_t clearable = 0;
            for (const char* dir : kClearable) clearable += folder_bytes(root + "/" + dir);
            info->clearable = clearable;
            info->audio = folder_bytes(root + "/soloist") + folder_bytes(root + "/go-librespot");
            info->done = true;
        }).detach();
    }

    std::string storage_value() const {
        if (!storage_ || !storage_->done) return "Counting\xE2\x80\xA6";
        return size_text(storage_->clearable + storage_->audio);
    }

    std::string storage_note() const {
        if (!storage_ || !storage_->done) return "Album art, lyrics and Spotify's audio cache";
        return "Art + lyrics " + size_text(storage_->clearable) + " (Enter clears) \xC2\xB7 audio cache " +
               size_text(storage_->audio) + " (kept)";
    }

    void confirm_clear() {
        std::vector<MenuItem> items;
        items.push_back({"Clear album art and lyrics", "They download again when needed",
                         [this] {
                             const std::string root = cache_root();
                             std::error_code ec;
                             for (const char* dir : kClearable) {
                                 const std::filesystem::path p = std::filesystem::path(root) / dir;
                                 if (root.empty() || !std::filesystem::is_directory(p, ec)) continue;
                                 for (const auto& entry : std::filesystem::directory_iterator(p, ec)) {
                                     std::filesystem::remove_all(entry.path(), ec);
                                 }
                             }
                             ctx_.shell->toast("Cleared album art and lyrics");
                             count_storage();
                         },
                         0});
        items.push_back({"Cancel", "Keep them", [] {}, 0});
        ctx_.shell->push(make_menu_screen(ctx_, "Clear cache?", std::move(items)));
    }

    void add_rows() {
        const bool soloist = ctx_.engine.soloist_mode();
        // PLAYBACK
        rows_.push_back({"PLAYBACK", "Volume levelling",
                         [this] { return level_ < 0 ? std::string("Default") : std::string(kLevelNames[level_]); },
                         [this](int dir) {
                             level_ = level_ < 0 ? 2 : (level_ + (dir < 0 ? 4 : 1)) % 5;
                             level_pending_ = true;
                             level_apply_at_ = epoch_ms() + 1500;
                         },
                         {},
                         [] { return std::string("Evens out loud and quiet songs. Soloist restarts to apply"); },
                         [soloist] { return soloist; }});
        rows_.push_back({"PLAYBACK", "Sleep timer", [this] { return sleep_value(); },
                         [this](int dir) { change_sleep(dir); }, {},
                         [this] {
                             return ctx_.engine.queue_available() ? std::string("Pauses the music (also in M\x27s menu)")
                                                                  : std::string("Needs Up Next running");
                         },
                         [this] { return ctx_.engine.queue_available(); }});
        // SOUND
        rows_.push_back({"SOUND", "Output", [this] { return output_value(); },
                         [this](int dir) { change_output(dir); }, {}, [this] { return output_note(); },
                         [this] { return ctx_.audio != nullptr && !audio_.no_pactl; }});
        rows_.push_back({"SOUND", "USB bit depth", [this] { return usb_value(); },
                         [this](int dir) {
                             static const int kBits[] = {0, 16, 24};
                             int at = usb_bits_ == 16 ? 1 : usb_bits_ == 24 ? 2 : 0;
                             at = (at + (dir < 0 ? 2 : 1)) % 3;
                             usb_bits_ = kBits[at];
                         },
                         [this] { confirm_usb(); }, [this] { return usb_note(); }, {}});
        // SCREEN
        rows_.push_back({"SCREEN", "Album art", [this] { return std::string(ctx_.album_art ? "On" : "Off"); },
                         [this](int) {
                             const bool on = !ctx_.album_art;
                             if (ctx_.set_album_art) ctx_.set_album_art(on);
                             else ctx_.album_art = on;
                             save("ui", "album_art", on ? "yes" : "no");
                         },
                         {}, [] { return std::string("Off saves memory and data"); }, {}});
        rows_.push_back({"SCREEN", "Lyrics", [this] { return std::string(ctx_.lyrics_on ? "On" : "Off"); },
                         [this](int) {
                             const bool on = !ctx_.lyrics_on;
                             if (ctx_.set_lyrics) ctx_.set_lyrics(on);
                             else ctx_.lyrics_on = on;
                             save("ui", "lyrics", on ? "yes" : "no");
                         },
                         {}, [] { return std::string("L on Now Playing; from lrclib.net"); }, {}});
        rows_.push_back({"SCREEN", "Key bar",
                         [this] { return std::string(ctx_.shell && ctx_.shell->hints_hidden() ? "Hidden" : "Shown"); },
                         [this](int) {
                             if (ctx_.shell) ctx_.shell->toggle_hints();
                         },
                         {}, [] { return std::string("The keys at the bottom (also Ctrl + H)"); }, {}});
        // ACCOUNT
        rows_.push_back({"ACCOUNT", "Spotify account",
                         [this] {
                             const auto& name = ctx_.engine.status().username;
                             return name.empty() ? std::string("Signed in") : name;
                         },
                         {}, [this] { ctx_.shell->open_setup(true); },
                         [this] {
                             const std::string other = ctx_.engine.soloist_other_account();
                             return other.empty() ? std::string("Enter: sign out or switch account")
                                                  : "Soloist plays for another account (" + other + ")";
                         },
                         {}});
        if (soloist) {
            rows_.push_back({"ACCOUNT", "Soloist API key",
                             [this] {
                                 if (!ctx_.helpers) return std::string("Saved");
                                 const HelperStatus s = ctx_.helpers->helper_status();
                                 return std::string(!s.has_key ? "Not set" : s.key_in_keyring ? "In keyring" : "Saved");
                             },
                             {}, [this] { ctx_.shell->open_setup(false); },
                             [] { return std::string("Enter: add or change it from your phone"); }, {}});
        }
        // ABOUT
        rows_.push_back({"ABOUT", "Storage", [this] { return storage_value(); }, {}, [this] { confirm_clear(); },
                         [this] { return storage_note(); }, {}});
        rows_.push_back({"ABOUT", "Versions", [] { return std::string("ZeroSpot " APP_VERSION_TEXT); }, {},
                         [this] { ctx_.shell->toast(versions_note(), false, 3000); },
                         [this] { return versions_note(); }, {}});
    }

    std::string versions_note() const {
        std::string soloist = ctx_.helpers ? ctx_.helpers->soloist_version() : std::string();
        return "ZeroSpot " APP_VERSION_TEXT + (soloist.empty() ? std::string() : " \xC2\xB7 " + soloist) +
               " \xC2\xB7 go-librespot (library)";
    }

    void render() {
        for (size_t i = 0; i < rows_.size(); ++i) {
            Row& row = rows_[i];
            if (!row.box) continue;
            const bool sel = static_cast<int>(i) == selected_;
            const bool on = !row.enabled || row.enabled();
            lv_obj_set_style_bg_color(row.box, lv_color_hex(sel ? colors::kSelected : colors::kElevated), 0);
            lv_obj_set_style_border_width(row.box, sel ? 1 : 0, 0);
            lv_obj_set_style_border_color(row.box, lv_color_hex(colors::kAccent), 0);
            lv_obj_set_style_text_color(row.name, lv_color_hex(on ? colors::kText : colors::kTextFaint), 0);
            std::string value = row.value ? row.value() : std::string();
            if (sel && row.change && on) value = "\xE2\x97\x80 " + value + " \xE2\x96\xB6"; // ◀ value ▶
            if (value != row.shown_value) {
                row.shown_value = value;
                lv_label_set_text(row.val, value.c_str());
            }
            lv_obj_set_style_text_color(row.val, lv_color_hex(!on ? colors::kTextFaint
                                                              : sel ? colors::kAccent
                                                                    : colors::kTextDim),
                                        0);
        }
        if (note_ && selected_ < static_cast<int>(rows_.size())) {
            const Row& row = rows_[static_cast<size_t>(selected_)];
            const std::string note = row.note ? row.note() : std::string();
            if (note != shown_note_) {
                shown_note_ = note;
                lv_label_set_text(note_, note.c_str());
            }
        }
        if (list_ && selected_ != scrolled_to_ && selected_ < static_cast<int>(rows_.size())) {
            scrolled_to_ = selected_;
            lv_obj_update_layout(list_);
            lv_obj_scroll_to_view(rows_[static_cast<size_t>(selected_)].box, LV_ANIM_OFF);
            if (selected_ == 0) lv_obj_scroll_to_y(list_, 0, LV_ANIM_OFF); // show the first header
        }
    }

    std::vector<Row> rows_;
    int selected_{0};
    int scrolled_to_{-1};
    lv_obj_t* list_{nullptr};
    lv_obj_t* note_{nullptr};
    std::string shown_note_;
    uint32_t ticks_{0};
    int level_{-1};
    bool level_pending_{false};
    int64_t level_apply_at_{0};
    int usb_bits_{0};
    int usb_bits_saved_{0};
    audio::OutputKind output_{audio::OutputKind::Auto};
    audio::Snapshot audio_;
    uint64_t seen_message_{0};
    bool waiting_move_{false};
    std::shared_ptr<StorageInfo> storage_;
};

} // namespace

std::unique_ptr<Screen> make_settings_screen(UiContext& ctx) {
    return std::make_unique<SettingsScreen>(ctx);
}

} // namespace player
