# Apps on M5's LVGL template

M5's [Template](https://github.com/CardputerZero/Template) is a C++ app on
LVGL 9.5 with CMake and CPack. Many Store apps start from it. Built as it
comes, it breaks several rules. Fix each one below before you ship. Paths
are the template's.

`tools/gh0st-app-check` finds most of them: run it on the source folder
and on the built `.deb`. It can't see the held-Esc exit in `app.cpp`,
the title bar's timer or LVGL's thread.

## 1. A service that starts the app at boot, as root

`cmake/cm0-package.cmake` installs `cmake/templates/app.service.in` when
`APP_INSTALL_SYSTEMD_SERVICE` is on, and it is on by default. The unit
runs the app at boot, as root, beside the launcher. Delete the option,
the `install()` of the unit and `app.service.in`. The launcher starts the
app.

## 2. One name for every file

The template uses three names: `template_app` (the CMake project),
`templateapp` (what CPack makes of it for Debian, which allows no `_`)
and `template-app` (the config file). Its icon is `template.png` in the
launcher's shared icon folder. Two apps from the template would own the
same files, and apt refuses the second.

- Pick one name that Debian allows: lowercase letters, digits, `+`, `-`
  and `.`. Not the name of a Debian package. Ask the user for it.
- Use it for `project()`, `package_name` in `app-builder.json`, the
  `.desktop` file, the icons in `share/images`, `/usr/share/doc/<name>`,
  `/etc/<name>.conf` and `~/.config/<name>`.

## 3. The screen: `/dev/fb0`

`CMakeLists.txt` sets `APP_FRAMEBUFFER_DEVICE` to `/dev/fb0`, and
`src/app/app.cpp` opens it. The number changes between boots and setups,
and on Gh0st OS the panel is `/dev/fb_lcd`. Default the CMake value to
empty and pick the device at run time:

```cpp
const char* framebuffer_device() {
    if (const char* env = std::getenv("LV_LINUX_FBDEV_DEVICE"); env && env[0] != '\0')
        return env;
    if (APP_FRAMEBUFFER_DEVICE[0] != '\0')
        return APP_FRAMEBUFFER_DEVICE;
    return "/dev/fb_lcd";
}
```

Use the framebuffer. DRM (`APP_USE_DRM`) is not part of the launcher's
contract.

## 4. The keys: every event device

With no `APP_KEY_INPUT_DEVICE`, `src/platform/linux_input.cpp` opens every
`/dev/input/event*` with Esc, an arrow or a few other keys. On Gh0st OS
with the `keyboard` permission that catches a gamepad or a second
keyboard too. In `discover_keypads`, try the launcher's keyboard first,
and scan only when none opens:

```cpp
const char* candidates[] = {
    std::getenv("LV_LINUX_KEYBOARD_DEVICE"),
    APP_KEY_INPUT_DEVICE,
    "/dev/input/cardputer-zero-internal",
    "/dev/input/by-path/platform-3f804000.i2c-event",
};
```

`try_create_keypad` lives in an anonymous namespace there, so this goes
in that file. Never call `EVIOCGRAB`.

## 5. Quitting: "Hold ESC to exit"

The template quits when Esc (or 4) is held on the first page, and says so
in a toast and in `src/view/widgets/help_popup.cpp`. On Gh0st OS the OS
owns a held Esc: it closes the app after 3 s. Quit on a short Esc on the
first page instead, drop the hold handling in `app.cpp`, and change the
help text.

## 6. The loop: 200 wakeups a second

The device loop in `src/app/app.cpp` runs `lv_timer_handler()` then
`lv_delay_ms(5)`, idle or not. LVGL already says when it next needs to
run, and pauses its redraw timer when nothing changed. Sleep in `poll`
until then, and wake early for a key or a signal.

1. **Block SIGTERM and SIGINT before `lv_init`,** before any thread
   exists, and read them from a signalfd. A signal blocked later can land
   on another thread and end the app without a save.

   ```cpp
   int open_signal_fd() {
       sigset_t set;
       sigemptyset(&set);
       sigaddset(&set, SIGTERM);
       sigaddset(&set, SIGINT);
       if (sigprocmask(SIG_BLOCK, &set, nullptr) != 0) return -1;
       int fd = signalfd(-1, &set, SFD_CLOEXEC | SFD_NONBLOCK);
       if (fd < 0) sigprocmask(SIG_UNBLOCK, &set, nullptr);
       return fd;
   }
   ```

