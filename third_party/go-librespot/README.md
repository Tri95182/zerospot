# go-librespot (bundled engine)

`tools/build-engine.sh` places the arm64 `go-librespot` binary here, with its
`LICENSE` and the pinned `VERSION`. CMake bundles it into the Debian package
as `/usr/lib/zerotune/go-librespot`. The binary itself is not committed.

go-librespot: https://github.com/devgianlu/go-librespot (GPL-3.0 licensed;
see LICENSE once built). It is a separate program that ZeroTune talks to over
its localhost HTTP API.
