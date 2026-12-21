#include "linux_input.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>

#if !USE_DESKTOP
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <linux/input.h>
#include <string>
#include <sys/ioctl.h>
#include <unistd.h>
#include <vector>
#endif

#ifndef APP_KEY_INPUT_DEVICE
#define APP_KEY_INPUT_DEVICE ""
#endif

namespace platform {
namespace {

std::array<lv_obj_t*, kNavKeyCount> nav_buttons{};
uint32_t last_key = 0;
bool last_key_pressed = false;
bool nav_shortcut_mode = false;
uint32_t pressed_key = 0;
uint32_t press_started_at = 0;
bool long_press_sent = false;
bool close_hold_sent = false;
bool pressed_key_consumed = false;
lv_timer_t* long_press_timer = nullptr;
KeyReleaseListener key_release_listener = nullptr;
void* key_release_listener_user_data = nullptr;
GlobalKeyListener global_key_listener = nullptr;
void* global_key_listener_user_data = nullptr;

constexpr uint32_t kLongPressMs = 700;
constexpr uint32_t kCloseHoldMs = 3000; // Esc held this long closes the app (as Gh0st OS does)

#if !USE_DESKTOP
struct EvdevKeypad {
    int fd{-1};
    std::string path;
    lv_indev_state_t state{LV_INDEV_STATE_RELEASED};
    uint32_t key{0};
    bool router_event_pending{false};
    uint32_t router_key{0};
    bool router_pressed{false};
};
#endif

size_t nav_key_to_index(uint32_t key) {
    if (nav_shortcut_mode) {
        switch (key) {
            case LV_KEY_ESC:
                return 4;
            case 'z':
            case 'Z':
            case LV_KEY_LEFT:
                return 1;
            case 'c':
            case 'C':
            case LV_KEY_RIGHT:
                return 3;
            default:
                return kNavKeyCount;
        }
    }

    switch (key) {
        case '4':
        case LV_KEY_ESC:
            return 0;
        case '5':
            return 1;
        case '6':
            return 2;
        case '7':
            return 3;
        case '8':
            return 4;
        default:
            return kNavKeyCount;
    }
}

void dispatch_nav_key(uint32_t key) {
    const auto index = nav_key_to_index(key);
    if (index >= nav_buttons.size()) {
        return;
    }

    auto* button = nav_buttons[index];
    if (!button || !lv_obj_is_valid(button) || !lv_obj_has_flag(button, LV_OBJ_FLAG_CLICKABLE)) {
        return;
    }

    lv_obj_send_event(button, LV_EVENT_CLICKED, nullptr);
}

bool emit_global_key(uint32_t key, bool long_pressed) {
    return global_key_listener &&
           global_key_listener(key, describe_key(key), long_pressed, global_key_listener_user_data);
}

void long_press_timer_cb(lv_timer_t*) {
    if (!pressed_key) {
        return;
    }
    const uint32_t held = lv_tick_elaps(press_started_at);
    if (pressed_key == LV_KEY_ESC && long_press_sent && !close_hold_sent && held >= kCloseHoldMs) {
        close_hold_sent = true;
        emit_global_key(kKeyCloseHold, false);
        return;
    }
    if (long_press_sent || held < kLongPressMs) {
        return;
    }

    long_press_sent = true;
    if (emit_global_key(pressed_key, true)) {
        pressed_key_consumed = true;
    }
}

void ensure_long_press_timer() {
    if (!long_press_timer) {
        long_press_timer = lv_timer_create(long_press_timer_cb, 40, nullptr);
    }
    if (long_press_timer) {
        lv_timer_resume(long_press_timer);
        lv_timer_reset(long_press_timer);
    }
}

void route_key_state(uint32_t key, bool pressed) {
    const bool new_hold = pressed && (!last_key_pressed || pressed_key != key);
    if (new_hold) {
        pressed_key = key;
        press_started_at = lv_tick_get();
        long_press_sent = false;
        close_hold_sent = false;
        pressed_key_consumed = emit_global_key(key, false);
        ensure_long_press_timer();
        if (!pressed_key_consumed) {
            dispatch_nav_key(key);
        }
    }
    else if (!pressed && last_key_pressed && pressed_key == key) {
        if (key_release_listener) {
            key_release_listener(key, describe_key(key), key_release_listener_user_data);
        }
        pressed_key = 0;
        pressed_key_consumed = false;
        if (long_press_timer) {
            lv_timer_pause(long_press_timer);
        }
    }

    last_key = key;
    last_key_pressed = pressed;
}

void key_event_cb(lv_event_t* event) {
    LV_UNUSED(event);

    auto* indev = lv_indev_active();
    if (!indev) {
        return;
    }

#if !USE_DESKTOP
    auto* keypad = static_cast<EvdevKeypad*>(lv_indev_get_driver_data(indev));
    if (keypad) {
        // LVGL emits LV_EVENT_KEY on every poll, even when evdev had no new event.
        if (!keypad->router_event_pending) {
            return;
        }

        keypad->router_event_pending = false;
        const auto key = keypad->router_key;
        const bool pressed = keypad->router_pressed;

        route_key_state(key, pressed);
        return;
    }
#endif

    const auto key = lv_indev_get_key(indev);
    const bool pressed = lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED;

    route_key_state(key, pressed);
}

#if !USE_DESKTOP
// Modifier state for translating evdev codes into characters.
bool shift_down = false;
bool caps_lock = false;
bool fn_down = false;
bool ctrl_down = false;
bool alt_down = false;            // only if the keyboard reports Fn as a key
bool text_entry_active = false;  // a text field (Search) has focus
bool os_owns_system_keys = false; // Gh0st OS: volume, mute and screenshot keys are the OS's
uint32_t pressed_as[KEY_MAX + 1] = {}; // key delivered for each held code
std::vector<lv_indev_t*> keypads;

bool is_fn_code(uint16_t code) {
    return code == KEY_FN;
}

bool is_shift_code(uint16_t code) {
    return code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT;
}

// Keys that auto-repeat while held (list scrolling, deleting, volume).
bool is_repeatable(uint32_t key) {
    switch (key) {
        case LV_KEY_UP:
        case LV_KEY_DOWN:
        case LV_KEY_LEFT:
        case LV_KEY_RIGHT:
        case LV_KEY_BACKSPACE:
        case ';':
        case '.':
        case ',':
        case '/':
        case '-':
        case '=':
        case '[':
        case ']':
            return true;
        default:
            return false;
    }
}

uint32_t map_letter(char letter) {
    const bool upper = shift_down != caps_lock;
    return static_cast<uint32_t>(upper ? letter - 'a' + 'A' : letter);
}

uint32_t map_evdev_key(uint16_t code) {
    if (os_owns_system_keys) {
        switch (code) {
            case KEY_VOLUMEUP:
            case KEY_VOLUMEDOWN:
            case KEY_MUTE:
            case KEY_SYSRQ:
            case KEY_BRIGHTNESSUP:
            case KEY_BRIGHTNESSDOWN:
                return 0;
            default:
                break;
        }
    }
    if (code == KEY_H && ctrl_down) return kKeyToggleHints; // Ctrl + H
    // The arrow legends: Z ◀, F ▲, X ▼, C ▶ are arrows without Fn. In a text
    // field (Search) they type their letters, and Fn + Z/F/X/C are the arrows.
    const bool letters_first = text_entry_active && !fn_down;
    switch (code) {
        case KEY_F: return letters_first ? map_letter('f') : static_cast<uint32_t>(LV_KEY_UP);
        case KEY_X: return letters_first ? map_letter('x') : static_cast<uint32_t>(LV_KEY_DOWN);
        case KEY_Z: return letters_first ? map_letter('z') : static_cast<uint32_t>(LV_KEY_LEFT);
        case KEY_C: return letters_first ? map_letter('c') : static_cast<uint32_t>(LV_KEY_RIGHT);
        default: break;
    }
    // Fn + Z/F/X/C may reach us as the kernel's arrow codes: arrows, also in
    // a text field.
    // Letters: KEY_Q.. are not contiguous, so map through a table.
    struct LetterMap {
        uint16_t code;
        char letter;
    };
    static constexpr LetterMap letters[] = {
        {KEY_A, 'a'}, {KEY_B, 'b'}, {KEY_C, 'c'}, {KEY_D, 'd'}, {KEY_E, 'e'}, {KEY_F, 'f'},
        {KEY_G, 'g'}, {KEY_H, 'h'}, {KEY_I, 'i'}, {KEY_J, 'j'}, {KEY_K, 'k'}, {KEY_L, 'l'},
        {KEY_M, 'm'}, {KEY_N, 'n'}, {KEY_O, 'o'}, {KEY_P, 'p'}, {KEY_Q, 'q'}, {KEY_R, 'r'},
        {KEY_S, 's'}, {KEY_T, 't'}, {KEY_U, 'u'}, {KEY_V, 'v'}, {KEY_W, 'w'}, {KEY_X, 'x'},
        {KEY_Y, 'y'}, {KEY_Z, 'z'},
    };
    for (const auto& entry : letters) {
        if (entry.code == code) {
            const bool upper = shift_down != caps_lock;
            return static_cast<uint32_t>(upper ? entry.letter - 'a' + 'A' : entry.letter);
        }
    }

    // US layout digits and punctuation, unshifted / shifted.
    struct SymbolMap {
        uint16_t code;
        char plain;
        char shifted;
    };
    static constexpr SymbolMap symbols[] = {
        {KEY_1, '1', '!'}, {KEY_2, '2', '@'}, {KEY_3, '3', '#'}, {KEY_4, '4', '$'},
        {KEY_5, '5', '%'}, {KEY_6, '6', '^'}, {KEY_7, '7', '&'}, {KEY_8, '8', '*'},
        {KEY_9, '9', '('}, {KEY_0, '0', ')'}, {KEY_MINUS, '-', '_'}, {KEY_EQUAL, '=', '+'},
        {KEY_LEFTBRACE, '[', '{'}, {KEY_RIGHTBRACE, ']', '}'}, {KEY_BACKSLASH, '\\', '|'},
        {KEY_SEMICOLON, ';', ':'}, {KEY_APOSTROPHE, '\'', '"'}, {KEY_GRAVE, '`', '~'},
        {KEY_COMMA, ',', '<'}, {KEY_DOT, '.', '>'}, {KEY_SLASH, '/', '?'},
    };
    for (const auto& entry : symbols) {
        if (entry.code == code) {
            return static_cast<uint32_t>(static_cast<unsigned char>(shift_down ? entry.shifted : entry.plain));
        }
    }

    switch (code) {
        case KEY_ESC:
            return LV_KEY_ESC;
        case KEY_LEFT:
            return LV_KEY_LEFT;
        case KEY_RIGHT:
            return LV_KEY_RIGHT;
        case KEY_UP:
            return LV_KEY_UP;
        case KEY_DOWN:
            return LV_KEY_DOWN;
        case KEY_ENTER:
        case KEY_KPENTER:
            return LV_KEY_ENTER;
        case KEY_BACKSPACE:
            return LV_KEY_BACKSPACE;
        case KEY_DELETE:
            return LV_KEY_DEL;
        case KEY_TAB:
            return LV_KEY_NEXT;
        case KEY_SPACE:
            return ' ';
        case KEY_HOME:
            return LV_KEY_HOME;
        case KEY_END:
            return LV_KEY_END;
        case KEY_PAGEUP:
            return '<';
        case KEY_PAGEDOWN:
            return '>';
        case KEY_PLAYPAUSE:
            return ' ';
        case KEY_VOLUMEUP:
            return '=';
        case KEY_PREVIOUSSONG:
            return kKeyMediaPrev;
        case KEY_NEXTSONG:
            return kKeyMediaNext;
        case KEY_MUTE:
            return kKeyMediaMute;
        case KEY_VOLUMEDOWN:
            return '-';
        case KEY_SYSRQ:
            return kKeyPrintScreen;
        case KEY_HELP:
            return kKeyHelp;
        default:
            return 0;
    }
}

bool has_nav_keys(int fd) {
    unsigned long key_bits[(KEY_MAX / (sizeof(unsigned long) * 8)) + 1] = {};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key_bits)), key_bits) < 0) {
        return false;
    }

    auto has_key = [&](int code) {
        const auto bits_per_word = static_cast<int>(sizeof(unsigned long) * 8);
        return (key_bits[code / bits_per_word] & (1UL << (code % bits_per_word))) != 0;
    };

    // Any device with a keyboard: the built-in matrix keyboard, or a USB
    // keyboard plugged into the Cardputer's USB-A port.
    return has_key(KEY_ESC) || has_key(KEY_ENTER) || has_key(KEY_SPACE) || has_key(KEY_A) ||
           has_key(KEY_LEFT) || has_key(KEY_RIGHT) || has_key(KEY_4) || has_key(KEY_SYSRQ) ||
           has_key(KEY_HELP);
}

