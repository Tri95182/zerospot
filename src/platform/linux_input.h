#pragma once

#include "lvgl.h"

#include <cstddef>
#include <cstdint>

namespace platform {

constexpr size_t kNavKeyCount = 5;
constexpr uint32_t kSpecialKeyBase = 0x200000U;
constexpr uint32_t kKeyPrintScreen = kSpecialKeyBase | 18U;
constexpr uint32_t kKeyHelp = kSpecialKeyBase | 19U;
// Media keys (CardputerZero Fn layer: play/pause, previous, next, mute).
constexpr uint32_t kKeyMediaPrev = kSpecialKeyBase | 20U;
constexpr uint32_t kKeyMediaNext = kSpecialKeyBase | 21U;
constexpr uint32_t kKeyMediaMute = kSpecialKeyBase | 22U;
// Ctrl + H: show or hide the key legend bar.
constexpr uint32_t kKeyToggleHints = kSpecialKeyBase | 23U;
// Esc held 3 s: close the app (sent once per hold).
constexpr uint32_t kKeyCloseHold = kSpecialKeyBase | 24U;

using KeyReleaseListener = void (*)(uint32_t key, const char* key_name, void* user_data);
using GlobalKeyListener = bool (*)(uint32_t key,
                                   const char* key_name,
                                   bool long_pressed,
                                   void* user_data);

void init_key_input(lv_display_t* display);
// The keyboard's file descriptors, for the main loop's poll(); then
// read_key_input() when one is readable (the keypads are in event mode).
size_t key_input_fds(int* fds, size_t max);
void read_key_input();
// Gh0st OS pause / resume: close the keyboard while behind, open it again.
void suspend_key_input();
void resume_key_input();
// Gh0st OS acts on the volume, mute, brightness and screenshot keys itself.
void set_os_owns_system_keys(bool owned);
void attach_key_router(lv_indev_t* indev);
void set_nav_shortcut_mode(bool enabled);
// CardputerZero arrow keys: Z/F/X/C (the ◀ ▲ ▼ ▶ legends) are arrows on their
// own. While a text field has focus, Fn + Z/F/X/C types those letters.
void set_text_entry_active(bool active);
void register_nav_button(size_t index, lv_obj_t* button);
void unregister_nav_button(size_t index, lv_obj_t* button);
void set_key_release_listener(KeyReleaseListener listener, void* user_data);
void clear_key_release_listener(KeyReleaseListener listener, void* user_data);
void set_global_key_listener(GlobalKeyListener listener, void* user_data);
void clear_global_key_listener(GlobalKeyListener listener, void* user_data);
const char* describe_key(uint32_t key);

} // namespace platform
