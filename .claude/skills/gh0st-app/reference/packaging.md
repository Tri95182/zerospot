# Packaging

Apps ship as a `.deb`. M5's Store and Gh0st's Store install it with apt,
as root, after the user types their password.

## The tree

```
DEBIAN/control
usr/share/APPLaunch/applications/myapp.desktop
usr/share/APPLaunch/bin/myapp                 launcher script, 0755
usr/share/APPLaunch/apps/myapp/...            your code
usr/share/APPLaunch/share/images/myapp.png    the icon
usr/share/doc/myapp/copyright                 your licence
usr/share/doc/myapp/gh0st-app-NOTICES.txt     an SDK app: the SDK's licences
```

Each starter's `build-deb.sh` builds this tree, from `Package`,
`Version` and `Architecture` in `DEBIAN/control`. An SDK app in Python
keeps the SDK in its code folder (`apps/myapp/vendor/gh0st_app`, with
`libgh0st_app.so.1`). One in C, C++ or Rust links it into the binary,
which goes in `bin/` itself. Every SDK app ships the SDK's notices: its
fonts, icons and code are under OFL, ISC, MIT, Apache-2.0, CC BY 4.0 and
others, all listed in that file (`docs/sdk.md`, Licences). The app's
own licence can be any.

## `DEBIAN/control`

```
Package: myapp
Version: 1.0.0
Architecture: all
Maintainer: Your Name <you@example.com>
Depends: python3 (>= 3.11), python3-pil
Section: APPLaunch
Priority: optional
Homepage: https://github.com/you/myapp
Description: One line about the app
 A longer paragraph, each line starting with a space.
```

- `Architecture` is `all` for Python and scripts, `arm64` for compiled code
  and for a Python app that carries the SDK's library.
- Every package the app uses is in `Depends:`, `python3` and fonts too.
  Only Debian's Essential packages may be assumed (`dependencies.md`).
- Every dependency must be in Debian 13 (trixie) for arm64. If one is
  missing, Gh0st's Store refuses the install before it changes anything.
- Don't use the name of a Debian package or a name starting with
  `gh0st`. The Store asks the user before an app replaces a Debian package
  of its name. Gh0st's updates keep your app, but on stock firmware a
  system update may put that package back over it.
- Need a Python library that Debian lacks? Ship it inside your app folder
  (a vendored copy) and add that folder to `sys.path`. Don't run `pip` at
  install time.

## Install scripts

`preinst`, `postinst`, `prerm` and `postrm` run as root on the user's
device. Keep them short and safe to run twice.

Fine:

- Add the device user to a group you need (`usermod -aG gpio "$user"`).
  New groups count from the user's next login, so a reboot may be needed.
- `systemctl daemon-reload` and `systemctl enable --now` for a socket
  unit you ship (`services.md`). A service starts from its socket.
- `udevadm control --reload-rules` for a udev rule you ship.
- `systemd-tmpfiles --create` for a tmpfiles file you ship.

Not fine:

- Swap files, `/etc/fstab`, `sysctl` changes, kernel modules.
- `pip install`, `curl`, `wget`, `git clone`: downloads at install time.
- Writing units or scripts into `/etc` from a script. Ship them in
  `/usr/lib/systemd/system/` inside the `.deb`, so apt removes them.
- Masking, disabling or editing services and files that aren't yours.
- Anything under `/root`, or a symlink from there.
- `debconf` answers for other packages.
- Files in `/etc/sudoers.d`, `NOPASSWD` lines, setuid or setgid files,
  polkit rules. No app gets passwordless root, on stock either.
- A service that runs as root, or one enabled at boot when a socket
  could start it (`services.md`).
- `apt install` from a script. Put the package in `Depends:`.
- Adding the user to `sudo`, `adm`, `disk` or another group as strong as
  root.

`prerm` must stop and disable every unit you enabled.

## Upgrades

apt installs a new version over the old one. The user's settings and
data in their home stay: the new version must read them.

- Put a version number in each file you keep, and read every older
  version. Move old data to the new form on first start, then write it
  with the new number. Never delete what you can't read: leave it, and
  start fresh beside it.
- Keep the package name, the `.desktop` file's name and the paths in
  home across versions. Renaming any of them loses the user's settings
  or their grants on Gh0st OS.
- A conffile in `/etc` that you rename stays behind under the old name.
  Remove it in `postinst` only when it is unchanged
  (`dpkg-maintscript-helper rm_conffile`).
- Test it: install the last version, use it, install the new one.

## Need a privilege, or a service?

`services.md` has the helper pattern: a small service started by its
socket, with no root and only the capabilities its job needs, that exits
when idle. It has the units, the helper and the install scripts to copy.

## Getting into M5's Store

