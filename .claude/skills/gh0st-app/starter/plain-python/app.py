#!/usr/bin/env python3
"""A starter app for the CardputerZero: works on stock firmware and on Gh0st OS.

It draws to the framebuffer, reads keys from evdev, exits on SIGTERM, and
speaks the Gh0st shell link when there is one. Rename it and build on it.

Host test without a panel:
    python3 app.py --fb /tmp/frame.raw --size 320x170 --once
"""

import argparse
import fcntl
import mmap
import os
import select
import signal
import socket
import struct
import sys

from PIL import Image, ImageChops, ImageDraw, ImageFont

APP_ID = "hello-zero"
# Write only under home. The working directory is the launcher's, not yours.
STATE = os.path.join(os.path.expanduser("~"), ".local", "share", APP_ID, "state")
ITEMS = ["Say hello", "Show a toast", "Keep screen on", "Quit"]

# linux/input-event-codes.h
EV_KEY = 1
KEY_ESC, KEY_ENTER, KEY_UP, KEY_DOWN = 1, 28, 103, 108
# Fn+F and Fn+X send Up and Down. F and X alone move too, as their printed arrows say.
KEY_F, KEY_X = 33, 45

FBIOGET_VSCREENINFO = 0x4600
FBIOGET_FSCREENINFO = 0x4602
EVENT = struct.Struct("llHHi")  # struct input_event
FIX = struct.Struct("16sL4I3HI")  # struct fb_fix_screeninfo, up to line_length

KEYBOARDS = (
    "/dev/input/cardputer-zero-internal",
    "/dev/input/by-path/platform-3f804000.i2c-event",
)


class Screen:
    """The panel. Its path comes from the launcher, its size from the driver."""

    def __init__(self, path=None, size=None):
        path = (path or os.environ.get("LV_LINUX_FBDEV_DEVICE")
                or os.environ.get("APPLAUNCH_LINUX_FBDEV_DEVICE") or "/dev/fb_lcd")
        if size:
            # A plain file on a PC: no driver to ask.
            self.width, self.height = size
            self.stride = self.width * 2
            self.fd = os.open(path, os.O_RDWR | os.O_CREAT, 0o644)
            os.ftruncate(self.fd, self.stride * self.height)
        else:
            self.fd = os.open(path, os.O_RDWR)
            var = bytearray(160)
            fcntl.ioctl(self.fd, FBIOGET_VSCREENINFO, var)
            self.width, self.height = struct.unpack_from("2I", var, 0)
            bpp = struct.unpack_from("I", var, 24)[0]
            if bpp != 16:
                raise OSError("expected a 16-bit framebuffer, got %d" % bpp)
            fix = bytearray(FIX.size)
            fcntl.ioctl(self.fd, FBIOGET_FSCREENINFO, fix)
            self.stride = FIX.unpack(fix)[-1]  # line_length
        self.map = mmap.mmap(self.fd, self.stride * self.height)

    def show(self, img):
        r, g, b = img.convert("RGB").split()
        high = ImageChops.add(r.point(lambda v: v & 0xF8), g.point(lambda v: v >> 5))
        low = ImageChops.add(g.point(lambda v: (v << 3) & 0xE0), b.point(lambda v: v >> 3))
        data = Image.merge("LA", (low, high)).tobytes()
        row = self.width * 2
        if self.stride == row:
            self.map[:len(data)] = data
            return
        for y in range(self.height):
            self.map[y * self.stride:y * self.stride + row] = data[y * row:(y + 1) * row]

    def close(self):
        self.map.close()
        os.close(self.fd)


class Keyboard:
    """The device keyboard. Under Gh0st's sandbox this path is the app's own keyboard."""

    def __init__(self):
        self.fd = None

    def open(self):
        self.close()
        paths = [os.environ.get("LV_LINUX_KEYBOARD_DEVICE"),
                 os.environ.get("APPLAUNCH_LINUX_KEYBOARD_DEVICE"), *KEYBOARDS]
        for path in filter(None, paths):
            try:
                self.fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
                return
            except OSError:
                continue
        raise OSError("no keyboard")

    def close(self):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None

    def read(self):
        """Key presses (value 1) and repeats (2) as (code, value). Never grabs the device."""
        try:
            data = os.read(self.fd, EVENT.size * 64)
        except BlockingIOError:
            return []
        keys = []
        for i in range(0, len(data) - EVENT.size + 1, EVENT.size):
            _, _, kind, code, value = EVENT.unpack_from(data, i)
            if kind == EV_KEY and value in (1, 2):
                keys.append((code, value))
        return keys


class Link:
    """The Gh0st shell link. Absent on stock firmware: every call is then a no-op."""

    def __init__(self):
        fd = os.environ.get("GH0ST_SHELL_FD")
        self.sock = None
        if fd and fd.isdigit():
            try:
                self.sock = socket.socket(fileno=int(fd))
                self.sock.set_inheritable(False)
                self.sock.setblocking(False)
                self.send("hello", "5")
            except OSError:
                self.sock = None

    def fileno(self):
        return self.sock.fileno()

    def send(self, *fields):
        if self.sock:
            try:
                self.sock.send("\t".join(fields).encode(), socket.MSG_NOSIGNAL)
            except OSError:
                pass  # The shell went away or its queue is full: keep running.

    def read(self):
        messages = []
        while self.sock:
            try:
                packet = self.sock.recv(8192)
            except BlockingIOError:
                break
            except OSError:
                self.sock = None
                break
            if not packet:
                self.sock = None
                break
            messages.append(packet.decode(errors="replace").split("\t"))
        return messages


