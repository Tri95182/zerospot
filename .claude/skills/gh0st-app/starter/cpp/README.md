# Hello Zero in C++, on SDK v1

The starter to begin a C or C++ app from. It has the Gh0st look, and
runs on stock firmware and on Gh0st OS. `docs/sdk-c.md` is its guide.

You need a C++17 compiler, `pkg-config` and the SDK kit (`docs/sdk-c.md`,
The kit). Run it on a PC with the kit for that PC:

```sh
make GH0ST_SDK=path/to/gh0st-app-sdk-1-mac
printf 'down\nenter\nwait 300\n' | ./hello-zero --sim frames
```

For the device, build with the arm64 kit on arm64 Linux, then pack the
`.deb` with the SDK's notices inside:

```sh
make clean && make GH0ST_SDK=path/to/gh0st-app-sdk-1-arm64
GH0ST_SDK=path/to/gh0st-app-sdk-1-arm64 ./build-deb.sh
```
