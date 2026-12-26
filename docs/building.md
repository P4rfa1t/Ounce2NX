# Building

## Linux and WSL2 prerequisites

- Linux x86-64 or WSL2 Ubuntu.
- [devkitPro](https://devkitpro.org/) at `/opt/devkitpro` with devkitA64,
  libnx, deko3d, uam, switch-glm, switch-lz4 and switch-tools.
- `make`, `git`, `patch`, `curl`, `sha256sum`, `python3` (with `venv`), a C
  and C++ compiler, `cmake` and `ninja`.
- For the shader tools: `meson`, `bison`, `flex`, Python's `mako` module and
  the .NET 10 SDK.
- For the desktop app: a C++17 compiler and SDL2 with its development files.
- For `make game`: your own console's keyset.

The first game build runs `bash scripts/build-avc.sh` to build a pinned
FFmpeg H.264 decoder for Cortex-A57. For an offline build, place the
upstream `ffmpeg-7.1.3.tar.xz` under `external/` first. The script checks
its SHA-256. Keep the separate archives in `external/avc` to avoid linking
the system FFmpeg configuration.

The host AVC test uses native libavcodec and libavutil development headers.

```bash
gcc -std=c11 -Wall -Wextra -Werror -Iinclude -Isrc/runtime \
    tests/test_movie_avc.c src/runtime/movie_avc.c src/common/yuv.c \
    $(pkg-config --cflags --libs libavcodec libavutil) -lm -o /tmp/test_movie_avc
/tmp/test_movie_avc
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
| `make check-i18n` | checks translation keys, format placeholders and UI string lookups |
| `make check-public` | checks the tree for keys, game files and local paths |
| `make clean` | removes build output |

Downloads, all into `external/`: borealis and hacBrewPack at fixed commits,
Mbed TLS 2.16.12, portable-file-dialogs and the IBM Plex fonts (checked
against their hashes), the uam source, the translator's NuGet packages, and
the Python packages in `tools/shaders/requirements.txt`. Release builds also
fetch FFmpeg, libvpx and astc-encoder. No game data, keys or firmware.

## Selective fragment precision experiments

Run a batch of translator jobs into separate scratch directories to compare
default GLSL with the optional fragment arithmetic relaxation. Use the
same job list, host settings and patched `o2n-uam` for both variants.

```sh
o2n_xlate glsl jobs.json strict
o2n_xlate glsl jobs.json relaxed --relax-frag-precise
```

`worker --relax-frag-precise` selects the same mode for worker sessions.
The flag relaxes eligible FP32 add and multiply temporaries in fragment
color and float-image output paths while preserving dependencies used for
depth, integer operations, addresses and control flow. Use separate shader
work directories for experiments so cached default modules stay reusable.

## Windows (MSYS2 UCRT64)

Open an MSYS2 UCRT64 shell and install the host build tools. Install the
Windows .NET 10 SDK and make sure `dotnet` is on the shell's PATH.

```bash
pacman -S --needed git make curl tar patch bison flex \
  mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,meson,pkgconf,SDL2,python,python-mako,python-pip}
```

From the checkout root, build the GUI, desktop Settings test app and host
tools. The GUI normally uses system SDL2 when available. Use the bundled
SDL2 build for the portable ZIP.

```bash
source scripts/env.sh
O2N_GUI_SYSTEM_SDL2=OFF ./scripts/build-gui.sh
./scripts/build-settings.sh desktop
./scripts/build-switch-tools.sh
./scripts/build-mtp.sh
./scripts/build-hacbrewpack.sh
./scripts/build-ffmpeg.sh
./scripts/build-astc.sh
./scripts/build-libusb.sh
make zbic
O2N_XLATE_SELF_CONTAINED=1 ./scripts/build-shader-tools.sh
```

Run `build/gui/ounce2nx-gui.exe` or `build/settings-desktop/Ounce2NX.exe`.
The host tools build Windows versions of `npdmtool`, `nacptool`,
hacBrewPack, uam and the shader translator. The Windows toolkit also
includes `external/bin/o2n-mtp.exe` for USB transfers, the ZBIC decoder,
FFmpeg and ffprobe, the ASTC encoder and libusb. The FFmpeg and libusb
source archives are written beside the toolkit with SHA-256 checksums.

For release packaging, place `o2n-game.nso` and `Ounce2NX.nro` from the
same revision in `build/`. Build them with devkitPro on Linux or WSL2, or
use the workflow's `switch` artifact. Also put its verified runtime decoder
source archive at `external/ffmpeg-7.1.3.tar.xz`; packaging checks its SHA-256.
Package from a Git checkout. The
portable ZIP embeds the source at `HEAD` and uses the GitHub `origin` to
identify it. Set `O2N_WINDOWS_REPO=<owner>/<repo>` to specify the source
repository explicitly.

```bash
python3 -I scripts/build-toolkit.py --out dist
python3 -I scripts/build-windows-bundle.py --toolkit dist --out out
python3 -I scripts/test-windows-bundle.py out/Ounce2NX-windows-x86_64.zip
```

The smoke test installs the bundled payload in a temporary directory
with only System32 on PATH and checks the Python environment and tools.

## Release builds

For the Linux toolkit and AppImage:

```bash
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

For local release assembly, put any additional `*-Patch.zip` archives in
`parts/patches/` before running `scripts/release-files.py parts dist`.
They are copied into `dist` and included in `SHA256SUMS`.

The **Check release assets** workflow accepts an existing release tag. It
checks the full asset set and prepares a candidate checksum file if the
published list differs. Verify any change against trusted originals before
replacing checksums. The workflow cannot modify a release.

When adding assets to a draft release, download all its existing assets into
an empty directory, add the new files there, then run
`python3 -I scripts/release-files.py --update-sums DIR`. Check the
resulting `SHA256SUMS` with `python3 -I scripts/release-files.py --check-sums DIR`, then upload the new
assets and replace the release's `SHA256SUMS` with this file. Repeat whenever
assets change; coordinate uploads so no other assets change during the update.
A published release needs the same process; earlier downloaded checksums will
not cover files added later.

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
