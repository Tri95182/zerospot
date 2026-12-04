#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
"""Check app-builder.json (and optionally the built .deb) against the
CardputerZero store rules, before `czdev publish` or the store's CI does.

Mirrors:
- CardputerZero/Template .agents/skills/cardputerzero-package-release/
  scripts/validate_app_builder.cmake (manifest <-> CMake project, assets,
  categories, permissions, package file name/version/arch);
- CardputerZero/AppBuilder docs/APP_BUILDER_JSON.md (field rules, enum,
  placeholder rejection) and scripts/czdev/publish.py preflight (.desktop
  present, no systemd service running as root, valid package name).

Usage: tools/validate_app_builder.py [--deb dist/ZeroSpot_..._arm64.deb]
"""
import argparse
import io
import json
import re
import struct
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

CATEGORIES = {
    "System Tools", "Development", "Hardware & IoT", "Security", "Radio & Comms", "AI",
    "Creative & Office", "Media", "Games", "Emulators", "Education", "Lifestyle", "Other",
}
PERMISSIONS = ("camera", "microphone", "imu", "network", "additional_hardware",
               "background_service", "external_display")
SYSTEMD_SYSTEM_DIRS = ("lib/systemd/system/", "usr/lib/systemd/system/", "etc/systemd/system/")

errors = []


def error(text):
    errors.append(text)


def png_size(path):
    """(width, height) of a PNG, or None."""
    with open(path, "rb") as f:
        head = f.read(24)
    if len(head) < 24 or head[:8] != b"\x89PNG\r\n\x1a\n" or head[12:16] != b"IHDR":
        return None
    return struct.unpack(">II", head[16:24])


def is_placeholder(value):
    text = str(value).strip()
    return (not text or text.upper().startswith("TODO") or text in ("M5Stack", "Your Name")
            or "example.invalid" in text)


def check_manifest():
    manifest = json.loads((ROOT / "app-builder.json").read_text(encoding="utf-8"))
    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    m = re.search(r"project\(\s*([A-Za-z0-9_.+-]+)\s+VERSION\s+([0-9]+(?:\.[0-9]+)+)", cmake)
    if not m:
        error("can't read project(NAME VERSION x.y.z) from CMakeLists.txt")
        project_name = project_version = None
    else:
        project_name, project_version = m.group(1), m.group(2)

    for field in ("app_name", "package_name", "version", "store"):
        if field not in manifest:
            error(f"missing field '{field}'")
    package = manifest.get("package_name", "")
    if project_name and package != project_name:
        error(f"package_name '{package}' does not match CMake project '{project_name}'")
    if project_version and manifest.get("version") != project_version:
        error(f"version '{manifest.get('version')}' does not match CMake project version '{project_version}'")
    if not re.fullmatch(r"[a-z0-9][a-z0-9.+-]+", package or ""):
        error(f"package_name '{package}' is not a valid Debian package name")

    store = manifest.get("store", {})
    for field in ("summary", "categories", "screenshots", "icon", "license", "source_repo",
                  "author", "share_code", "permissions"):
        if field not in store:
            error(f"missing field 'store.{field}'")

    summary = store.get("summary", "")
    if len(summary) > 80:
        error(f"store.summary is {len(summary)} characters (80 max)")
    for field in ("summary", "description", "license"):
        if field in store and is_placeholder(store[field]):
            error(f"store.{field} is still a placeholder")

    categories = store.get("categories", [])
    if not isinstance(categories, list) or not 1 <= len(categories) <= 2:
        error("store.categories must have 1-2 entries")
    for c in categories if isinstance(categories, list) else []:
        if c not in CATEGORIES:
            error(f"store.categories: '{c}' is not a store category")

    screenshots = store.get("screenshots", [])
    if not isinstance(screenshots, list) or not 1 <= len(screenshots) <= 6:
        error("store.screenshots must list 1-6 files")
    for shot in screenshots if isinstance(screenshots, list) else []:
        path = ROOT / shot
        if not path.is_file():
            error(f"screenshot does not exist: {shot}")
        elif png_size(path) != (320, 170):
            error(f"screenshot {shot} must be a 320x170 PNG (is {png_size(path)})")

    icon = store.get("icon", "")
    icon_path = ROOT / icon if icon else None
    if not icon_path or not icon_path.is_file():
        error(f"icon does not exist: {icon}")
    else:
        size = png_size(icon_path)
        if not size or size[0] != size[1] or not 128 <= size[0] <= 512:
            error(f"icon {icon} must be a square PNG, 128-512 px (is {size})")

    author = store.get("author", {})
    if not isinstance(author, dict) or is_placeholder(author.get("display_name", "")):
        error("store.author.display_name is missing or a placeholder")
    if isinstance(author, dict) and author.get("github") and is_placeholder(author["github"]):
        error("store.author.github is a placeholder")

    if not re.fullmatch(r"[A-Z0-9]{4}", str(store.get("share_code", ""))) or store.get("share_code") in ("TEMP", "TODO"):
        error("store.share_code must be 4 letters/digits (A-Z, 0-9), not a placeholder")

    repo = str(store.get("source_repo", ""))
    if not repo.startswith(("http://", "https://")) or "CardputerZero/Template" in repo:
        error("store.source_repo must be this app's public http(s) repository")

    perms = store.get("permissions", {})
    for key in PERMISSIONS:
        if not isinstance(perms.get(key), bool):
            error(f"store.permissions.{key} must be true or false")
    for key in perms:
        if key not in PERMISSIONS:
            error(f"store.permissions has an unknown key '{key}'")
    return manifest


