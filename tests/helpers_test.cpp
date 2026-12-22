// SPDX-FileCopyrightText: 2026 ZeroSpot contributors
// SPDX-License-Identifier: MIT
//
// The app's helper supervisor (src/app/helpers.cpp) against fake helper
// programs: start, restart after a crash, the Soloist download, the key
// file, the phone setup page on demand, sign-out, and that every helper is
// gone after stop() and when the app is killed.
//
//   g++ -std=c++17 -Isrc/app -Isrc/view/player tests/helpers_test.cpp src/app/helpers.cpp -lpthread -o /tmp/ht && /tmp/ht

#include "helpers.h"

#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

int failures = 0;

void check(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

bool wait_for(const std::function<bool()>& done, int ms) {
    for (int waited = 0; waited < ms; waited += 50) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return done();
}

std::string read_file(const std::string& path) {
    std::ifstream in(path);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

int count_lines(const std::string& path, const std::string& needle) {
    std::ifstream in(path);
    std::string line;
    int n = 0;
    while (std::getline(in, line)) n += line.find(needle) != std::string::npos;
    return n;
}

void write_script(const std::string& path, const std::string& body) {
    std::ofstream(path) << "#!/bin/sh\n" << body;
    ::chmod(path.c_str(), 0755);
}

// Every fake helper logs "start NAME PID" / "stop NAME" to $HT_LOG and
// keeps running until SIGTERM.
std::string fake_loop(const std::string& name, const std::string& extra = "") {
    return "echo \"start " + name + " $$ $*\" >> \"$HT_LOG\"\n" + extra +
           "trap 'echo \"stop " + name + "\" >> \"$HT_LOG\"; exit 0' TERM\n"
           "while :; do sleep 1 & wait $!; done\n";
}

// Running (a zombie waiting for its parent to collect it counts as gone).
bool alive(pid_t pid) {
    if (pid <= 0 || ::kill(pid, 0) != 0) return false;
    const std::string stat = read_file("/proc/" + std::to_string(pid) + "/stat");
    const size_t paren = stat.rfind(')');
    return paren == std::string::npos || paren + 2 >= stat.size() || stat[paren + 2] != 'Z';
}

std::vector<pid_t> started_pids(const std::string& log) {
    std::vector<pid_t> pids;
    std::istringstream in(read_file(log));
    std::string word, name;
    long pid;
    while (in >> word) {
        if (word == "start" && in >> name >> pid) pids.push_back(static_cast<pid_t>(pid));
    }
    return pids;
}

} // namespace

int main() {
    char tmpl[] = "/tmp/zerospot-helpers-XXXXXX";
    const std::string root = ::mkdtemp(tmpl);
    const std::string lib = root + "/lib", home = root + "/home", log = root + "/log";
    ::mkdir(lib.c_str(), 0700);
    ::mkdir(home.c_str(), 0700);
    ::setenv("HT_LOG", log.c_str(), 1);
    ::setenv("HOME", home.c_str(), 1);
    ::unsetenv("XDG_DATA_HOME");
    ::unsetenv("XDG_CONFIG_HOME");
    ::unsetenv("XDG_CACHE_HOME");
    ::setenv("GH0ST_SHELL_FD", "99", 1); // must not reach the helpers

    write_script(lib + "/zerospot-engine-launch",
                 fake_loop("engine", "echo \"engine state=$ZEROSPOT_ENGINE_STATE cache=$XDG_CACHE_HOME "
                                     "shell=${GH0ST_SHELL_FD:-none}\" >> \"$HT_LOG\"\n"));
    write_script(lib + "/zerospot-queue", fake_loop("queue"));
    write_script(lib + "/zerospot-setup", fake_loop("setup"));
    // Soloist: reports the key's length (never the key) and a failed sign-in.
    write_script(lib + "/zerospot-soloist-launch",
                 "[ -e \"$HOME/expired\" ] && exit 10\n" // Soloist: this build has expired
                 "[ -x \"$ZEROSPOT_SOLOIST_BIN\" ] || exit 20\n"
                 "[ -n \"$API_KEY\" ] || exit 21\n"
                 "echo \"soloist key-length ${#API_KEY}\" >> \"$HT_LOG\"\n"
                 "echo 'login failed: invalid API key'\n" +
                     fake_loop("soloist"));
    write_script(lib + "/zerospot-soloist-fetch",
                 "echo \"fetch $1\" >> \"$HT_LOG\"\nsleep 0.3\nmkdir -p \"$1\"\nrm -f \"$HOME/expired\"\n"
                 "printf '#!/bin/sh\\n' > \"$1/soloist\"; chmod 700 \"$1/soloist\"\necho Installed test\n");

    // The key from the phone page.
    const std::string config = home + "/.config/zerospot";
    if (std::system(("mkdir -p '" + config + "'").c_str()) != 0) return 2;
    std::ofstream(config + "/soloist.env") << "# test\nAPI_KEY=abcdefghijklmnopqrstuvwxyz\n";

    app::HelperOptions options;
    options.libexec = lib;
    options.use_keyring = false;
    check("paths from HOME", app::HelperPaths::from_environment(options.paths) &&
                                 options.paths.data == home + "/.local/share/zerospot" &&
                                 options.paths.config == config && options.paths.cache == home + "/.cache/zerospot");

    {
        app::Helpers helpers(options);
        check("starts", helpers.start());
        check("engine and Up Next start",
              wait_for([&] { return count_lines(log, "start engine") == 1 && count_lines(log, "start queue") == 1; },
                       3000));
        check("engine gets its folders, not the shell link",
              wait_for([&] { return count_lines(log, "engine state=" + home + "/.local/share/zerospot/engine cache=" +
                                                         home + "/.cache/zerospot shell=none") == 1; },
                       2000));
        check("Up Next gets its ports", count_lines(log, "start queue") == 1 &&
                                            read_file(log).find("--port 3679 --engine-port 3678 --soloist-port 9878") !=
                                                std::string::npos);
        check("Soloist is downloaded first", wait_for([&] { return count_lines(log, "fetch ") == 1; }, 3000));
        check("then Soloist starts with the key", wait_for([&] { return count_lines(log, "start soloist") == 1; }, 4000) &&
                                                      count_lines(log, "soloist key-length 26") == 1);
        check("Soloist's failed sign-in is reported",
              wait_for([&] { return helpers.helper_status().login_error == "invalid API key"; }, 2000));
        check("has a key, in the file (no keyring)",
              helpers.helper_status().has_key && !helpers.helper_status().key_in_keyring);

        // A crashed helper comes back.
        std::vector<pid_t> pids = started_pids(log);
        const pid_t engine_pid = pids.empty() ? -1 : pids[0];
        ::kill(engine_pid, SIGKILL);
        check("a crashed engine restarts", wait_for([&] { return count_lines(log, "start engine") == 2; }, 5000));

        // The phone page runs only while asked for.
        helpers.open_setup_page();
        check("setup page starts on demand", wait_for([&] { return count_lines(log, "start setup") == 1; }, 2000));
        helpers.close_setup_page();
        check("and stops when the page closes", wait_for([&] { return count_lines(log, "stop setup") == 1; }, 2000));

        // Sign out: the engine's saved login goes, the engine starts again.
        const std::string state = home + "/.local/share/zerospot/engine/state.json";
        std::ofstream(state) << "{}";
        helpers.sign_out_engine();
        check("sign-out restarts the engine", wait_for([&] { return count_lines(log, "start engine") == 3; }, 4000));
        check("and deletes its login", ::access(state.c_str(), F_OK) != 0);

        // A new key from the phone: Soloist starts again.
        helpers.restart_soloist();
        check("restart Soloist", wait_for([&] { return count_lines(log, "start soloist") == 2; }, 4000));

        // Soloist's build expired (it exits with 10): the new one is fetched,
        // then Soloist starts again (not a restart loop, not "not downloaded").
        std::ofstream(home + "/expired") << "1";
        helpers.restart_soloist();
        check("expired Soloist: a new one is fetched", wait_for([&] { return count_lines(log, "fetch ") == 2; }, 4000));
        check("expired Soloist: then it starts again",
              wait_for([&] { return count_lines(log, "start soloist") == 3; }, 4000));
        check("expired Soloist: no problem left", helpers.helper_status().soloist_problem.empty());

        // No key at all: Soloist waits for one.
        ::unlink((config + "/soloist.env").c_str());
        helpers.restart_soloist();
        check("no key: Soloist waits", wait_for([&] { return !helpers.helper_status().has_key; }, 3000));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        check("and doesn't start", count_lines(log, "start soloist") == 3);

        const auto t0 = std::chrono::steady_clock::now();
        helpers.stop();
        const auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        std::printf("     stop took %lld ms\n", static_cast<long long>(ms));
        check("stop is quick", ms < 2500);
        bool any = false;
        for (pid_t pid : started_pids(log)) any = any || alive(pid);
        check("no helper left after stop", !any);
    }

    // With a keyring (a fake secret-tool): the key moves out of the file.
    {
        const std::string vault = root + "/vault";
        write_script(lib + "/secret-tool",
                     "case \"$1\" in\n"
                     "store) cat > '" + vault + "' ;;\n"
                     "lookup) [ -s '" + vault + "' ] && cat '" + vault + "' ;;\n"
                     "*) exit 1 ;;\n"
                     "esac\n");
        std::ofstream(config + "/soloist.env") << "API_KEY=zyxwvutsrqponmlkjihgfedcba\n";
        std::ofstream(log, std::ios::trunc).flush();
        app::HelperOptions keyring = options;
        keyring.use_keyring = true;
        keyring.secret_tool = lib + "/secret-tool";
        app::Helpers helpers(keyring);
        helpers.start();
        check("keyring: Soloist starts with the key",
              wait_for([&] { return count_lines(log, "soloist key-length 26") == 1; }, 5000));
        check("keyring: the key moved out of the file",
              helpers.helper_status().key_in_keyring && ::access((config + "/soloist.env").c_str(), F_OK) != 0 &&
                  read_file(vault) == "zyxwvutsrqponmlkjihgfedcba");
        helpers.restart_soloist();
        check("keyring: read back on the next start",
              wait_for([&] { return count_lines(log, "soloist key-length 26") == 2; }, 5000));
        helpers.stop();
    }

    // The app killed outright (SIGKILL): its helpers die with it.
    std::ofstream(config + "/soloist.env") << "API_KEY=abcdefghijklmnopqrstuvwxyz\n";
    std::ofstream(log, std::ios::trunc).flush();
    const pid_t app = ::fork();
    if (app == 0) {
        app::Helpers helpers(options);
        helpers.start();
        for (;;) ::pause();
    }
    check("helpers of a killed app: started",
          wait_for([&] { return count_lines(log, "start engine") == 1 && count_lines(log, "start soloist") == 1; }, 5000));
    const std::vector<pid_t> pids = started_pids(log);
    ::kill(app, SIGKILL);
    ::waitpid(app, nullptr, 0);
    check("helpers of a killed app: gone", wait_for([&] {
              bool any = false;
              for (pid_t pid : pids) any = any || alive(pid);
              return !any;
          }, 3000));

    if (std::system(("rm -rf '" + root + "'").c_str()) != 0) std::printf("cleanup failed\n");
    std::printf("%s (%d failed)\n", failures ? "FAILED" : "all passed", failures);
    return failures ? 1 : 0;
}