void evdev_read_cb(lv_indev_t* indev, lv_indev_data_t* data) {
    auto* keypad = static_cast<EvdevKeypad*>(lv_indev_get_driver_data(indev));
    data->continue_reading = false;
    if (!keypad || keypad->fd < 0) {
        data->state = LV_INDEV_STATE_RELEASED;
        if (keypad) data->key = keypad->key;
        return;
    }

    input_event input{};
    while (read(keypad->fd, &input, sizeof(input)) == sizeof(input)) {
        if (input.type != EV_KEY) {
            continue;
        }

        if (is_shift_code(input.code)) {
            shift_down = input.value != 0;
            continue;
        }
        if (input.code == KEY_CAPSLOCK) {
            if (input.value == 1) caps_lock = !caps_lock;
            continue;
        }
        if (input.code == KEY_LEFTCTRL || input.code == KEY_RIGHTCTRL) {
            ctrl_down = input.value != 0;
            continue;
        }
        if (input.code == KEY_LEFTALT || input.code == KEY_RIGHTALT) {
            alt_down = input.value != 0;
            continue;
        }
        if (is_fn_code(input.code)) {
            fn_down = input.value != 0;
            continue;
        }
        if (input.code > KEY_MAX) {
            continue;
        }

        // Release (and autorepeat) deliver what the press delivered, even if
        // the text field gained or lost focus meanwhile.
        uint32_t key = 0;
        if (input.value == 1) {
            key = map_evdev_key(input.code);
            pressed_as[input.code] = key;
        } else {
            key = pressed_as[input.code] ? pressed_as[input.code] : map_evdev_key(input.code);
            if (input.value == 0) pressed_as[input.code] = 0;
        }
        if (!key) {
            continue;
        }
        if (input.value == 2) {
            // Kernel autorepeat: deliver navigation keys again as fresh presses.
            if (is_repeatable(key)) {
                emit_global_key(key, false);
            }
            continue;
        }

        keypad->key = key;
        keypad->state = input.value ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        keypad->router_event_pending = true;
        keypad->router_key = key;
        keypad->router_pressed = keypad->state == LV_INDEV_STATE_PRESSED;
        data->continue_reading = true;
        break;
    }

    data->key = keypad->key;
    data->state = keypad->state;
}