M5's catalog is the one list both Stores read: M5's AppStore and Gh0st's
Store install the same `.deb` from it. M5 runs it, in
[CardputerZero/packages](https://github.com/CardputerZero/packages). Its
README and
[docs/PUBLISHING.md](https://github.com/CardputerZero/packages/blob/main/docs/PUBLISHING.md)
are the source for what follows.

1. **Describe the listing.** Put an `app-builder.json` with a `store`
   section next to your code. Its schema:
   [docs/APP_BUILDER_JSON.md](https://github.com/CardputerZero/AppBuilder/blob/main/docs/APP_BUILDER_JSON.md)
   in [CardputerZero/AppBuilder](https://github.com/CardputerZero/AppBuilder).
   It wants:
   - `package_name` (the deb's), `app_name` (the Store's title, unique
     across the Store), `bin_name` and `version`.
   - `store.summary`, 80 characters at most.
   - `store.categories`, one or two of: `System Tools`, `Development`,
     `Hardware & IoT`, `Security`, `Radio & Comms`, `AI`,
     `Creative & Office`, `Media`, `Games`, `Emulators`, `Education`,
     `Lifestyle`, `Other`.
   - `store.screenshots`, one to six 320x170 PNGs.
   - `store.icon`, a square PNG from 128 to 512 px (256 is best).
   - `store.license` (an SPDX id), `store.author.display_name`.
   - `store.share_code`, 4 letters or digits, unique: users type it to
     find the app.
   - `store.permissions`, exactly seven booleans: `camera`,
     `microphone`, `imu`, `network`, `additional_hardware`,
     `background_service`, `external_display` (below, Permissions).
2. **Send it**, one of two ways:
   - `czdev publish --deb myapp_1.0.0_arm64.deb`, run where
     `app-builder.json` is. `czdev` is a Python script in AppBuilder:
     `./czdev login` once, with GitHub. It puts the deb in a release of
     your fork of `CardputerZero/packages`, and opens a pull request with
     the listing, the pictures and the deb's URL and SHA-256.
   - The upload page at [dev.cardputer.cc](https://dev.cardputer.cc):
     pick the deb and log in with GitHub. It takes the listing from the
     source repo's `app-builder.json`, or makes one from the deb.
3. **M5's checks run.** The deb must unpack and have a `.desktop` file.
   No setuid files, and no systemd service that runs as root (give it
   `User=` or `DynamicUser=yes`). A name in `/usr/bin`, `/etc`, the unit
   folders, or a folder in `/usr/share`, `/usr/lib`, `/opt` or
   `/var/lib` must start with the package name (case, `-`, `_` and `.`
   ignored): `usr/bin/myapp-cli`, `usr/share/myapp/`. Nothing goes in
   `usr/local`. The version must be higher than the one listed.
   M5 doesn't check names in `/usr/share/APPLaunch` or
   `/usr/share/doc`, but other apps share those folders too: name your
   files there after the package as well.
4. **A person merges the first release.** Post a short video of the app
   running on a real device in the pull request. Later versions merge by
   themselves once the checks pass.

- The package name is yours once your GitHub login publishes it first.
  Only you, or M5, can publish or withdraw it after that.
- M5 rejects what a template left behind: a `Maintainer` or author of
  `Your Name` or `M5Stack`, a field starting with `TODO`, a share code of
  `TEMP`. The starters' `DEBIAN/control` says `Your Name
  <you@example.com>`: put yours in.

## What Gh0st does with it

- **It reads M5's list.** The device fetches M5's `registry.json` (made
  in [CardputerZero/cardputerzero.github.io](https://github.com/CardputerZero/cardputerzero.github.io),
  `generated/registry.json`) over HTTPS. No server of Gh0st's sits in
  between, and nothing signs the list: HTTPS keeps it whole on the way.
- **The `.deb` must match its entry**: SHA-256, size, package name and
  version. `Architecture` must be `arm64` or `all`.
- **One `.desktop` file.** Gh0st's Store finds it in the installed
  package's file list to tell which app the package is. Keep its name
  across versions.
- **apt installs it.** Before the install the Store simulates it. It
  fails, with nothing changed, if a dependency is missing or if apt would
  remove another package.
- **Every app runs in its own sandbox** (`contract.md`).
- Screenshots: 320x170 PNG, under 2 MB each. Others are skipped. The
  Store shows icons at 48 px. Store text is shown in English.

### Permissions

Two lists, read by different programs:

- **M5's seven words** (`store.permissions`) are the listing's. Gh0st's
  Store shows them on the app's page, and acts on none of them.
- **`X-Gh0st-Permissions`** in the `.desktop` file is what Gh0st's sandbox
  acts on: `network`, `camera`, `mic`, `keyboard`, `nettools`, `;`
  between them.

| M5's word | On Gh0st OS |
|---|---|
| `network` | `network`: on unless the user turns it off |
| `camera` | `camera`: on unless the user turns it off |
| `microphone` | `mic`: on unless the user turns it off |
| `imu`, `additional_hardware` | Nothing to ask: the sandbox keeps the user's devices and groups |
| `background_service` | A system service runs outside the sandbox, all day (`services.md`). For the app itself to run behind others: `X-Gh0st-Background=true` |
| `external_display` | `X-Gh0st-Screen=any` lays the app out on a TV's window |
| (none) | `keyboard`: every input device, mice and gamepads too. Gh0st asks the user first |
| (none) | `nettools`: Kali's network tools with the two network caps, through the SDK's `net_tool`. Off until the user grants it, with the password |

Say the same thing in both: tick `network` for M5 and write `network` for
Gh0st.
