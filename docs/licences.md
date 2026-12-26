# Licences

Ounce2NX is MIT ([LICENSE](../LICENSE)). Its builds contain parts made by
others, under their own licences.

## Where the texts are

Every build carries the licence texts of what it contains, with a
`README.txt` index (made by `scripts/collect-licenses.py`):

| Build | Licence texts |
|---|---|
| The settings app (`Ounce2NX.nro`) | `romfs:/licenses/` inside the NRO |
| The desktop app | `resources/licenses/` beside the program |
| The prebuilt tools | `build/licenses/` in the toolkit zip |
| The AppImage | `usr/bin/resources/licenses/` inside it |
| The Windows zip | `Ounce2NX/resources/licenses/` |
| The macOS app | `Contents/Resources/resources/licenses/` inside it |

Texts that no fetched source carries as a file of its own are in
[`third_party/licenses/`](../third_party/licenses/README.md).

## What the builds contain

- The runtime: libnx (ISC), newlib (BSD-style), deko3d (zlib), libgcc (GCC
  Runtime Library Exception), libvpx (BSD-3-Clause), the FSR 1 shaders (MIT),
  nxnative's decoder protocol (MIT), stb_truetype (MIT or public domain) and
  limitlessNX, the frame generation
  library (MIT). The network it needs is Lossless Scaling's and in no build:
  each player makes the file from their own `Lossless.dll`.
- The settings app: libnx, newlib, deko3d, libstdc++ and borealis
  (Apache-2.0) with the libraries it carries (nanovg, yoga, {fmt}, tweeny,
  TinyXML-2, GLM, stb and others).
- The desktop app: borealis, portable-file-dialogs (WTFPL), IBM Plex
  (OFL-1.1) and stb (MIT or public domain).
- The tools: hacBrewPack (GPL-2.0) with Mbed TLS 2.16.12, npdmtool and
  nacptool (ISC), uam (zlib) with Mesa code (MIT) and mimalloc (MIT), the shader
  translator (Ryujinx's library and nxnative's additions, MIT) with the .NET
  runtime (MIT), FFmpeg (LGPL-2.1-or-later) with libvpx, and the picture
  converter with Arm's astc-encoder (Apache-2.0). On Windows and macOS also
  libusb (LGPL-2.1).
- The Windows zip and the macOS app add SDL2 (zlib) and Python 3.12 (PSF-2.0)
  with its libraries, lz4 and backports.zstd. The Windows zip also has
  MinGW-w64's runtime.
- The AppImage adds SDL2 (zlib), Python 3.12 (PSF-2.0) with its libraries,
  lz4, backports.zstd, and the AppImage runtime (MIT) with libfuse
  (LGPL-2.1). The Windows bundle includes its own Python with lz4 and
  backports.zstd and carries the corresponding notices.

## Source that goes with them

- Each toolkit includes the verified `build/runtime-source/ffmpeg-7.1.3.tar.xz` used by
  the Switch runtime. The same archive is a separate release asset. For a
  runtime distribution include the matching runtime source and build scripts.
  The runtime links FFmpeg statically. To relink with a modified library,
  build it with the flags and allocator symbol changes in
  `scripts/build-avc.sh`, replace the two archives under `external/avc/lib`,
  then run `make -C app FRONT=game`. Use the source and build scripts from
  the same release; rebuilding also requires the Switch build dependencies.
- hacBrewPack (GPL-2.0): `hacbrewpack-source-<commit>.zip` in each release
  and in each app, with the Mbed TLS archive and the build script.
- FFmpeg (LGPL-2.1-or-later): `ffmpeg-source-<version>.zip`, and libusb
  (LGPL-2.1): `libusb-source-<version>.zip`, each with its build script, in
  each release and in the apps that carry them.
- libfuse (LGPL-2.1): its source and the AppImage runtime's are in the
  AppImage, under `usr/share/ounce2nx/source/`.
- Ounce2NX itself: this repository; each app carries it as `source.zip`.

## Choices made

- borealis's notification manager is GPL-3.0. Neither app builds it: they
  use their own (`src/borealis_notify/`, MIT).
- hacBrewPack is GPL-2.0, which the Apache-2.0 Mbed TLS in its checkout
  cannot be combined with. It is built against Mbed TLS 2.16.12 instead,
  used under the GPL-2.0-or-later.
- The apps' Python has no `dbm`, `tkinter` or IDLE.
