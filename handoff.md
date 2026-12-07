# Ounce2NX development handoff

## 1. Repository snapshot

| Item | Status at handoff |
| --- | --- |
| Local checkout | Run build and verification commands from the repository root |
| Branch and version | `main` includes Windows build, release and internationalization changes from `bb9c6c2`. The source version is `0.1.2` |
| Remote | `origin` uses `https://github.com/P4rfa1t/Ounce2NX.git` for both fetch and push |
| GitHub status | The 2026-12-07 check found zero tags, releases, open issues and open pull requests |
| Upstream release | [Author's GBAtemp release thread](https://gbatemp.net/threads/release-ounce2nx-play-your-switch-2-game-dumps-natively-on-a-switch-1.687303/) |

Check the remote status on GitHub. [Repository](https://github.com/P4rfa1t/Ounce2NX) · [Tags](https://github.com/P4rfa1t/Ounce2NX/tags) · [Releases](https://github.com/P4rfa1t/Ounce2NX/releases) · [Open issues](https://github.com/P4rfa1t/Ounce2NX/issues?q=is%3Aissue+is%3Aopen) · [Open pull requests](https://github.com/P4rfa1t/Ounce2NX/pulls?q=is%3Apr+is%3Aopen)

| Commit | Change |
| --- | --- |
| `0c37579` | Initial codebase |
| `9ff2870` | Marked the game support list as a work in progress in the README |
| `e78d1a6` | Fixed a GPU crash caused by depth textures and bumped the version to `0.1.1` |
| `9054027` | Fixed `dFdy` in the shader compiler, added support for recompiling only affected shaders and bumped the version to `0.1.2` |

## 2. Main workflows

1. **Offline PC builds, shaders and video.** Use the ExeFS and RomFS from your own game dump, or use `o2n_nup.py` to restore the dump directory from a `.nup`. `pack-game.py` reads the game profile, generates a per-title NPDM and NACP, and packages the shared `o2n-game.nso` into an NSP. When `exefs` is configured, the packer also verifies the dump's module build ID. Deploy the game's ExeFS, RomFS and resource packs separately on the SD card. `o2n_shextract.py` extracts NVN2 programs, `o2n_xlate` uses the vendored Ryujinx code to translate Ampere instructions to GLSL, and patched `o2n-uam` compiles the GLSL to Maxwell DKSH. `o2n_shbuild.py` manages caching, parallel compilation and custom shaders. `o2n_shpack.py` collects DKSH and binding metadata. The optional `o2n_movies.py` uses FFmpeg and libvpx VP9 to re-encode larger WebM files and produces a RomFS overlay pack with entries that match the original file lengths.
2. **Switch 1 game runtime.** The installed title's `src/game/main.c` reads the current Program ID, locates the matching `game.ini` on the SD card, loads `settings.ini` and calls `o2n_boot`. The runtime verifies the NPDM, NSO and module build ID, loads, rewrites and maps modules, sets up SVC and IPC adapters, RomFS and memory, then starts the game thread. The game's AArch64 code runs natively. The game thread records commands through the NVN compatibility layer. The graphics service thread uses deko3d to manage resources, submit work and present frames. It loads Maxwell shaders from the offline pack. The supervisor loop handles exits, crashes, stalls and diagnostics.
3. **Settings NRO and desktop management.** Use `Ounce2NX.nro` to edit each game's `settings.ini`, check runtime status, stop titles that are still running and clear the HOME icon cache. The desktop GUI launches `tools/engine/o2n_engine.py` through `engine.cpp`/`proc.cpp` and reads progress, logs, results and errors over the JSON Lines protocol. The Python backend reuses the CLI implementation to select dumps, build NSPs, start or track shader jobs, prepare video packs and transfer files. `o2n_fetch.py` ships with the GUI, resolves GitHub refs, installs a toolkit for the matching commit and verifies the payloads bundled in the AppImage and Windows portable ZIP.

## 3. Code and build entry points

### Native modules

| Location | Key files and responsibilities |
| --- | --- |
| `src/game/` | `main.c` is the entry point for installed titles. It displays the reason if the configuration is missing or startup stops early |
| `src/runtime/` | `boot.c` manages startup and cleanup. `layout.c`, `loader.c`, `rewrite.c` and `ro.c` handle module layout, mapping, Cortex-A57 adaptation and dynamic modules. `gate.c`/`gate_asm.s`, `ipc.c`, `iface.c`, `hook.c`/`hook_asm.s` and `s2only.c` handle system calls and SDK services. `commit_boot.c`/`commit_asm.s`, `reclaim.c` and `zerofill.c` handle lazy memory. `romfs_boot.c`/`romfs_io.c` handle RomFS. `gfx_service.c`, `nvn.c`, `nvn_dk.c`, `nvn_vpool.c` and `nvn_upscale.c` handle graphics. `movie*` and `vdec*` handle media. `crash.c`, `stall.c` and `logfile.c` provide diagnostics. `shaders/` contains built-in GLSL |
| `src/common/` | `config.c` and `settings_model.c` handle configuration and settings. `dump.c`, `nso.c`, `nro.c`, `npdm.c`, `codec.c`, `patch.c` and `romfs.c` handle file formats and validation. `commit.c`, `slab.c` and `spanset.c` manage memory. `nvn_cmd.c`, `nvn_fmt.c`, `nvn_state.c` and `nvn_vmap.c` provide portable graphics logic. `movie_core.c`, `vdec_core.c` and `yuv.c` provide core video logic |
| `src/settings/` | `main.cpp`, `game_tab.cpp`, `console_tab.cpp`, `kit.*` and `games.*` implement the UI. `platform_switch.c` uses Switch services, and `platform_desktop.c` provides test data driven by environment variables. `script.cpp` supports scripted desktop UI actions and screenshots |
| `src/gui/` | `main.cpp`, `app.cpp` and `*_tab.cpp` organize the screens. `engine.*`, `proc.*`, `json.*` and `tasks.*` handle subprocesses and the protocol. `desk.*`, `widgets.*`, `pick.*` and `icon.*` provide shared UI, file selection and icon conversion |
| `src/mtp/` | Implements the Windows Portable Devices helper used for USB MTP transfer |
| `src/borealis_notify/` | Contains `notification_manager.cpp`, its header and `notification_manager.cmake`. CMake replaces the upstream notification manager for both UIs |
| `include/o2n/` | `boot.h`, `gate.h`, `loader.h` and `rewrite.h` define runtime interfaces. `config.h`, `settings_model.h` and `patch.h` handle configuration. `nvn_abi.h`, `nvn_pack.h`, `nvn_cmd.h`, `romfs.h` and `movie_core.h` are among the headers that define the ABI and data formats |
| `app/Makefile` | Builds with devkitA64/libnx using `-std=gnu11`, `-march=armv8-a -mtune=cortex-a57 -mtp=soft -fPIE`, `-O2 -g` and section flags. Produces the runtime NSO, template NPDM and linker map. Builds the deko3d replacement objects separately with `-std=gnu++17 -fno-rtti -fno-exceptions` |
| `src/settings/CMakeLists.txt` and `src/gui/CMakeLists.txt` | Require CMake 3.20 or later. Settings uses C11/C++17, with deko3d on Switch and SDL2 for desktop tests. ASan is off by default on Windows. The GUI uses C++17 and SDL2, defaults to Release and uses bundled SDL2 for the Windows portable ZIP |
| `src/settings/i18n.*` and both UIs' `res/i18n/` | The UIs share language resolution for `en-US` and `zh-Hans` and CJK font fallback. CMake copies the built-in Borealis resources, then adds each UI's translation JSON |
| `config/` | `game.npdm.json` is the 64-bit application metadata template. It defines threads, service access, memory and kernel capabilities. The packer fills in each title's Program ID. `settings.ini.example` shows version 3 of the user settings, including diagnostics, rendering, upscaling, dynamic resolution and frame rate |

### Game profiles

| Directory | `profile.ini` | `asm/` | `patches/` | `custom_shaders/` | `versions/` |
| --- | --- | --- | --- | --- | --- |
| `games/fast-fusion/` (Fast Fusion) | Yes | 8 `.s` files | 14 `.ini` files | None | None |
| `games/mariotennis/` (Mario Tennis Fever) | Yes | None | 8 `.ini` files | None | None |
| `games/pokopia/` (Pokopia) | Yes | 1 `.s` file | 12 `.ini` files | 9 `.glsl` files | None |

`games/local.ini.template` lists paths for the local ExeFS, game icon, shader pack and video pack, along with clock and video preferences. Copy it into the matching profile directory as the ignored `local.ini`. The public `patches/*.ini` files load in filename order. Multi-version profiles support `versions/<version>/version.ini` and per-version `patches/`, `asm/` and `custom_shaders/` directories. All three current profiles target a single version each. Module build IDs and the expected original patch values constrain the target code. See the [profile guide](docs/profile.md).

### PC tools and scripts

| Location | Contents and responsibilities |
| --- | --- |
| `tools/shaders/` | `o2n_cra.py` reads CRA, `o2n_shextract.py` extracts NVN2, `o2n_shbuild.py` translates, compiles and packs shaders, and `o2n_uamcheck.py` verifies incremental rules. `requirements.txt` pins `lz4` and, for Python versions earlier than 3.14, `backports.zstd`. `LICENSE-nxnative.txt` records the source. `uam/` contains `o2n-uam.patch` and `changes.json` |
| `tools/shaders/xlate/` | `Program.cs` supports GLSL or SPIR-V output and binding JSON. `o2n_xlate.csproj` defines a `net10.0` executable, enables unsafe code, disables nullable analysis and references the vendored Ryujinx code. `selftest` includes `HalfLaneTest.cs` and `PredLutTest.cs` |
| `tools/host/` | `o2n_nup.py` validates and unpacks NUP files. `o2n_movies.py` re-encodes video and builds overlay packs. `o2n_shpack.py` writes the main DKSH pack, split volumes, patch packs and storage-buffer correction tables |
| `tools/engine/` | `o2n_engine.py` connects the local CLI to the GUI. `o2n_fetch.py` fetches source and a toolkit for the matching commit or installs the payload bundled in a desktop release |
| `scripts/bootstrap.sh`, `env.sh` and `build.sh` | Set up a new checkout and check tools, load the environment, and forward to `make`, respectively |
| `scripts/build-settings.sh`, `build-gui.sh`, `build-shader-tools.sh` and `build-hacbrewpack.sh` | Build Settings, the desktop GUI, the offline shader tools and the standalone NSP packer, respectively |
| `scripts/build-switch-tools.sh`, `build-windows-bundle.py`, `test-windows-bundle.py` and `o2n_pe.py` | Build Windows host tools in UCRT64, assemble the portable ZIP and verify isolated installation and PE dependencies |
| `scripts/build-mtp.sh` | Builds the UCRT64 USB MTP helper at `external/bin/o2n-mtp.exe` |
| `scripts/fetch-borealis.sh`, `fetch-fonts.sh` and `fetch-pfd.sh` | Fetch pinned versions of Borealis, IBM Plex and portable-file-dialogs, respectively |
| `scripts/build-toolkit.py`, `build-appimage.sh` and `test-appimage.sh` | Assemble prebuilt tools with matching source, package the AppImage and run isolated smoke tests, respectively |
| `scripts/pack-game.py`, `o2n_profile.py` and `o2n_cave.py` | Create profiles and package NSPs, parse profiles, and generate and validate patch INI files from cave assembly, respectively |
| `scripts/o2n_card.py` and `sdftp.py` | Wrap FTP, mounted directories and USB MTP through Windows Portable Devices or Linux GIO. Provide commands for generating configuration, syncing to the SD card and downloading logs |
| `scripts/collect-licenses.py` and `check-public-tree.sh` | Generate the license inventory and check the linker map, and scan the public tree for privacy and distribution violations, respectively |

`third_party/` contains a subset of the deko3d 0.5.0 source and two patches, the VP8/VP9 decoding subset of libvpx 1.17.0, the Ryujinx 1.3.2 Shader/Common/Spv.Generator projects with nxnative and Ounce2NX changes, stb image headers and license texts. The ignored `external/` holds downloaded or built copies of Borealis, portable-file-dialogs, IBM Plex, hacBrewPack, Mbed TLS and uam, along with translator output and the shader Python virtual environment. devkitPro supplies the remaining runtime deko3d objects, libnx, stock uam and switch-tools. See the [build guide](docs/building.md), [command-line guide](docs/usage.md), [desktop GUI guide](docs/gui.md), [profile guide](docs/profile.md), [FAQ](docs/faq.md) and [licenses](docs/licences.md).

## 4. Windows builds and internationalization

- MSYS2 UCRT64 builds the native `build/gui/ounce2nx-gui.exe`, `build/settings-desktop/Ounce2NX.exe`, `npdmtool.exe` and `nacptool.exe`, as well as hacBrewPack, patched uam and the self-contained translator. The portable ZIP bundles SDL2 and Python and installs the payload to `%LOCALAPPDATA%\Ounce2NX` on first launch. The GUI writes its settings to `%APPDATA%\Ounce2NX\desktop.ini`.
- Both UIs support `en-US` and `zh-Hans` and use the system language by default. Choose a language manually under **Settings** in the desktop GUI or **System** in the Settings NRO, then restart the app. For desktop tests, `O2N_LANG` can override the system language in **Auto** mode. The Settings NRO reads `ui.ini` from the Ounce2NX directory on the SD card. Set `O2N_SD_ROOT` to use an isolated directory in the desktop test build.
- Use WSL2 Ubuntu for Linux builds and public-tree checks. Local builds of the real Switch runtime and NRO, cave verification and runtime linker map checks still require devkitPro, devkitA64, libnx, deko3d, stock uam and switch-tools.

## 5. Development setup runbook

1. In WSL2 Ubuntu, go to the repository root and run `git config core.hooksPath .githooks`. Verify the setup with `git config --get core.hooksPath` and `git ls-files --eol`, and check new files' bytes separately. Run `make check-public`.
2. Install dependencies for the target. The Switch runtime needs devkitPro, devkitA64, libnx, deko3d, stock uam and switch-tools. The shader tools need Meson, Bison, Flex, Mako and the .NET 10 SDK. The desktop GUI needs SDL2 development files and working OpenGL through WSLg/Mesa. Video re-encoding needs FFmpeg. See `.github/workflows/release.yml` for additional AppImage dependencies.
3. Run `./scripts/bootstrap.sh`. It checks tools, fetches Borealis, creates `.env` from `.env.example` if needed, attempts to build hacBrewPack and patched uam, and runs `make app`. Edit the ignored `.env` as needed to set `O2N_KEYS`, the transfer method `O2N_VIA` and any corresponding FTP parameters, and the package output directory `O2N_OUTPUT`. In each new shell, run `source scripts/env.sh` from the repository root. To enable the upscaler, make sure `./scripts/build-shader-tools.sh --uam-only` or `make shader-tools` succeeds before running `make app`.
4. Run `make gui` or `make game PROFILE=games/<folder>` as needed. Use your own dumps and keys. Keep large files, output packages and shader work directories outside the repository, preferably on the WSL2 Linux file system. Set `O2N_OUTPUT` for package output and `O2N_WORK` for shader work.
5. Ubuntu 26.04.1 is suitable for local development. Official Linux x86-64 releases target Ubuntu 22.04 and use GitHub Actions. For local packaging tests on newer distributions, you can pass `--allow-libs` to `scripts/build-toolkit.py` and `scripts/build-appimage.sh`. This option skips release compatibility checks. Use the resulting artifacts only for local verification.
6. On Windows, build the desktop apps and host tools from a UCRT64 shell. Package with Switch artifacts from the same commit. Build the toolkit first, then build and verify the portable ZIP. See the [Windows build guide](docs/building.md#windows-msys2-ucrt64).

## 6. Verification and CI

| Check | Coverage | Status at handoff |
| --- | --- | --- |
| `make check-public`, `scripts/check-public-tree.sh` | Scan the public tree. The hook uses the same script | Checked in WSL2 Ubuntu |
| `py -3 -I -B scripts/check-i18n.py` / `make check-i18n` | Check translation keys, placeholders and literal lookup calls | Both UIs passed with both languages. The Borealis resources and project JSON in the build directories matched their sources |
| `py -3 -I -B -m unittest discover -s tests` | `tests/test_win_mtp.py` exercises the MTP helper protocol. `tests/test_windows_compat.py` covers Windows host workflows and cache invalidation | Run after changes to the host tools or MTP helper |
| `make check-cave` | Assemble with devkitA64 and compare the generated patch INI files | Found 9 `.s` files. Blocked by missing `aarch64-none-elf-as` |
| `external/xlate/o2n_xlate selftest` or `external/xlate/o2n_xlate.exe selftest` | Half-precision lane folding, all 256 PLOP3 truth tables and operand constraints | The Windows translator passed in the portable ZIP smoke test |
| `python3 -I scripts/collect-licenses.py --check-runtime-map app/build/game/o2n-game.map` | Check that the license inventory covers every statically linked library | Passed in the GitHub Actions `switch` job |
| `scripts/test-appimage.sh <AppImage>` | Unpack and install with an isolated temporary HOME and PATH, then check tools, licenses, Python dependencies, selftest, a DKSH sample, the uam ID and shared libraries | Passed in the GitHub Actions `appimage` job. Verify window behavior separately |
| `python3 -I scripts/test-windows-bundle.py <Windows ZIP>` | Check installation, PE imports, licenses, doctor and tools in an isolated directory | Passed with the built Switch NSO and NRO in the GitHub Actions `windows` job |
| `python3 -I tools/shaders/o2n_uamcheck.py <old-uam> <new-uam> <work-dir>` | Compare output from two uam versions to find shaders missed by the `changes.json` rules | Pending both compiler versions and a GLSL work directory |
| `python3 -I tools/engine/o2n_engine.py --repo . doctor` | Report the current checkout's tools, payload and prerequisites for each step | Passed in the isolated installation of the Windows portable ZIP |
| `py -3 -I -B`, `bash -n` and `git diff --check` | Check changed files' byte format, Python/JSON/YAML and Bash syntax, and whitespace in the diff | Final working-tree checks |
| `boot_stop=selftest` / `boot_stop=map` | On Switch 1, stop after the synthetic CPU self-test or at the end of mapping, respectively, to isolate startup problems | Pending the runtime, a compliant dump and hardware |
| `src/runtime/selftest.c`, `commit_boot.c`, `nvn_selftest.c` and `nvn_cstest.c` | Verify rewriting, mapping and the SVC gate, lazy memory fault recovery, NVN and compute shaders on hardware. Additional self-tests cover upscaling and YUV | Pending hardware |
| `O2N_LANG`, `O2N_UI_SCRIPT` and `O2N_UI_SHOTS` | Start the desktop UIs, verify the language, take screenshots and exit | Both Windows apps exited normally in `en-US` and `zh-Hans`. In isolated directories, both apps saved `zh-Hans` through the UI and restored it on restart from `desktop.ini` and `ui.ini` |

The release workflow, `.github/workflows/release.yml`, runs manually or when a `v*` tag is pushed. The `switch` job builds the runtime and NRO in a devkitA64 container and checks patched uam and linker map license coverage. The `linux` job builds the Linux x86-64 toolkit. The `appimage` job builds and tests the AppImage on Ubuntu 22.04, with additional smoke tests on Debian 12, Fedora 41 and Arch. The `windows` job reuses the `switch` artifacts, builds the native tools and GUI in UCRT64 on Windows, produces the toolkit and portable ZIP, and runs smoke tests. A tag run collects the artifacts from both platforms and creates a draft release. Manual run 47878644765 for `bb9c6c2` passed `switch`, `linux`, `appimage` and `windows` with the built Switch NSO and NRO. The `release` job was skipped as expected for `workflow_dispatch`. The runtime and NRO still need hardware verification. [GitHub Actions run 47878644765](https://github.com/P4rfa1t/Ounce2NX/actions/runs/47878644765)

## 7. Maintenance pitfalls

- **Patched uam and caching.** Game shader packs and runtime upscaling depend on the project's patched `o2n-uam`. `app/Makefile` records `uam-kind` and rebuilds the relevant shaders and `nvn_upscale.o` when switching between stock and patched uam. After changing the patch, update the last entry in `changes.json`. It uses source IDs and matching rules to decide whether to reuse cached output. Rules can match GLSL or constant data in an old module. An empty rule list means zero shaders are affected. Missing rules or an unknown compiler ID trigger a full rebuild.
- **Game threads and memory.** `GAME_THREAD_OBJS` uses `-mgeneral-regs-only -fno-tree-loop-distribute-patterns`. NVN, movie and vdec use per-object rules for FP/NEON. Game threads avoid newlib and libnx thread state and blocking locks. Return the appropriate error type for unimplemented operations and log each kind only once. The default `memory = lazy` reserves a larger virtual heap, commits memory on demand and reclaims zero-filled pages when eligible. Initialization or self-test failures fall back to the real heap. `memory = real` uses the available real heap directly.
- **FAT32 splitting and overlay precedence.** Large RomFS files go in `<name>.o2n-parts/` with parts named `0`, `1` and so on. Each part is 4,294,901,760 bytes, and the final part may be shorter. Shader packs use `shaders.pack` and `shaders.<n>.pack`, with a default split threshold of 3,584 MiB. `shaders.fix.pack` takes precedence over the main pack. A stale patch pack can override newer modules after a pack update.
- **Licenses and the public tree.** Both UIs use the MIT-licensed `src/borealis_notify/` to replace the GPL-3.0 notification manager. The standalone GPL-2.0 `hacBrewPack` links against Mbed TLS 2.16.12 and ships with the corresponding source. Release symbol ceilings are glibc 2.35 and `GLIBCXX_3.4.30`. `o2n-uam` must never link against `jemalloc`. The public-tree check rejects keys, game data, game icons, logs, specific private or generated directories, files larger than 4 MiB, machine-specific user paths and game `title_id` values outside allowed locations. See `scripts/check-public-tree.sh` and the [licenses guide](docs/licences.md).
- **Outdated documentation.** `third_party/deko3d/README.md` still mentions the removed `make check`/`check-build` targets. The header of `fetch-pfd.sh` incorrectly names bootstrap as the caller. The GUI build and packaging scripts call it. Use the root `Makefile`, the scripts and the release workflow to determine the current entry points.
- **WSL2 memory and cross-drive performance.** Large shader builds use both memory and disk bandwidth. Keep dumps and work directories on the WSL2 Linux file system when possible. If a build runs out of memory, check the WSL2 memory limit and build parallelism. Adjust `O2N_SHADER_JOBS` and `O2N_SHADER_MEM_GIB` as needed, and restart WSL if required after changing its settings.
