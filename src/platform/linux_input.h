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
// Alt + Tab: show or hide the key legend bar.
constexpr uint32_t kKeyToggleHints = kSpecialKeyBase | 23U;

using KeyReleaseListener = void (*)(uint32_t key, const char* key_name, void* user_data);
using GlobalKeyListener = bool (*)(uint32_t key,
                                   const char* key_name,
                                   bool long_pressed,
                                   void* user_data);

void init_key_input(lv_display_t* display);
void attach_key_router(lv_indev_t* indev);
void set_nav_shortcut_mode(bool enabled);
// CardputerZero arrow keys: Z/F/X/C (the ◀ ▲ ▼ ▶ legends) are arrows on their
// own. While a text field has focus, Fn + Z/F/X/C types those letters.
void set_text_entry_active(bool active);
// Password entry: every letter key types its letter (Z/F/X/C too).
void set_raw_text_entry(bool active);
void register_nav_button(size_t index, lv_obj_t* button);
void unregister_nav_button(size_t index, lv_obj_t* button);
void set_key_release_listener(KeyReleaseListener listener, void* user_data);
void clear_key_release_listener(KeyReleaseListener listener, void* user_data);
void set_global_key_listener(GlobalKeyListener listener, void* user_data);
void clear_global_key_listener(GlobalKeyListener listener, void* user_data);
const char* describe_key(uint32_t key);

} // namespace platform
