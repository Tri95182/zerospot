# Architecture: light on CPU and memory

The CardputerZero has four slow cores and 512 MB of RAM for the OS and
every open app. An app behind others on Gh0st OS is paused, not closed:
what it holds stays held. The panel hangs off SPI, and the device runs on
a battery. Each rule below follows from that.

SDK v1 apps get most of this from the SDK: one loop, redraw on change,
jobs off the loop, pause and resume
([docs/lifecycle.md](https://github.com/therezor/CardPuterZeroOS/blob/main/docs/lifecycle.md)).
Read on for what the SDK can't do for you.

## One loop that sleeps

- Wait in `poll`, `select` or `epoll` on everything that can wake you:
  the keyboard, the shell link, your workers' pipes, your sockets.
- The timeout is the next thing you must do, or forever. Never a fixed
  short tick, and never `sleep(0.01)` in a loop.
- A timer runs only while it shows something: an animation stops its
  timer when it ends. A clock wakes once a minute, on the minute.
- Watch files with inotify and the network with netlink or D-Bus signals.
  Don't read them again and again to see if they changed.

A timer while something moves, in Python:

```python
deadline = None                      # set while the display must tick
while True:
    timeout = None if deadline is None else max(0, deadline - time.monotonic())
    ready, _, _ = select.select([keys, link], [], [], timeout)
    # handle ready fds; on a tick, draw and set the next deadline,
    # or set deadline = None when nothing moves any more
```

Measure time with a monotonic clock (`time.monotonic()`,
`CLOCK_MONOTONIC`). The wall clock jumps when the time syncs.

Check: `top` shows the app at 0.0% while you don't type. Its wakeups:
read `voluntary_ctxt_switches` in `/proc/<pid>/status` twice, ten seconds
apart. Idle, the number barely moves.

## Draw only what changed

- Redraw when something changed, not on a timer.
- Write to the framebuffer only the rows that changed. The driver sends
  changed rows over SPI, and SPI time is what a full frame costs.
- Don't animate what doesn't need it. A spinner while you wait is fine; a
  moving background is not.

## Slow work goes elsewhere

- Network, decoding, scanning and big files run off the loop: in a child
  process, or a thread that ends when its job ends. The result comes back
  over a pipe that the loop waits on.
- No pool of threads that sit idle. A thread or child exists while it
  works.
- Stop your children when you exit. A child left running keeps your app
  "open", and the OS kills the whole group 3 s after SIGTERM.
- In the SDK, `cx.spawn` runs a job as a child process and its output
  joins the loop. In Python without the SDK, `subprocess.Popen` with a
  pipe, or a `threading.Thread` that returns.

## Memory

- **Load late.** Import a heavy module (`numpy`, a codec, a big table)
  when it is first needed, not at start.
- **Free early.** Drop caches, decoded images and buffers when the app
  goes behind (`pause` on the shell link, or the SDK's pause) and when a
  screen closes.
- **Bound everything.** Every cache and queue has a size limit. Logs and
  histories are rings, not lists that grow.
- **Stream.** Read files in pieces or `mmap` them. Never read a whole file
  you don't need whole.
- **Decode at screen size.** The screen is 320x170. Scale a picture as you
  decode it, not after. Keep frames in RGB565, not 32-bit colour.
- **Pick a light runtime.** Python is fine for small apps. Rust, C and C++
  suit heavy ones. A browser engine, Electron or a JVM does not fit.

Check: `grep -E '^(Rss|Pss)' /proc/<pid>/smaps_rollup` right after start,
after heavy use, and once the app has gone behind. Pss should fall back
after heavy use, not climb.

## Pause, resume and exit

- On Gh0st OS, Fn+Tab, a dark screen or the lock pauses the app in front.
  An app on the shell link gets `pause` first: stop timers, let go of
  sound, save, then answer `paused`. After resume, draw the whole frame.
- Stock firmware sends no pause. Idle well anyway: the rules above keep
  an app cheap while it waits.
- SIGTERM: save, stop your children, exit within 3 s.

## Storage

- The card wears and is slow. Write state when it changes, or on pause,
  not every second.
- Write a temp file next to the target, then rename it over the target.
  A crash then leaves the old file whole.
- Data in `~/.local/share/<app>`, settings in `~/.config/<app>`, a cache
  in `~/.cache/<app>` that you keep small.

## Network

- Fetch on open or when the user asks, not on a timer while closed.
- Use push (a socket the server writes to) rather than asking every few
  seconds.
- The user can turn the app's network off on Gh0st OS. Show that you are
  offline and keep working.

## Privacy

- No analytics, tracking or crash reports, and no library that sends
  them.
- Send the user's data only where the app's purpose sends it. Say on
  screen where it goes, and in the Store listing.
- Log to stderr: the journal keeps nothing on Gh0st OS until the user
  turns logs on. Never write a log file that grows. Never log passwords,
  tokens or the user's content.

## Secrets

- Keep passwords and tokens in the keyring through the Secret Service
  (`libsecret-1-0`, or Python's `keyring` from `python3-keyring`).
  Gh0st OS has one (`contract.md`).
- Where no keyring answers, write a file with mode 0600 in
  `~/.config/<app>` and say so. Never put a secret in the code.
- Keep TLS certificate checks on. Never `verify=False`, `curl -k` or
  `CURLOPT_SSL_VERIFYPEER` 0.

## Services

Work that needs a privilege, or that runs while the app is closed, is a
service. It starts on demand and stops when idle: `services.md`.
