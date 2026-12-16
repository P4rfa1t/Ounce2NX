# Ounce2NX

Ounce2NX runs Switch 2 games natively on a Switch 1, from your own game
dumps. Each game gets its own installable NSP.

The game's code runs directly on the Switch 1. Ounce2NX fills in what the
Switch 1 is missing and converts the game's shaders for its GPU.

## Games (work in progress)

- Pokopia
- Mario Tennis Fever
- Fast Fusion
- Fire Emblem: Fortune's Weave (this fork, experimental)
- Persona 3 Reload (this fork, experimental)
- Donkey Kong Bananza (experimental, needs overclocking)

The desktop app shows experimental games. To hide them, set
**Settings** > **Experimental** to **Hidden**.

## Fork highlights

- **Faster copies.** Hardware self-tests gate the 2D fast paths and
  inline 3D depth copies. Depth copies keep Zcull coherent even when scaling.
- **Fewer GPU waits.** `gpu_target_barrier = smart` skips redundant
  render-target barriers. `O2nNvnWindowPins` pins pool ranges without locks.
- **Local shader preparation.** After translation, `o2n_shbuild.py` runs
  the game's `prepare_shaders.py` automatically for unresolved swaps.
  It generates optimized replacements deterministically from your own dump.
  The repository contains no copyrighted game shader source. Missing
  optional `@<option>` swaps warn and skip unless you use `--strict-swaps`.
- **Settings protection.** This fork mirrors extended options from
  `settings.ini` to `settings.ext.ini`. They survive a save in the official
  or a third-party `Ounce2NX.nro`. Examples include `vibration = half`,
  `low` or `soft`, `upscaling = catrom_sharp`, `texture_size = 256` or `128`,
  and `aa:fxaa_console`. We recommend this fork's bundled
  `/switch/ounce2nx/Ounce2NX.nro`.

## Switch 1 hardware results

Both games were tested on Switch 1 with `v0.1.5` (build `152ac25fb0ddeede`).

### Fire Emblem: Fortune's Weave

You can try running Fire Emblem: Fortune's Weave on the switch 1:https://drive.google.com/drive/folders/13AC3CY-ghNJZP116cYLtf7-5cqfsZRiJ?usp=drive_link

The game ran stably at `960x540` with `audiopool:192`. Free RAM dipped
to about 285 MiB. Smart barriers saved about 15.9 barriers per frame.

All five copy self-tests passed on hardware. Four tested 2D SrcCopy
(`0x25`, `0x38`, `0x01` and `0x05`). The fifth tested inline 3D fullscreen
depth copies and nearest-neighbor blits for `0x34`. Zcull stayed coherent
at `1:1`, `1/2` and `3/4`.

Standalone `0x29` → `0x3f` 2D blits also bypass the copy engine (CE).
Together, the fast paths cut CE copies by about 75%, from 3,318 to 846
per measurement window. They eliminated the depth stalls at `256x256`
(5.85 ms) and when scaling `960x540` to `1280x720` (1.88 ms).

### Persona 3 Reload (update 262144)

You can try running Persona 3 Reload on the switch 1:https://drive.google.com/drive/folders/1vAOB515nKuBkz3m0G-56KiwzHetPwVNN?usp=sharing

Gameplay ran for 4,756+ continuous frames with no crashes or failed pool
mappings using `texpool:640` and `output:720`. Smart barriers saved 38–48
full GPU barriers per frame.

Dynamic resolution ranged from a floor of `864x486` to `1280x720`.
Gameplay stayed near 30 FPS, typically at `992x558` to `1184x666`, reaching
`1280x720` in lighter scenes. The test used `catrom_sharp`, `aa:fxaa_console`
and `vibration = soft` for HD Rumble. The game's `prepare_shaders.py`
generated all 27 Wave 1 and Wave 2 shader swaps locally with no register
spills in the optimized shaders.

## Fire Emblem: Fortune's Weave (this fork)

You can try running Fire Emblem: Fortune's Weave on the switch 1:https://drive.google.com/drive/folders/13AC3CY-ghNJZP116cYLtf7-5cqfsZRiJ?usp=drive_link



The profile in `games/fire-emblem-fortune-s-weave/` targets Update 1.1.1.
Use ExeFS and RomFS from your own dump. The audio pool defaults to
250 MiB. The tested 192 MiB setting saves 58 MiB.

### What it takes

- **Memory.** Demand-paged physical allocations, partial GPU pools,
  4K-to-720p render-target slimming and `texture_size = 256` reduce peak
  memory. Finalized-pool reclaim protects backing data seen in later
  pools. The runtime keeps NPOT textures at full resolution.
- **Shaders.** The v13.2 `shaders.fix.pack` includes image-conversion
  fixes and centered shadow filters. Its Performance option keeps
  directional light, clustered dynamic lights and local probes and skips
  point and spot shadow-map taps in deferred passes. Contact shadows can
  be disabled independently. `gpu_bind_cache = on` reduces repeated GPU binds.
  Recompile existing packs with the updated `o2n-uam` and refresh or remove
  an older `shaders.fix.pack` so it cannot override the rebuilt modules.
- **Resolution and graphics.** The live-resolution hook adjusts the 3D
  scene between 640×360 and 960×540 before upscaling to 720p output.
  Shadow-map and character-shadow atlas sizes can be set separately.
- **Video and language.** The video overlay supplies re-encoded clips from
  the dump. The NSP wrapper fills all supported language slots so the
  game can follow the console language.

