#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
"""Tests zerospot-pulse-relay: python3 tests/pulse_relay_test.py ./zerospot-pulse-relay

Needs root and setpriv (to connect from different accounts); skips otherwise.
A Unix echo server stands in for PipeWire's socket.
"""
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

BINARY = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./zerospot-pulse-relay")
PORT = 14713
RELAY_UID = 1000     # the login user running the relay
SOLOIST_UID = 61234  # stands in for Soloist's DynamicUser account
OTHER_UID = 1001     # another local account
failures = 0


def check(name, ok):
    global failures
    print(("ok   " if ok else "FAIL ") + name)
    if not ok:
        failures += 1


if os.geteuid() != 0 or not shutil.which("setpriv"):
    print("skip: needs root and setpriv")
    sys.exit(0)

tmp = tempfile.mkdtemp()
os.chmod(tmp, 0o755)
# The relay runs as another account, which may not reach the checkout.
shutil.copy(BINARY, os.path.join(tmp, "relay"))
os.chmod(os.path.join(tmp, "relay"), 0o755)
BINARY = os.path.join(tmp, "relay")
upstream = os.path.join(tmp, "native")
server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
server.bind(upstream)
os.chmod(upstream, 0o777)
server.listen(8)


def echo():
    while True:
        conn, _ = server.accept()

        def serve(c):
            with c:
                while True:
                    data = c.recv(65536)
                    if not data:
                        return
                    c.sendall(data)
        threading.Thread(target=serve, args=(conn,), daemon=True).start()


threading.Thread(target=echo, daemon=True).start()

PROBE = r"""
import socket, sys
s = socket.create_connection(("127.0.0.1", int(sys.argv[1])), timeout=5)
payload = b"pulse" * 20000
try:
    s.sendall(payload)
    got = b""
    while len(got) < len(payload):
        d = s.recv(65536)
        if not d:
            break
        got += d
    print("echo" if got == payload else "closed")
except OSError:
    print("closed")
"""


def connect_as(uid):
    out = subprocess.run(["setpriv", "--reuid=%d" % uid, "--regid=%d" % uid, "--clear-groups",
                          sys.executable, "-I", "-c", PROBE, str(PORT)],
                         capture_output=True, text=True, timeout=20)
    return out.stdout.strip()


def start_relay(*extra):
    return subprocess.Popen(["setpriv", "--reuid=%d" % RELAY_UID, "--regid=%d" % RELAY_UID, "--clear-groups",
                             BINARY, "--upstream", upstream, "--port", str(PORT), *extra],
                            stderr=subprocess.PIPE, text=True)


def wait_listening():
    for _ in range(50):
        try:
            socket.create_connection(("127.0.0.1", PORT), timeout=0.2).close()
            return True
        except OSError:
            time.sleep(0.1)
    return False


out = subprocess.run([BINARY, "--upstream", upstream, "--port", str(PORT)], capture_output=True, text=True)
check("refuses to run as root", out.returncode != 0 and "not as root" in out.stderr)

relay = start_relay("--allow-user", "", "--allow-uid", str(SOLOIST_UID))
try:
    check("relay listens", wait_listening())
    check("Soloist's account gets through to PipeWire (100 kB round trip)", connect_as(SOLOIST_UID) == "echo")
    check("another login account is refused", connect_as(OTHER_UID) == "closed")
    check("nobody is refused", connect_as(65534) == "closed")
    check("root is refused", connect_as(0) == "closed")
    check("the relay's own user is refused", connect_as(RELAY_UID) == "closed")
    second = start_relay("--allow-user", "", "--allow-uid", str(SOLOIST_UID))
    try:
        second.wait(timeout=5)
        check("a second relay exits quietly (port taken)", second.returncode == 0)
    except subprocess.TimeoutExpired:
        second.kill()
        check("a second relay exits quietly (port taken)", False)
    check("Soloist still gets through after that", connect_as(SOLOIST_UID) == "echo")
finally:
    relay.terminate()
    _, log = relay.communicate(timeout=5)

check("refusals are logged with the uid", "refused a connection from uid %d" % OTHER_UID in log)

# By the account file Soloist's launcher writes (/run/zerospot-soloist/uid):
# images without nss-systemd can't look the DynamicUser account up by name.
uid_dir = os.path.join(tmp, "soloist-run")
uid_file = os.path.join(uid_dir, "uid")


def write_uid_file(content, owner, file_mode=0o644, dir_mode=0o755):
    os.makedirs(uid_dir, exist_ok=True)
    with open(uid_file, "w") as f:
        f.write("%d\n" % content)
    os.chown(uid_dir, owner, owner)
    os.chown(uid_file, owner, owner)
    os.chmod(uid_dir, dir_mode)
    os.chmod(uid_file, file_mode)


write_uid_file(SOLOIST_UID, SOLOIST_UID)
relay = start_relay("--allow-user", "", "--allow-uid-file", uid_file)
try:
    check("relay listens (account file)", wait_listening())
    check("the account in the file gets through", connect_as(SOLOIST_UID) == "echo")
    check("other accounts are refused (account file)", connect_as(OTHER_UID) == "closed")
    write_uid_file(OTHER_UID, SOLOIST_UID)
    check("a file naming another account than its owner is refused", connect_as(OTHER_UID) == "closed")
    write_uid_file(SOLOIST_UID, SOLOIST_UID, file_mode=0o666)
    check("a file others can write is refused", connect_as(SOLOIST_UID) == "closed")
    write_uid_file(SOLOIST_UID, SOLOIST_UID, dir_mode=0o777)
    check("a folder others can write is refused", connect_as(SOLOIST_UID) == "closed")
    write_uid_file(SOLOIST_UID, SOLOIST_UID)
    check("read again per connection (fixed file works again)", connect_as(SOLOIST_UID) == "echo")
    write_uid_file(0, 0)
    check("root is never allowed, even from the file", connect_as(0) == "closed")
finally:
    relay.terminate()
    relay.communicate(timeout=5)

# By account name, looked up per connection (Soloist's DynamicUser uid can
# change between restarts). "nobody" stands in for zerospot-soloist here.
relay = start_relay("--allow-user", "nobody")
try:
    check("relay listens (by name)", wait_listening())
    check("the named account gets through", connect_as(65534) == "echo")
    check("other accounts are refused (by name)", connect_as(OTHER_UID) == "closed")
finally:
    relay.terminate()
    relay.communicate(timeout=5)
server.close()
shutil.rmtree(tmp, ignore_errors=True)
print("all passed" if failures == 0 else f"{failures} failed")
sys.exit(1 if failures else 0)