void evdev_delete_cb(lv_event_t* event) {
    auto* indev = static_cast<lv_indev_t*>(lv_event_get_target(event));
    auto* keypad = static_cast<EvdevKeypad*>(lv_indev_get_driver_data(indev));
    if (!keypad) {
        return;
    }

    if (keypad->fd >= 0) {
        close(keypad->fd);
    }
    for (auto it = keypads.begin(); it != keypads.end(); ++it) {
        if (*it == indev) {
            keypads.erase(it);
            break;
        }
    }
    delete keypad;
}

lv_indev_t* create_keypad_from_fd(int fd, const char* path) {
    auto* keypad = new EvdevKeypad;
    keypad->fd = fd;
    keypad->path = path;

    auto* indev = lv_indev_create();
    if (!indev) {
        delete keypad;
        close(fd);
        return nullptr;
    }

    lv_indev_set_type(indev, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(indev, evdev_read_cb);
    lv_indev_set_driver_data(indev, keypad);
    lv_indev_add_event_cb(indev, evdev_delete_cb, LV_EVENT_DELETE, nullptr);
    // Read only when the main loop's poll() says a key arrived (no timer).
    lv_indev_set_mode(indev, LV_INDEV_MODE_EVENT);
    attach_key_router(indev);
    keypads.push_back(indev);
    return indev;
}

lv_indev_t* try_create_keypad(const char* path) {
    if (!path || path[0] == '\0') {
        return nullptr;
    }

    const int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        LV_LOG_WARN("failed to open input device %s: %s", path, strerror(errno));
        return nullptr;
    }

    if (!has_nav_keys(fd)) {
        close(fd);
        return nullptr;
    }

    std::fprintf(stderr, "zerospot: keyboard %s\n", path);
    return create_keypad_from_fd(fd, path);
}

