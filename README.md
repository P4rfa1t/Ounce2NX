# Ounce2NX

Ounce2NX runs AArch64 code from your own Switch 2 game dumps natively on a
Switch 1. The PC tools convert shaders offline, re-encode video as needed
and build a separate installable NSP wrapper for each game.

This checkout documents fork tag `v0.1.7-r1`, based on upstream
`v0.1.7`. The tag integrates upstream `v0.1.7` (including `limitlessNX`
frame generation and the updated desktop/settings layout) while keeping
the fork's NVN replay and synchronization optimizations, adaptive memory
packing, raw SD swap spill, shader code give-back guard, and Fire Emblem
and Persona 3 Reload shader updates. See the
[changelog](CHANGELOG.md#017-r1) and
[release verification](handoff.md#december-25-v017-r1-release). The
desktop app and Switch Settings support English and Simplified Chinese.

Ounce2NX 可在 Switch 1 上原生运行你自行转储的 Switch 2 游戏的 AArch64 代码。
电脑端可离线转换着色器、按需转码视频，并为每款游戏生成独立的 NSP 安装包。
当前文档对应基于上游 `v0.1.7` 的分支标签 `v0.1.7-r1`。实机数据请参照下方所列测试版本。
电脑端和 Switch 设置应用均完整支持简体中文和英文。

- Pokopia
- Mario Tennis Fever
- Fast Fusion
- Donkey Kong Bananza (experimental)
- Mewgenics

To hide experimental games in the desktop app, turn off **Settings** >
**Show experimental games**.

For DLC from your own dump, see the [desktop guide](docs/gui.md). Rebuild wrappers when upgrading to this runtime.

- A Switch 1 on firmware 23.5.0 or newer, with Atmosphère and signature
  patches
- Your own dump of the game: its `exefs` and `romfs` folders, or a `.nup`
  file
- Optional: your own dumps of the game's DLC
- Your console's keys (`prod.keys`)
- A PC with Linux or Windows 10/11, or a Mac with Apple silicon
- An FTP app on the Switch or a card reader, to copy the Ounce2NX app to the
  console the first time
- Optional: a USB cable, for installs and copies
- Optional: `Lossless.dll` from your own copy of Lossless Scaling 3.2.2 or
  3.3, for opt-in frame generation in Donkey Kong Bananza, Persona 3 Reload,
  Fire Emblem: Fortune's Weave, PRAGMATA, and Splatoon Raiders

## Getting started

1. Download the desktop app from [Releases](../../releases) and start it:

   | System | File |
   |---|---|
   | Linux | `Ounce2NX-x86_64.AppImage` |
   | Windows 10 and 11 | `Ounce2NX-windows-x86_64.zip` |
   | macOS 12 or newer, Apple silicon (beta) | `Ounce2NX-macos-arm64-beta.zip` |

   Windows and macOS warn before the first start:
   [what to click](docs/gui.md#start-the-app).
2. In **Setup**, choose your console keys.
3. In **Console**, choose how to reach the console and test it. Then press
   **Copy** beside **Settings app**. It puts the **Ounce2NX** app on the console.
   By hand: put `Ounce2NX.nro` from [Releases](../../releases) into
   `/switch/ounce2nx/` on the SD card.
4. In **Games**, open your game and follow its steps.
5. For the last step, open **Ounce2NX** in the console's homebrew menu, then
   **System**, **Install a title**. The desktop app installs the title over USB
   or the network. Then start the game from the home screen.

To change a game's settings, open the **Ounce2NX** app in the homebrew menu,
or press + or − on the game's start screen.

### Other NSP installers

Awoo, DBI and other installers can install the title too. The full title's
`.nsp` is all they need.

- If an older version is installed, remove it with **Delete Software** first.
  Other installers can leave its data behind, and you lose that space. Your
  saves stay. **Install a title** in the **Ounce2NX** app removes the old
  version itself.
- An `Update.nsp` only works on top of the full title it was made from.

More in [docs/gui.md](docs/gui.md#the-nsp-file).

## Reporting bugs / 反馈问题

[Open an issue](https://github.com/P4rfa1t/Ounce2NX/issues) with the game
version and steps to reproduce. Always attach
`/switch/ounce2nx/games/<game-folder>/logs/last.log` from the affected run.
For performance reports, set `diagnostics = on` before reproducing the issue.
Attach save data if needed to reach a specific scene or reproduce a crash.

请在 [Issues](https://github.com/P4rfa1t/Ounce2NX/issues) 中注明游戏版本和复现步骤，
并务必附上本次运行的 `/switch/ounce2nx/games/<game-folder>/logs/last.log`。
反馈性能问题时，请先设置 `diagnostics = on` 再复现。如需特定存档才能进入相关场景
或复现崩溃，请一并附上存档。

## Building from source

For the Switch runtime and Linux desktop builds, use Linux or WSL2 Ubuntu
with devkitPro installed.

```bash
./scripts/bootstrap.sh
source scripts/env.sh
make shader-tools
make gui
```

For native Windows desktop and host-tool builds, use MSYS2 UCRT64.
See [docs/building.md](docs/building.md) for both build environments and
[docs/usage.md](docs/usage.md) for the command line tools.

## Documentation

- [docs/gui.md](docs/gui.md): the desktop app
- [docs/usage.md](docs/usage.md): the command line tools
- [docs/building.md](docs/building.md): building from source
- [docs/profile.md](docs/profile.md): game profiles
- [docs/engine-switches.md](docs/engine-switches.md): SD writes and memory packing
- [docs/romfs-format.md](docs/romfs-format.md): RomFS images and overlays
- [docs/faq.md](docs/faq.md): questions and answers
- [docs/licences.md](docs/licences.md): third-party licences

## Legal

Only use dumps of games you own, on a console you own.

Ounce2NX contains no game files, keys or Nintendo code. Your keys stay on
your PC and are only used to pack the title. What you build from your dump
(titles, shader packs, movie packs) contains game data, so don't share it.
The same goes for the frame generation file made from your `Lossless.dll`:
Ounce2NX contains nothing from Lossless Scaling.

Questions about getting games, keys or dumps will be closed.

Ounce2NX is not affiliated with Nintendo or Lossless Scaling. Nintendo
Switch is a trademark of Nintendo. Game names belong to their owners.

## Credits

- [devkitPro](https://devkitpro.org/), [libnx](https://github.com/switchbrew/libnx),
  deko3d and uam: toolchain, system library and graphics
- [nxnative](https://github.com/seedds/nxnative): the video decoder
  protocol, the Switch 2 shader decoder, the shader extractor's design and
  the CRA archive reader
- Ryujinx's shader library: shader translation
- [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere): kernel
  reference
- [nx-hbloader](https://github.com/switchbrew/nx-hbloader): how game code is
  loaded
- [libvpx](https://chromium.googlesource.com/webm/libvpx): movie decoding
- [AMD FidelityFX Super Resolution 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR):
  upscaling
- Timothy Lottes' FXAA 3.11: the anti-aliasing algorithm
- [borealis](https://github.com/xfangfang/borealis): the settings app and
  desktop app UI
- [hacBrewPack](https://github.com/gayhearts/hacBrewPack) and
  [Mbed TLS](https://github.com/Mbed-TLS/mbedtls): NSP packing
- [FFmpeg](https://ffmpeg.org) and
  [astc-encoder](https://github.com/ARM-software/astc-encoder): movie and
  picture conversion
- [libusb](https://libusb.info) and
  [mimalloc](https://github.com/microsoft/mimalloc): USB installs and faster
  shader builds
- [IBM Plex](https://github.com/IBM/plex), [stb](https://github.com/nothings/stb),
  [SDL2](https://libsdl.org),
  [python-build-standalone](https://github.com/astral-sh/python-build-standalone),
  the [AppImage runtime](https://github.com/AppImage/type2-runtime) and the
  .NET runtime

Licence texts: [docs/licences.md](docs/licences.md).

## License

MIT, see [LICENSE](LICENSE).
