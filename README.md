# Ounce2NX

Ounce2NX runs AArch64 code from your own Switch 2 game dumps natively on a
Switch 1. The PC tools convert shaders offline, re-encode video as needed
and build a separate installable NSP wrapper for each game.

This fork integrates upstream `v0.1.8` in `v0.1.8-r1`. See the
[changelog](CHANGELOG.md) for release notes and the
[handoff](handoff.md) for hardware verification. The desktop app and
Switch Settings support English and Simplified Chinese.

Ounce2NX 可在 Switch 1 上原生运行你自行转储的 Switch 2 游戏的 AArch64 代码。
电脑端可离线转换着色器、按需转码视频，并为每款游戏生成独立的 NSP 安装包。
本分支在 `v0.1.8-r1` 中合并了上游 `v0.1.8`。请对照更新记录和交接文档查看各项实机验证结果。
电脑端和 Switch 设置应用均完整支持简体中文和英文。

[Quick start / 快速上手](#getting-started-windows-linux--switch) ·
[Releases / 下载](https://github.com/P4rfa1t/Ounce2NX/releases) ·
[Issues / 反馈问题](https://github.com/P4rfa1t/Ounce2NX/issues)

## Games

For DLC from your own dump, see the [desktop guide](docs/gui.md). Rebuild wrappers when upgrading to this runtime.

| Profile group | Games |
| --- | --- |
| **Upstream profiles** | Pokopia 3.0.0, Mario Tennis Fever, Fast Fusion, Donkey Kong Bananza (experimental, needs overclocking), Mewgenics |
| **This fork (hardware-tested)** | [Fire Emblem: Fortune's Weave](#fire-emblem-fortunes-weave-update-111) (Update 1.1.1), [Persona 3 Reload](#persona-3-reload-update-262144) (Update 262144) |
| **This fork (early / experimental profiles)** | Orbitals, PRAGMATA, Resident Evil 7 biohazard Gold Edition, The Adventures of Elliot: The Millennium Tales |

The desktop app shows experimental profiles by default. To hide them, choose
**Settings > Experimental > Hidden**.

实机测试结果仅适用于下列版本和测试场景。早期实验配置仍在开发中，可在电脑端的设置中隐藏。

## Fork highlights

- **Faster GPU copies.** Boot self-tests enable 2D SrcCopy for `0x25`,
  `0x38`, `0x01` and `0x05` and gate inline 3D fullscreen depth copies
  and nearest-neighbor blits for `0x34` (`ZF32`). Zcull stays coherent at
  `1:1`, `1/2` and `3/4`. Eligible standalone `0x29` → `0x3f` 2D blits
  bypass the copy engine (CE).
- **Fewer GPU waits.** `gpu_target_barrier = smart` skips redundant
  render-target barriers. `O2nNvnWindowPins` pins pool ranges without
  locks to avoid contention during lookups. Maxwell shader write detection
  avoids unnecessary image barriers. Eligible 2D copies share an exit
  barrier, and queue waits can reuse an earlier acquire of the same
  producer publication.
- **Less CPU replay work.** The service defers target binds and reuses
  unchanged vertex buffer, program and descriptor state. Mapping lookups
  cache recent ranges, and the rewritten CAS and tick stubs are shorter.
- **Local shader preparation.** After translation, `o2n_shbuild.py`
  automatically runs the game's `prepare_shaders.py` with
  `--out <work_dir>/custom_shaders` for unresolved swaps. It generates
  replacements deterministically from your dump. Git contains no copyrighted
  game shader source. Missing optional `@<option>` swaps produce a warning
  and are skipped unless you pass `--strict-swaps`. Missing unconditional
  swaps always fail the build.
- **Settings protection.** The fork mirrors extended options from
  `settings.ini` to `settings.ext.ini` so they survive a save with an
  official or third-party `Ounce2NX.nro`. These include `vibration = half`,
  `low` or `soft`, `upscaling = catrom_sharp`, `texture_size = 256` or
  `128`, and `aa:fxaa_console`.
- **Image quality and HD Rumble.** Choose 5-Tap Catmull-Rom or its Sharp
  variant (`catrom_sharp`), FSR 1 (EASU-only), FXAA 3.11 Console
  (`aa:fxaa_console`), SMAA 1x or SMAA 1x Fast. Fitted Soft HD Rumble uses
  `vibration = soft`.
- **Frame generation (`limitlessNX` / LSFG3).** Opt-in frame generation
  is available for Pokopia, Donkey Kong Bananza, Fire Emblem: Fortune's
  Weave, Persona 3 Reload, PRAGMATA and The Adventures of Elliot. Supply your
  own `Lossless.dll` (Lossless Scaling 3.2.2 or 3.3) in the desktop app to generate
  `limitlessnx-network.pack` locally, then switch between **Quality**
  and **Performance** in Switch Settings. Choose 60, 45, 30 or Auto for
  the output FPS target.
- **Sleep/wake and mixed-pool safety.** Scoped graphics timeouts clear
  their soft latch when the service completes cleanly on wake from Sleep
  Mode (fixing false-positive `0xea01` force closes). `shader_code_giveback`
  automatically protects large mixed CPU/GPU-cached pools from
  destructive zeroing.
- **Memory savings.** The runtime allocates physical backing on demand
  and uses LZ4 compression on the CPU to reclaim RAM. The desktop app
  can trim BNTX texture mip levels offline. Optional SD swap supports
  sequential logging, raw 64 KiB spill under low-memory pressure,
  demand-read merging and read-ahead. Fire Emblem and Persona 3 Reload
  enable adaptive packing and cold GPU backing reclaim.
  See [SD writes and memory packing](docs/engine-switches.md).

## Switch 1 hardware results

The Switch 1 results reported for [v0.1.5-r2](CHANGELOG.md#015-r2)
were measured with runtime `v0.1.5` (build `152ac25fb0ddeede`). Results depend on
the scene and clock speeds.

| Game | Observed gameplay | Redundant barriers skipped per frame |
| --- | --- | --- |
| Fire Emblem: Fortune's Weave | Stable at `960x540` with `audiopool:192`. Minimum free RAM was about 285 MiB. | 15.9 on average |
| Persona 3 Reload | Near 30 FPS over 4,756+ continuous frames with `texpool:640` and `output:720`. No crashes or failed pool mappings. | 38–48 |

- **Fire Emblem** passed all five copy self-tests. CE copies fell from
  3,318 to 846 per measurement window (about 75% fewer). The fast paths
  eliminated the measured depth stalls at `256x256` (5.85 ms) and when
  scaling `960x540` to `1280x720` (1.88 ms).
- **Persona 3 Reload** typically rendered at `992x558` to `1184x666`,
  reaching `1280x720` in lighter scenes. The configured floor was
  `864x486`. The test used `catrom_sharp`, `aa:fxaa_console` and
  `vibration = soft`.

以下为推荐配置，部分选项与默认值不同。日常游玩建议关闭诊断，测试性能时再开启。

## Fire Emblem: Fortune's Weave (Update 1.1.1)

You can try running Fire Emblem: Fortune's Weave on the switch 1: https://drive.google.com/drive/folders/13AC3CY-ghNJZP116cYLtf7-5cqfsZRiJ?usp=drive_link

Use [the Fire Emblem profile](games/fire-emblem-fortune-s-weave/) with
ExeFS and RomFS from your own Update 1.1.1 dump. Build the video overlay
for re-encoded clips. The wrapper lets the game follow the console language.

- **Memory.** The 192 MiB audio pool saves 58 MiB over the 250 MiB default.
  Partial GPU pools and smaller render targets reduce peak memory. The
  runtime keeps non-power-of-two textures at full resolution.
- **Shaders.** Rebuild with the fork's patched `o2n-uam` and let
  `prepare_shaders.py` generate the replacements locally. When replacing
  `shaders.pack`, update or remove any stale `shaders.fix.pack` on the SD
  card. The runtime checks the fix pack first. `ibl:full` and `ibl:fast`
  select optimized Queue 2 IBL compute shaders. `spcf:ultra` also covers
  deferred and forward lighting and Queue 2 work, while `ao:off` uses a
  stub for the disabled pass.

### Recommended settings

| Setting | Recommendation | Alternative |
| --- | --- | --- |
| Render and frame rate | `render = 960x540`, `fps_limit = 30` | |
| Frame generation (recommended) | `frame_generation = performance`, target `60 fps` (requires your own `limitlessnx-network.pack`) | `frame_generation = off` |
| Dynamic resolution | `dynamic = off` | `dynamic = on` with `dynamic_floor = 640x360` |
| Upscaling and AA | `upscaling = catrom_sharp`, `aa:fxaa_console` | |
| Textures and audio | `texture_size = 256`, `audiopool:192` | |
| Shadow map | `shadow:256` | `shadow:768` |
| Shadows and lighting | `spcf:ultra` (experimental) | `spcf:perf2` |
| Character shadows | `env:quarter` (512) | `env:half` (1024) |
| G-buffer and environment lighting | `gbuf:fast`, `ibl:fast` | |
| Ambient occlusion, temporal filter and contact shadows | `ao:off`, `temporal:off`, `cshadow:off` | |
| Diagnostics | `diagnostics = off` for play | `diagnostics = on` for profiling |
| Handheld clocks (desktop per-game settings) | `handheld_clocks = system` with external clock control | `handheld_clocks = retail` for stock handheld clocks |

## Persona 3 Reload (Update 262144)

You can try running Persona 3 Reload on the switch 1: https://drive.google.com/drive/folders/1vAOB515nKuBkz3m0G-56KiwzHetPwVNN?usp=sharing

Use [the Persona 3 Reload profile](games/persona-3-reload/) with Update
262144. Extract the Unreal PAK and IoStore archives using a local key file.
Keep it outside the repository. After translation, `prepare_shaders.py`
generates the configured replacements locally. `sfilter:fast` shares
projected shadow samples and weights with the transmission filter.
`reflect:lite`, `gbuffer:fast` and `contact:off` cover additional hotspots.
The optional `dshadow:64` cap applies to Update 262144.

### Recommended settings

| Setting | Recommendation |
| --- | --- |
| Render, output and frame rate | `render = 1280x720`, `output:720`, `fps_limit = 30` |
| Frame generation (recommended) | `frame_generation = quality` (with `fps_limit = 30`), target `60 fps` (requires your own `limitlessnx-network.pack`) |
| Dynamic resolution | `dynamic = on`, `dynamic_floor = 864x486` |
| Texture pool | `texpool:640` or `texpool:600` for extra RAM headroom |
| Shadows and reflections | `shadow:1024`, `sfilter:fast`, `reflect:lite`, `contact:off` |
| G-buffer and post-processing | `gbuffer:fast`, `post:fast` |
| Translucency and ambient occlusion | `trans:fast`, `ao:fast` |
| HD Rumble | `vibration = soft` |
| Upscaling and AA | `upscaling = catrom_sharp`, `aa:fxaa_console` |
| Diagnostics | `diagnostics = off` for play |

## Getting started (Windows, Linux & Switch)

You need a Switch 1 on firmware 23.5.0 or newer with Atmosphère, signature
patches,
your console's `prod.keys`, and your own game dump (`exefs` and `romfs`
folders or a `.nup` file). Install FFmpeg on the PC for movie re-encoding.

### Downloads / 下载

Choose a published PC package from [Releases](https://github.com/P4rfa1t/Ounce2NX/releases).
See the [handoff](handoff.md) for build and test status.
Both desktop packages include the toolkit.

| Platform | Release asset | How to use it |
| --- | --- | --- |
| Windows x64 | `Ounce2NX-windows-x86_64.zip` | Extract the ZIP. Run `Ounce2NX.exe` in release builds or `bin\ounce2nx-gui.exe` in native MSYS2 builds. |
| Linux x86-64 | `Ounce2NX-x86_64.AppImage` | Run `chmod +x Ounce2NX-x86_64.AppImage`, then `./Ounce2NX-x86_64.AppImage`. |
| Switch Settings app | `Ounce2NX.nro` | Copy this standalone app directly to `/switch/ounce2nx/Ounce2NX.nro` on the SD card. It automatically maintains `settings.ext.ini`. |
| Prebuilt command-line toolkits | `ounce2nx-toolkit-windows-x86_64.zip`, `ounce2nx-toolkit-linux-x86_64.zip` | See the [command-line guide](docs/usage.md). |
| Source and checksums | `hacbrewpack-source-<commit>.zip`, `SHA256SUMS` | Get the bundled packer's source or verify the downloaded files. |

### First launch / 首次运行

1. In **Setup**, select your `prod.keys` file.
2. In **Console**, choose FTP, USB or an SD card reader and test the connection.
  Use **Copy to console** beside **Settings app** to install the Settings app.
  You can also copy the NRO by hand as shown above.
3. In **Games**, select the profile and dump. Build the NSP, shader pack
  and any required movie pack.
4. Copy the prepared files to the console. For manual transfers, follow
  [Copying by hand](docs/usage.md#copying-by-hand).
5. On Switch, open **Ounce2NX** from the homebrew menu and select **System**
  > **Install a title**. Install from the desktop app over USB or LAN, or
  select the NSP under **On the SD card**.
6. Open `/switch/ounce2nx/Ounce2NX.nro` from the homebrew menu to adjust
  per-game settings. Launch the game from the HOME Menu.

Both apps detect the system language. To switch between English and
Simplified Chinese, choose **Settings** on the desktop or **System** in
the Switch app, then restart the app.

Windows 用户请将压缩包解压到纯英文路径。电脑端先在 **Setup** 选择自己的
`prod.keys`，再到 **Console** 测试连接。在 **Games** 选择游戏和转储文件，
生成 NSP、着色器包及所需的视频包，然后复制到主机。安装 NSP 后，从自制软件菜单
打开 `/switch/ounce2nx/Ounce2NX.nro` 调整游戏设置，再从 HOME 菜单启动游戏。
两端均可切换简体中文和英文，重启应用后生效。

### Updating / 更新

1. In the homebrew menu, open **Ounce2NX** > **System** > **Update Ounce2NX**.
  For 0.1.7.1 and older, copy the new Settings app from the desktop first.
2. For **Update titles**, select your `prod.keys` under **Console keys** or use
  **Copy to console** beside **Console keys** in the desktop app.
3. If a game shows **Rebuild recommended**, rebuild the parts listed under
  **Files** in the desktop app, then build and install the title again.

在主机的 **系统** 页面更新 Ounce2NX。更新已安装的游戏前，请选择主机上的
`prod.keys` 或从电脑端复制密钥。如果游戏提示“建议重新构建”，请在电脑端
重新生成 **文件** 页面列出的内容，再构建并安装游戏。

See [Updating](docs/gui.md#updating) and [Other NSP installers](docs/gui.md#the-nsp-file).

### Moving a game between your own Switches / 换机

Copy the entire `/switch/ounce2nx/games/<game-folder>/` directory,
including `game.ini`, `shaders.pack`, all split parts, the matching
`shaders.fix.pack` if present, `settings.ini` and `settings.ext.ini`.
Copy the Settings app and install the matching NSP on the destination Switch.

换机时请完整复制游戏目录，保留所有着色器分包、配套的 `shaders.fix.pack`
和两份设置文件。将设置应用复制到新主机，并安装对应的 NSP。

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
- [docs/patches.md](docs/patches.md): your own patches, for example a cheat overlay's
- [docs/faq.md](docs/faq.md): questions and answers
- [docs/licences.md](docs/licences.md): third-party licences

## Legal

Only use dumps of games you own, on a console you own.

Ounce2NX contains no game files, keys or Nintendo code. Your keys are only used
to pack and update your titles. They stay on your PC, unless you copy them to
your console to update titles there. What you build from your dump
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
- [Mesa](https://gitlab.freedesktop.org/mesa/mesa)'s NAK compiler,
  Ryujinx's decoder tables and yuzu's instruction list: the encoding of
  Maxwell's image atomics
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