// The keyboard the launcher names ($LV_LINUX_KEYBOARD_DEVICE), else the
// CardputerZero's own keyboard by its stable names. Never grabbed: the OS
// keeps reading it too (Gh0st OS closes apps on a held Esc).
void discover_keypads(lv_display_t* display) {
    std::vector<std::string> candidates;
    for (const char* name : {"LV_LINUX_KEYBOARD_DEVICE", "APPLAUNCH_LINUX_KEYBOARD_DEVICE"}) {
        const char* value = std::getenv(name);
        if (value && value[0] == '/') candidates.emplace_back(value);
    }
    if (APP_KEY_INPUT_DEVICE[0] != '\0') candidates.emplace_back(APP_KEY_INPUT_DEVICE);
    candidates.emplace_back("/dev/input/cardputer-zero-internal");
    candidates.emplace_back("/dev/input/by-path/platform-3f804000.i2c-event");
    for (const auto& path : candidates) {
        if (auto* indev = try_create_keypad(path.c_str())) {
            lv_indev_set_display(indev, display);
            return;
        }
    }
    std::fprintf(stderr, "zerospot: no keyboard found (set LV_LINUX_KEYBOARD_DEVICE)\n");
}
#endif

} // namespace

void init_key_input(lv_display_t* display) {
#if !USE_DESKTOP
    discover_keypads(display);
#else
    LV_UNUSED(display);
#endif
}

