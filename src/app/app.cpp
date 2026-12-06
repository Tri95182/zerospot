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
#include "pipewire_link.h"
#include "soloist_client.h"
#include "linux_input.h"
#include "logger.h"
#include "shell.h"
#include "theme.h"
#include "ui_context.h"

#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <memory>
#include <string>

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
#define APP_FRAMEBUFFER_DEVICE "/dev/fb0"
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

    if (lv_linux_fbdev_set_file(display, APP_FRAMEBUFFER_DEVICE) != LV_RESULT_OK) {
        lv_display_delete(display);
        return nullptr;
    }

    platform::init_key_input(display);
    return display;
#endif
}
#endif

} // namespace

int Application::run() {
    logger::Logger::init();
    logger::Logger::set_tag("zerospot");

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

    // The Spotify engine (go-librespot) runs as its own service; music keeps
    // playing after this UI exits.
    spotify::EngineClient engine(config.engine_host, static_cast<uint16_t>(config.engine_port));
    spotify::SoloistClient soloist("127.0.0.1", static_cast<uint16_t>(config.soloist_port));
    if (config.playback == "soloist") {
        engine.use_soloist(&soloist);
        soloist.start();
        LOG_INFO("playback through Spotify Soloist on port {}", config.soloist_port);
#if !USE_DESKTOP
        // PipeWire images: let Soloist play into PipeWire (background).
        PipeWireLinkOptions pipewire;
        pipewire.setup_port = config.setup_port;
        start_pipewire_link(pipewire);
#endif
    }
    engine.start();
    spotify::ArtCache art;
    if (config.album_art) {
        art.start();
        if (!art.available()) {
            LOG_WARN("album art disabled: curl not found in PATH");
        }
    }

    player::UiContext context{engine, art, assets, view_model, player::Fonts::load(assets)};
    context.album_art = config.album_art;
    context.setup_port = config.setup_port;
    spotify::LyricsService lyrics;
    if (config.lyrics) {
        lyrics.start();
        context.lyrics = &lyrics;
        if (!lyrics.available()) LOG_WARN("lyrics unavailable: curl not found in PATH");
    }

    player::Shell shell(context);
    shell.build();
    KeyRouter key_router(shell);

    bool running = true;
    auto* quit_observer = lv_subject_add_observer(view_model.quit_requested_subject(),
                                                  quit_requested_observer,
                                                  &running);

    LOG_INFO("ZeroSpot started at {}x{}", lv_display_get_horizontal_resolution(display),
             lv_display_get_vertical_resolution(display));
    while (running
#if USE_DESKTOP
           && simulator_frame.process_events()
#endif
    ) {
        const uint32_t idle_ms = lv_timer_handler();
        // Sleep until the next LVGL timer is due (capped), saving battery.
        lv_delay_ms(idle_ms == LV_NO_TIMER_READY ? 20 : (idle_ms < 5 ? 5 : (idle_ms > 20 ? 20 : idle_ms)));
    }

    if (quit_observer) {
        lv_observer_remove(quit_observer);
    }
    engine.stop();
    soloist.stop();
    art.stop();
    return 0;
}

} // namespace app
