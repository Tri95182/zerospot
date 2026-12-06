/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 *
 * zerospot-setup: lets a phone on the same Wi-Fi enter the Spotify Soloist
 * API key, so setup needs no command line.
 *
 * - Closed by default: while closed, connections from other devices are
 *   dropped unread. The Cardputer UI opens a setup window from the device
 *   itself (loopback only: POST /local/open), which creates a fresh 20-
 *   character setup code (100 bits) shown on the screen and inside the QR
 *   code's #fragment (never sent over the network). The window closes after
 *   a few minutes, after a successful save, or after 5 wrong codes.
 * - A phone opens http://<cardputer-ip>:<port>/#c=CODE, pastes the key, and
 *   the page encrypts it with keys derived from the code (HMAC-SHA256
 *   keystream + HMAC tag) before posting it to /api/key. The key is written
 *   to $STATE_DIRECTORY/soloist.env (0600). The service then touches
 *   $RUNTIME_DIRECTORY/soloist-restart; a systemd path unit sees it and
 *   systemd restarts Spotify Soloist with the new key.
 * - The Cardputer UI can ask for the same Soloist restart, or sign the
 *   library engine out (POST /local/restart-soloist, /local/sign-out,
 *   loopback only, and only from a login user's program, never from a web
 *   page). Both only touch a marker file; systemd does the rest
 *   (zerospot-soloist-restart.path, zerospot-engine-signout.path), so no
 *   part of ZeroSpot needs root or a password.
 * - Only IP-address Host headers (no DNS rebinding), JSON-only posts, the
 *   page's script pinned by hash in the CSP, a 10 s limit per request.
 * - The key and the code are never logged or sent back to the network.
 */

#include "json.h"
#include "loopback_peer.h"
#include "sha256.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace {

namespace json = spotify::json;

constexpr size_t kMaxHeader = 8192;
constexpr size_t kMaxBody = 4096;
constexpr int kMaxCodeFailures = 5;
constexpr size_t kCodeLength = 20; // 100 bits

struct Options {
    int port = 8088;
    std::string state_dir;
    std::string runtime_dir; // markers the systemd path units watch
    int window_seconds = 600;
};

struct SetupState {
    bool open = false;
    std::string code; // 20 chars, Crockford base32, only on the Cardputer screen / QR
    time_t open_until = 0;
    int failures = 0;
    int saved = 0;           // successful saves since start
    std::string message;     // last outcome, shown on the Cardputer
};

Options g_options;
SetupState g_state;

time_t now() { return std::time(nullptr); }

void log_line(const char* text) {
    std::fprintf(stderr, "zerospot-setup: %s\n", text);
    std::fflush(stderr);
}

std::string key_file() { return g_options.state_dir + "/soloist.env"; }

bool key_file_exists() {
    struct stat st {};
    return ::stat(key_file().c_str(), &st) == 0 && st.st_size > 0;
}

