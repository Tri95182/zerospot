// Hello Zero: a starter app on SDK v1, for stock firmware and Gh0st OS.
//
// A list page with the Gh0st look: the OS bars, a menu on 8, Help on
// Fn+H, a dialog, a job and a setting that lasts. The SDK draws to the
// panel, reads the keys, and exits on SIGTERM. Rename it and build on it.
//
// On a PC, built against the SDK kit for that PC:
//
//   printf 'down\nenter\nwait 300\n' | ./hello-zero --sim frames
#include "gh0st_app.hpp"

#include <string>

namespace {

constexpr const char *AWAKE = "hello-zero.awake";
constexpr const char *NAME = "hello-zero.name";
constexpr uint32_t RENAME = 1;
constexpr uint32_t KEEP_AWAKE = 2;

class Home : public gh0st::Page {
public:
    std::string_view title() const override { return "Hello Zero"; }
    std::string_view icon() const override { return "sparkles"; }
    std::string_view about() const override {
        return "A starter app on SDK v1. Rename it and build on it.";
    }

    void commands(gh0st::Commands &c) const override {
        c.action(RENAME, "Your name").keys("r").opens();
        c.toggle(KEEP_AWAKE, "Keep screen on", awake_).keys("k");
    }

    void start(gh0st::Cx &cx) override {
        awake_ = cx.get_bool(AWAKE).value_or(false);
        name_ = cx.get_str(NAME).value_or("friend");
        cx.keep_awake(awake_);
        // Slow work runs as a job: the page never waits on it.
        cx.spawn({"uname", "-r"}, [this](gh0st::Cx &, const gh0st::JobEvent &e) {
            if (e.kind == gh0st::JobEvent::Line) kernel_ = std::string(e.line);
        });
    }

    void command(uint32_t id, const gh0st::Step &, gh0st::Cx &cx) override {
        if (id == RENAME) rename(cx);
        if (id == KEEP_AWAKE) flip_awake(cx);
    }

    void key(const gh0st::Key &k, gh0st::Cx &cx) override {
        auto a = list_.key(k);
        if (!a) return;
        bool open = a->kind == gh0st::Action::Open;
        if (a->index == 0 && open) cx.toast("Hello, " + name_);
        if (a->index == 1 && open) rename(cx);
        if (a->index == 2) flip_awake(cx);
    }

    void draw(gh0st::Ui &ui) const override {
        ui.list(list_, {
                           gh0st::Row::text("Say hello").icon("sparkles"),
                           gh0st::Row::link("Your name").value(name_).icon("user"),
                           gh0st::Row::toggle("Keep screen on", awake_).icon("sun"),
                           gh0st::Row::info("Kernel", kernel_).icon("cpu"),
                       });
    }

private:
    void rename(gh0st::Cx &cx) {
        auto d = gh0st::Dialog::text("Your name", "name").value(name_).yes("save");
        cx.ask(d, [this](gh0st::Cx &cx, const gh0st::Answer &a) {
            if (!a.yes() || a.text.empty()) return;
            name_ = std::string(a.text);
            cx.set_str(NAME, name_);
        });
    }

    void flip_awake(gh0st::Cx &cx) {
        awake_ = !awake_;
        cx.set_bool(AWAKE, awake_);
        cx.keep_awake(awake_);
    }

    gh0st::List list_;
    bool awake_ = false;
    std::string name_ = "friend";
    std::string kernel_ = "…";
};

} // namespace

int main(int argc, char **argv) { return gh0st::run(std::make_unique<Home>(), argc, argv); }
