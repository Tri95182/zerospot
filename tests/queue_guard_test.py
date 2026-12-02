#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 ZeroTune contributors
# SPDX-License-Identifier: MIT
"""Queue guard in zerotune-setup: a song taken out of Up Next is skipped when
it starts, with no ZeroTune app running.

    python3 tests/queue_guard_test.py ./zerotune-setup
"""

import json
import os
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request

BINARY = sys.argv[1] if len(sys.argv) > 1 else "./zerotune-setup"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MOCK_PORT, SOLOIST_PORT, SETUP_PORT = 18301, 18302, 18303


def http(method, port, path, body=None):
    data = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(f"http://127.0.0.1:{port}{path}", data=data, method=method,
                                 headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=5) as resp:
        raw = resp.read()
        return json.loads(raw) if raw else {}


def wait_port(port):
    for _ in range(100):
        try:
            socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
            return
        except OSError:
            time.sleep(0.1)
    raise SystemExit(f"port {port} never opened")


def wait_for(fn, seconds=5.0):
    end = time.time() + seconds
    while time.time() < end:
        if fn():
            return True
        time.sleep(0.1)
    return False


failures = 0


def check(name, ok):
    global failures
    print(("ok   " if ok else "FAIL ") + name)
    failures += 0 if ok else 1


procs = []
with tempfile.TemporaryDirectory() as state:
    try:
        procs.append(subprocess.Popen([sys.executable, os.path.join(ROOT, "tools", "mock_engine.py"),
                                       "--port", str(MOCK_PORT), "--soloist-port", str(SOLOIST_PORT)],
                                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        wait_port(MOCK_PORT)
        wait_port(SOLOIST_PORT)
        procs.append(subprocess.Popen([BINARY, "--port", str(SETUP_PORT), "--state-dir", state,
                                       "--soloist-port", str(SOLOIST_PORT)],
                                      stderr=subprocess.PIPE, text=True))
        wait_port(SETUP_PORT)
        check("guard connects to Soloist",
              wait_for(lambda: http("GET", SETUP_PORT, "/local/queue/hidden")["guard"] is True))

        http("POST", MOCK_PORT, "/mock/soloist/demo")
        now = http("GET", MOCK_PORT, "/mock/soloist/now")
        hidden, after = now["upcoming"][0], now["upcoming"][1]
        reply = http("POST", SETUP_PORT, "/local/queue/hide", {"uid": "", "uri": hidden})
        check("hide accepted", reply.get("ok") is True and reply.get("guard") is True)
        listed = http("GET", SETUP_PORT, "/local/queue/hidden")["items"]
        check("hidden song listed", [i["uri"] for i in listed] == [hidden])

        http("POST", MOCK_PORT, "/mock/soloist/next")  # the song ends: the hidden one would start
        check("hidden song skipped", wait_for(lambda: http("GET", MOCK_PORT, "/mock/soloist/now")["uri"] == after))
        check("entry used up", http("GET", SETUP_PORT, "/local/queue/hidden")["items"] == [])

        http("POST", MOCK_PORT, "/mock/soloist/next")
        time.sleep(0.8)
        check("other songs not skipped",
              http("GET", MOCK_PORT, "/mock/soloist/now")["uri"] == now["upcoming"][2])
    finally:
        for p in reversed(procs):
            p.terminate()
        log = procs[1].communicate(timeout=5)[1] if len(procs) > 1 else ""
        procs[0].wait(timeout=5)
    check("guard logged the skip", "skipped a song taken out of Up Next" in log)

print("all passed" if failures == 0 else f"{failures} failed")
sys.exit(1 if failures else 0)
