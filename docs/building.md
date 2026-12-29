# Building

## Prerequisites

- Linux x86-64.
- [devkitPro](https://devkitpro.org/) at `/opt/devkitpro` with devkitA64,
  libnx, deko3d, uam, switch-glm and switch-tools.
- `make`, `git`, `patch`, `curl`, `sha256sum`, `python3` (with `venv`), a C
  and C++ compiler, `cmake` and `ninja`.
- For the shader tools: `meson`, `bison`, `flex`, Python's `mako` module and
  the .NET 10 SDK.
- For the desktop app: a C++17 compiler and SDL2 with its development files.
- For `make game`: your own console's keyset.

The first game build runs `bash scripts/build-avc.sh` to build a pinned
FFmpeg H.264 decoder for Cortex-A57. For an offline build, place the
upstream `ffmpeg-7.1.3.tar.xz` under `external/` first. The script checks
its SHA-256 and requires `xz` and `strings` (binutils). The runtime links
the two archives installed under `external/avc/lib`.

The host AVC test uses native libavcodec and libavutil development headers.

```bash
gcc -std=c11 -Wall -Wextra -Werror -Iinclude -Isrc/runtime \
    tests/test_movie_avc.c src/runtime/movie_avc.c src/common/yuv.c \
    $(pkg-config --cflags --libs libavcodec libavutil) -lm -o /tmp/test_movie_avc
/tmp/test_movie_avc
# Optional reorder and drain test with 45 frames, including 33 B frames.
ffmpeg -f lavfi -i color=red:s=32x32:r=30 -frames:v 45 -c:v libx264 \
    -x264-params bframes=3:b-adapt=0:b-pyramid=normal:scenecut=0:keyint=60:aud=1 \
    -f h264 /tmp/reorder.h264
/tmp/test_movie_avc /tmp/reorder.h264
```

## First setup

```bash
./scripts/bootstrap.sh
source scripts/env.sh
```

`bootstrap.sh` checks the toolchain, writes `.env` from `.env.example`,
builds hacBrewPack and fetches borealis into `external/`, and builds the
runtime and the settings app. Install the shader tools' prerequisites
first: the runtime's upscalers are compiled with Ounce2NX's uam, and
without it they stay off. Then edit `.env`:

| Variable | Meaning |
|---|---|
| `O2N_KEYS` | your keyset (default `~/.switch/prod.keys`) |
| `O2N_VIA` | how `sdftp.py` reaches the SD card: `ftp` (default), `usb` or a card folder |
| `O2N_FTP_HOST`, `O2N_FTP_PORT`, `O2N_FTP_USER`, `O2N_FTP_PASS` | the console's FTP server |
| `O2N_OUTPUT` | a folder for titles and shader packs, outside the checkout |

## Build targets

| Command | Result |
|---|---|
| `make` | `build/o2n-game.nso` (the runtime) and `build/Ounce2NX.nro` (the settings app). The runtime's log names it by its build ID, so titles need building again only when its code changed |
| `make shader-tools` | uam with Ounce2NX's patch, the shader translator and the extractor's Python, under `external/` |
| `make gui` | the desktop app, `build/gui/ounce2nx-gui` |
| `make game PROFILE=games/<folder>` | one game's title, `build/games/<Name>.nsp` (needs its shader pack) |
| `make check-cave` | checks that a profile's cave code (`games/*/asm`) matches its patch files |
| `make check-public` | checks the tree for keys, game files and local paths |
| `make clean` | removes build output |

Downloads, all into `external/`: borealis and hacBrewPack at fixed commits,
Mbed TLS 2.16.12, portable-file-dialogs and the IBM Plex fonts (checked
against their hashes), the uam source, the translator's NuGet packages, and
the Python packages in `tools/shaders/requirements.txt`. Release builds also
fetch FFmpeg, libvpx and astc-encoder. No game data, keys or firmware.

## Release builds

```bash
make
O2N_XLATE_SELF_CONTAINED=1 make shader-tools
scripts/build-ffmpeg.sh
scripts/build-astc.sh
python3 scripts/build-toolkit.py --out dist
scripts/build-appimage.sh
scripts/test-appimage.sh dist/Ounce2NX-x86_64.AppImage
```

`build-toolkit.py` packs the prebuilt tools, `build-appimage.sh` the
AppImage, and `test-appimage.sh` checks it with no tools on the PATH.
`build-appimage.sh` also needs `mksquashfs` and the development files SDL2
needs for X11, Wayland and OpenGL (its header lists them).

The Windows zip is built on Linux (`O2N_TARGET=windows`,
`scripts/build-windows.sh`), the macOS app on a Mac with Apple silicon
(`scripts/build-macapp.sh`). The
[release workflow](../.github/workflows/release.yml) shows every step for all
three.

Build the Linux files on a system as old as Ubuntu 22.04: newer glibc versions are
refused. For your own use on a newer system, add `--allow-libs` to
`build-toolkit.py` and `build-appimage.sh`.

Release builds need a git checkout (a clone, not a downloaded archive):
they are made for the commit checked out. Without a GitHub `origin` remote,
set `O2N_APPIMAGE_REPO=<owner>/<repo>` first (`O2N_APP_REPO` for Windows and
macOS).

## Troubleshooting

| Problem | Fix |
|---|---|
| `Please set DEVKITPRO` | `source scripts/env.sh` |
| deko3d or uam not found | install the devkitPro packages `deko3d` and `uam` |
| `glm/vec2.hpp: No such file or directory` | install the devkitPro package `switch-glm` (a glm installed for the host does not reach the Switch compiler) |
| `make game` says keys are missing | set `O2N_KEYS` to your keyset |
| `hacbrewpack not found` | run `scripts/build-hacbrewpack.sh` |
| The install stays at "checking" | the console lacks signature patches |
| "No game files for this title" | copy the game (`sdftp.py push-game`) |
