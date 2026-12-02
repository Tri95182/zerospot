/*
 * SPDX-FileCopyrightText: 2026 ZeroTune contributors
 *
 * SPDX-License-Identifier: MIT
 *
 * zerotune-setup: lets a phone on the same Wi-Fi enter the Spotify Soloist
 * API key, so setup needs no command line.
 *
 * - Closed by default. The Cardputer UI opens a setup window from the device
 *   itself (loopback only: POST /local/open), which creates a fresh 6-digit
 *   PIN shown on the screen and inside the QR code. The window closes after
 *   a few minutes, after a successful save, or after 5 wrong PINs.
 * - A phone opens http://<cardputer-ip>:<port>/#pin=NNNNNN, pastes the key
 *   and posts it to /api/key. The key is written to
 *   $STATE_DIRECTORY/soloist.env (0600); a systemd path unit restarts Spotify
 *   Soloist with it.
 * - The Cardputer can also ask for a Spotify sign-out (loopback only: POST
 *   /local/relogin). It writes relogin.request; zerotune-engine-relogin.path
 *   then clears the library engine's saved login so it shows the sign-in QR.
 * - Queue guard: Spotify Soloist can't remove queue entries, so songs taken
 *   out of Up Next (loopback: POST /local/queue/hide) are skipped when they
 *   start. This runs here, as a service, so it works while the ZeroTune app
 *   is closed and the music plays on.
 * - The key and the PIN are never logged or sent back to the network.
 */

#include "json.h"
#include "ws_client.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

namespace {

namespace json = spotify::json;

constexpr size_t kMaxHeader = 8192;
constexpr size_t kMaxBody = 4096;
constexpr int kMaxPinFailures = 5;

struct Options {
    int port = 8088;
    std::string state_dir;
    int window_seconds = 600;
    int soloist_port = 9878; // 0: no queue guard
};

struct SetupState {
    bool open = false;
    std::string pin;
    time_t open_until = 0;
    int failures = 0;
    int saved = 0;           // successful saves since start
    std::string message;     // last outcome, shown on the Cardputer
};

Options g_options;
SetupState g_state;

// --- Queue guard --------------------------------------------------------------

struct HiddenEntry {
    std::string uid;
    std::string uri;
    time_t added;
};

constexpr size_t kMaxHidden = 200;
constexpr long kHiddenMaxAge = 24 * 3600; // a song not reached in a day is dropped

std::mutex g_hidden_mutex;
std::deque<HiddenEntry> g_hidden;
bool g_guard_connected = false;

void prune_hidden_locked() {
    const time_t cutoff = std::time(nullptr) - kHiddenMaxAge;
    while (!g_hidden.empty() && (g_hidden.size() > kMaxHidden || g_hidden.front().added < cutoff)) {
        g_hidden.pop_front();
    }
}

void guard_log(const char* text);

// Follows Soloist's events; when a hidden song starts, skips it.
void queue_guard_loop() {
    spotify::WsClient ws;
    std::string current_uri;
    for (;;) {
        std::string error;
        if (!ws.connect("127.0.0.1", static_cast<uint16_t>(g_options.soloist_port), "/", 2000, error)) {
            {
                std::lock_guard<std::mutex> lock(g_hidden_mutex);
                g_guard_connected = false;
            }
            std::this_thread::sleep_for(std::chrono::seconds(3));
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(g_hidden_mutex);
            g_guard_connected = true;
        }
        ws.send_text(R"({"command":"get_state"})");
        for (;;) {
            std::string message;
            const auto result = ws.read_message(message, 5000);
            if (result == spotify::WsClient::ReadResult::Timeout) continue;
            if (result == spotify::WsClient::ReadResult::Closed) break;
            const json::Value event = json::parse(message);
            const std::string type = event["type"].str();
            if (type != "playback_state" && type != "track_changed") continue;
            const std::string uri = event["item"]["uri"].str();
            if (uri.empty() || uri == current_uri) continue;
            current_uri = uri;
            bool skip = false;
            {
                std::lock_guard<std::mutex> lock(g_hidden_mutex);
                prune_hidden_locked();
                for (auto it = g_hidden.begin(); it != g_hidden.end(); ++it) {
                    if (it->uri == uri) {
                        g_hidden.erase(it);
                        skip = true;
                        break;
                    }
                }
            }
            if (skip) {
                ws.send_text(R"({"command":"skip_next"})");
                guard_log("skipped a song taken out of Up Next");
            }
        }
        ws.close();
        current_uri.clear();
    }
}

time_t now() { return std::time(nullptr); }

void log_line(const char* text) {
    std::fprintf(stderr, "zerotune-setup: %s\n", text);
    std::fflush(stderr);
}

void guard_log(const char* text) {
    log_line(text);
}

std::string key_file() { return g_options.state_dir + "/soloist.env"; }

bool key_file_exists() {
    struct stat st {};
    return ::stat(key_file().c_str(), &st) == 0 && st.st_size > 0;
}

void close_window(const std::string& message) {
    g_state.open = false;
    g_state.pin.clear();
    g_state.open_until = 0;
    g_state.failures = 0;
    if (!message.empty()) g_state.message = message;
}

void expire_window() {
    if (g_state.open && now() >= g_state.open_until) {
        close_window("Setup timed out");
        log_line("setup window timed out");
    }
}

std::string random_pin() {
    unsigned char bytes[8] = {};
    int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t got = ::read(fd, bytes, sizeof bytes);
        (void)got;
        ::close(fd);
    }
    uint64_t value = 0;
    for (unsigned char b : bytes) value = (value << 8) | b;
    char text[8];
    std::snprintf(text, sizeof text, "%06u", static_cast<unsigned>(value % 1000000u));
    return text;
}

