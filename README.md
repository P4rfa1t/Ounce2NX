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
- Donkey Kong Bananza (experimental, needs overclocking)

The desktop app shows experimental games. To hide them, set
**Settings** > **Experimental** to **Hidden**.

## Switch 1 hardware results

| Game | Verified progress | Observed frame rate |
|---|---|---|
| Fire Emblem: Fortune's Weave | Battles and the Chapter 4 hub and town | Roughly 10–20+ FPS in dialogue and hub scenes |
| Persona 3 Reload (update 262144, local profile only) | 26,812 continuous frames (about 15 minutes) through April 7 at Gekkoukan High | 26.45 FPS average, 22–29 FPS by scene |

**Fire Emblem.** Selecting `audiopool:192` saved 58 MiB with zero audio
allocation failures. Earlier town and cutscene transitions put physical
memory under pressure. Repacking with CPU LZ4 compression, the rewrite
cache and `gpu_bind_cache` is on hold.

**Persona 3 Reload.** Build `a3a89cf9` ran from the title screen through
the opening H.264 movie, Iwatodai Station, Strip Mall 1F and the dorm to
school. A null read in `Scene_AddLight` stopped the run at frame 26,812.
The 50 timing windows through frame 26,489 averaged 31.35 ms of GPU
busy time per frame. At 960×540 → 1920×1080, SMAA 1x Fast with 5-Tap
Catmull-Rom + Sharp took 2.185 ms per measured frame and used 5.86 MiB
of intermediate memory, compared with 25.38 MiB for the EASU path.

- The warm rewrite scan took 53 ms, down from 783 ms (14.8× faster).
- CPU LZ4 compression saved 316 MiB net, peaking at 335 MiB. All 6,796
  fault restores succeeded.
- `gpu_bind_cache` appeared to reduce bindings by about 56.65%. The
  follow-up adds exact slot counts to check this estimate.

Build `72daf1041eb911ba` passed local checks and awaits a hardware run.
It adds emergency reclaim, longer cooldowns for incompressible chunks,
live slab compaction, near-null crash diagnostics, point and spot shadow
tuning and a single-pass hook catalog. See the [handoff](handoff.md)
for the retest plan. The Persona profile remains outside the public tree.

The extractor handles Unreal PAK and IoStore archives using a local key
file. Rebuild older shader output for the TXQ `.b` depth query and Ampere
triangle-input geometry shader fixes.

The v0.1.4.1 runtime streams compressed NSO segments through 64 KiB of
input scratch. Large modules can exceed the 48 MiB launcher heap if the
decoded arena fits in memory. The loader places executable stubs within
branch range of each module's code and rejects layouts it cannot reach.

## Fire Emblem: Fortune's Weave (this fork)

You can try running Fire Emblem: Fortune's Weave on the switch 1:https://drive.google.com/drive/folders/13AC3CY-ghNJZP116cYLtf7-5cqfsZRiJ?usp=drive_link

Algorithm : MD5

Hash      : 56909BB289AB5237A21241470E3A0293

The profile in `games/fire-emblem-fortune-s-weave/` targets Update 1.1.1.
The latest Switch 1 lighting test used the post-`v0.1.4` runtime and a
recompiled shader pack. Newly packaged titles use the runtime version
(`0.1.4.1`). Use ExeFS and RomFS from your own dump.

For lighter processing, try FXAA 3.11 Console and either 5-Tap Catmull-Rom
or FSR 1 (EASU-only). The latter skips sharpening. The audio pool defaults
to 250 MiB. Try 192, 160 or 128 MiB if memory runs low and check audio
during scene transitions.

### Earlier hardware tests (through 2026-12-12)

- Earlier Switch 1 tests verified boot without a display flash, gameplay,
  dialogue, battles, the world map, console-language inheritance, and live
  dynamic resolution.
- At 960×540, v11 measured 22.6 ms average and 31.8 ms peak for a hot
  deferred lighting pass. The contact-shadow pass averaged 2.8 ms and peaked
  at 4.4 ms. v11 exhausted memory at frame 8,571 on a 3,032 KiB allocation.
- The v14 runtime, the 256 px trimmed RomFS image and the v13.2 shader
  fix pack were deployed to Switch 1. The shader fix eliminated black
  shadow-acne blotches at a 512 px shadow map size in hardware testing.
- The corrected `o2n-uam` signed multiply and runtime support for
  attachmentless fragment `imageStore` fixed indoor SSAO and dungeon
  lighting in Switch 1 testing, including Obelisk Sanctuary. The runtime
  writes back graphics image stores before dependent work and checks array
  layers, primitive IDs and signed vertex remainders at boot.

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
| Upscaling | `upscaling = sharp` (bilinear + sharpening) |
| Texture size | `texture_size = 256` |
| Frame rate limit | `fps_limit = 30` |
| Shadow map | `shadow:768` |
| Shadow and lighting | `spcf:perf` (Performance) |
| Character shadows | `env:half` (1024) |
| Contact shadows | `cshadow:off` |
| Diagnostics | `diagnostics = on` for hardware verification, `off` for normal play |
| Console clocks | `handheld_clocks = system` in desktop per-game settings when using external clock control. Use `retail` for the stock handheld performance request. Compare timings at matched measured clocks. |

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
  the path. A Windows path like `D:\switch\prod.keys` works too.
- Movie re-encoding needs ffmpeg: `sudo apt install ffmpeg`
- WSL2 gets half of your PC's memory. If a shader pack build runs out of
  memory, give WSL2 more in WSL Settings and restart it with
  `wsl --shutdown`.
- Keep your dump in the Linux file system, for example in your home folder.
  Reading from `/mnt/c` is slow.
- USB copying is tested on Linux, not in WSL2.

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