void close_window(const std::string& message) {
    g_state.open = false;
    g_state.code.clear();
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

// The setup code: 20 characters of Crockford base32 (100 random bits).
// Empty if the kernel can't give us randomness (then setup stays closed,
// rather than opening with a guessable code).
std::string random_code() {
    static constexpr char kAlphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"; // 32, no I L O U
    unsigned char bytes[kCodeLength] = {};
    size_t have = 0;
    while (have < sizeof bytes) {
        const ssize_t got = ::getrandom(bytes + have, sizeof bytes - have, 0);
        if (got < 0) {
            if (errno == EINTR) continue;
            return {};
        }
        have += static_cast<size_t>(got);
    }
    std::string code;
    for (unsigned char b : bytes) code += kAlphabet[b & 31]; // 256 % 32 == 0: unbiased
    return code;
}

bool hex_decode(const std::string& text, std::string& out) {
    if (text.size() % 2) return false;
    out.clear();
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < text.size(); i += 2) {
        const int hi = nibble(text[i]), lo = nibble(text[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out += static_cast<char>((hi << 4) | lo);
    }
    return true;
}

std::string base64(const std::string& data) {
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    for (; i + 2 < data.size(); i += 3) {
        const unsigned v = (static_cast<unsigned char>(data[i]) << 16) | (static_cast<unsigned char>(data[i + 1]) << 8) |
                           static_cast<unsigned char>(data[i + 2]);
        out += kTable[v >> 18]; out += kTable[(v >> 12) & 63]; out += kTable[(v >> 6) & 63]; out += kTable[v & 63];
    }
    if (i + 1 == data.size()) {
        const unsigned v = static_cast<unsigned char>(data[i]) << 16;
        out += kTable[v >> 18]; out += kTable[(v >> 12) & 63]; out += "==";
    } else if (i + 2 == data.size()) {
        const unsigned v = (static_cast<unsigned char>(data[i]) << 16) | (static_cast<unsigned char>(data[i + 1]) << 8);
        out += kTable[v >> 18]; out += kTable[(v >> 12) & 63]; out += kTable[(v >> 6) & 63]; out += '=';
    }
    return out;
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

bool write_key(const std::string& key) {
    const std::string path = key_file();
    const std::string tmp = path + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    const std::string body = "# Written by zerospot-setup (phone setup)\nAPI_KEY=" + key + "\n";
    bool ok = ::write(fd, body.data(), body.size()) == static_cast<ssize_t>(body.size());
    ok = ::fsync(fd) == 0 && ok;
    ::close(fd);
    if (!ok || ::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

// Touches $RUNTIME_DIRECTORY/<name>. A systemd path unit (PathChanged=)
// fires when the file is closed after writing and starts a unit that makes
// systemd restart Soloist or sign the engine out. No data is passed.
bool touch_marker(const char* name) {
    if (g_options.runtime_dir.empty()) return false;
    const std::string path = g_options.runtime_dir + "/" + name;
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    char stamp[32];
    const int len = std::snprintf(stamp, sizeof stamp, "%lld\n", static_cast<long long>(now()));
    const bool ok = ::write(fd, stamp, static_cast<size_t>(len)) == len;
    return ::close(fd) == 0 && ok;
}

// --- The phone page -------------------------------------------------------

// The page is split so the server can put the script's SHA-256 in the
// Content-Security-Policy (only this exact script may run).
const char* kPageHead = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="referrer" content="no-referrer">
<title>ZeroSpot setup</title>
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
<h1>ZeroSpot setup</h1>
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
<div id="coderow"><label for="code">Code shown on the Cardputer</label>
<input id="code" spellcheck="false" autocapitalize="characters" autocorrect="off" maxlength="32" placeholder="XXXXX XXXXX XXXXX XXXXX"></div>
<button id="save" type="submit">Save to Cardputer</button>
</form>
<div id="msg"></div>
</div>
<div class="step"><h2><span class="n">3</span>Pick the Cardputer in Spotify</h2>
<p>When the Cardputer says <b>Pick this Cardputer in Spotify</b>, open Spotify on this phone, tap the devices icon and choose <b>Cardputer Zero</b>. You only do this once.</p>
</div>
<p class="small">Your key is encrypted on this phone with the code from the Cardputer's screen before it is sent, and is stored on the Cardputer only. The code itself never goes over the network. Keep your key private.</p>
</main><script>)HTML";

// Encrypt-then-MAC with HMAC-SHA256 only (WebCrypto needs HTTPS, which a
// Cardputer on a home network can't offer): keystream block i =
// HMAC(kEnc, nonce||i), tag = HMAC(kMac, "v1"||nonce||ct), keys derived from
// the 100-bit setup code. Must match decrypt_key() below; the crypto block
// is also run by tests/setup_server_test.py (node) against Python.
const char* kScript = R"JS(
/*crypto-begin*/
var K=[0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2];
function rotr(x,n){return (x>>>n)|(x<<(32-n));}
function sha256(bytes){
var H=[0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19];
var m=bytes.slice(),bits=bytes.length*8,i,o;m.push(0x80);while(m.length%64!==56)m.push(0);
for(i=7;i>=0;i--)m.push(Math.floor(bits/Math.pow(2,8*i))&255);
var w=new Array(64);
for(o=0;o<m.length;o+=64){
for(i=0;i<16;i++)w[i]=(m[o+4*i]<<24)|(m[o+4*i+1]<<16)|(m[o+4*i+2]<<8)|m[o+4*i+3];
for(i=16;i<64;i++){var x=w[i-15],y=w[i-2];
w[i]=(w[i-16]+(rotr(x,7)^rotr(x,18)^(x>>>3))+w[i-7]+(rotr(y,17)^rotr(y,19)^(y>>>10)))|0;}
var a=H[0],b=H[1],c=H[2],d=H[3],e=H[4],f=H[5],g=H[6],h=H[7];
for(i=0;i<64;i++){
var t1=(h+(rotr(e,6)^rotr(e,11)^rotr(e,25))+((e&f)^(~e&g))+K[i]+w[i])|0;
var t2=((rotr(a,2)^rotr(a,13)^rotr(a,22))+((a&b)^(a&c)^(b&c)))|0;
h=g;g=f;f=e;e=(d+t1)|0;d=c;c=b;b=a;a=(t1+t2)|0;}
H[0]=(H[0]+a)|0;H[1]=(H[1]+b)|0;H[2]=(H[2]+c)|0;H[3]=(H[3]+d)|0;
H[4]=(H[4]+e)|0;H[5]=(H[5]+f)|0;H[6]=(H[6]+g)|0;H[7]=(H[7]+h)|0;}
var out=[];for(i=0;i<8;i++)out.push((H[i]>>>24)&255,(H[i]>>>16)&255,(H[i]>>>8)&255,H[i]&255);
return out;}
function hmac(key,msg){if(key.length>64)key=sha256(key);var k=key.slice(),i,ip=[],op=[];
while(k.length<64)k.push(0);for(i=0;i<64;i++){ip.push(k[i]^0x36);op.push(k[i]^0x5c);}
return sha256(op.concat(sha256(ip.concat(msg))));}
function utf8(s){return Array.prototype.slice.call(new TextEncoder().encode(s));}
function hex(a){return a.map(function(b){return(b<16?'0':'')+b.toString(16);}).join('');}
function normCode(s){return s.toUpperCase().replace(/[^0-9A-Z]/g,'').replace(/O/g,'0').replace(/[IL]/g,'1');}
function seal(code,text,nonce){
var c=utf8(normCode(code)),kEnc=hmac(c,utf8('zerospot-setup-v1 enc')),kMac=hmac(c,utf8('zerospot-setup-v1 mac'));
var pt=utf8(text),ct=[],i,j;
for(i=0;i*32<pt.length;i++){var ks=hmac(kEnc,nonce.concat([(i>>>24)&255,(i>>>16)&255,(i>>>8)&255,i&255]));
for(j=0;j<32&&i*32+j<pt.length;j++)ct.push(pt[i*32+j]^ks[j]);}
return{nonce:hex(nonce),ct:hex(ct),tag:hex(hmac(kMac,utf8('v1').concat(nonce,ct)))};}
/*crypto-end*/
(function(){
var code=document.getElementById('code');
var m=/c=([0-9A-Za-z]{20})/.exec(location.hash);
if(m){code.value=m[1];document.getElementById('coderow').style.display='none';history.replaceState(null,'',location.pathname);}
var key=document.getElementById('key');
document.getElementById('show').onchange=function(e){key.type=e.target.checked?'text':'password';};
var msg=document.getElementById('msg'),btn=document.getElementById('save');
function say(t,ok){msg.textContent=t;msg.className=ok?'ok':'err';}
document.getElementById('f').onsubmit=function(e){
e.preventDefault();
if(normCode(code.value).length!==20){document.getElementById('coderow').style.display='block';say('Type the 20-character code shown on the Cardputer.',false);return;}
btn.disabled=true;say('Saving…',true);
var nonce=Array.prototype.slice.call(crypto.getRandomValues(new Uint8Array(16)));
var body=seal(code.value,key.value.trim(),nonce);
fetch('/api/key',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)})
.then(function(r){return r.json().then(function(j){return{ok:r.ok,j:j};});})
.then(function(r){if(r.ok){key.value='';say('Saved! The Cardputer is starting Spotify Soloist. Now do step 3.',true);}
else{btn.disabled=false;if(r.j.code_needed){document.getElementById('coderow').style.display='block';}say(r.j.error||'Something went wrong.',false);}})
.catch(function(){btn.disabled=false;say('Could not reach the Cardputer. Is setup still open on it, and is this phone on the same Wi-Fi?',false);});
};
})();
)JS";

const char* kPageTail = R"HTML(</script></body></html>
)HTML";

