---
name: gh0st-app-audit
description: Review an M5Stack CardputerZero app, its source or its .deb, against the gh0st-app rules before it ships or is published to the Store. Use when asked to check, audit, review or vet a CardputerZero or Gh0st OS app, its dependencies, install scripts, services, memory or CPU use, or whether it works on both stock firmware and Gh0st OS.
---

# Audit an app

This skill checks an app and reports. It changes nothing unless the user
asks for fixes; then follow `../gh0st-app-port/SKILL.md`.

It needs the `gh0st-app` skill beside this one: the rules are in
`../gh0st-app/SKILL.md` and the checker in `../gh0st-app/tools/`.

## 1. Run the checker

On the source folder, and on the built `.deb` when there is one. They
find different things: the source shows code, the `.deb` shows what
really ships.

```sh
python3 <skills>/gh0st-app/tools/gh0st-app-check --json path/to/app
python3 <skills>/gh0st-app/tools/gh0st-app-check --json path/to/app_1.0_arm64.deb
```

`<skills>` is the folder the skills sit in, such as `.claude/skills`.

Exit code 0 means no errors, 1 errors, 2 an input it can't read. Each
finding has a level (`error`, `warning`, `note`), a file and line, a
message and a fix.

On a CardputerZero, add `--device`: dpkg and apt then say who owns each
file the app opens, whether `Depends:` installs, and which services it
would bring.

## 2. Read what the checker can't

The checker reads text. Read the code for these yourself:

- **Dependencies at run time.** A path built from pieces, a command
  named in a config file, a library opened with `dlopen`. Each one's
  package must be in `Depends:`. Only Debian's Essential set is free
  (`../gh0st-app/reference/dependencies.md`).
- **Font and file fallbacks.** For every font or shared file the app
  opens: what happens when the load fails? A null font in LVGL hangs the
  app. Follow the value to its use.
- **The main loop.** Does the app wait in `poll`/`select` with a timeout
  of "next thing to do" or forever? Any fixed short tick, any loop with a
  sleep of under a second, any timer left running while nothing moves?
  (`../gh0st-app/reference/architecture.md`)
- **Memory.** Caches and queues without a size limit. Whole files read
  into memory. Pictures decoded at full size. Heavy modules imported at
  start.
- **Children and exit.** Does SIGTERM save and exit within 3 s? Are
  children stopped? Does anything `setsid` or daemonize itself?
- **A helper service.** Does it run as a dynamic user with only the
  capabilities it needs? Is it socket-started, and does it exit when
  idle? Does it check every request, and offer only fixed commands?
  (`../gh0st-app/reference/services.md`)
- **Root in disguise.** A script that writes sudoers, a setuid copy made
  at run time, a polkit rule, a unit that runs as root. On stock each one
  hands root to every program of the user.
- **Privacy.** Analytics, tracking, crash reports, or user data sent
  anywhere the app's purpose doesn't need. Log files that grow.
- **Network and secrets.** TLS checks turned off. Passwords or tokens in
  plain files, in the code or in logs.
- **Sound.** ALSA `hw:` opened directly, or streams left open while
  paused.
- **Upgrades.** Does the new version read what the last one saved?
- **Both systems.** On stock there is no shell link and no sandbox. On
  Gh0st OS there is no root and the app may be paused. Does the app
  handle a missing `GH0ST_SHELL_FD`, a missing helper socket, the network
  turned off?

## 3. Report

Write the report for the app's author. Plain words, short sentences.

1. **Verdict, one line:** ready to ship, ready after fixes, or not
   ready.
2. **Must fix:** every checker error and every problem from step 2 that
   breaks a rule. For each: the file and line, what goes wrong and on
   which system, and the fix.
3. **Should fix:** warnings that cost memory, CPU or battery.
4. **Check by hand:** what only a device can show. Open from the home
   screen, Fn+Tab away and back, Esc held 3 s leaves no process,
   `top` at 0.0% while idle, install and remove leave nothing behind.

Don't list notes the author can do nothing about. Don't pad the report.