void attach_key_router(lv_indev_t* indev) {
    if (!indev || lv_indev_get_type(indev) != LV_INDEV_TYPE_KEYPAD) {
        return;
    }

    lv_indev_add_event_cb(indev, key_event_cb, LV_EVENT_KEY, nullptr);
}

void set_nav_shortcut_mode(bool enabled) {
    nav_shortcut_mode = enabled;
}

void set_os_owns_system_keys(bool owned) {
#if !USE_DESKTOP
    os_owns_system_keys = owned;
#else
    (void)owned;
#endif
}

size_t key_input_fds(int* fds, size_t max) {
    size_t n = 0;
#if !USE_DESKTOP
    for (lv_indev_t* indev : keypads) {
        auto* keypad = static_cast<EvdevKeypad*>(lv_indev_get_driver_data(indev));
        if (keypad && keypad->fd >= 0 && n < max) fds[n++] = keypad->fd;
    }
#else
    (void)fds;
    (void)max;
#endif
    return n;
}

void read_key_input() {
#if !USE_DESKTOP
    for (lv_indev_t* indev : std::vector<lv_indev_t*>(keypads)) lv_indev_read(indev);
#endif
}

void suspend_key_input() {
#if !USE_DESKTOP
    for (lv_indev_t* indev : keypads) {
        auto* keypad = static_cast<EvdevKeypad*>(lv_indev_get_driver_data(indev));
        if (!keypad) continue;
        if (keypad->fd >= 0) close(keypad->fd);
        keypad->fd = -1;
        keypad->state = LV_INDEV_STATE_RELEASED;
        keypad->router_event_pending = false;
    }
    // Keys held when we went behind come back released.
    shift_down = fn_down = ctrl_down = alt_down = false;
    std::memset(pressed_as, 0, sizeof pressed_as);
    pressed_key = 0;
    last_key_pressed = false;
    pressed_key_consumed = false;
    if (long_press_timer) lv_timer_pause(long_press_timer);
#endif
}

