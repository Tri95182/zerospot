/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#include "app.h"

#include "application_config.h"
#include "art_cache.h"
#include "asset_manager.h"
#include "base_viewmodel.h"
#include "engine_client.h"
#include "lyrics.h"
#include "soloist_client.h"
#include "linux_input.h"
#include "logger.h"
#include "shell.h"
#include "system_audio.h"
#include "theme.h"
#include "ui_context.h"

#if !USE_DESKTOP
#include "gh0st_link.h"
#include "helpers.h"
#endif

#include <cerrno>
#include <csignal>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <memory>
#include <string>

#include <fcntl.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <poll.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/signalfd.h>
#include <unistd.h>

#if USE_DESKTOP
#include "desktop_simulator_frame.h"
#endif

#if !USE_DESKTOP
#if APP_USE_DRM
#include "src/drivers/display/drm/lv_linux_drm.h"
#else
#include "src/drivers/display/fb/lv_linux_fbdev.h"
#endif
#endif

#ifndef APP_FRAMEBUFFER_DEVICE
#define APP_FRAMEBUFFER_DEVICE "" // set at build time for development only
#endif

#ifndef APP_DRM_DEVICE
#define APP_DRM_DEVICE "/dev/dri/card0"
#endif

#ifndef APP_DRM_CONNECTOR_ID
#define APP_DRM_CONNECTOR_ID -1
#endif

#ifndef APP_CONFIG_FILE
#define APP_CONFIG_FILE "zerospot.conf"
#endif

namespace app {
namespace {

void quit_requested_observer(lv_observer_t* observer, lv_subject_t* subject) {
    auto* running = static_cast<bool*>(lv_observer_get_user_data(observer));
    if (running && lv_subject_get_int(subject)) {
        *running = false;
    }
}

std::string writable_config_path() {
#if USE_DESKTOP
    return APP_CONFIG_FILE;
#else
    if (const char* xdg_config_home = std::getenv("XDG_CONFIG_HOME")) {
        const std::filesystem::path root(xdg_config_home);
        if (!root.empty() && root.is_absolute()) {
            return (root / "zerospot" / "zerospot.conf").string();
        }
    }
    if (const char* home = std::getenv("HOME")) {
        const std::filesystem::path root(home);
        if (!root.empty() && root.is_absolute()) {
            return (root / ".config" / "zerospot" / "zerospot.conf").string();
        }
    }
    return APP_CONFIG_FILE;
#endif
}

// Routes platform key events into the UI shell.
class KeyRouter {
public:
    explicit KeyRouter(player::Shell& shell) : shell_(shell) {
        platform::set_global_key_listener(on_key, this);
        platform::set_key_release_listener(on_release, this);
    }
    ~KeyRouter() {
        platform::clear_key_release_listener(on_release, this);
        platform::clear_global_key_listener(on_key, this);
    }
    KeyRouter(const KeyRouter&) = delete;
    KeyRouter& operator=(const KeyRouter&) = delete;

private:
    static bool on_key(uint32_t key, const char*, bool long_pressed, void* user_data) {
        auto* router = static_cast<KeyRouter*>(user_data);
        return router && router->shell_.handle_key(key, long_pressed);
    }
    static void on_release(uint32_t key, const char*, void* user_data) {
        auto* router = static_cast<KeyRouter*>(user_data);
        if (router) router->shell_.handle_key_release(key);
    }

