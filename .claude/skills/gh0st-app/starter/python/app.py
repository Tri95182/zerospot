#!/usr/bin/env python3
"""Hello Zero: a starter app on SDK v1, for stock firmware and Gh0st OS.

A list page with the Gh0st look: the OS bars, a menu on 8, Help on Fn+H,
a dialog, a job and a setting that lasts. The SDK draws to the panel,
reads the keys, and exits on SIGTERM. Rename it and build on it.

On a PC, with the SDK kit's library for that PC:

    printf 'down\\nenter\\nwait 300\\n' | python3 app.py --sim frames
"""

import os
import sys

# The SDK ships inside the app: stock firmware has no package of ours.
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "vendor"))

import gh0st_app as g  # noqa: E402

APP_ID = "hello-zero"
AWAKE = APP_ID + ".awake"
NAME = APP_ID + ".name"


class Home(g.Page):
    def __init__(self) -> None:
        self.list = g.List()
        self.awake = False
        self.name = "friend"
        self.kernel = "…"

    def title(self) -> str:
        return "Hello Zero"

    def icon(self) -> str:
        return "sparkles"

    def about(self) -> str:
        return "A starter app on SDK v1. Rename it and build on it."

    def commands(self, c: g.Commands) -> None:
        c.action(self.rename, "Your name", keys="r", opens=True)
        c.toggle(self.flip_awake, "Keep screen on", self.awake, keys="k")

    def start(self, cx: g.Cx) -> None:
        self.awake = bool(cx.get_bool(AWAKE))
        self.name = cx.get_str(NAME) or self.name
        cx.keep_awake(self.awake)
        # Slow work runs as a job: the page never waits on it.
        cx.spawn(["uname", "-r"], self.got_kernel)

    def got_kernel(self, cx: g.Cx, e: g.JobEvent) -> None:
        if e.kind == g.JobEvent.LINE:
            self.kernel = e.line

    def rename(self, cx: g.Cx, step: g.Step) -> None:
        cx.ask(g.Dialog.text("Your name", "name", value=self.name, yes="save"), self.renamed)

    def renamed(self, cx: g.Cx, answer: g.Answer) -> None:
        if answer.yes and answer.text.strip():
            self.name = answer.text.strip()
            cx.set_str(NAME, self.name)

    def flip_awake(self, cx: g.Cx, step: g.Step) -> None:
        self.awake = not self.awake
        cx.set_bool(AWAKE, self.awake)
        cx.keep_awake(self.awake)

    def key(self, key: g.Key, cx: g.Cx) -> None:
        a = self.list.key(key)
        if a is None:
            return
        if a.index == 0 and a.kind == g.Action.OPEN:
            cx.toast(f"Hello, {self.name}")
        elif a.index == 1 and a.kind == g.Action.OPEN:
            self.rename(cx, g.Step(g.Step.RUN))
        elif a.index == 2:
            self.flip_awake(cx, g.Step(g.Step.RUN))

    def draw(self, ui: g.Ui) -> None:
        ui.list(self.list, [
            g.Row.text("Say hello", icon="sparkles"),
            g.Row.link("Your name", value=self.name, icon="user"),
            g.Row.toggle("Keep screen on", self.awake, icon="sun"),
            g.Row.info("Kernel", self.kernel, icon="cpu"),
        ])


if __name__ == "__main__":
    raise SystemExit(g.run(Home(), app_id=APP_ID))
