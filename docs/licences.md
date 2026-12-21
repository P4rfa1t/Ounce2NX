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

Texts that no fetched source carries as a file of its own are in
[`third_party/licenses/`](../third_party/licenses/README.md).

## What the builds contain

- The runtime: libnx (ISC), newlib (BSD-style), deko3d (zlib), libgcc (GCC
  Runtime Library Exception), LZ4 (BSD-2-Clause), libvpx 1.17.0
  (BSD-3-Clause, with Google's patent grant), FFmpeg 7.1.3's H.264 decoder
  and libavutil (LGPL-2.1-or-later), the FSR 1 shaders (MIT)
  and nxnative's decoder protocol (MIT).
- The settings app: libnx, newlib, deko3d, libstdc++ and borealis
  (Apache-2.0) with the libraries it carries (nanovg, yoga, {fmt}, tweeny,
  TinyXML-2, GLM, stb and others).
- The desktop app: borealis, portable-file-dialogs (WTFPL), IBM Plex
  (OFL-1.1) and stb (MIT or public domain).
- The tools: hacBrewPack (GPL-2.0) with Mbed TLS 2.16.12, npdmtool and
  nacptool (ISC), uam (zlib) with Mesa code (MIT), and the shader translator
  (Ryujinx's library and nxnative's additions, MIT) with the .NET runtime
  (MIT).
- The AppImage adds SDL2 (zlib), Python 3.12 (PSF-2.0) with its libraries,
  lz4, backports.zstd, and the AppImage runtime (MIT) with libfuse
  (LGPL-2.1). The Windows bundle includes its own Python with lz4 and
  backports.zstd and carries the corresponding notices.

## Source that goes with them

- For a runtime distribution include the matching runtime source, build
  scripts and `external/ffmpeg-7.1.3.tar.xz`. The runtime links FFmpeg
  statically. To relink with a modified library, build it with the flags
  and allocator symbol changes in `scripts/build-avc.sh`, replace the two
  archives under `external/avc/lib`, then run `make -C app FRONT=game`.
- hacBrewPack (GPL-2.0): `hacbrewpack-source-<commit>.zip` in each release
  and in the AppImage, with the Mbed TLS archive and the build script.
- libfuse (LGPL-2.1): its source and the AppImage runtime's are in the
  AppImage, under `usr/share/ounce2nx/source/`.
- Ounce2NX itself: this repository; the AppImage carries it as `source.zip`.

## Choices made

- borealis's notification manager is GPL-3.0. Neither app builds it: they
  use their own (`src/borealis_notify/`, MIT).
- hacBrewPack is GPL-2.0, which the Apache-2.0 Mbed TLS in its checkout
  cannot be combined with. It is built against Mbed TLS 2.16.12 instead,
  used under the GPL-2.0-or-later.
- The AppImage's Python has no `dbm`, `tkinter` or IDLE.

The GPL-2.0 ZBIC decoder ships as the standalone `o2n-zbic` host executable
in the toolkit, Windows bundle and AppImage. Its complete build sources are
in the toolkit under `build/zbic-source/`. Python invokes it over pipes,
and the Switch runtime has no dependency on it.
[Decoder provenance](../third_party/zbic/PROVENANCE.md)
