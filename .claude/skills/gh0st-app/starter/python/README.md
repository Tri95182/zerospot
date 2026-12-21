# Hello Zero in Python, on SDK v1

The starter to begin a Python app from. It has the Gh0st look, and runs
on stock firmware and on Gh0st OS. `docs/sdk-python.md` is its guide.

You need Python 3.11 or newer and the SDK kit: one for your PC to run
it under `--sim`, and the arm64 one for the `.deb` (`docs/sdk-c.md`,
The kit). Nothing from pip.

Run it on a PC, keys from stdin and frames into `frames`:

```sh
mkdir -p vendor && cp -R $KIT/python/gh0st_app vendor/
cp $KIT/lib/libgh0st_app.* vendor/gh0st_app/
printf 'down\nenter\nwait 300\n' | python3 app.py --sim frames
```

Build the `.deb`, with the SDK and its notices inside:

```sh
GH0ST_SDK=path/to/gh0st-app-sdk-1-arm64 ./build-deb.sh
```

Every file of the folder goes into the app, sub-folders too. `MAIN=...`
names another file to start.