bool same_secret(const std::string& a, const std::string& b) {
    if (a.size() != b.size() || a.empty()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

// IPv4 addresses phones can reach, Wi-Fi first.
std::vector<std::string> lan_addresses() {
    std::vector<std::string> wifi, other;
    struct ifaddrs* list = nullptr;
    if (::getifaddrs(&list) != 0) return {};
    for (struct ifaddrs* it = list; it; it = it->ifa_next) {
        if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET) continue;
        if (!(it->ifa_flags & IFF_UP) || (it->ifa_flags & IFF_LOOPBACK)) continue;
        char text[INET_ADDRSTRLEN] = {};
        const auto* sin = reinterpret_cast<const sockaddr_in*>(it->ifa_addr);
        if (!::inet_ntop(AF_INET, &sin->sin_addr, text, sizeof text)) continue;
        const std::string name = it->ifa_name ? it->ifa_name : "";
        (name.rfind("wl", 0) == 0 ? wifi : other).push_back(text);
    }
    ::freeifaddrs(list);
    wifi.insert(wifi.end(), other.begin(), other.end());
    return wifi;
}

// Accepts what Spotify issues (printable ASCII, no spaces) and rejects
// anything that could break the systemd EnvironmentFile line.
std::string clean_key(const std::string& raw, std::string& error) {
    size_t begin = 0, end = raw.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(raw[begin]))) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(raw[end - 1]))) --end;
    std::string key = raw.substr(begin, end - begin);
    if (key.empty()) {
        error = "Paste your API key first.";
        return {};
    }
    for (char c : key) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x21 || u > 0x7e || c == '"' || c == '\'' || c == '\\' || c == '`' || c == '$') {
            error = "That doesn't look like an API key (it has spaces or unusual characters).";
            return {};
        }
    }
    if (key.size() < 16 || key.size() > 512) {
        error = "That doesn't look like an API key (it is " + std::to_string(key.size()) +
                " characters long).";
        return {};
    }
    return key;
}

