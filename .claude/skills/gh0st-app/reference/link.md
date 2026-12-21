# The Gh0st shell link

Optional. An app that never uses it runs fine. An app that does can show
toasts, keep the screen on, and pause cleanly instead of being frozen. The
full spec is "Shell link" in
[docs/apps.md](https://github.com/therezor/CardPuterZeroOS/blob/main/docs/apps.md).

On stock firmware there is no link: `GH0ST_SHELL_FD` is unset. Make every
link call a no-op then, as `starter/plain-python/app.py` does.

## Transport

- `GH0ST_SHELL_FD` holds the number of an fd your app inherited. It is one
  end of a `socketpair(AF_UNIX, SOCK_SEQPACKET)`. No path, no listener.
- Set close-on-exec on it at once, so your children don't inherit it.
- One message per packet, UTF-8, fields split by a tab:
  `verb<TAB>arg<TAB>arg`. Up to 8 KB.
- Send with `MSG_NOSIGNAL`. If a send fails, keep running.
- Ignore verbs you don't know. Both sides do.

```python
import os, socket

fd = os.environ.get("GH0ST_SHELL_FD")
link = socket.socket(fileno=int(fd)) if fd else None
if link:
    link.set_inheritable(False)
    link.setblocking(False)

def send(*fields):
    if link:
        try:
            link.send("\t".join(fields).encode(), socket.MSG_NOSIGNAL)
        except OSError:
            pass
```

Put `link.fileno()` in the same `select` or `poll` as your keyboard.

## Say hello

The shell sends `hello 5 ...` first. Answer `hello` with the version you
speak:

```python
send("hello", "5")
```

Saying `hello` makes your app "linked". From then on the shell expects you
to answer `pause`.

## Messages you send

| Message | What it does |
|---|---|
| `hello` `5` | You speak the link |
| `paused` | The answer to `pause`, within 100 ms |
| `toast` text | A short message for 1.5 s |
| `awake` `1` or `0` | Keep the screen on while you are in front, or let it go dark again |
| `close-hint` | Esc on your first page: the shell shows "Hold Esc to close" |
| `sound` name | A system sound: `move`, `select`, `back`, `open`, `close`, `error`, `notice`, `warn` and more. Only while in front, and only while `gh0st.sounds` in `~/.config/cardputerzero/config.json` is not `false`: the shell doesn't check it, you do |
| `open` name | Open another app by its `.desktop` stem. Yours comes back when it closes |
| `open-file` path | Open a file in the app its type opens with |
| `open-with` name path | Open a file in app `name`. The path is absolute and the file exists |
| `leave` | Step back to the app that opened yours, or home, without closing |

A path is one field. Write `%` as `%25`, and a control byte (a tab, a
line break) or a byte that isn't UTF-8 as `%XX`. Decode paths you get
the same way.

```python
def esc_path(path: bytes) -> str:
    return "".join(chr(b) if 0x20 <= b < 0x7f and b != 0x25 else "%%%02X" % b
                   for b in path)
```

That escapes every byte outside ASCII too, which is allowed: the shell
decodes any `%XX`.

## Messages you get

| Message | What to do |
|---|---|
| `hello` `5` [words] | The shell's version and offers. Ignore offers you don't use |
| `pause` | Stop drawing. Close the keyboard. Let go of a camera or a half-written file. Send `paused` |
| `resume` | Open the keyboard. Draw the whole screen |
| `lowmem` level | Memory is short (50, 100, 255 is critical). Drop caches |
| `open` path | Another app opened this file in yours |
| `action` tag id | The user picked action `id` of your notice `tag` |
| `lock` `1` or `0` | The device locked or unlocked |

## Pausing well

```python
def on_shell(fields):
    if fields[0] == "pause":
        keyboard.close()
        send("paused")
    elif fields[0] == "resume":
        keyboard.open()
        draw_everything()
```

After `paused`, the shell stops your process group, unless the user lets
your app run behind. On `resume` you are running again: redraw all of the
screen, not only what changed.

An app with `X-Gh0st-Background=true` that answers `hello` keeps running
behind. It must then really stop drawing on `pause`, or it draws over the
app in front.

## Advanced, for apps that need them

- **`keys`**: answer `hello 5 keys` and the shell sends each key as
  `key code value` instead of typing into your keyboard device. Only do
  this if you stop reading evdev at the same time.
- **`bar`**: the shell offers `bar` where it can draw the top bar for you.
  You then send `bar 1 icon title context status tone tabs front` and leave
  rows 0 to 17 blank.
- **`pointer`**: where the shell reads a mouse, it sends
  `pointer kind x y` for clicks on your screen.

SDK v1, for Python, C, C++ and Rust (`SKILL.md`, Pick a path), does all
of this for you. Its `hello` adds `sdk=1`, so a later Gh0st OS
keeps speaking to it as SDK v1 expects.
