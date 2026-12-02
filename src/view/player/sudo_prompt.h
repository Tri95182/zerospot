/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 *
 * Full-screen "password needed" prompt for ZeroSpot's few root-only actions.
 * The typed password is passed to sudo (platform::privileged) on a worker
 * thread and wiped; it is never stored or logged. When sudo needs no
 * password (or ZeroSpot runs as root) the prompt never shows.
 */

#pragma once

#include "ui_context.h"

#include "lvgl.h"

#include <functional>
#include <memory>
#include <string>

namespace player {

class SudoPrompt {
public:
    using Done = std::function<void(bool ok)>;

    explicit SudoPrompt(UiContext& ctx);
    ~SudoPrompt();

    SudoPrompt(const SudoPrompt&) = delete;
    SudoPrompt& operator=(const SudoPrompt&) = delete;

    // Runs `action` (see platform::privileged) after asking for the password
    // if needed. `reason` tells the user what it's for. Ignored while busy.
    void ask(const std::string& action, const std::string& reason, Done done);

    bool active() const { return phase_ != Phase::Idle; }
    // True while the password field has focus (letters type, Z/F/X/C too).
    bool typing() const { return phase_ == Phase::Asking; }
    bool handle_key(uint32_t key); // consumes every key while active
    void tick();

private:
    enum class Phase { Idle, Checking, Asking, Working, Error };
    struct Job; // shared with the worker thread

    void build();
    void render();
    void submit();
    void finish(bool ok);

    UiContext& ctx_;
    Phase phase_{Phase::Idle};
    std::string action_;
    std::string reason_;
    std::string message_; // under the field: "Wrong password", errors
    std::string password_;
    int wrong_{0};
    bool silent_{false}; // sudo needs no password: no panel unless it fails
    Done done_;
    std::shared_ptr<Job> job_;

    lv_obj_t* root_{nullptr};
    lv_obj_t* title_{nullptr};
    lv_obj_t* reason_label_{nullptr};
    lv_obj_t* user_label_{nullptr};
    lv_obj_t* field_{nullptr};
    lv_obj_t* field_text_{nullptr};
    lv_obj_t* message_label_{nullptr};
    lv_obj_t* hints_{nullptr};
};

} // namespace player
