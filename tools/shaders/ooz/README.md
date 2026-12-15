# Oodle decoder for Unreal shaders

The extractor loads this optional host library only for Oodle data. It uses
the MIT-licensed [oozextract](https://crates.io/crates/oozextract) decoder.
It needs neither the Oodle SDK nor files from another game.

Install Rust and Cargo, then run these commands from the checkout root
on Linux or in MSYS2 UCRT64 with Cargo on PATH.

```sh
source scripts/env.sh
bash scripts/build-ooz.sh
```

The library goes in `external/bin`. Build it in the checkout selected in the
desktop app, then rerun extraction. The helper is separate from the Switch
runtime. Windows toolkits include the DLL when it is present at packaging time.
