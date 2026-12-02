/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "privileged.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace platform::privileged {
namespace {

constexpr const char* kHelper = "/usr/lib/zerospot/zerospot-privileged";
constexpr const char* kSudo = "/usr/bin/sudo";

// Test builds (the headless harness) may point these at fakes.
std::string helper_path() {
#ifdef ZEROSPOT_TESTING
    if (const char* p = std::getenv("ZEROSPOT_PRIVILEGED_HELPER"); p && *p) return p;
#endif
    return kHelper;
}

std::string sudo_path() {
#ifdef ZEROSPOT_TESTING
    if (const char* p = std::getenv("ZEROSPOT_SUDO"); p && *p) return p;
#endif
    return kSudo;
}

bool running_as_root() {
#ifdef ZEROSPOT_TESTING
    if (std::getenv("ZEROSPOT_SUDO")) return false; // exercise the sudo path in tests
#endif
    return ::geteuid() == 0;
}

struct Outcome {
    bool started = false;
    bool timed_out = false;
    int exit_code = -1;
    std::string err; // stderr (sudo's messages)
};

// Spawns argv with a minimal environment; writes `input` to its stdin (if
// any), reads its stderr, and waits up to `timeout_ms`.
Outcome spawn_and_wait(const std::vector<std::string>& args, std::string* input, int timeout_ms) {
    Outcome out;
    int in_fds[2] = {-1, -1};
    int err_fds[2] = {-1, -1};
    if (::pipe2(in_fds, O_CLOEXEC) != 0) return out;
    if (::pipe2(err_fds, O_CLOEXEC) != 0) {
        ::close(in_fds[0]);
        ::close(in_fds[1]);
        return out;
    }
    std::vector<char*> argv;
    std::vector<std::string> owned = args;
    for (auto& a : owned) argv.push_back(a.data());
    argv.push_back(nullptr);
    std::string env_path = "PATH=/usr/sbin:/usr/bin:/sbin:/bin";
    std::string env_lang = "LC_ALL=C"; // sudo's messages in English, to tell wrong password apart
    char* envp[] = {env_path.data(), env_lang.data(), nullptr};

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, in_fds[0], STDIN_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_adddup2(&actions, err_fds[1], STDERR_FILENO);
    pid_t pid = 0;
    const int rc = ::posix_spawn(&pid, argv[0], &actions, nullptr, argv.data(), envp);
    posix_spawn_file_actions_destroy(&actions);
    ::close(in_fds[0]);
    ::close(err_fds[1]);
    if (rc != 0) {
        ::close(in_fds[1]);
        ::close(err_fds[0]);
        return out;
    }
    out.started = true;

    if (input && !input->empty()) {
        // sudo may exit before reading (e.g. no password needed): don't die on SIGPIPE.
        ::signal(SIGPIPE, SIG_IGN);
        std::string line = *input + "\n";
        const char* p = line.data();
        size_t left = line.size();
        while (left > 0) {
            const ssize_t n = ::write(in_fds[1], p, left);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            p += n;
            left -= static_cast<size_t>(n);
        }
        wipe(line);
    }
    ::close(in_fds[1]); // EOF: sudo can't ask again

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    char buf[256];
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) {
            out.timed_out = true;
            break;
        }
        pollfd pfd{err_fds[0], POLLIN, 0};
        const int ready = ::poll(&pfd, 1, static_cast<int>(left));
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) continue;
        const ssize_t n = ::read(err_fds[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break; // EOF
        if (out.err.size() < 4096) out.err.append(buf, static_cast<size_t>(n));
    }
    ::close(err_fds[0]);
    if (out.timed_out) ::kill(pid, SIGTERM);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    out.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
    return out;
}

bool contains(const std::string& text, const char* what) { return text.find(what) != std::string::npos; }

std::string last_line(const std::string& text) {
    size_t end = text.find_last_not_of("\r\n ");
    if (end == std::string::npos) return {};
    const size_t start = text.rfind('\n', end);
    return text.substr(start == std::string::npos ? 0 : start + 1, end - (start == std::string::npos ? 0 : start + 1) + 1);
}

} // namespace

void wipe(std::string& secret) {
    volatile char* p = secret.data();
    for (size_t i = 0; i < secret.size(); ++i) p[i] = 0;
    secret.clear();
    secret.shrink_to_fit();
}

bool is_known_action(const std::string& action) {
    return action == "restart-soloist" || action == "relogin";
}

bool password_needed() {
    if (running_as_root()) return false;
    // -n: never prompt; succeeds only if sudo needs no password here.
    const Outcome out = spawn_and_wait({sudo_path(), "-n", "--", helper_path(), "check"}, nullptr, 5000);
    return !(out.started && !out.timed_out && out.exit_code == 0);
}

Result run(const std::string& action, std::string& password, std::string* detail) {
    if (!is_known_action(action)) {
        wipe(password);
        if (detail) *detail = "unknown action";
        return Result::Failed;
    }
    Outcome out;
    if (running_as_root()) {
        out = spawn_and_wait({helper_path(), action}, nullptr, 60000);
    } else {
        // -S: password from stdin; -k: always check it; -p "": no prompt text.
        out = spawn_and_wait({sudo_path(), "-S", "-k", "-p", "", "--", helper_path(), action}, &password, 60000);
    }
    wipe(password);
    if (!out.started) {
        if (detail) *detail = "sudo isn't installed";
        return Result::Failed;
    }
    if (out.timed_out) {
        if (detail) *detail = "timed out";
        return Result::Failed;
    }
    if (out.exit_code == 0) return Result::Ok;
    const std::string& e = out.err;
    if (contains(e, "incorrect password") || contains(e, "Sorry, try again") || contains(e, "no password was provided")) {
        return Result::WrongPassword;
    }
    if (contains(e, "not in the sudoers") || contains(e, "is not allowed to") || contains(e, "may not run sudo")) {
        return Result::NotAllowed;
    }
    if (detail) *detail = last_line(e).empty() ? "exit code " + std::to_string(out.exit_code) : last_line(e);
    return Result::Failed;
}

} // namespace platform::privileged