// --- HTTP plumbing ----------------------------------------------------------

struct Request {
    std::string method;
    std::string path;
    std::string body;
    std::string content_type;
    std::string host;
    bool loopback = false;
    bool has_origin = false; // sent by browsers (web pages), never by ZeroSpot
    unsigned peer_port = 0;
};

// Whole request must arrive within this time (a slow client can't hold the
// single-threaded server, which the Cardputer's own setup screen also uses).
constexpr int kRequestSeconds = 10;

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
    // Only the page's own script (by its SHA-256) may run.
    static const std::string script_hash =
        "'sha256-" + base64(setup_crypto::to_string(setup_crypto::sha256(kScript))) + "'";
    out += "Cross-Origin-Resource-Policy: same-origin\r\n";
    out += "Content-Security-Policy: default-src 'none'; script-src " + script_hash + "; "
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
    const time_t deadline = now() + kRequestSeconds;
    while (header_end == std::string::npos) {
        if (now() > deadline) return false;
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
        } else if (name == "host") {
            req.host = line.substr(colon + 1);
            while (!req.host.empty() && req.host.front() == ' ') req.host.erase(0, 1);
        } else if (name == "content-type") {
            req.content_type = line.substr(colon + 1);
            for (char& c : req.content_type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        } else if (name == "origin") {
            req.has_origin = true;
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
        if (now() > deadline) return false;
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
        v.set("code", json::Value::make_string(g_state.code));
        if (!ips.empty()) {
            v.set("url", json::Value::make_string("http://" + ips.front() + ":" + std::to_string(g_options.port) +
                                                  "/#c=" + g_state.code));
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
    std::string nonce, ct, tag;
    if (!body.is_object() || !hex_decode(body["nonce"].str(), nonce) || !hex_decode(body["ct"].str(), ct) ||
        !hex_decode(body["tag"].str(), tag) || nonce.size() != 16 || tag.size() != 32 || ct.empty() ||
        ct.size() > 600) {
        respond_json(fd, 400, error_json("Bad request. Reload the page and try again."));
        return;
    }
    // Keys from the setup code (never sent over the network); the tag proves
    // the phone knows the code and that nothing was changed on the way.
    const std::string kEnc = setup_crypto::to_string(setup_crypto::hmac_sha256(g_state.code, "zerospot-setup-v1 enc"));
    const std::string kMac = setup_crypto::to_string(setup_crypto::hmac_sha256(g_state.code, "zerospot-setup-v1 mac"));
    const std::string expected = setup_crypto::to_string(setup_crypto::hmac_sha256(kMac, "v1" + nonce + ct));
    if (!same_secret(tag, expected)) {
        ++g_state.failures;
        if (g_state.failures >= kMaxCodeFailures) {
            close_window("Too many wrong codes: setup closed");
            log_line("too many wrong codes; setup window closed");
            respond_json(fd, 403, error_json("Too many wrong codes. Open setup on the Cardputer again."));
            return;
        }
        json::Value err = error_json("Wrong code. Use the code shown on the Cardputer.");
        err.set("code_needed", json::Value::make_bool(true));
        respond_json(fd, 403, err);
        return;
    }
    std::string plain;
    for (size_t block = 0; block * 32 < ct.size(); ++block) {
        std::string counter(4, '\0');
        for (int b = 0; b < 4; ++b) counter[static_cast<size_t>(b)] = static_cast<char>((block >> (24 - 8 * b)) & 0xff);
        const auto stream = setup_crypto::hmac_sha256(kEnc, nonce + counter);
        for (size_t k = 0; k < 32 && block * 32 + k < ct.size(); ++k) {
            plain += static_cast<char>(ct[block * 32 + k] ^ static_cast<char>(stream[k]));
        }
    }
    std::string key_error;
    const std::string key = clean_key(plain, key_error);
    std::fill(plain.begin(), plain.end(), '\0');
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
    if (touch_marker("soloist-restart")) {
        log_line("API key saved from the phone page; Spotify Soloist will restart");
    } else {
        log_line("API key saved from the phone page, but Soloist could not be restarted (no runtime directory)");
    }
    json::Value ok = json::Value::make_object();
    ok.set("ok", json::Value::make_bool(true));
    respond_json(fd, 200, ok);
}

// The Host header must be an IP address (or localhost): a web page that
// points its own domain at this Cardputer (DNS rebinding) is turned away.
bool host_allowed(const std::string& host) {
    std::string name = host;
    const size_t colon = name.rfind(':');
    if (colon != std::string::npos) {
        const std::string port = name.substr(colon + 1);
        if (port.empty() || port.find_first_not_of("0123456789") != std::string::npos) return false;
        name.resize(colon);
    }
    if (name == "localhost") return true;
    in_addr addr{};
    return !name.empty() && ::inet_pton(AF_INET, name.c_str(), &addr) == 1;
}

void handle(int fd, const Request& req) {
    if (!host_allowed(req.host)) {
        respond_json(fd, 400, error_json("Open the address shown on the Cardputer."));
        return;
    }
    if (req.path.rfind("/local/", 0) == 0) {
        // Only the Cardputer's own ZeroSpot app: from this device, not from
        // a web page (browsers always send Origin on these requests), and
        // from a login user's program, not another service's account.
        uid_t peer = 0;
        if (!req.loopback || req.has_origin ||
            !loopback_peer::peer_uid(req.peer_port, static_cast<unsigned>(g_options.port), peer) ||
            !loopback_peer::is_login_user(peer)) {
            respond_json(fd, 403, error_json("Forbidden."));
            return;
        }
        if (req.path == "/local/info" && req.method == "GET") {
            respond_json(fd, 200, info_json(true));
        } else if (req.path == "/local/open" && req.method == "POST") {
            expire_window();
            if (!g_state.open) {
                const std::string code = random_code();
                if (code.empty()) {
                    log_line("no randomness for a setup code; setup stays closed");
                    respond_json(fd, 500, error_json("Could not make a setup code."));
                    return;
                }
                g_state.open = true;
                g_state.code = code;
                g_state.failures = 0;
                g_state.message.clear();
                log_line("setup window opened on the device");
            }
            g_state.open_until = now() + g_options.window_seconds;
            respond_json(fd, 200, info_json(true));
        } else if ((req.path == "/local/restart-soloist" || req.path == "/local/sign-out") && req.method == "POST") {
            const bool sign_out = req.path == "/local/sign-out";
            if (!touch_marker(sign_out ? "sign-out" : "soloist-restart")) {
                respond_json(fd, 500, error_json("Could not reach systemd."));
                return;
            }
            log_line(sign_out ? "signing the library engine out (asked on the device)"
                              : "restarting Spotify Soloist (asked on the device)");
            json::Value ok = json::Value::make_object();
            ok.set("ok", json::Value::make_bool(true));
            respond_json(fd, 200, ok);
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
        respond(fd, 200, "text/html; charset=utf-8", std::string(kPageHead) + kScript + kPageTail);
        return;
    }
    if (req.path == "/api/key") {
        if (req.method != "POST") {
            respond_json(fd, 405, error_json("Method not allowed."));
            return;
        }
        // JSON only: browsers can't send that cross-site without asking first,
        // so other web pages can't post to this form.
        if (req.content_type.find("application/json") == std::string::npos) {
            respond_json(fd, 400, error_json("Bad request."));
            return;
        }
        handle_save_key(fd, req);
        return;
    }
    respond(fd, 404, "text/plain; charset=utf-8", "Not found\n");
}

int usage() {
    std::fprintf(stderr, "usage: zerospot-setup [--port N] [--state-dir DIR] [--runtime-dir DIR] [--window SECONDS]\n");
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    const char* state_env = std::getenv("STATE_DIRECTORY");
    g_options.state_dir = state_env && *state_env ? state_env : "/var/lib/zerospot-setup";
    // STATE_DIRECTORY may list several directories separated by ':'.
    const size_t colon = g_options.state_dir.find(':');
    if (colon != std::string::npos) g_options.state_dir.resize(colon);
    const char* runtime_env = std::getenv("RUNTIME_DIRECTORY");
    if (runtime_env && *runtime_env) {
        g_options.runtime_dir = runtime_env;
        const size_t sep = g_options.runtime_dir.find(':');
        if (sep != std::string::npos) g_options.runtime_dir.resize(sep);
    }

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (i + 1 >= argc) return usage();
        if (arg == "--port") {
            g_options.port = std::atoi(argv[++i]);
        } else if (arg == "--state-dir") {
            g_options.state_dir = argv[++i];
        } else if (arg == "--runtime-dir") {
            g_options.runtime_dir = argv[++i];
        } else if (arg == "--window") {
            g_options.window_seconds = std::atoi(argv[++i]);
        } else {
            return usage();
        }
    }
    if (g_options.port <= 0 || g_options.port > 65535 || g_options.window_seconds <= 0) return usage();

    ::signal(SIGPIPE, SIG_IGN);
    ::umask(077);

    int server = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (server < 0) {
        std::perror("zerospot-setup: socket");
        return 1;
    }
    int yes = 1;
    ::setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(static_cast<uint16_t>(g_options.port));
    if (::bind(server, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || ::listen(server, 8) != 0) {
        std::perror("zerospot-setup: bind");
        return 1;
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
        timeval timeout{2, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);

        Request req;
        req.loopback = (ntohl(peer.sin_addr.s_addr) >> 24) == 127;
        req.peer_port = ntohs(peer.sin_port);
        // While setup is closed, other devices get nothing: the connection is
        // closed before a single byte is read.
        expire_window();
        if (!req.loopback && !g_state.open) {
            ::close(fd);
            continue;
        }
        int error_status = 0;
        if (read_request(fd, req, error_status)) {
            handle(fd, req);
        } else if (error_status) {
            respond_json(fd, error_status, error_json(reason(error_status)));
        }
        ::close(fd);
    }
}
