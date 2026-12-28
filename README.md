# Ounce2NX

Ounce2NX runs Switch 2 games natively on a Switch 1, from your own game
dumps. Each game gets its own installable NSP.

The game's code runs directly on the Switch 1. Ounce2NX fills in what the
Switch 1 is missing and converts the game's shaders for its GPU.

## Games (work in progress)

- Pokopia
- Mario Tennis Fever
- Fast Fusion
- Donkey Kong Bananza (experimental)
- Mewgenics

To hide experimental games in the desktop app, turn off **Settings** >
**Show experimental games**.

## What you need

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
  3.3, for frame generation in Donkey Kong Bananza and Pokopia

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
   **Copy to console** beside **Settings app**. It puts the **Ounce2NX** app on
   the console.
   By hand: put `Ounce2NX.nro` from [Releases](../../releases) into
   `/switch/ounce2nx/` on the SD card.
4. In **Games**, open your game and follow its steps.
5. For the last step, open **Ounce2NX** in the console's homebrew menu, then
   **System**, **Install a title**. The desktop app installs the title over USB
   or the network. Then start the game from the home screen.

To change a game's settings, open the **Ounce2NX** app in the homebrew menu,
or press + or − on the game's start screen.

### Updating

1. On the console, open **Ounce2NX** in the homebrew menu, then **System**,
   **Update Ounce2NX**. Version 0.1.7.1 and older don't have this yet: copy the
   app once more with the new desktop app (step 3 above).
2. **Update titles** on the same page brings your installed games to the new
   version.
3. When a game says **Rebuild recommended**, build it again in the new desktop
   app and install it.

More in [docs/gui.md](docs/gui.md#updating).

### Other NSP installers

Awoo, DBI and other installers can install the title too. The full title's
`.nsp` is all they need.

- If an older version is installed, remove it with **Delete Software** first.
  Other installers can leave its data behind, and you lose that space. Your
  saves stay. **Install a title** in the **Ounce2NX** app removes the old
  version itself.
- An `Update.nsp` only works on top of the full title it was made from.

More in [docs/gui.md](docs/gui.md#the-nsp-file).

## Building from source

With devkitPro installed:

```bash
./scripts/bootstrap.sh
source scripts/env.sh
make shader-tools
make gui
```

Details in [docs/building.md](docs/building.md). The command line tools are
in [docs/usage.md](docs/usage.md).

## Documentation

- [docs/gui.md](docs/gui.md): the desktop app
- [docs/usage.md](docs/usage.md): the command line tools
- [docs/building.md](docs/building.md): building from source
- [docs/profile.md](docs/profile.md): game profiles
- [docs/patches.md](docs/patches.md): your own patches, for example a cheat overlay's
- [docs/faq.md](docs/faq.md): questions and answers
- [docs/licences.md](docs/licences.md): third-party licences

## Legal

Only use dumps of games you own, on a console you own.

Ounce2NX contains no game files, keys or Nintendo code. Your keys are only used
to pack and update your titles. They stay on your PC, unless you copy them to
your console to update titles there. What you build from your dump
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
- [Mesa](https://gitlab.freedesktop.org/mesa/mesa)'s NAK compiler,
  Ryujinx's decoder tables and yuzu's instruction list: the encoding of
  Maxwell's image atomics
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
