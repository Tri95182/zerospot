#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
"""Tests zerospot-setup end to end: python3 tests/setup_server_test.py ./zerospot-setup"""

import hashlib
import hmac
import json
import re
import shutil
import os
import socket
import stat
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

BINARY = sys.argv[1] if len(sys.argv) > 1 else "./zerospot-setup"
PORT = 18088
KEY = "abcDEF123-_.~ghiJKL456mnoPQR789"


def call(method, path, body=None, host="127.0.0.1", headers=None):
    data = None if body is None else json.dumps(body).encode()
    hdrs = {"Content-Type": "application/json"}
    hdrs.update(headers or {})
    req = urllib.request.Request(f"http://{host}:{PORT}{path}", data=data, method=method, headers=hdrs)
    try:
        with urllib.request.urlopen(req, timeout=5) as resp:
            raw = resp.read()
            return resp.status, (json.loads(raw) if resp.headers.get_content_type() == "application/json" else raw)
    except urllib.error.HTTPError as err:
        raw = err.read()
        try:
            return err.code, json.loads(raw)
        except ValueError:
            return err.code, raw


def lan_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("192.0.2.1", 9))  # no packet is sent
        ip = s.getsockname()[0]
    except OSError:
        ip = None
    finally:
        s.close()
    return None if not ip or ip.startswith("127.") else ip


failures = 0


def check(name, condition):
    global failures
    print(("ok   " if condition else "FAIL ") + name)
    if not condition:
        failures += 1


# Reference implementation of the page's encryption (Python's hashlib/hmac).
def h(key, msg):
    return hmac.new(key, msg, hashlib.sha256).digest()