def service_runs_as_root(text):
    """Same rule as czdev publish: root unless User=<non-root> or DynamicUser=yes."""
    in_service, user, dynamic = False, None, False
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith(("#", ";")):
            continue
        if line.startswith("[") and line.endswith("]"):
            in_service = line.lower() == "[service]"
            continue
        if not in_service or "=" not in line:
            continue
        key, _, val = line.partition("=")
        key, val = key.strip().lower(), val.strip()
        if key == "user":
            user = val
        elif key == "dynamicuser":
            dynamic = val.lower() in ("1", "yes", "true", "on")
    if dynamic:
        return False
    return not user or user in ("root", "0")


# The store's install-path policy (CardputerZero/packages
# .github/scripts/install_path_policy.py): files in shared folders must be
# named after the package, so an app cannot shadow system files.
PKG_DIR_ROOTS = ("usr/share/", "usr/lib/", "opt/", "var/lib/")
FILE_NAMED_DIRS = (
    (re.compile(r"etc/default/"), None),
    (re.compile(r"etc/logrotate\.d/"), None),
    (re.compile(r"usr/share/lintian/overrides/"), None),
    (re.compile(r"usr/share/bash-completion/completions/"), None),
    (re.compile(r"usr/lib/tmpfiles\.d/"), re.compile(r"\.conf$")),
    (re.compile(r"usr/lib/udev/rules\.d/"), re.compile(r"^\d+-|\.rules$")),
    (re.compile(r"usr/share/man/(?:[^/]+/)?man[1-9][^/]*/"), re.compile(r"\.[1-9][^.]*(?:\.gz)?$")),
)
# The store's maintainer-script scan (validate-package-pr.sh).
DANGEROUS_SCRIPT = re.compile(
    r"rm\s+(-[a-zA-Z]+\s+)*(/(\s|$)|/(bin|etc|usr|var|home|boot|lib))"
    r"|(curl|wget)[^|]*\|\s*(ba)?sh|mkfs|/etc/(passwd|shadow|sudoers)|dd\s[^|]*of=/dev/", re.M)


def named_after(name, package):
    norm = lambda s: re.sub(r"[-_.]", "", s.lower())
    name = norm(re.sub(r"\.(service|socket|timer|target|path|mount)$", "", name))
    return bool(name) and name.startswith(norm(package))


