#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
"""Tests zerotune-setup end to end: python3 tests/setup_server_test.py ./zerotune-setup"""

import json
import os
import socket
import stat
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

BINARY = sys.argv[1] if len(sys.argv) > 1 else "./zerotune-setup"
PORT = 18088
KEY = "abcDEF123-_.~ghiJKL456mnoPQR789"


def call(method, path, body=None, host="127.0.0.1"):
    data = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(f"http://{host}:{PORT}{path}", data=data, method=method,
                                 headers={"Content-Type": "application/json"})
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


with tempfile.TemporaryDirectory() as state:
    proc = subprocess.Popen([BINARY, "--port", str(PORT), "--state-dir", state, "--window", "3"],
                            stderr=subprocess.PIPE, text=True)
    try:
        for _ in range(50):
            try:
                socket.create_connection(("127.0.0.1", PORT), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        key_file = os.path.join(state, "soloist.env")

        status, page = call("GET", "/")
        check("page served", status == 200 and b"ZeroSpot setup" in page)

        status, body = call("POST", "/api/key", {"pin": "000000", "key": KEY})
        check("closed by default", status == 403 and "closed" in body["error"])

        status, info = call("POST", "/local/open")
        pin = info.get("pin", "")
        check("open gives a 6-digit pin", status == 200 and info["open"] and len(pin) == 6 and pin.isdigit())
        check("info reports no key yet", info["key_file"] is False)

        wrong = "%06d" % ((int(pin) + 1) % 1000000)
        status, body = call("POST", "/api/key", {"pin": wrong, "key": KEY})
        check("wrong pin rejected", status == 403 and body.get("pin_needed") is True)

        status, body = call("POST", "/api/key", {"pin": pin, "key": "short"})
        check("short key rejected", status == 400 and "characters" in body["error"])
        status, body = call("POST", "/api/key", {"pin": pin, "key": "abc def ghi jkl mno pqr"})
        check("key with spaces rejected", status == 400)
        status, body = call("POST", "/api/key", {"pin": pin, "key": 'abc"def$ghijklmnopqrstu'})
        check("key with quotes rejected", status == 400)

        status, body = call("POST", "/api/key", {"pin": pin, "key": "  " + KEY + "\n"})
        check("good key saved", status == 200 and body.get("ok") is True)
        with open(key_file) as f:
            content = f.read()
        check("key file content", f"API_KEY={KEY}\n" in content)
        check("key file mode 0600", stat.S_IMODE(os.stat(key_file).st_mode) == 0o600)

        status, info = call("GET", "/local/info")
        check("closed after save", info["open"] is False and info["saved"] == 1 and info["key_file"] is True)
        check("no pin when closed", "pin" not in info)

        status, body = call("POST", "/api/key", {"pin": pin, "key": KEY})
        check("old pin unusable after save", status == 403)

        # Lockout after 5 wrong PINs.
        status, info = call("POST", "/local/open")
        pin = info["pin"]
        wrong = "%06d" % ((int(pin) + 7) % 1000000)
        for _ in range(5):
            status, body = call("POST", "/api/key", {"pin": wrong, "key": KEY})
        check("locked after 5 wrong pins", status == 403 and "Too many" in body["error"])
        status, body = call("POST", "/api/key", {"pin": pin, "key": KEY})
        check("right pin unusable after lockout", status == 403)

        # Window timeout (3 s in this test).
        status, info = call("POST", "/local/open")
        time.sleep(3.3)
        status, info = call("GET", "/local/info")
        check("window times out", info["open"] is False)

        status, body = call("POST", "/local/relogin")
        relogin = os.path.join(state, "relogin.request")
        check("relogin request written", status == 200 and body.get("ok") is True and os.path.exists(relogin))
        first = open(relogin).read()
        time.sleep(1.1)
        call("POST", "/local/relogin")
        check("relogin request rewritten each time", open(relogin).read() != first)
        status, body = call("GET", "/local/relogin")
        check("relogin needs POST", status == 404)

        status, body = call("POST", "/api/key", {"pin": "1", "key": "x" * 5000})
        check("oversized body rejected", status == 413)

        # A form post from another web page (text/plain, no preflight) is refused.
        req = urllib.request.Request(f"http://127.0.0.1:{PORT}/api/key", method="POST",
                                     data=json.dumps({"pin": "000000", "key": KEY}).encode(),
                                     headers={"Content-Type": "text/plain"})
        try:
            urllib.request.urlopen(req, timeout=5)
            code = 200
        except urllib.error.HTTPError as err:
            code = err.code
        check("non-JSON post rejected", code == 400)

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
            with urllib.request.urlopen(f"http://127.0.0.1:{PORT}/api/state", timeout=20) as resp:
                served = resp.status == 200
        except OSError:
            served = False
        check("slow client is cut off (served in %.0fs)" % (time.time() - started),
              served and time.time() - started < 15)

        ip = lan_ip()
        if ip:
            status, body = call("POST", "/local/open", host=ip)
            check("local endpoints refuse non-loopback peers", status == 403)
            status, body = call("POST", "/local/relogin", host=ip)
            check("relogin refuses non-loopback peers", status == 403)
        else:
            print("skip non-loopback check (no LAN address)")
    finally:
        proc.terminate()
        _, log = proc.communicate(timeout=5)

    check("log never contains the key", KEY not in log)
    check("log never contains a pin", pin not in log)

print("all passed" if failures == 0 else f"{failures} failed")
sys.exit(1 if failures else 0)