def seal(code, text, nonce=None):
    nonce = nonce if nonce is not None else os.urandom(16)
    c = code.encode()
    k_enc, k_mac = h(c, b"zerospot-setup-v1 enc"), h(c, b"zerospot-setup-v1 mac")
    pt = text.encode()
    ct = bytearray()
    for i in range(0, len(pt), 32):
        ks = h(k_enc, nonce + (i // 32).to_bytes(4, "big"))
        ct += bytes(a ^ b for a, b in zip(pt[i:i + 32], ks))
    tag = h(k_mac, b"v1" + nonce + bytes(ct))
    return {"nonce": nonce.hex(), "ct": bytes(ct).hex(), "tag": tag.hex()}


with tempfile.TemporaryDirectory() as state, tempfile.TemporaryDirectory() as run_dir:
    restart_marker = os.path.join(run_dir, "soloist-restart")
    signout_marker = os.path.join(run_dir, "sign-out")
    proc = subprocess.Popen([BINARY, "--port", str(PORT), "--state-dir", state, "--runtime-dir", run_dir,
                             "--window", "3"],
                            stderr=subprocess.PIPE, text=True)
    code = "0000000000"
    try:
        for _ in range(50):
            try:
                socket.create_connection(("127.0.0.1", PORT), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        key_file = os.path.join(state, "soloist.env")

        req = urllib.request.Request(f"http://127.0.0.1:{PORT}/")
        with urllib.request.urlopen(req, timeout=5) as resp:
            page = resp.read().decode()
            csp = resp.headers.get("Content-Security-Policy", "")
        check("page served", "ZeroSpot setup" in page)
        script = re.search(r"<script>(.*)</script>", page, re.S).group(1)
        want = "'sha256-" + __import__("base64").b64encode(hashlib.sha256(script.encode()).digest()).decode() + "'"
        check("CSP allows only the page's script (hash)", want in csp and "unsafe-inline'; connect" not in csp.split("style-src")[0])

        # The page's JavaScript encrypts exactly like the reference.
        node = shutil.which("node")
        if node:
            crypto = script.split("/*crypto-begin*/")[1].split("/*crypto-end*/")[0]
            nonce = bytes(range(16))
            text = KEY + "é" * 20  # > 32 bytes, multi-byte UTF-8
            js = crypto + "\nconsole.log(JSON.stringify(seal(%s,%s,%s)));" % (
                json.dumps("abcde-fghjk mnpqr stvwx"), json.dumps(text), json.dumps(list(nonce)))
            out = subprocess.run([node, "-e", js], capture_output=True, text=True, timeout=20)
            check("page crypto matches Python (SHA-256/HMAC/stream/tag)",
                  out.returncode == 0 and json.loads(out.stdout) == seal("ABCDEFGHJKMNPQRSTVWX", text, nonce))
        else:
            print("skip page crypto check (no node)")

        status, body = call("POST", "/api/key", seal("0" * 20, KEY))
        check("closed by default", status == 403 and "closed" in body["error"])

        status, info = call("POST", "/local/open")
        code = info.get("code", "")
        check("open gives a 20-character code",
              status == 200 and info["open"] and re.fullmatch(r"[0-9A-HJKMNP-TV-Z]{20}", code) is not None)
        check("QR URL carries the code in the fragment", info.get("url", "").endswith("/#c=" + code) or not info.get("url"))
        check("info reports no key yet", info["key_file"] is False)
        status, info2 = call("POST", "/local/open")
        check("reopening keeps the code", info2.get("code") == code)

        wrong = ("1" if code[0] != "1" else "2") + code[1:]
        status, body = call("POST", "/api/key", seal(wrong, KEY))
        check("wrong code rejected", status == 403 and body.get("code_needed") is True)

        sealed = seal(code, KEY)
        tampered = dict(sealed, ct=("00" if sealed["ct"][:2] != "00" else "11") + sealed["ct"][2:])
        status, body = call("POST", "/api/key", tampered)
        check("changed ciphertext rejected", status == 403)
        status, body = call("POST", "/api/key", {"pin": "123456", "key": KEY})
        check("old plain-text form rejected", status == 400)
        status, body = call("POST", "/api/key", seal(code, "short"))
        check("short key rejected", status == 400 and "characters" in body["error"])
        status, body = call("POST", "/api/key", seal(code, "abc def ghi jkl mno pqr"))
        check("key with spaces rejected", status == 400)
        status, body = call("POST", "/api/key", seal(code, 'abc"def$ghijklmnopqrstu'))
        check("key with quotes rejected", status == 400)

        check("no Soloist restart before a key is saved", not os.path.exists(restart_marker))
        status, body = call("POST", "/api/key", seal(code, "  " + KEY + "\n"))
        check("good key saved", status == 200 and body.get("ok") is True)
        check("saving the key asks systemd to restart Soloist (marker)", os.path.exists(restart_marker))
        with open(restart_marker) as f:
            check("marker holds no key", KEY not in f.read())
        with open(key_file) as f:
            content = f.read()
        check("key file content", f"API_KEY={KEY}\n" in content)
        check("key file mode 0600", stat.S_IMODE(os.stat(key_file).st_mode) == 0o600)

        status, info = call("GET", "/local/info")
        check("closed after save", info["open"] is False and info["saved"] == 1 and info["key_file"] is True)
        check("no code when closed", "code" not in info)

        status, body = call("POST", "/api/key", sealed)
        check("replay after save refused", status == 403)

        # Lockout after 5 wrong codes.
        status, info = call("POST", "/local/open")
        code = info["code"]
        wrong = ("1" if code[0] != "1" else "2") + code[1:]
        for _ in range(5):
            status, body = call("POST", "/api/key", seal(wrong, KEY))
        check("locked after 5 wrong codes", status == 403 and "Too many" in body["error"])
        status, body = call("POST", "/api/key", seal(code, KEY))
        check("right code unusable after lockout", status == 403)

        # Window timeout (3 s in this test).
        status, info = call("POST", "/local/open")
        time.sleep(3.3)
        status, info = call("GET", "/local/info")
        check("window times out", info["open"] is False)

        os.unlink(restart_marker)
        status, body = call("POST", "/local/restart-soloist")
        check("R on the key screen: restart marker", status == 200 and os.path.exists(restart_marker))
        status, body = call("GET", "/local/sign-out")
        check("sign-out needs POST", status == 404 and not os.path.exists(signout_marker))
        status, body = call("POST", "/local/sign-out")
        check("sign out: marker for zerospot-engine-signout.path", status == 200 and os.path.exists(signout_marker))
        status, body = call("POST", "/local/relogin")
        check("old sudo-era endpoint name unknown", status == 404)

        status, body = call("POST", "/api/key", {"ct": "x" * 5000})
        check("oversized body rejected", status == 413)

        status, body = call("GET", "/", headers={"Host": "evil.example.com"})
        check("other host names refused (DNS rebinding)", status == 400)
        status, body = call("GET", "/local/info", headers={"Host": "localhost:%d" % PORT})
        check("localhost host name accepted", status == 200)

        # A form post from another web page (text/plain, no preflight) is refused.
        call("POST", "/local/open")
        req = urllib.request.Request(f"http://127.0.0.1:{PORT}/api/key", method="POST",
                                     data=json.dumps(seal(code, KEY)).encode(),
                                     headers={"Content-Type": "text/plain"})
        try:
            urllib.request.urlopen(req, timeout=5)
            got = 200
        except urllib.error.HTTPError as err:
            got = err.code
        check("non-JSON post rejected", got == 400)
        call("POST", "/local/close")

        # A client trickling a byte a second can't hold the server forever.
        def trickle():
            s = socket.create_connection(("127.0.0.1", PORT))
            try:
                for ch in b"GET / HTTP/1.1\r\nX: " + b"a" * 60:
                    s.send(bytes([ch]))
                    time.sleep(1)
            except OSError:
                pass
            finally:
                s.close()
        import threading
        threading.Thread(target=trickle, daemon=True).start()
        time.sleep(0.5)
        started = time.time()
        try:
            with urllib.request.urlopen(f"http://127.0.0.1:{PORT}/local/info", timeout=20) as resp:
                served = resp.status == 200
        except OSError:
            served = False
        check("slow client is cut off (served in %.0fs)" % (time.time() - started),
              served and time.time() - started < 15)

        ip = lan_ip()
        if ip:
            try:
                status, body = call("GET", "/", host=ip)
            except OSError:
                status = None
            check("other devices get nothing while setup is closed", status is None)
            call("POST", "/local/open")
            status, body = call("GET", "/", host=ip)
            check("other devices get the page while setup is open", status == 200)
            status, body = call("POST", "/local/open", host=ip)
            check("local endpoints refuse non-loopback peers", status == 403)
            os.unlink(signout_marker)
            status, body = call("POST", "/local/sign-out", host=ip)
            check("other devices can't sign the Cardputer out", status == 403 and not os.path.exists(signout_marker))
            status, body = call("POST", "/local/restart-soloist", host=ip)
            check("other devices can't restart Soloist", status == 403)
            call("POST", "/local/close")
        else:
            print("skip non-loopback checks (no LAN address)")

        # Web pages (a browser on the Cardputer) can't drive the local routes.
        if os.path.exists(signout_marker):
            os.unlink(signout_marker)
        status, body = call("POST", "/local/sign-out", headers={"Origin": "http://evil.example"})
        check("web pages can't sign the Cardputer out", status == 403 and not os.path.exists(signout_marker))
        status, body = call("GET", "/local/info", headers={"Origin": "null"})
        check("web pages can't read the setup code", status == 403 and "code" not in body)

        # Only login users' programs: not other services' accounts.
        import shutil
        if os.geteuid() == 0 and shutil.which("setpriv"):
            probe = ("import urllib.request,sys\n"
                     "r=urllib.request.Request('http://127.0.0.1:%d/local/'+sys.argv[1],method=sys.argv[2],"
                     "data=b'' if sys.argv[2]=='POST' else None)\n"
                     "try:\n print(urllib.request.urlopen(r,timeout=5).status)\n"
                     "except urllib.error.HTTPError as e:\n print(e.code)\n" % PORT)

            def as_uid(uid, route, method):
                out = subprocess.run(["setpriv", "--reuid=%d" % uid, "--regid=%d" % uid, "--clear-groups",
                                      sys.executable, "-I", "-c", probe, route, method],
                                     capture_output=True, text=True, timeout=10)
                return out.stdout.strip()

            check("service accounts (nobody) can't read the setup code", as_uid(65534, "info", "GET") == "403")
            check("service accounts (DynamicUser range) can't sign out", as_uid(61200, "sign-out", "POST") == "403"
                  and not os.path.exists(signout_marker))
            check("system accounts (uid 100) can't restart Soloist", as_uid(100, "restart-soloist", "POST") == "403")
            check("a login user's program (uid 1000) can", as_uid(1000, "info", "GET") == "200")
        else:
            print("skip uid checks (needs root and setpriv)")
    finally:
        proc.terminate()
        _, log = proc.communicate(timeout=5)

    check("log never contains the key", KEY not in log)
    check("log never contains a code", code not in log)

print("all passed" if failures == 0 else f"{failures} failed")
sys.exit(1 if failures else 0)
