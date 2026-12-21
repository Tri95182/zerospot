//! Hello Zero: a starter app on SDK v1, for stock firmware and Gh0st OS.
//!
//! A list page with the Gh0st look: the OS bars, a menu on 8, Help on
//! Fn+H, a dialog, a job and a setting that lasts. The SDK draws to the
//! panel, reads the keys, and exits on SIGTERM. Rename it and build on it.
//!
//! On a PC:
//!
//!     printf 'down\nenter\nwait 300\n' | cargo run -- --sim frames

use gh0st_app::prelude::*;

const AWAKE: &str = "hello-zero.awake";
const NAME: &str = "hello-zero.name";
const RENAME: u32 = 1;
const KEEP_AWAKE: u32 = 2;

struct Home {
    list: List,
    awake: bool,
    name: String,
    kernel: String,
}

impl Home {
    fn rename(&self, cx: &mut Cx) {
        let d = Dialog::text("Your name", "name")
            .value(&self.name)
            .yes("save");
        cx.ask(RENAME, d);
    }

    fn flip_awake(&mut self, cx: &mut Cx) {
        self.awake = !self.awake;
        cx.settings().set_bool(AWAKE, self.awake);
        cx.keep_awake(self.awake);
    }
}

impl Page for Home {
    fn title(&self) -> &str {
        "Hello Zero"
    }

    fn icon(&self) -> &str {
        "sparkles"
    }

    fn about(&self) -> &str {
        "A starter app on SDK v1. Rename it and build on it."
    }

    fn commands(&self, c: &mut Commands) {
        c.add(Command::action(RENAME, "Your name").keys("r").opens());
        c.add(Command::toggle(KEEP_AWAKE, "Keep screen on", self.awake).keys("k"));
    }

    fn start(&mut self, cx: &mut Cx) {
        self.awake = cx.settings().get_bool(AWAKE).unwrap_or(false);
        if let Some(name) = cx.settings().get_str(NAME) {
            self.name = name.to_string();
        }
        cx.keep_awake(self.awake);
        // Slow work runs as a job: the page never waits on it.
        cx.spawn(&["uname", "-r"]);
    }

    fn job(&mut self, _: Job, event: JobEvent, _: &mut Cx) {
        if let JobEvent::Line(line) = event {
            self.kernel = line;
        }
    }

    fn command(&mut self, id: u32, _: Step, cx: &mut Cx) {
        match id {
            RENAME => self.rename(cx),
            KEEP_AWAKE => self.flip_awake(cx),
            _ => {}
        }
    }

    fn answer(&mut self, id: u32, answer: Answer, cx: &mut Cx) {
        if let (RENAME, Answer::Yes(name)) = (id, answer)
            && !name.trim().is_empty()
        {
            self.name = name.trim().to_string();
            cx.settings().set_str(NAME, &self.name);
        }
    }

    fn key(&mut self, key: Key, cx: &mut Cx) {
        match self.list.key(key) {
            Some(Action::Open(0)) => cx.toast(&format!("Hello, {}", self.name)),
            Some(Action::Open(1)) => self.rename(cx),
            Some(Action::Open(2) | Action::Change(2, _)) => self.flip_awake(cx),
            _ => {}
        }
    }

    fn draw(&self, ui: &mut Ui) {
        ui.list(
            &self.list,
            &[
                Row::text("Say hello").icon("sparkles"),
                Row::link("Your name").value(&self.name).icon("user"),
                Row::toggle("Keep screen on", self.awake).icon("sun"),
                Row::info("Kernel", &self.kernel).icon("cpu"),
            ],
        );
    }
}

fn main() {
    gh0st_app::run(Home {
        list: List::new(),
        awake: false,
        name: "friend".into(),
        kernel: "…".into(),
    });
}
