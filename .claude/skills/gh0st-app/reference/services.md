# Services: on demand, never root by default

A service is a program that runs apart from the app: as another user, with
a privilege, or while the app is closed. On a 512 MB device that runs on a
battery, a service starts when it is asked and stops when it is idle.

## Do you need one?

1. **Can the app do it as the user?** Then do it in the app, or in a child
   of the app. No service. Most work is like this: files in home, the
   network, sound, the camera, I2C, SPI, GPIO and serial through the
   user's groups.
2. **Does it need raw sockets or monitor mode for a network tool?** On
   Gh0st OS, ask for `nettools` and run the tool through the SDK's
   `net_tool`
   ([docs/sdk.md](https://github.com/therezor/CardPuterZeroOS/blob/main/docs/sdk.md),
   Network tools). The user grants it, with their password. On stock,
   say the feature is missing and keep the rest working.
3. **Does it need another privilege?** A USB reset, a pin, a kernel
   setting. Ship a small helper: below.
4. **Must it run while the app is closed?** An alarm, a server, a logger.
   This is rare. It costs memory and battery all day. Say so in the Store
   listing (`background_service`) and give the user a way to turn it off.

## Never

- **No sudo, ever, stock included.** No `sudo`, `pkexec` or `doas` in the
  app, no file in `/etc/sudoers.d`, no `NOPASSWD`, no setuid or setgid
  file, no polkit rule that allows without a password. On Gh0st OS every
  one of them fails, and on stock each one hands root to every program of
  the user.
- **No service that runs as root.** Use `DynamicUser=yes` and only the
  capabilities the job needs. M5's Store refuses a root service too.
- **No service enabled at boot** unless running all day is the app's
  purpose. Use socket activation.
- **No `systemctl` from the app.** The Gh0st sandbox refuses it, and
  starting a system unit needs the user's password.
- **No user units** (`/usr/lib/systemd/user`). The Gh0st sandbox can't
  start them.
- **No timers or cron jobs.** Do periodic work while the app is open.

## The helper pattern

- **The app** runs as the user, draws, reads keys and asks the helper.
- **The helper** does only the privileged job. systemd starts it when the
  app connects to its socket, and it exits after a short idle time.
  Nothing runs until the app asks.
- **Any program of the user can reach the socket**, sandboxed apps too.
  The helper offers a few fixed commands and checks every argument.
  "Run this command" is never one of them.
- A socket path in `/run` works even when the user turns the app's
  network off. The system bus does not, so prefer a socket to D-Bus.

`/usr/lib/systemd/system/myapp-helper.socket`:

```ini
[Unit]
Description=myapp helper socket

[Socket]
ListenSequentialPacket=/run/myapp/helper.sock
SocketMode=0666
DirectoryMode=0755

[Install]
WantedBy=sockets.target
```

`/usr/lib/systemd/system/myapp-helper.service`:

```ini
[Unit]
Description=myapp helper
Requires=myapp-helper.socket

[Service]
Type=simple
DynamicUser=yes
ExecStart=/usr/bin/python3 -I /usr/lib/myapp/helper.py
AmbientCapabilities=CAP_NET_ADMIN
CapabilityBoundingSet=CAP_NET_ADMIN
NoNewPrivileges=yes
ProtectSystem=strict
ProtectHome=yes
PrivateTmp=yes
ProtectKernelTunables=yes
ProtectKernelModules=yes
ProtectControlGroups=yes
RestrictNamespaces=yes
RestrictSUIDSGID=yes
LockPersonality=yes
MemoryDenyWriteExecute=yes
RestrictAddressFamilies=AF_UNIX AF_NETLINK
IPAddressDeny=any
```

Give it only the capabilities and address families its job needs.
Without a device, add `PrivateDevices=yes`. For one device, add
`DevicePolicy=closed` and `DeviceAllow=/dev/<node> rw` instead:
`PrivateDevices=yes` hides every real device, that one too.

`/usr/lib/myapp/helper.py`:

```python
import os
import select
import socket
import struct
import sys

IDLE = 30  # seconds with no client, then exit; the socket starts it again
COMMANDS = {"status", "reset"}


def handle(conn):
    pid, uid, gid = struct.unpack("3i", conn.getsockopt(
        socket.SOL_SOCKET, socket.SO_PEERCRED, 12))
    # People and root only: not system services or dynamic users. Some
    # stock images run the launcher, and so the app, as root.
    if uid != 0 and not 1000 <= uid < 60000:
        return
    words = conn.recv(256).decode("utf-8", "replace").split("\t")
    if words[0] not in COMMANDS or len(words) != 1:
        conn.send(b"error\tunknown")
        return
    # Do the one job here, with fixed arguments.
    conn.send(b"ok")


def main():
    if os.environ.get("LISTEN_PID") != str(os.getpid()):
        sys.exit("start me from myapp-helper.socket")
    server = socket.socket(fileno=3)
    while True:
        ready, _, _ = select.select([server], [], [], IDLE)
        if not ready:
            return
        conn, _ = server.accept()
        with conn:
            conn.settimeout(5)
            try:
                handle(conn)
            except OSError:
                pass


main()
```

`postinst`:

```sh
#!/bin/sh
set -e
if [ -d /run/systemd/system ]; then
    systemctl daemon-reload || true
    systemctl enable --now myapp-helper.socket || true
fi
exit 0
```

`prerm`:

```sh
#!/bin/sh
set -e
if [ "$1" = remove ] && [ -d /run/systemd/system ]; then
    systemctl disable --now myapp-helper.socket myapp-helper.service || true
fi
exit 0
```

The socket is enabled at boot, but a socket costs nothing: no process runs
until the app connects.

In the app, connect, send, read, close:

```python
s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
s.connect("/run/myapp/helper.sock")
s.send(b"status")
answer = s.recv(256)
s.close()
```

If the socket is missing (the helper isn't installed, or on a host
without systemd), show what can't be done and keep the rest working.

## Work only while the app is open

Most "background" work only matters while the app is open: a download, a
scan, a player. Run it as a child of the app. It stops with the app, it
pauses with the app on Gh0st OS, and it needs no install script.

On Gh0st OS an app on the shell link can also ask to keep running behind
other apps: `X-Gh0st-Background=true` (`link.md`). That is still the app,
in its sandbox, and the user can turn it off.

## Services from your dependencies

A package in `Depends:` may start its own service at boot.
`dependencies.md`, Dependencies that start a service, says how to avoid
that.