class App:
    def __init__(self, screen, keyboard, link):
        self.screen, self.keyboard, self.link = screen, keyboard, link
        self.selected = load_state()
        self.message = "Hello from the starter app"
        self.awake = False
        self.running = True
        self.paused = False
        self.font = load_font(15)

    def draw(self):
        w, h = self.screen.width, self.screen.height
        img = Image.new("RGB", (w, h), (12, 12, 16))
        d = ImageDraw.Draw(img)
        d.rectangle((0, 0, w, 18), fill=(30, 30, 40))
        d.text((6, 1), "Starter", font=self.font, fill=(235, 235, 235))
        row = 24
        for i, item in enumerate(ITEMS):
            y = 24 + i * row
            if i == self.selected:
                d.rectangle((4, y, w - 5, y + row - 3), fill=(52, 92, 200))
            label = item + (": on" if item == "Keep screen on" and self.awake else "")
            d.text((10, y + 2), label, font=self.font, fill=(255, 255, 255))
        d.text((6, h - 19), self.message, font=self.font, fill=(160, 160, 170))
        self.screen.show(img)

    def key(self, code, value):
        if code in (KEY_UP, KEY_F):
            self.selected = (self.selected - 1) % len(ITEMS)
        elif code in (KEY_DOWN, KEY_X):
            self.selected = (self.selected + 1) % len(ITEMS)
        elif code == KEY_ENTER:
            self.choose()
        elif code == KEY_ESC:
            # A first page has nowhere to go back to: Gh0st shows "Hold Esc to close".
            if value == 1:
                self.link.send("close-hint")
            return
        else:
            return
        self.draw()

    def choose(self):
        item = ITEMS[self.selected]
        if item == "Say hello":
            self.message = "Hello, %s" % os.environ.get("USER", "friend")
        elif item == "Show a toast":
            self.link.send("toast", "A toast from the starter app")
            self.message = "Toast sent" if self.link.sock else "No Gh0st shell here"
        elif item == "Keep screen on":
            self.awake = not self.awake
            self.link.send("awake", "1" if self.awake else "0")
        elif item == "Quit":
            self.running = False

    def shell(self, fields):
        verb = fields[0]
        if verb == "pause":
            # Let go of what a stop would freeze, then say so within 100 ms.
            self.paused = True
            self.keyboard.close()
            self.link.send("paused")
        elif verb == "resume":
            self.paused = False
            try:
                self.keyboard.open()
            except OSError:
                self.running = False
                return
            self.draw()  # The whole screen, every time.
        elif verb == "lowmem":
            pass  # Drop caches here.


def load_state():
    try:
        with open(STATE) as f:
            return int(f.read()) % len(ITEMS)
    except (OSError, ValueError):
        return 0


def save_state(selected):
    os.makedirs(os.path.dirname(STATE), exist_ok=True)
    tmp = STATE + ".tmp"
    with open(tmp, "w") as f:
        f.write(str(selected))
    os.replace(tmp, STATE)


def load_font(size):
    for path in ("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                 "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf"):
        try:
            return ImageFont.truetype(path, size)
        except OSError:
            continue
    return ImageFont.load_default()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--fb", help="framebuffer, or a file with --size")
    parser.add_argument("--size", help="WxH, for a plain file on a PC")
    parser.add_argument("--once", action="store_true", help="draw one frame and exit")
    args = parser.parse_args()
    size = tuple(int(v) for v in args.size.split("x")) if args.size else None

    screen = Screen(args.fb, size)
    keyboard = Keyboard()
    link = Link()
    app = App(screen, keyboard, link)
    app.draw()
    if args.once:
        screen.close()
        return 0
    keyboard.open()

    # SIGTERM comes from a held Esc: save, then exit within 3 s.
    wake_r, wake_w = os.pipe()
    os.set_blocking(wake_w, False)
    signal.set_wakeup_fd(wake_w)

    def stop(*_):
        app.running = False
    for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
        signal.signal(sig, stop)

    # One loop, no timers: the app sleeps until a key, a shell message or a signal.
    while app.running:
        fds = [wake_r]
        if keyboard.fd is not None:
            fds.append(keyboard.fd)
        if link.sock:
            fds.append(link.fileno())
        try:
            ready, _, _ = select.select(fds, [], [])
        except InterruptedError:
            continue
        if wake_r in ready:
            os.read(wake_r, 64)
        if link.sock and link.fileno() in ready:
            for fields in link.read():
                app.shell(fields)
        if keyboard.fd is not None and keyboard.fd in ready and not app.paused:
            for code, value in keyboard.read():
                app.key(code, value)
                if not app.running:
                    break

    save_state(app.selected)
    keyboard.close()
    screen.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