void resume_key_input() {
#if !USE_DESKTOP
    for (lv_indev_t* indev : keypads) {
        auto* keypad = static_cast<EvdevKeypad*>(lv_indev_get_driver_data(indev));
        if (!keypad || keypad->fd >= 0 || keypad->path.empty()) continue;
        keypad->fd = open(keypad->path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (keypad->fd < 0) {
            std::fprintf(stderr, "zerospot: can't reopen keyboard %s: %s\n", keypad->path.c_str(), strerror(errno));
        }
    }
#endif
}

void set_text_entry_active(bool active) {
#if !USE_DESKTOP
    text_entry_active = active;
#else
    (void)active;
#endif
}

void register_nav_button(size_t index, lv_obj_t* button) {
    if (index >= nav_buttons.size()) {
        return;
    }

    nav_buttons[index] = button;
}

void unregister_nav_button(size_t index, lv_obj_t* button) {
    if (index >= nav_buttons.size()) {
        return;
    }

    if (!button || nav_buttons[index] == button) {
        nav_buttons[index] = nullptr;
    }
}

void set_key_release_listener(KeyReleaseListener listener, void* user_data) {
    key_release_listener = listener;
    key_release_listener_user_data = user_data;
}

void clear_key_release_listener(KeyReleaseListener listener, void* user_data) {
    if (key_release_listener == listener && key_release_listener_user_data == user_data) {
        key_release_listener = nullptr;
        key_release_listener_user_data = nullptr;
    }
}

void set_global_key_listener(GlobalKeyListener listener, void* user_data) {
    global_key_listener = listener;
    global_key_listener_user_data = user_data;
}

void clear_global_key_listener(GlobalKeyListener listener, void* user_data) {
    if (global_key_listener == listener && global_key_listener_user_data == user_data) {
        global_key_listener = nullptr;
        global_key_listener_user_data = nullptr;
    }
}

const char* describe_key(uint32_t key) {
    switch (key) {
        case LV_KEY_ESC:
            return "Esc";
        case LV_KEY_LEFT:
            return "Left";
        case LV_KEY_RIGHT:
            return "Right";
        case LV_KEY_UP:
            return "Up";
        case LV_KEY_DOWN:
            return "Down";
        case LV_KEY_ENTER:
            return "Enter";
        case LV_KEY_BACKSPACE:
            return "Backspace";
        case LV_KEY_NEXT:
            return "Tab";
        case kKeyPrintScreen:
            return "PrintScreen";
        case kKeyHelp:
            return "Help";
        default:
            break;
    }

    static char buffer[24];
    if (key >= 32 && key <= 126) {
        std::snprintf(buffer, sizeof(buffer), "%c", static_cast<char>(key));
    }
    else {
        std::snprintf(buffer, sizeof(buffer), "Key_%u", key);
    }
    return buffer;
}

} // namespace platform
