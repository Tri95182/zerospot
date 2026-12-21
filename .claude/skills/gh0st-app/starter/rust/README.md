# Hello Zero in Rust, on SDK v1

The starter to begin a Rust app from. It has the Gh0st look, and runs on
stock firmware and on Gh0st OS. `docs/sdk.md` is its guide.

You need Rust, the latest stable, and the device's target:

```sh
rustup target add aarch64-unknown-linux-musl
```

Run it on a Mac or Linux PC, keys from stdin and frames into `frames`.
On Windows, use WSL:

```sh
printf 'down\nenter\nwait 300\n' | cargo run -- --sim frames
```

Build for the device and pack the `.deb`. `.cargo/config.toml` links a
static binary with rust-lld and keeps out the crypto instructions the
device's CPU lacks:

```sh
cargo build --release --target aarch64-unknown-linux-musl
./build-deb.sh
```

`gh0st-app-NOTICES.txt` is the SDK's licences, and the `.deb` carries it.
Take a new copy from `crates/gh0st-app/NOTICES.txt` when you update the
SDK.
