# Hello Zero in plain Python

An app that draws every pixel itself with Pillow and speaks the
launcher's contract by hand (`reference/contract.md`). Start from it
only when the SDK can't do what you need, such as a game on its own
engine. Otherwise start from `../python`, on SDK v1.

On the device Pillow comes from Debian (`python3-pil`). On a PC, install
it in a virtual environment outside this folder (everything in this
folder goes into the `.deb`):

```sh
python3 -m venv ~/.venvs/cardputer
~/.venvs/cardputer/bin/pip install pillow
~/.venvs/cardputer/bin/python3 app.py --fb /tmp/frame.raw --size 320x170 --once
```

Build the `.deb`:

```sh
./build-deb.sh
```

Every file of the folder goes into the app, sub-folders too. `MAIN=...`
names another file to start.