### Recommended settings

| Setting | Value |
| --- | --- |
| Render resolution | `render = 960x540` |
| Dynamic resolution | `dynamic = on` |
| Lowest resolution | `dynamic_floor = 640x360` |
| Upscaling | `upscaling = catrom_sharp` |
| Anti-aliasing | `aa:fxaa_console` |
| Audio pool | `audiopool:192` |
| Texture size | `texture_size = 256` |
| Frame rate limit | `fps_limit = 30` |
| Shadow map | `shadow:768` |
| Shadow and lighting | `spcf:perf` (Performance) |
| Character shadows | `env:half` (1024) |
| Contact shadows | `cshadow:off` |
| Diagnostics | `diagnostics = off` for play, `on` for profiling |
| Console clocks | `handheld_clocks = system` in desktop per-game settings when using external clock control. Use `retail` for the stock handheld performance request. Compare timings at matched measured clocks. |

## Persona 3 Reload (this fork)

Use update 262144. The extractor reads Unreal PAK and IoStore archives
using a local key file.

### Recommended settings

| Setting | Value |
| --- | --- |
| Render resolution | `render = 1280x720` |
| Dynamic resolution | `dynamic = on` |
| Lowest resolution | `dynamic_floor = 864x486` |
| Frame rate limit | `fps_limit = 30` |
| Texture pool | `texpool:640` |
| Output | `output:720` |
| HD Rumble | `vibration = soft` |
| Upscaling | `upscaling = catrom_sharp` |
| Anti-aliasing | `aa:fxaa_console` |
| Diagnostics | `diagnostics = off` for play |

## What you need

- A Switch 1 with Atmosphère, signature patches and an NSP installer
- Your own dump of the game: its `exefs` and `romfs` folders, or a `.nup`
  file
- Your console's keys (`prod.keys`)
- A PC with x86-64 Linux or native Windows x64
- A way to copy files to the SD card: an FTP app on the Switch, USB, or a
  card reader
- ffmpeg, if you want to re-encode a game's movies

## Getting started on Linux

1. Download the package for your PC from [Releases](../../releases).
  On Linux, make `Ounce2NX-x86_64.AppImage` executable with
  `chmod +x Ounce2NX-x86_64.AppImage` and run it with
  `./Ounce2NX-x86_64.AppImage`. On Windows, extract
  `Ounce2NX-windows-x86_64.zip` and open `bin\ounce2nx-gui.exe`.

2. In **Setup**, choose your keys file.
3. In **Console**, choose how to reach the SD card and test the connection.
4. In **Games**, open your game and follow its steps: choose the dump,
  build the title, build the shader pack and the movie pack, copy
  everything to the console.
5. On the Switch, install `/switch/ounce2nx/install/<Name>.nsp` with your
  NSP installer. Then start the game from the home screen.

You can change each game's settings in the **Ounce2NX** app in the homebrew
menu.

Both apps detect the system language and support English and Simplified
Chinese. To choose a language yourself, use **Settings** on the desktop or
**System** in the homebrew app, then restart the app.

To copy the files yourself, see
[docs/usage.md](docs/usage.md#copying-by-hand).

## Windows (WSL2)

Use WSL2 with Ubuntu to build the Switch runtime and homebrew app from
source on Windows. You can also run the Linux AppImage there.

- The window needs the OpenGL drivers:
  `sudo apt install libgl1-mesa-dri`
- File dialogs need zenity: `sudo apt install zenity`. Without it, you type
  the path. Windows paths work too.
- Movie re-encoding needs ffmpeg: `sudo apt install ffmpeg`
- WSL2 gets half of your PC's memory. If a shader pack build runs out of
  memory, give WSL2 more in WSL Settings and restart it with
  `wsl --shutdown`.
- Keep your dump in the Linux file system, for example in your home folder.
  Reading from `/mnt/c` is slow.
- USB copying is tested on Linux, not in WSL2.

## Reporting bugs

[Open an issue](https://github.com/P4rfa1t/Ounce2NX/issues) with the game
version, steps to reproduce and `/switch/ounce2nx/games/<game-folder>/logs/last.log`.
For performance reports, set `diagnostics = on` before reproducing the issue.
Include save data if needed to reach a specific scene or reproduce a crash.

请在上方链接提交问题，附上游戏版本、复现步骤和 `last.log`。反馈性能问题时，请先开启
`diagnostics = on` 再复现。如需特定存档才能进入相关场景或复现崩溃，请一并附上。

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
- [docs/faq.md](docs/faq.md): questions and answers
- [docs/licences.md](docs/licences.md): third-party licences

## Legal

Only use dumps of games you own, on a console you own.

Ounce2NX contains no game files, keys or Nintendo code. Your keys stay on
your PC and are only used to pack the title. What you build from your dump
(titles, shader packs, movie packs) contains game data, so don't share it.

Questions about getting games, keys or dumps will be closed.

Ounce2NX is not affiliated with Nintendo. Nintendo Switch is a trademark of
Nintendo. Game names belong to their owners.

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
- [IBM Plex](https://github.com/IBM/plex), [stb](https://github.com/nothings/stb),
  [SDL2](https://libsdl.org),
  [python-build-standalone](https://github.com/astral-sh/python-build-standalone),
  the [AppImage runtime](https://github.com/AppImage/type2-runtime) and the
  .NET runtime

Licence texts: [docs/licences.md](docs/licences.md).

## License

MIT, see [LICENSE](LICENSE).