    player::Shell& shell_;
};

#if !USE_DESKTOP
// LVGL's lv_delay_ms() spins the CPU unless a delay callback is set (the
// SDL simulator sets SDL_Delay). On the device, really sleep.
void device_delay_ms(uint32_t ms) {
    struct timespec ts{static_cast<time_t>(ms / 1000), static_cast<long>(ms % 1000) * 1000000L};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

// The screen the launcher names ($LV_LINUX_FBDEV_DEVICE, Gh0st OS and
// stock), else /dev/fb_lcd, else the build's default. Never assume fb0.
std::string framebuffer_path() {
    for (const char* name : {"LV_LINUX_FBDEV_DEVICE", "APPLAUNCH_LINUX_FBDEV_DEVICE"}) {
        const char* value = std::getenv(name);
        if (value && value[0] == '/') return value;
    }
    if (APP_FRAMEBUFFER_DEVICE[0] != '\0' && ::access("/dev/fb_lcd", F_OK) != 0) return APP_FRAMEBUFFER_DEVICE;
    return "/dev/fb_lcd";
}

lv_display_t* init_device_display() {
#if APP_USE_DRM
    auto* display = lv_linux_drm_create();
    if (!display) {
        return nullptr;
    }

    if (lv_linux_drm_set_file(display, APP_DRM_DEVICE, APP_DRM_CONNECTOR_ID) != LV_RESULT_OK) {
        lv_display_delete(display);
        return nullptr;
    }

    platform::init_key_input(display);
    return display;
#else
    auto* display = lv_linux_fbdev_create();
    if (!display) {
        return nullptr;
    }

    const std::string fb = framebuffer_path();
    if (lv_linux_fbdev_set_file(display, fb.c_str()) != LV_RESULT_OK) {
        LOG_ERROR("can't open the screen {}", fb);
        lv_display_delete(display);
        return nullptr;
    }

    platform::init_key_input(display);
    return display;
#endif
}
#endif

#if !USE_DESKTOP
// One ZeroSpot at a time: the helpers use fixed local ports.
int take_instance_lock(const std::string& data_dir) {
    std::error_code ec;
    std::filesystem::create_directories(data_dir, ec);
    const std::string path = data_dir + "/running.lock";
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return -2;
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}
#endif

} // namespace

int Application::run() {
    // SIGTERM (Gh0st OS closing the app, or the launcher), SIGINT and SIGHUP
    // arrive through a signalfd in the main loop. Blocked before any thread
    // starts, so every thread inherits the mask.
    sigset_t quit_signals;
    sigemptyset(&quit_signals);
    sigaddset(&quit_signals, SIGTERM);
    sigaddset(&quit_signals, SIGINT);
    sigaddset(&quit_signals, SIGHUP);
    pthread_sigmask(SIG_BLOCK, &quit_signals, nullptr);
    const int signal_fd = ::signalfd(-1, &quit_signals, SFD_CLOEXEC | SFD_NONBLOCK);
    std::signal(SIGPIPE, SIG_IGN);

    logger::Logger::init();
    logger::Logger::set_tag("zerospot");

#if !USE_DESKTOP
    Gh0stLink link;
    const bool gh0st = link.open_from_environment();
    HelperOptions helper_options;
    if (!HelperPaths::from_environment(helper_options.paths)) {
        LOG_ERROR("HOME is not set; ZeroSpot keeps its files in your home folder");
        return 1;
    }
    const int instance_lock = take_instance_lock(helper_options.paths.data);
    if (instance_lock == -1) {
        LOG_ERROR("ZeroSpot is already running");
        return 1;
    }
#endif

    lv_init();
#if !USE_DESKTOP
    lv_delay_set_cb(device_delay_ms);
#endif

    AssetManager assets;
    for (const auto& root : assets.roots()) {
        LOG_INFO("asset root: {}", root.string());
    }

    viewmodel::BaseViewModel view_model;
    const std::string user_config_path = writable_config_path();
    std::string loaded_config_path = APP_CONFIG_FILE;
    if (user_config_path != APP_CONFIG_FILE) {
        std::error_code filesystem_error;
        if (std::filesystem::is_regular_file(user_config_path, filesystem_error)) {
            loaded_config_path = user_config_path;
        }
    }

    ApplicationConfig config;
    std::string config_error;
    if (load_application_config(loaded_config_path, config, config_error)) {
        LOG_INFO("loaded config: {} (engine={}:{}, album_art={})", loaded_config_path,
                 config.engine_host, config.engine_port, config.album_art ? "yes" : "no");
    } else {
        LOG_WARN("failed to load config {}: {}; using defaults", loaded_config_path, config_error);
    }
    view_model.set_dark_mode(config.dark_mode);

#if USE_DESKTOP
    DesktopSimulatorFrame simulator_frame(assets);
    auto* display = simulator_frame.display();
#else
    auto* display = init_device_display();
    platform::set_os_owns_system_keys(gh0st);
#endif
    if (!display) {
        LOG_ERROR("failed to initialize display");
        return 1;
    }

    auto* standard_font = assets.load_standard_font(14);
    view::apply_lvgl_theme(display,
                           view_model.is_dark_mode(),
                           standard_font ? standard_font : LV_FONT_DEFAULT);

#if USE_DESKTOP
    simulator_frame.bind_dark_mode(view_model.dark_mode_subject());
#endif

#if !USE_DESKTOP
    // The library engine, Spotify Soloist, Up Next (and the phone setup page
    // while its screen is open) run as this app's children, as you, only
    // while ZeroSpot is open. Closing ZeroSpot stops them and the music.
    if (const char* libexec = std::getenv("ZEROSPOT_LIBEXEC"); libexec && libexec[0] == '/') {
        helper_options.libexec = libexec; // development builds
    }
    helper_options.engine_port = static_cast<uint16_t>(config.engine_port);
    helper_options.soloist_port = static_cast<uint16_t>(config.soloist_port);
    helper_options.setup_port = static_cast<uint16_t>(config.setup_port);
    helper_options.volume_normalization = config.volume_normalization;
    helper_options.autoplay = config.autoplay;
    Helpers helpers(helper_options);
    helpers.start();
#endif

    spotify::EngineClient engine(config.engine_host, static_cast<uint16_t>(config.engine_port));
    spotify::SoloistClient soloist("127.0.0.1", static_cast<uint16_t>(config.soloist_port));
    engine.use_soloist(&soloist);
    soloist.start();
    engine.start();
    spotify::ArtCache art;
    if (config.album_art) {
        art.start();
        if (!art.available()) {
            LOG_WARN("album art disabled: curl not found");
        }
    }

    player::UiContext context{engine, art, assets, view_model, player::Fonts::load(assets)};
    context.album_art = config.album_art;
    context.setup_port = config.setup_port;
#if !USE_DESKTOP
    context.helpers = &helpers;
    context.gh0st = gh0st;
    context.close_hint = [&link] { link.send({"close-hint"}); };
#endif
    spotify::LyricsService lyrics;
    if (config.lyrics) {
        lyrics.start();
        context.lyrics = &lyrics;
        if (!lyrics.available()) LOG_WARN("lyrics unavailable: curl not found");
    }
    context.config_path = user_config_path;
    context.volume_normalization = config.volume_normalization;
    context.output = config.output;
    context.autoplay = config.autoplay;
    context.lyrics_on = config.lyrics;
    context.set_lyrics = [&context, &lyrics](bool on) {
        if (on) lyrics.start();
        context.lyrics = on ? &lyrics : nullptr;
        context.lyrics_on = on;
    };
    context.set_album_art = [&context, &art](bool on) {
        if (on) art.start();
        context.album_art = on;
    };
    player::audio::SystemAudio system_audio;
    context.audio = &system_audio;

    player::Shell shell(context);
    shell.build();
    KeyRouter key_router(shell);

    bool running = true;
    auto* quit_observer = lv_subject_add_observer(view_model.quit_requested_subject(),
                                                  quit_requested_observer,
                                                  &running);

    LOG_INFO("ZeroSpot started at {}x{}{}", lv_display_get_horizontal_resolution(display),
             lv_display_get_vertical_resolution(display),
#if !USE_DESKTOP
             gh0st ? " (Gh0st OS shell link)" : ""
#else
             ""
#endif
    );

#if USE_DESKTOP
    while (running && simulator_frame.process_events()) {
        const uint32_t idle_ms = lv_timer_handler();
        lv_delay_ms(idle_ms == LV_NO_TIMER_READY ? 20 : (idle_ms < 5 ? 5 : (idle_ms > 20 ? 20 : idle_ms)));
    }
#else
    // Sleep in poll() until LVGL's next timer is due, a key arrives, the
    // Gh0st shell writes, or a quit signal comes. No fixed tick.
    bool paused = false; // Gh0st OS: behind another app or the screen is dark
    // Hand freed memory inside the heap back to the system once a minute
    // (and when going behind); malloc only returns what is at its top.
    auto trim_memory = [] {
#ifdef __GLIBC__
        malloc_trim(0);
#endif
    };
    uint32_t last_trim = lv_tick_get();
    while (running) {
        if (lv_tick_elaps(last_trim) >= 60000) {
            trim_memory();
            last_trim = lv_tick_get();
        }
        int timeout_ms = -1;
        if (!paused) {
            const uint32_t idle_ms = lv_timer_handler();
            if (!running) break;
            timeout_ms = idle_ms == LV_NO_TIMER_READY ? -1 : static_cast<int>(idle_ms);
        }
        pollfd fds[8];
        nfds_t count = 0;
        if (signal_fd >= 0) fds[count++] = {signal_fd, POLLIN, 0};
        const nfds_t link_index = count;
        if (link.available()) fds[count++] = {link.fd(), POLLIN, 0};
        const nfds_t keys_index = count;
        if (!paused) {
            int key_fds[4];
            const size_t keys = platform::key_input_fds(key_fds, 4);
            for (size_t i = 0; i < keys; ++i) fds[count++] = {key_fds[i], POLLIN, 0};
        }
        if (::poll(fds, count, timeout_ms) < 0 && errno != EINTR) {
            LOG_ERROR("poll failed: {}", std::strerror(errno));
            break;
        }
        if (signal_fd >= 0 && fds[0].revents) {
            signalfd_siginfo info{};
            const ssize_t got = ::read(signal_fd, &info, sizeof info);
            if (got == static_cast<ssize_t>(sizeof info)) {
                LOG_INFO("signal {}: closing", info.ssi_signo);
                running = false;
                break;
            }
        }
        if (link.available() && link_index < count && fds[link_index].revents) {
            bool closed = false;
            for (const auto& message : link.receive(closed)) {
                const std::string& verb = message[0];
                if (verb == "hello") {
                    link.send({"hello", "5"});
                } else if (verb == "pause" && !paused) {
                    // Behind another app or the screen is dark: stop drawing,
                    // let go of the keyboard. The music keeps playing
                    // (X-Gh0st-Background=true).
                    paused = true;
                    platform::suspend_key_input();
                    link.send({"paused"});
                    trim_memory();
                } else if (verb == "pause") {
                    link.send({"paused"});
                } else if (verb == "resume" && paused) {
                    paused = false;
                    platform::resume_key_input();
                    lv_obj_invalidate(lv_screen_active());
                    lv_obj_invalidate(lv_layer_top());
                } else if (verb == "lowmem") {
                    LOG_INFO("low memory ({})", message.size() > 1 ? message[1] : std::string("?"));
                }
            }
            if (closed) {
                LOG_WARN("the Gh0st shell link closed");
                link.close();
            }
        }
        if (!paused) {
            for (nfds_t i = keys_index; i < count; ++i) {
                if (fds[i].revents) {
                    platform::read_key_input();
                    break;
                }
            }
        }
    }
#endif

    if (quit_observer) {
        lv_observer_remove(quit_observer);
    }
#if !USE_DESKTOP
    // Helpers first: their sockets close, so the clients below stop at once.
    helpers.stop();
#endif
    engine.stop();
    soloist.stop();
    art.stop();
    lyrics.stop();
#if !USE_DESKTOP
    if (instance_lock >= 0) ::close(instance_lock);
#endif
    if (signal_fd >= 0) ::close(signal_fd);
    return 0;
}

} // namespace app
