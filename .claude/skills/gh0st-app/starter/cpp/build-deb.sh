#!/bin/sh
# Builds hello-zero_<version>_<arch>.deb in this folder from the binary
# `make` built for the device. Needs dpkg-deb (Debian, Ubuntu, WSL, or
# `brew install dpkg` on a Mac).
#
#   GH0ST_SDK=path/to/gh0st-app-sdk-1-arm64 ./build-deb.sh
set -eu
cd "$(dirname "$0")"
kit=${GH0ST_SDK:?set GH0ST_SDK to the unpacked gh0st-app-sdk-1-arm64 kit}
pkg=$(sed -n 's/^Package: //p' DEBIAN/control)
ver=$(sed -n 's/^Version: //p' DEBIAN/control)
arch=$(sed -n 's/^Architecture: //p' DEBIAN/control)
[ -x "$pkg" ] || { echo "build $pkg first: make GH0ST_SDK=..." >&2; exit 1; }
root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
chmod 0755 "$root"  # mktemp makes it 0700, and the deb's ./ would carry that

install -d "$root/DEBIAN" \
  "$root/usr/share/APPLaunch/applications" \
  "$root/usr/share/APPLaunch/bin" \
  "$root/usr/share/APPLaunch/share/images" \
  "$root/usr/share/doc/$pkg"
install -m 0644 DEBIAN/control "$root/DEBIAN/control"
install -m 0644 "$pkg.desktop" "$root/usr/share/APPLaunch/applications/$pkg.desktop"
install -m 0755 "$pkg" "$root/usr/share/APPLaunch/bin/$pkg"
install -m 0644 icon.png "$root/usr/share/APPLaunch/share/images/$pkg.png"
# The SDK's fonts, icons and code come with their licences.
install -m 0644 "$kit/NOTICES.txt" "$root/usr/share/doc/$pkg/gh0st-app-NOTICES.txt"

dpkg-deb --root-owner-group --build "$root" "${pkg}_${ver}_${arch}.deb"