def install_path_issue(path, package):
    if path.startswith("usr/local/"):
        return "the store forbids usr/local"
    for d in ("lib/systemd/system/", "usr/lib/systemd/system/"):
        if path.startswith(d):
            unit = path[len(d):]
            return None if "/" not in unit and named_after(unit, package) else "unit name must start with the package name"
    if path.startswith(("bin/", "sbin/", "lib/", "lib32/", "lib64/", "libx32/")):
        return "usr-merge alias path; use the /usr equivalent"
    if path.startswith(("usr/share/APPLaunch/", "usr/share/doc/")):
        return None
    for pattern, strip in FILE_NAMED_DIRS:
        m = pattern.match(path)
        if m:
            name = path[m.end():]
            ok = "/" not in name and named_after(strip.sub("", name) if strip else name, package)
            return None if ok else f"file name under {m.group(0)} must start with the package name"
    if path.startswith("etc/"):
        return None if named_after(path[4:].split("/", 1)[0], package) else "etc/ entries must be named after the package"
    if path.startswith("usr/bin/"):
        exe = path[len("usr/bin/"):]
        return None if "/" not in exe and named_after(exe, package) else "usr/bin names must start with the package name"
    for root in PKG_DIR_ROOTS:
        if path.startswith(root):
            rest = path[len(root):]
            if "/" in rest and named_after(rest.split("/", 1)[0], package):
                return None
            return f"must be inside {root}<package>/"
    return "not an allowed install location"


def dpkg_field(deb, field):
    return subprocess.run(["dpkg-deb", "-f", str(deb), field], capture_output=True,
                          text=True, check=True).stdout.strip()


def check_deb(deb, manifest):
    deb = Path(deb)
    if not deb.is_file():
        error(f"package file does not exist: {deb}")
        return
    version = manifest.get("version", "")
    if not re.search(rf"_{re.escape(version)}_[^/]*_arm64\.deb$", deb.name):
        error(f"package file name doesn't carry version {version} and arm64: {deb.name}")
    package = dpkg_field(deb, "Package")
    if package != manifest.get("package_name"):
        error(f"Debian Package '{package}' is not package_name '{manifest.get('package_name')}'")
    deb_version = dpkg_field(deb, "Version")
    if deb_version != version and not deb_version.startswith(version + "-"):
        error(f"Debian Version '{deb_version}' does not match manifest version '{version}'")
    if dpkg_field(deb, "Architecture") != "arm64":
        error("Debian Architecture is not arm64")
    maintainer = dpkg_field(deb, "Maintainer")
    if is_placeholder(maintainer) or "m5stack" in maintainer.lower():
        error(f"Debian Maintainer is still a placeholder: '{maintainer}' (APP_MAINTAINER in cmake/cm0-package.cmake)")

    tar_bytes = subprocess.run(["dpkg-deb", "--fsys-tarfile", str(deb)], capture_output=True, check=True).stdout
    has_desktop = False
    with tarfile.open(fileobj=io.BytesIO(tar_bytes)) as tf:
        for member in tf.getmembers():
            name = member.name.lstrip("./")
            if member.isdir() or not name:
                continue
            if member.mode & 0o6000:
                error(f"setuid/setgid file (the store rejects it): {name}")
            if member.isdev():
                error(f"device file (the store rejects it): {name}")
            issue = install_path_issue(name, package)
            if issue:
                error(f"install path the store rejects: {name} ({issue})")
            if name.startswith("usr/share/APPLaunch/applications/") and name.endswith(".desktop"):
                has_desktop = True
            if member.isfile() and name.endswith(".service") and name.startswith(SYSTEMD_SYSTEM_DIRS):
                text = tf.extractfile(member).read().decode("utf-8", "replace")
                if service_runs_as_root(text):
                    error(f"systemd service runs as root (the store rejects it): {name}")
    if not has_desktop:
        error("the package has no usr/share/APPLaunch/applications/*.desktop file")
    with tempfile.TemporaryDirectory() as control:
        subprocess.run(["dpkg-deb", "-e", str(deb), control], check=True)
        for script in ("preinst", "postinst", "prerm", "postrm"):
            path = Path(control) / script
            if path.is_file() and DANGEROUS_SCRIPT.search(path.read_text(errors="replace")):
                error(f"maintainer script {script} matches the store's dangerous-pattern scan")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--deb", help="also check this built package")
    args = parser.parse_args()
    manifest = check_manifest()
    if args.deb:
        check_deb(args.deb, manifest)
    if errors:
        print("app-builder/package validation failed:", file=sys.stderr)
        for e in errors:
            print(f"  - {e}", file=sys.stderr)
        return 1
    print("app-builder/package validation passed" + (f" ({args.deb})" if args.deb else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
