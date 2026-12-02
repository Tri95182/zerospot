/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "sudo_prompt.h"

#include "privileged.h"
#include "screen.h"

#include <pwd.h>
#include <unistd.h>

#include <atomic>
#include <mutex>
#include <thread>

namespace player {

namespace privileged = platform::privileged;

// Shared with the detached worker thread, so quitting never waits for sudo.
struct SudoPrompt::Job {
    std::mutex mutex;
    bool checked = false;        // password_needed() finished
    bool needs_password = true;
    bool done = false;           // run() finished
    privileged::Result result = privileged::Result::Failed;
    std::string detail;
};

namespace {

constexpr size_t kMaxPassword = 128;
constexpr int kScreenH = 170;

std::string user_name() {
    if (const passwd* pw = ::getpwuid(::geteuid()); pw && pw->pw_name) return pw->pw_name;
    return "this user";
}

bool is_enter(uint32_t key) { return key == LV_KEY_ENTER || key == '\r' || key == '\n'; }

} // namespace

SudoPrompt::SudoPrompt(UiContext& ctx) : ctx_(ctx) {}

SudoPrompt::~SudoPrompt() {
    privileged::wipe(password_);
    if (root_) lv_obj_delete(root_);
}

void SudoPrompt::ask(const std::string& action, const std::string& reason, Done done) {
    if (active() || !privileged::is_known_action(action)) {
        if (done && !active()) done(false);
        return;
    }
    action_ = action;
    reason_ = reason;
    done_ = std::move(done);
    message_.clear();
    wrong_ = 0;
    privileged::wipe(password_);
    silent_ = false;
    phase_ = Phase::Checking;
    job_ = std::make_shared<Job>();
    std::thread([job = job_] {
        const bool needed = privileged::password_needed();
        std::lock_guard<std::mutex> lock(job->mutex);
        job->needs_password = needed;
        job->checked = true;
    }).detach();
}

void SudoPrompt::build() {
    if (root_) return;
    const Fonts& f = ctx_.fonts;
    root_ = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(root_);
    lv_obj_set_size(root_, kWidth, kScreenH);
    lv_obj_set_pos(root_, 0, 0);
    lv_obj_set_style_bg_color(root_, lv_color_hex(colors::kBackground), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_SCROLLABLE);

    title_ = make_label(root_, f.title, colors::kText, "Password needed");
    lv_obj_set_width(title_, kWidth - 20);
    lv_obj_set_pos(title_, 10, 6);

    reason_label_ = make_label(root_, f.small, colors::kTextDim, "", LV_LABEL_LONG_WRAP);
    lv_obj_set_width(reason_label_, kWidth - 20);
    lv_obj_set_pos(reason_label_, 10, 32);

    user_label_ = make_label(root_, f.small, colors::kTextDim, "");
    lv_obj_set_width(user_label_, kWidth - 20);
    lv_obj_set_pos(user_label_, 10, 70);

    field_ = make_box(root_, 10, 86, kWidth - 20, 28);
    lv_obj_set_style_bg_color(field_, lv_color_hex(colors::kElevated), 0);
    lv_obj_set_style_bg_opa(field_, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(field_, 6, 0);
    lv_obj_set_style_border_color(field_, lv_color_hex(colors::kAccent), 0);
    lv_obj_set_style_border_width(field_, 1, 0);
    field_text_ = make_label(field_, f.body, colors::kText, "", LV_LABEL_LONG_CLIP);
    lv_obj_set_width(field_text_, kWidth - 36);
    lv_obj_align(field_text_, LV_ALIGN_LEFT_MID, 8, 0);

    message_label_ = make_label(root_, f.small, colors::kError, "", LV_LABEL_LONG_WRAP);
    lv_obj_set_width(message_label_, kWidth - 20);
    lv_obj_set_pos(message_label_, 10, 118);

    hints_ = make_label(root_, f.tiny, colors::kTextDim, "");
    lv_label_set_recolor(hints_, true);
    lv_obj_set_width(hints_, kWidth - 10);
    lv_obj_set_pos(hints_, 5, kScreenH - kHintH + 1);
}

void SudoPrompt::render() {
    // No password needed: run without showing anything (errors still show).
    if (phase_ == Phase::Idle || phase_ == Phase::Checking || (phase_ == Phase::Working && silent_)) {
        if (root_) set_hidden(root_, true);
        return;
    }
    build();
    set_hidden(root_, false);
    lv_obj_move_foreground(root_);
    lv_label_set_text(reason_label_, reason_.c_str());
    const std::string who = "Linux password for " + user_name() + " (for sudo):";
    lv_label_set_text(user_label_, who.c_str());

    std::string shown;
    if (phase_ == Phase::Working) {
        shown = "Working\xE2\x80\xA6";
    } else if (password_.empty()) {
        shown = "";
    } else {
        for (size_t i = 0; i < password_.size(); ++i) shown += "\xE2\x80\xA2"; // •
    }
    lv_label_set_text(field_text_, shown.c_str());
    lv_obj_set_style_text_color(field_text_, lv_color_hex(phase_ == Phase::Working ? colors::kTextDim : colors::kText), 0);
    set_hidden(field_, phase_ == Phase::Error);
    set_hidden(user_label_, phase_ == Phase::Error);

    lv_obj_set_style_text_color(message_label_, lv_color_hex(phase_ == Phase::Error || wrong_ ? colors::kError : colors::kTextDim), 0);
    lv_label_set_text(message_label_, message_.c_str());
    if (phase_ == Phase::Error) lv_obj_set_pos(message_label_, 10, 70);
    else lv_obj_set_pos(message_label_, 10, 118);

    std::string hints;
    if (phase_ == Phase::Asking) {
        hints = key_hint("Enter", "OK") + "  " + key_hint("Del", "Erase") + "  " + key_hint("Esc", "Cancel");
    } else if (phase_ == Phase::Error) {
        hints = key_hint("Enter", "OK");
    }
    lv_label_set_text(hints_, hints.c_str());
}

void SudoPrompt::submit() {
    if (password_.empty()) return;
    phase_ = Phase::Working;
    message_.clear();
    job_ = std::make_shared<Job>();
    // One shared copy for the worker, which wipes it; ours is wiped right away.
    auto secret = std::make_shared<std::string>(password_);
    std::thread([job = job_, action = action_, secret]() {
        std::string detail;
        const auto result = privileged::run(action, *secret, &detail);
        std::lock_guard<std::mutex> lock(job->mutex);
        job->result = result;
        job->detail = detail;
        job->done = true;
    }).detach();
    privileged::wipe(password_);
    render();
}

void SudoPrompt::finish(bool ok) {
    privileged::wipe(password_);
    phase_ = Phase::Idle;
    job_.reset();
    render();
    Done done = std::move(done_);
    done_ = nullptr;
    if (done) done(ok);
}

bool SudoPrompt::handle_key(uint32_t key) {
    if (!active()) return false;
    if (phase_ == Phase::Asking) {
        if (is_enter(key)) {
            submit();
        } else if (key == LV_KEY_ESC) {
            finish(false);
        } else if (key == LV_KEY_BACKSPACE || key == LV_KEY_DEL) {
            if (!password_.empty()) {
                password_.back() = '\0';
                password_.pop_back();
            }
            render();
        } else if (key >= 0x20 && key < 0x7f && password_.size() < kMaxPassword) {
            password_.push_back(static_cast<char>(key));
            render();
        }
    } else if (phase_ == Phase::Error) {
        if (is_enter(key) || key == LV_KEY_ESC) finish(false);
    }
    return true; // nothing else reacts while the prompt is up
}

void SudoPrompt::tick() {
    if (!job_) return;
    std::unique_lock<std::mutex> lock(job_->mutex);
    if (phase_ == Phase::Checking && job_->checked) {
        const bool needed = job_->needs_password;
        lock.unlock();
        if (needed) {
            phase_ = Phase::Asking;
            render();
        } else {
            // No password needed: run straight away, without the panel.
            password_.clear();
            silent_ = true;
            phase_ = Phase::Working;
            job_ = std::make_shared<Job>();
            std::thread([job = job_, action = action_]() {
                std::string none, detail;
                const auto result = privileged::run(action, none, &detail);
                std::lock_guard<std::mutex> l(job->mutex);
                job->result = result;
                job->detail = detail;
                job->done = true;
            }).detach();
            render();
        }
        return;
    }
    if (phase_ == Phase::Working && job_->done) {
        const auto result = job_->result;
        const std::string detail = job_->detail;
        lock.unlock();
        switch (result) {
            case privileged::Result::Ok:
                finish(true);
                return;
            case privileged::Result::WrongPassword:
                ++wrong_;
                if (wrong_ >= 3) {
                    phase_ = Phase::Error;
                    message_ = "Wrong password 3 times. Nothing was changed.";
                } else {
                    phase_ = Phase::Asking;
                    message_ = "Wrong password. Try again.";
                }
                break;
            case privileged::Result::NotAllowed:
                phase_ = Phase::Error;
                message_ = user_name() + " isn't allowed to use sudo on this Cardputer, so ZeroSpot can't do this.";
                break;
            case privileged::Result::Failed:
                phase_ = Phase::Error;
                message_ = "That didn't work: " + (detail.empty() ? std::string("unknown error") : detail);
                break;
        }
        render();
    }
}

} // namespace player