2. **Read keys on demand.** In `create_keypad_from_fd`, call
   `lv_indev_set_mode(indev, LV_INDEV_MODE_EVENT)`. Give
   `linux_input.cpp` three small functions for `app.cpp`: one that lists
   the open keypads' fds, one that calls `lv_indev_read` on each, and one
   that deletes the keypad of a closed fd. The scan can open more than
   one keypad, so poll them all.

3. **The loop:**

   ```cpp
   while (running) {
       uint32_t next = lv_timer_handler();
       pollfd fds[9];
       nfds_t n = 0;
       if (signal_fd >= 0) fds[n++] = {signal_fd, POLLIN, 0};
       int keys[8];
       size_t k = platform::keypad_fds(keys, 8);
       for (size_t i = 0; i < k; ++i) fds[n++] = {keys[i], POLLIN, 0};

       int timeout = next == LV_NO_TIMER_READY ? -1 : static_cast<int>(next);
       int ready = poll(fds, n, timeout);
       if (ready < 0 && errno == EINTR) continue;
       if (ready <= 0) { if (ready < 0) break; continue; }

       size_t first = 0;
       if (signal_fd >= 0) {
           first = 1;
           if (fds[0].revents & POLLIN) break;           // save, then exit
       }
       bool keys_ready = false;
       for (nfds_t i = first; i < n; ++i) {
           if (fds[i].revents & (POLLERR | POLLHUP | POLLNVAL))
               platform::close_keypad(fds[i].fd);       // or poll spins forever
           else if (fds[i].revents & POLLIN)
               keys_ready = true;
       }
       if (keys_ready) platform::read_keypads();
   }
   ```

   The desktop build (`USE_DESKTOP`) has no keypad fds: keep its SDL loop
   under `#if USE_DESKTOP`.

The template's long press is its own `lv_timer`, so it keeps working in
event mode.

## 7. Timers and threads that run while idle

- `src/view/widgets/titlebar.cpp` redraws the clock every second and
  reads the battery and network from sysfs every 5 s. Fire the timer once
  a minute, on the minute, read status then, and change a label only when
  its text changes.
- `src/config/lv_conf_cm0.h` sets `LV_USE_OS LV_OS_PTHREAD`, which keeps
  a draw thread waiting all the time. Use `LV_OS_NONE`.

## 8. The fonts

`src/app/asset_manager.cpp` loads
`/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc` and
`NotoSansCJK-Medium.ttc`, but the CPack `Depends` in
`cmake/cm0-package.cmake` names neither package. When the file is
missing, `load_standard_font` returns `nullptr`. An app that passes that
to a label fails `LV_ASSERT_NULL`, and LVGL's default assert handler is
`while(1);`: the app hangs on a frozen screen. The template's own screens
check for null; code you add may not.

1. **Depend on the font,** or drop it. Add `fonts-noto-cjk` to
   `APP_DEBIAN_DEPENDS`. It costs about 90 MB: an app that shows no
   Chinese, Japanese or Korean text can use the built-in Montserrat, or
   ship a small font under the OFL, and depend on nothing.
2. **Use Bold, not Medium.** `NotoSansCJK-Bold.ttc` is in
   `fonts-noto-cjk`. Medium needs `fonts-noto-cjk-extra`, 215 MB more.
3. **Never return null.** In `load_standard_font`, return
   `fallback_font(size)` when the load fails, and make the return type
   `const lv_font_t*`. Callers that keep it change too:
   `src/view/screens/apple_screen.cpp` holds it in `lv_font_t*` members.
   `fallback_font` exists only in the device build; the desktop branch
   keeps returning `nullptr` unless you give it one too.
4. **Make a failed assert end the app,** not hang it. In
   `src/config/lv_conf_cm0.h`:

   ```c
   #define LV_ASSERT_HANDLER_INCLUDE <stdlib.h>
   #define LV_ASSERT_HANDLER abort();
   ```

## 9. Memory

- `LV_COLOR_DEPTH 32` draws in 32-bit colour for a 16-bit panel. With 16,
  LVGL's buffers are half the size. The template builds at 16; check
  your images and gradients on the device after the change.
- `LV_MEM_SIZE` is 32 MB. Pages count only once used, but set it to what
  the app needs.

## The rest

- The template keeps the dark-mode setting in `~/.config`, which is
  right. Write it to a temp file beside it, then rename.
- Put your name in `APP_MAINTAINER` and fill every `TODO` in
  `app-builder.json`. Store screenshots are 320x170, the Store icon is a
  square PNG of 128 to 512 px.
- Everything else in `SKILL.md`, the rules and Before you ship.