// Asks systemd (zerotune-engine-relogin.path) to sign the engine out. The
// file is rewritten, never deleted, so the path unit fires once per request.
bool write_relogin_request() {
    const std::string path = g_options.state_dir + "/relogin.request";
    const std::string tmp = path + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    const std::string body = "requested " + std::to_string(static_cast<long long>(now())) + "\n";
    bool ok = ::write(fd, body.data(), body.size()) == static_cast<ssize_t>(body.size());
    ok = ::fsync(fd) == 0 && ok;
    ::close(fd);
    if (!ok || ::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

bool write_key(const std::string& key) {
    const std::string path = key_file();
    const std::string tmp = path + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    const std::string body = "# Written by zerotune-setup (phone setup)\nAPI_KEY=" + key + "\n";
    bool ok = ::write(fd, body.data(), body.size()) == static_cast<ssize_t>(body.size());
    ok = ::fsync(fd) == 0 && ok;
    ::close(fd);
    if (!ok || ::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

// --- The phone page -------------------------------------------------------

const char* kPage = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="referrer" content="no-referrer">
<title>ZeroTune setup</title>
<style>
:root{color-scheme:dark}
body{margin:0;background:#121212;color:#f2f2f2;font:16px/1.45 system-ui,-apple-system,Segoe UI,Roboto,sans-serif}
main{max-width:460px;margin:0 auto;padding:22px 18px 40px}
h1{font-size:22px;margin:0 0 4px}
.sub{color:#a7a7a7;margin:0 0 22px}
.step{background:#1f1f1f;border-radius:12px;padding:16px;margin:0 0 14px}
.step h2{font-size:16px;margin:0 0 6px}
.step p{margin:0 0 10px;color:#cfcfcf}
.n{display:inline-block;width:22px;height:22px;border-radius:11px;background:#1ed760;color:#000;text-align:center;font-weight:700;font-size:14px;line-height:22px;margin-right:8px}
a.btn,button{display:block;width:100%;box-sizing:border-box;border:0;border-radius:24px;padding:13px;font:700 16px system-ui,sans-serif;text-align:center;text-decoration:none;cursor:pointer}
a.btn{background:#2a2a2a;color:#f2f2f2;margin-top:8px}
button{background:#1ed760;color:#000;margin-top:12px}
button:disabled{opacity:.5}
label{display:block;font-size:14px;color:#a7a7a7;margin:10px 0 4px}
input{width:100%;box-sizing:border-box;background:#121212;color:#f2f2f2;border:1px solid #3a3a3a;border-radius:8px;padding:12px;font:15px ui-monospace,Menlo,monospace}
input:focus{outline:2px solid #1ed760;border-color:transparent}
#msg{margin-top:14px;padding:12px;border-radius:8px;display:none}
#msg.ok{display:block;background:#123d22;color:#9ff0bd}
#msg.err{display:block;background:#3d1218;color:#ffb3bb}
.small{font-size:13px;color:#8a8a8a}
</style></head><body><main>
<h1>ZeroTune setup</h1>
<p class="sub">Add your Spotify Soloist API key to this Cardputer.</p>
<div class="step"><h2><span class="n">1</span>Get your API key</h2>
<p>Sign in to Spotify for Developers with your Premium account, accept the terms if asked and generate a key. Then copy it.</p>
<a class="btn" href="https://developer.spotify.com/dashboard/soloist" target="_blank" rel="noopener noreferrer">Open Spotify for Developers Soloist</a>
<a class="btn" href="https://developer.spotify.com/documentation/soloist/tutorials/getting-started" target="_blank" rel="noopener noreferrer">Step-by-step guide</a>
</div>
<div class="step"><h2><span class="n">2</span>Paste it here</h2>
<form id="f" autocomplete="off">
<label for="key">Soloist API key</label>
<input id="key" type="password" spellcheck="false" autocapitalize="off" autocorrect="off" placeholder="Paste your key">
<label><input id="show" type="checkbox" style="width:auto"> Show key</label>
<div id="pinrow"><label for="pin">PIN shown on the Cardputer</label>
<input id="pin" inputmode="numeric" maxlength="6" placeholder="6 digits"></div>
<button id="save" type="submit">Save to Cardputer</button>
</form>
<div id="msg"></div>
</div>
<div class="step"><h2><span class="n">3</span>Pick the Cardputer in Spotify</h2>
<p>When the Cardputer says <b>Pick this Cardputer in Spotify</b>, open Spotify on this phone, tap the devices icon and choose <b>Cardputer Zero</b>. You only do this once.</p>
</div>
<p class="small">Your key goes straight to the Cardputer on your Wi-Fi and is stored there only. Keep it private.</p>
</main><script>
(function(){
var m=/pin=(\d{6})/.exec(location.hash);var pin=document.getElementById('pin');
if(m){pin.value=m[1];document.getElementById('pinrow').style.display='none';history.replaceState(null,'',location.pathname);}
var key=document.getElementById('key');
document.getElementById('show').onchange=function(e){key.type=e.target.checked?'text':'password';};
var msg=document.getElementById('msg'),btn=document.getElementById('save');
function say(t,ok){msg.textContent=t;msg.className=ok?'ok':'err';}
document.getElementById('f').onsubmit=function(e){
e.preventDefault();btn.disabled=true;say('Saving…',true);
fetch('/api/key',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({pin:pin.value.trim(),key:key.value})})
.then(function(r){return r.json().then(function(j){return{ok:r.ok,j:j};});})
.then(function(r){if(r.ok){key.value='';say('Saved! The Cardputer is starting Spotify Soloist. Now do step 3.',true);}
else{btn.disabled=false;if(r.j.pin_needed){document.getElementById('pinrow').style.display='block';}say(r.j.error||'Something went wrong.',false);}})
.catch(function(){btn.disabled=false;say('Could not reach the Cardputer. Is this phone on the same Wi-Fi?',false);});
};
})();
</script></body></html>
)HTML";

// --- HTTP plumbing ----------------------------------------------------------

struct Request {
    std::string method;
    std::string path;
    std::string body;
    bool loopback = false;
};

const char* reason(int status) {
    switch (status) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 500: return "Internal Server Error";
        default: return "Error";
    }
}

void send_all(int fd, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return;
        }
        sent += static_cast<size_t>(n);
    }
}

void respond(int fd, int status, const std::string& type, const std::string& body) {
    std::string out = "HTTP/1.1 " + std::to_string(status) + " " + reason(status) + "\r\n";
    out += "Content-Type: " + type + "\r\n";
    out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    out += "Cache-Control: no-store\r\n";
    out += "X-Content-Type-Options: nosniff\r\n";
    out += "X-Frame-Options: DENY\r\n";
    out += "Referrer-Policy: no-referrer\r\n";
    out += "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; "
           "style-src 'unsafe-inline'; connect-src 'self'; form-action 'self'; frame-ancestors 'none'\r\n";
    out += "Connection: close\r\n\r\n";
    out += body;
    send_all(fd, out);
}

void respond_json(int fd, int status, const json::Value& value) {
    respond(fd, status, "application/json", value.dump());
}

json::Value error_json(const std::string& message) {
    json::Value v = json::Value::make_object();
    v.set("error", json::Value::make_string(message));
    return v;
}

bool read_request(int fd, Request& req, int& error_status) {
    std::string data;
    char buf[1024];
    size_t header_end = std::string::npos;
    while (header_end == std::string::npos) {
        ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        data.append(buf, static_cast<size_t>(n));
        header_end = data.find("\r\n\r\n");
        if (header_end == std::string::npos && data.size() > kMaxHeader) {
            error_status = 413;
            return false;
        }
    }
    const std::string head = data.substr(0, header_end);
    std::string rest = data.substr(header_end + 4);

    const size_t line_end = head.find("\r\n");
    const std::string first = head.substr(0, line_end);
    const size_t sp1 = first.find(' ');
    const size_t sp2 = first.find(' ', sp1 == std::string::npos ? 0 : sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) {
        error_status = 400;
        return false;
    }
    req.method = first.substr(0, sp1);
    req.path = first.substr(sp1 + 1, sp2 - sp1 - 1);
    const size_t query = req.path.find_first_of("?#");
    if (query != std::string::npos) req.path.resize(query);

    size_t content_length = 0;
    size_t pos = line_end == std::string::npos ? head.size() : line_end + 2;
    while (pos < head.size()) {
        size_t next = head.find("\r\n", pos);
        if (next == std::string::npos) next = head.size();
        std::string line = head.substr(pos, next - pos);
        pos = next + 2;
        const size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string name = line.substr(0, colon);
        for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (name == "content-length") {
            content_length = static_cast<size_t>(std::strtoul(line.c_str() + colon + 1, nullptr, 10));
        } else if (name == "transfer-encoding") {
            error_status = 400; // not needed by our page
            return false;
        }
    }
    if (content_length > kMaxBody) {
        error_status = 413;
        return false;
    }
    while (rest.size() < content_length) {
        ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        rest.append(buf, static_cast<size_t>(n));
    }
    req.body = rest.substr(0, content_length);
    return true;
}

// --- Handlers -----------------------------------------------------------------

json::Value info_json(bool include_secret) {
    expire_window();
    json::Value v = json::Value::make_object();
    v.set("open", json::Value::make_bool(g_state.open));
    v.set("expires_in", json::Value::make_number(g_state.open ? static_cast<double>(g_state.open_until - now()) : 0));
    v.set("saved", json::Value::make_number(g_state.saved));
    v.set("key_file", json::Value::make_bool(key_file_exists()));
    v.set("message", json::Value::make_string(g_state.message));
    v.set("port", json::Value::make_number(g_options.port));
    json::Value addresses = json::Value::make_array();
    const auto ips = lan_addresses();
    for (const auto& ip : ips) addresses.push(json::Value::make_string(ip));
    v.set("addresses", addresses);
    if (include_secret && g_state.open) {
        v.set("pin", json::Value::make_string(g_state.pin));
        if (!ips.empty()) {
            v.set("url", json::Value::make_string("http://" + ips.front() + ":" + std::to_string(g_options.port) +
                                                  "/#pin=" + g_state.pin));
        }
    }
    return v;
}

void handle_save_key(int fd, const Request& req) {
    expire_window();
    if (!g_state.open) {
        respond_json(fd, 403, error_json("Setup is closed. Open the setup screen on the Cardputer "
                                         "(press K) and scan the new QR code."));
        return;
    }
    std::string parse_error;
    const json::Value body = json::parse(req.body, &parse_error);
    if (!body.is_object()) {
        respond_json(fd, 400, error_json("Bad request."));
        return;
    }
    if (!same_secret(body["pin"].str(), g_state.pin)) {
        ++g_state.failures;
        if (g_state.failures >= kMaxPinFailures) {
            close_window("Too many wrong PINs: setup closed");
            log_line("too many wrong PINs; setup window closed");
            respond_json(fd, 403, error_json("Too many wrong PINs. Open setup on the Cardputer again."));
            return;
        }
        json::Value err = error_json("Wrong PIN. Use the 6 digits shown on the Cardputer.");
        err.set("pin_needed", json::Value::make_bool(true));
        respond_json(fd, 403, err);
        return;
    }
    std::string key_error;
    const std::string key = clean_key(body["key"].str(), key_error);
    if (key.empty()) {
        respond_json(fd, 400, error_json(key_error));
        return;
    }
    if (!write_key(key)) {
        log_line("could not write the key file");
        respond_json(fd, 500, error_json("The Cardputer could not save the key."));
        return;
    }
    ++g_state.saved;
    close_window("API key saved");
    log_line("API key saved from the phone page; Spotify Soloist will restart");
    json::Value ok = json::Value::make_object();
    ok.set("ok", json::Value::make_bool(true));
    respond_json(fd, 200, ok);
}

void handle(int fd, const Request& req) {
    if (req.path.rfind("/local/", 0) == 0) {
        if (!req.loopback) {
            respond_json(fd, 403, error_json("Forbidden."));
            return;
        }
        if (req.path == "/local/info" && req.method == "GET") {
            respond_json(fd, 200, info_json(true));
        } else if (req.path == "/local/open" && req.method == "POST") {
            expire_window();
            if (!g_state.open) {
                g_state.open = true;
                g_state.pin = random_pin();
                g_state.failures = 0;
                g_state.message.clear();
                log_line("setup window opened on the device");
            }
            g_state.open_until = now() + g_options.window_seconds;
            respond_json(fd, 200, info_json(true));
        } else if (req.path == "/local/relogin" && req.method == "POST") {
            if (!write_relogin_request()) {
                respond_json(fd, 500, error_json("Could not request the sign-out."));
                return;
            }
            log_line("Spotify sign-out requested on the device");
            json::Value ok = json::Value::make_object();
            ok.set("ok", json::Value::make_bool(true));
            respond_json(fd, 200, ok);
        } else if (req.path == "/local/queue/hide" && req.method == "POST") {
            const json::Value body = json::parse(req.body);
            const std::string uri = body["uri"].str();
            if (uri.rfind("spotify:", 0) != 0) {
                respond_json(fd, 400, error_json("Bad request."));
                return;
            }
            json::Value ok = json::Value::make_object();
            {
                std::lock_guard<std::mutex> lock(g_hidden_mutex);
                g_hidden.push_back({body["uid"].str(), uri, now()});
                prune_hidden_locked();
                ok.set("guard", json::Value::make_bool(g_guard_connected));
            }
            ok.set("ok", json::Value::make_bool(true));
            respond_json(fd, 200, ok);
        } else if (req.path == "/local/queue/hidden" && req.method == "GET") {
            json::Value v = json::Value::make_object();
            json::Value items = json::Value::make_array();
            {
                std::lock_guard<std::mutex> lock(g_hidden_mutex);
                prune_hidden_locked();
                for (const auto& h : g_hidden) {
                    json::Value e = json::Value::make_object();
                    e.set("uid", json::Value::make_string(h.uid));
                    e.set("uri", json::Value::make_string(h.uri));
                    items.push(e);
                }
                v.set("guard", json::Value::make_bool(g_guard_connected));
            }
            v.set("items", items);
            respond_json(fd, 200, v);
        } else if (req.path == "/local/close" && req.method == "POST") {
            if (g_state.open) log_line("setup window closed on the device");
            close_window("");
            respond_json(fd, 200, info_json(false));
        } else {
            respond_json(fd, 404, error_json("Not found."));
        }
        return;
    }
    if (req.path == "/" || req.path == "/index.html") {
        if (req.method != "GET" && req.method != "HEAD") {
            respond_json(fd, 405, error_json("Method not allowed."));
            return;
        }
        respond(fd, 200, "text/html; charset=utf-8", kPage);
        return;
    }
    if (req.path == "/api/key") {
        if (req.method != "POST") {
            respond_json(fd, 405, error_json("Method not allowed."));
            return;
        }
        handle_save_key(fd, req);
        return;
    }
    if (req.path == "/api/state" && req.method == "GET") {
        expire_window();
        json::Value v = json::Value::make_object();
        v.set("open", json::Value::make_bool(g_state.open));
        respond_json(fd, 200, v);
        return;
    }
    respond(fd, 404, "text/plain; charset=utf-8", "Not found\n");
}

int usage() {
    std::fprintf(stderr, "usage: zerotune-setup [--port N] [--state-dir DIR] [--window SECONDS]\n");
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    const char* state_env = std::getenv("STATE_DIRECTORY");
    g_options.state_dir = state_env && *state_env ? state_env : "/var/lib/zerotune-setup";
    // STATE_DIRECTORY may list several directories separated by ':'.
    const size_t colon = g_options.state_dir.find(':');
    if (colon != std::string::npos) g_options.state_dir.resize(colon);

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (i + 1 >= argc) return usage();
        if (arg == "--port") {
            g_options.port = std::atoi(argv[++i]);
        } else if (arg == "--state-dir") {
            g_options.state_dir = argv[++i];
        } else if (arg == "--window") {
            g_options.window_seconds = std::atoi(argv[++i]);
        } else if (arg == "--soloist-port") {
            g_options.soloist_port = std::atoi(argv[++i]);
        } else {
            return usage();
        }
    }
    if (g_options.port <= 0 || g_options.port > 65535 || g_options.window_seconds <= 0) return usage();

    ::signal(SIGPIPE, SIG_IGN);
    ::umask(077);

    int server = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (server < 0) {
        std::perror("zerotune-setup: socket");
        return 1;
    }
    int yes = 1;
    ::setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(static_cast<uint16_t>(g_options.port));
    if (::bind(server, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || ::listen(server, 8) != 0) {
        std::perror("zerotune-setup: bind");
        return 1;
    }
    if (g_options.soloist_port > 0 && g_options.soloist_port <= 65535) {
        std::thread(queue_guard_loop).detach();
    }
    char started[96];
    std::snprintf(started, sizeof started, "listening on port %d (setup closed until opened on the Cardputer)",
                  g_options.port);
    log_line(started);

    for (;;) {
        sockaddr_in peer{};
        socklen_t peer_len = sizeof peer;
        int fd = ::accept4(server, reinterpret_cast<sockaddr*>(&peer), &peer_len, SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR) continue;
            ::usleep(100000);
            continue;
        }
        timeval timeout{5, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);

        Request req;
        req.loopback = (ntohl(peer.sin_addr.s_addr) >> 24) == 127;
        int error_status = 0;
        if (read_request(fd, req, error_status)) {
            handle(fd, req);
        } else if (error_status) {
            respond_json(fd, error_status, error_json(reason(error_status)));
        }
        ::close(fd);
    }
}
