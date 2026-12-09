# Ounce2NX development handoff

Snapshot as of 2026-12-09. Read [AGENTS.md](AGENTS.md) for development rules and run commands from the repository root.

## Repository and build snapshot

| Item | Status at handoff |
| --- | --- |
| Branch, HEAD and version | `main` at `1146fca`, following `0270305`. The `AGENTS.md` and `handoff.md` update is the next commit. Source version `0.1.3` in `include/o2n/version.h` |
| Remotes | `origin` is `https://github.com/P4rfa1t/Ounce2NX.git`. `upstream` is `https://github.com/traumzip/Ounce2NX.git` |
| Local PR branches | `pr/fix-bindless-txq-size` and `pr/shader-perf` |
| Latest compiled and deployed runtime | Build `b4bdd27d05d501d1` corresponds to the runtime source in `0270305`, with `uam-kind = o2n`. Reported SHA-256 of `build/o2n-game.nso` is `61ee010e00c0fa59134cc93ffa830275c71baa77dd9ede2710d79153b0e4b9b2` |
| Deployment | The build report records the runtime packed into the game NSP, synced to the Windows portable bundle and installed on Switch via DBI MTP. The diagnostic repro is pending |
| Upstream release | [Author's GBAtemp release thread](https://gbatemp.net/threads/release-ounce2nx-play-your-switch-2-game-dumps-natively-on-a-switch-1.687303/) |

GitHub links for checking remote status. [Repository](https://github.com/P4rfa1t/Ounce2NX) · [Tags](https://github.com/P4rfa1t/Ounce2NX/tags) · [Releases](https://github.com/P4rfa1t/Ounce2NX/releases) · [Open issues](https://github.com/P4rfa1t/Ounce2NX/issues?q=is%3Aissue+is%3Aopen) · [Open pull requests](https://github.com/P4rfa1t/Ounce2NX/pulls?q=is%3Apr+is%3Aopen)

| Commit | Change |
| --- | --- |
| `0c37579` | Initial codebase |
| `9ff2870` | Marked the game support list as a work in progress in the README |
| `e78d1a6` | Fixed a GPU crash caused by depth textures and bumped the version to `0.1.1` |
| `9054027` | Fixed `dFdy` in the shader compiler, added support for recompiling only affected shaders and bumped the version to `0.1.2` |
| `bb9c6c2`, `538f425` | Added Windows releases and bilingual UIs, then wrote the development and handoff docs in English |
| `b13b241`, `77a4656` | Added Windows MTP, fixed bundles and host compatibility, sped up shader processing and fixed prebuilt tool discovery in release CI |
| `e671189`, `afe23d2` | Released upstream `0.1.3` with anti-aliasing, more render sizes and game removal. Merged it while preserving Windows, internationalization and shader changes |
| `2de2294`, `db03e55` | Fixed standalone update NUP profile versioning and added the standalone host ZBIC decoder and NSO normalization |
| `a2ea9a9`, `e747047` | Sped up shader extraction from loose RomFS files and added a dynamic memory budget and bilingual shader ETA |
| `26bb7fe` | Fixed bindless `TextureQuerySize` operand type lookup |
| `f1bbeca`, `e5ad903` | Sped up movie pack builds, added encoding speed controls and retried oversized encodes to fit original slots |
| `eaca3cd`, `8e595af` | Added split RomFS images on SD and removed duplicate host scripts from the toolkit archive |
| `365b767` | Translated `PACGA` using QARMA5-64 |
| `0270305` | Harden runtime, add VP9 native bridge, fix startup flash, and bracket GPU faults |
| `1146fca` | Populate all NACP language slots in game wrapper |

## Recent runtime and wrapper changes (0270305, 1146fca)

The runtime changes landed in `0270305` and the wrapper language change landed in `1146fca` on `main`.

| Group | Files and behavior |
| --- | --- |
| Reference runtime adaptations | `src/runtime/gate.c` and the new `src/runtime/gate_affinity.h` adapt thread affinity and the SVC gate. `src/runtime/ipc.c` and `include/o2n/ipc.h` adapt Switch 2 `IAudioDevice` IPC for Switch 1. |
| Logging and stalls | `src/runtime/logfile.c`, `src/common/log.c`, `src/runtime/stall.c`, `src/runtime/boot.c`, `include/o2n/boot.h` and `include/o2n/log.h` cover logging, the play-time log writer and stall reporting. |
| NVN and memory hardening | `src/common/nvn_cmd.c`, `include/o2n/nvn_cmd.h`, `src/common/nvn_fmt.c`, `src/runtime/nvn.c`, `src/runtime/nvn_dk.c` and `src/runtime/nvn_vpool.c` cover command-buffer handling, NVN info, binding and virtual-pool mapping. `src/runtime/reclaim.c` and `include/o2n/reclaim.h` harden reclaim. The hook limit also changes in `include/o2n/hook.h`, `src/common/nro.c` and `src/runtime/boot.c`. |
| New runtime host tests | `tests/test_gate_affinity.c`, `tests/test_ipc_audio_device.c`, `tests/test_log_and_nvn_info.c` and `tests/test_nvn_cmd_cb.c`. |
| VP9 native video bridge | `vdec → NVNnativeImage → NVNtexture` spans the new `include/o2n/vdec_native.h`, `include/o2n/vdec.h`, `src/runtime/vdec_priv.h`, `src/runtime/vdec.c`, `src/runtime/vdec_vpx.c`, `include/o2n/nvn_abi.h`, `src/runtime/nvn_priv.h`, `src/runtime/nvn.c` and `src/runtime/nvn_dk.c`. `src/runtime/boot.c` selects compatible decoder hooks and defers decoder startup. The new `tests/test_vdec_native.c` covers the native image bridge. |
| Wrapper language | `fix_nacp` in `scripts/pack-game.py` sets the 16-language mask and fills empty title and publisher slots. `tests/test_windows_compat.py` covers it. |
| Startup display | `app/Makefile` wraps `__nx_win_init` and `__nx_win_exit`. `config/game.npdm.json` grants `vi:u`. `include/o2n/gfx.h`, `src/game/main.c`, `src/runtime/gfx.c`, `src/runtime/gfx_service.c`, `src/runtime/boot.c`, `src/runtime/nvn_priv.h` and `src/runtime/nvn_dk.c` defer the boot console, manage VI lifetime and retain a compatible swapchain in `g_sc_cache` across same-layer reopens. |
| GPU fault and timeout diagnostics | In `src/runtime/nvn_dk.c`, `gpu_channel_log()` returns the NV error type. Both `gpu_error_report()` and `gpu_error_poll()` use `gpu_fault_bracket_dump()` to log the failed and sibling queue list tables. On a type 4 timeout with a known last completed list, the dump prioritizes full records for the first unpassed list within the retained record range. |

### Local untracked workspace files

Only the three local WIP profile directories `games/fire-emblem-fortune-s-weave/`, `games/pragmata/` and `games/the-legend-of-zelda-ocarina-of-time/` remain untracked. Leave them unstaged and out of runtime commits unless their inclusion is intended.

## Switch 1 hardware status

The December 9 hardware report covers *Fire Emblem: Fortune's Weave* with Update 1.1.1.

### Verified on hardware

| Change | Observed result |
| --- | --- |
| VP9 opening cutscene, build `ee72b05369542f98` or later | Held 30.0 FPS over 600/600 frames at 33.3 ms per frame, with zero black frames and zero deko3d errors. |
| Wrapper language selection, build `258c20124d4a727f` or later | `GetDesiredLanguage` returned `"zh-Hans"` automatically without a manual language override. |
| Startup flash, build `3f0e7e8f5eb19f72` or later | The user confirmed the flash was gone. `window 1` reused the cached swapchain across a window reopen. |
| Post-dialogue 147 MiB allocation failure | With per-game `texture_size = 512` in `settings.ini`, the runtime skipped 554 MiB of larger mip levels and returned 239 MiB. It loaded pools 463–486 and reached frame 2075 with 106 MiB free and zero failed maps. |

### Perceived loading time

Measured startup times were comparable before and after the flash fix.

| Interval | Before (`258c2012`) | After (`3f0e7e8f`) |
| --- | --- | --- |
| Self-test to `rtld` | 2.89 s | 2.91 s |
| `rtld` to present 1 | 4.40 s | 4.51 s |
| `rtld` to present 64 | 9.35 s | 9.41 s |
| `rtld` to present 512 | 24.66 s | 24.69 s |

Removing the boot and layer-swap flashes merged startup and the game's first 60-plus pure-black frames into one continuous black screen. After dialogue, clearing the old allocation failure lets the game load the scene, then the screen stays black for the 4.51 s GPU timeout wait before the crash. Revisit the loading experience once gameplay continues past dialogue.

### Active post-dialogue GPU timeout

On build `3f0e7e8f5eb19f72`, frame 2075 was the first 3D gameplay frame after dialogue. The GPU was at 1152 MHz with 106 MiB free and zero failed maps. Queue 1 timed out after 4,511 ms in `NC_SYNC_POLL` (op 9). The log showed `notification 0x0 status 0xffff info32 8 info16 0` and `error 0x0 type 4`, followed by deko3d error `0x367` at record `4681344` (op 8, `OP_UBO`, in `list_split`) and game `svcBreak` at `sdk+0x1a5500`.

That build's `gpu_error_report()` lacked list-table bracketing, so the failing draw, shader, indirect command or wait remains unidentified. Build `b4bdd27d05d501d1` is installed for a repro with the shared bracketing diagnostics.

Compare the next log against these unconfirmed candidates.

- A hanging shader or loop, a corrupt indirect draw or dispatch, or an `OP_EVENT` wait.
- A cross-queue `WaitFence` stall on queue 2.
- A side effect of the mixed-stage `bind_program` changes or the virtual-pool mapping changes in `nvn_vpool.c`, both introduced in `0270305`.
- A Switch 2 stub call such as `PushGraphicsConstants`, `PushComputeConstants`, `SetComputeOverlapMode` or `SetZCullZF32CompressionEnable`.

## Immediate next steps

1. Run the installed `b4bdd27d05d501d1` build once to reproduce the crash. Pull `/switch/ounce2nx/games/fire-emblem-fortune-s-weave/logs/last.log` from the Switch SD card via MTP. Read the bracketed `list_table_log` output, the full first unpassed list and the state of queue 2.
2. Identify and fix the cause of the frame-2075 timeout. Run the affected host tests and build the Switch runtime in Docker with `uam-kind = o2n`. Verify the fix on Switch by playing past the dialogue.
3. Re-evaluate startup and loading black screens after gameplay continues reliably.
4. Run the documentation checks before committing `AGENTS.md` and `handoff.md` together. Leave the local WIP profiles unstaged.

## Main workflows

1. **Offline PC builds, shaders and video.** Use the ExeFS and RomFS from your own game dump, or restore the dump directory from a `.nup` with `o2n_nup.py`. `pack-game.py` reads the profile, generates a per-title NPDM and NACP, and packages the shared `o2n-game.nso` into an NSP. With `exefs` configured, the packer verifies the dump's module build ID. Deploy ExeFS, RomFS and resource packs separately on the SD card. `o2n_romfs_pack.py` can package loose RomFS files as a split image. `o2n_shextract.py` extracts NVN2 programs, `o2n_xlate` translates Ampere instructions to GLSL using vendored Ryujinx code, and patched `o2n-uam` compiles GLSL to Maxwell DKSH. `o2n_shbuild.py` manages caching, parallel compilation and custom shaders. `o2n_shpack.py` collects DKSH and binding metadata. The optional `o2n_movies.py` uses FFmpeg and libvpx VP9 to re-encode larger WebM files and keeps overlay entries at the original file lengths.
2. **Switch 1 game runtime.** The installed title's `src/game/main.c` reads the current Program ID, locates the matching `game.ini` on the SD card, loads `settings.ini` and calls `o2n_boot`. The runtime verifies the NPDM, NSO and module build ID, loads, rewrites and maps modules, sets up SVC and IPC adapters, RomFS and memory, then starts the game thread. The game's AArch64 code runs natively. The game thread records commands through the NVN compatibility layer. The graphics service thread uses deko3d to manage resources, submit work and present frames. It loads Maxwell shaders from the offline pack. The supervisor loop handles exits, crashes, stalls and diagnostics.
3. **Settings NRO and desktop management.** Use `Ounce2NX.nro` to edit each game's `settings.ini`, check runtime status, stop titles that are still running and clear the HOME icon cache. The desktop GUI launches `tools/engine/o2n_engine.py` through `engine.cpp`/`proc.cpp` and reads progress, logs, results and errors over the JSON Lines protocol. The Python backend reuses the CLI implementation to select dumps, build NSPs, start or track shader jobs, prepare video packs and transfer files. `o2n_fetch.py` ships with the GUI, resolves GitHub refs, installs a toolkit for the matching commit and verifies the payloads bundled in the AppImage and Windows portable ZIP.

## Architecture and entry points

### Native modules

| Location | Key files and responsibilities |
| --- | --- |
| `src/game/` | `main.c` is the entry point for installed titles. It opens the boot console on error or early stop and displays the reason |
| `src/runtime/` | `boot.c` manages startup and cleanup. `layout.c`, `loader.c`, `rewrite.c` and `ro.c` handle module layout, mapping, Cortex-A57 adaptation and dynamic modules. `gate.c`/`gate_asm.s`, `ipc.c`, `iface.c`, `hook.c`/`hook_asm.s` and `s2only.c` handle system calls and SDK services. `commit_boot.c`/`commit_asm.s`, `reclaim.c` and `zerofill.c` handle lazy memory. `romfs_boot.c`/`romfs_io.c` handle RomFS. `gfx_service.c`, `nvn.c`, `nvn_dk.c`, `nvn_vpool.c` and `nvn_upscale.c` handle graphics. `movie*` and `vdec*` handle media. `crash.c`, `stall.c` and `logfile.c` provide diagnostics. `shaders/` contains built-in GLSL |
| `src/common/` | `config.c` and `settings_model.c` handle configuration and settings. `dump.c`, `nso.c`, `nro.c`, `npdm.c`, `codec.c`, `patch.c` and `romfs.c` handle file formats and validation. `commit.c`, `slab.c` and `spanset.c` manage memory. `nvn_cmd.c`, `nvn_fmt.c`, `nvn_state.c` and `nvn_vmap.c` provide portable graphics logic. `movie_core.c`, `vdec_core.c` and `yuv.c` provide core video logic |
| `src/settings/` | `main.cpp`, `game_tab.cpp`, `console_tab.cpp`, `kit.*` and `games.*` implement the UI. `platform_switch.c` uses Switch services, and `platform_desktop.c` provides test data driven by environment variables. `script.cpp` supports scripted desktop UI actions and screenshots |
| `src/gui/` | `main.cpp`, `app.cpp` and `*_tab.cpp` organize the screens. `engine.*`, `proc.*`, `json.*` and `tasks.*` handle subprocesses and the protocol. `desk.*`, `widgets.*`, `pick.*` and `icon.*` provide shared UI, file selection and icon conversion |
| `src/mtp/` | Implements the Windows Portable Devices helper used for USB MTP transfer |
| `src/borealis_notify/` | Contains `notification_manager.cpp`, its header and `notification_manager.cmake`. CMake replaces the upstream notification manager for both UIs |
| `include/o2n/` | `boot.h`, `gate.h`, `loader.h` and `rewrite.h` define runtime interfaces. `config.h`, `settings_model.h` and `patch.h` handle configuration. `nvn_abi.h`, `nvn_pack.h`, `nvn_cmd.h`, `romfs.h` and `movie_core.h` define ABI and data formats. `vdec_native.h` defines the native image bridge |
| `app/Makefile` | Builds with devkitA64/libnx using `-std=gnu11`, `-march=armv8-a -mtune=cortex-a57 -mtp=soft -fPIE`, `-O2 -g` and section flags. Produces the runtime NSO, template NPDM and linker map. Builds the deko3d replacement objects separately with `-std=gnu++17 -fno-rtti -fno-exceptions` |
| `src/settings/CMakeLists.txt` and `src/gui/CMakeLists.txt` | Require CMake 3.20 or later. Settings uses C11/C++17, with deko3d on Switch and SDL2 for desktop tests. ASan is off by default on Windows. The GUI uses C++17 and SDL2, defaults to Release and uses bundled SDL2 for the Windows portable ZIP |
| `src/settings/i18n.*` and both UIs' `res/i18n/` | The UIs share language resolution for `en-US` and `zh-Hans` and CJK font fallback. CMake copies the built-in Borealis resources, then adds each UI's translation JSON |
| `config/` | `game.npdm.json` is the 64-bit application metadata template. It defines threads, service access, memory and kernel capabilities. The packer fills in each title's Program ID. `settings.ini.example` shows version 3 of the user settings, including diagnostics, rendering, upscaling, dynamic resolution and frame rate |

### Game profiles

| Directory | `profile.ini` | `asm/` | `patches/` | `custom_shaders/` | `versions/` |
| --- | --- | --- | --- | --- | --- |
| `games/fast-fusion/` (Fast Fusion) | Yes | 8 `.s` files | 15 `.ini` files | None | None |
| `games/mariotennis/` (Mario Tennis Fever) | Yes | None | 8 `.ini` files | None | None |
| `games/pokopia/` (Pokopia) | Yes | 1 `.s` file | 12 `.ini` files | 9 `.glsl` files | None |

The table lists tracked profiles. For the local WIP profiles, see [Local untracked workspace files](#local-untracked-workspace-files).

`games/local.ini.template` lists paths for the local ExeFS, game icon, shader pack and video pack, along with clock and video preferences. Copy it into the matching profile directory as the ignored `local.ini`. The public `patches/*.ini` files load in filename order. Multi-version profiles support `versions/<version>/version.ini` and per-version `patches/`, `asm/` and `custom_shaders/` directories. The three tracked profiles each target a single version. Module build IDs and expected original patch values constrain the target code. See the [profile guide](docs/profile.md).

### PC tools and scripts

| Location | Contents and responsibilities |
| --- | --- |
| `tools/shaders/` | `o2n_cra.py` reads CRA, `o2n_shextract.py` extracts NVN2, `o2n_shbuild.py` translates, compiles and packs shaders, and `o2n_uamcheck.py` verifies incremental rules. `requirements.txt` pins `lz4` and, for Python versions earlier than 3.14, `backports.zstd`. `LICENSE-nxnative.txt` records the source. `uam/` contains `o2n-uam.patch` and `changes.json` |
| `tools/shaders/xlate/` | `Program.cs` supports GLSL or SPIR-V output and binding JSON. `o2n_xlate.csproj` defines a `net10.0` executable, enables unsafe code, disables nullable analysis and references the vendored Ryujinx code. `selftest` includes `HalfLaneTest.cs` and `PredLutTest.cs` |
| `tools/host/` | `o2n_nup.py` validates and unpacks NUP files. `o2n_movies.py` re-encodes video and builds overlay packs. `o2n_shpack.py` writes the main DKSH pack, split volumes, patch packs and storage-buffer correction tables. `o2n_romfs_pack.py` builds split RomFS images. `o2n_zbic.c` and `o2n_zbic.py` provide standalone ZBIC decoding and NSO preparation |
| `tools/engine/` | `o2n_engine.py` connects the local CLI to the GUI. `o2n_fetch.py` fetches source and a toolkit for the matching commit or installs the payload bundled in a desktop release |
| `scripts/bootstrap.sh`, `env.sh` and `build.sh` | Set up a new checkout and check tools, load the environment, and forward to `make`, respectively |
| `scripts/build-settings.sh`, `build-gui.sh`, `build-shader-tools.sh` and `build-hacbrewpack.sh` | Build Settings, the desktop GUI, the offline shader tools and the standalone NSP packer, respectively |
| `scripts/build-switch-tools.sh`, `build-windows-bundle.py`, `test-windows-bundle.py` and `o2n_pe.py` | Build Windows host tools in UCRT64, assemble the portable ZIP and verify isolated installation and PE dependencies |
| `scripts/build-mtp.sh` | Builds the UCRT64 USB MTP helper at `external/bin/o2n-mtp.exe` |
| `scripts/build-zbic.sh` | Builds the standalone host ZBIC decoder. The root Makefile exposes it as `make zbic` |
| `scripts/fetch-borealis.sh`, `fetch-fonts.sh` and `fetch-pfd.sh` | Fetch pinned versions of Borealis, IBM Plex and portable-file-dialogs, respectively |
| `scripts/build-toolkit.py`, `build-appimage.sh` and `test-appimage.sh` | Assemble prebuilt tools with matching source, package the AppImage and run isolated smoke tests, respectively |
| `scripts/pack-game.py`, `o2n_profile.py` and `o2n_cave.py` | Create profiles and package NSPs, parse profiles, and generate and validate patch INI files from cave assembly, respectively |
| `scripts/o2n_card.py` and `sdftp.py` | Wrap FTP, mounted directories and USB MTP through Windows Portable Devices or Linux GIO. Provide commands for generating configuration, syncing to the SD card and downloading logs |
| `scripts/collect-licenses.py` and `check-public-tree.sh` | Generate the license inventory and check the linker map, and scan the public tree for privacy and distribution violations, respectively |
| `tests/` | Python unittest modules cover movies (`test_movies.py`), NUP (`test_nup.py`), split RomFS (`test_romfs_pack.py`), shader performance (`test_shader_perf.py`), WPD MTP (`test_win_mtp.py`), Windows workflows (`test_windows_compat.py`) and ZBIC preparation (`test_zbic_preparation.py`). Standalone C11 tests cover split RomFS reads (`romfs_image.c`), `PACGA` (`test_pacga.c`) and the runtime changes listed above |

`third_party/` contains a subset of the deko3d 0.5.0 source and two patches, the VP8/VP9 decoding subset of libvpx 1.17.0, the Ryujinx 1.3.2 Shader/Common/Spv.Generator projects with nxnative and Ounce2NX changes, stb image headers and license texts. The ignored `external/` holds downloaded or built copies of Borealis, portable-file-dialogs, IBM Plex, hacBrewPack, Mbed TLS and uam, along with translator output and the shader Python virtual environment. devkitPro supplies the remaining runtime deko3d objects, libnx, stock uam and switch-tools. See the [build guide](docs/building.md), [command-line guide](docs/usage.md), [desktop GUI guide](docs/gui.md), [profile guide](docs/profile.md), [FAQ](docs/faq.md) and [licenses](docs/licences.md).

## Windows builds and internationalization

- MSYS2 UCRT64 builds the native `build/gui/ounce2nx-gui.exe`, `build/settings-desktop/Ounce2NX.exe`, `npdmtool.exe` and `nacptool.exe`, as well as hacBrewPack, patched uam and the self-contained translator. The portable ZIP bundles SDL2 and Python and installs the payload to `%LOCALAPPDATA%\Ounce2NX` on first launch. The GUI writes its settings to `%APPDATA%\Ounce2NX\desktop.ini`.
- Both UIs support `en-US` and `zh-Hans` and use the system language by default. Choose a language manually under **Settings** in the desktop GUI or **System** in the Settings NRO, then restart the app. For desktop tests, `O2N_LANG` can override the system language in **Auto** mode. The Settings NRO reads `ui.ini` from the Ounce2NX directory on the SD card. Set `O2N_SD_ROOT` to use an isolated directory in the desktop test build.
- Use WSL2 Ubuntu for Linux builds and public-tree checks. For a runtime-only build without local devkitPro, use a devkitA64 Docker container with the patched `external/bin/o2n-uam` on `PATH`, then run `make -C app FRONT=game`. Switch runtime and NRO builds, cave verification and linker map coverage checks need the corresponding devkitPro tools or build outputs.
- Use `py -3 -I -X utf8 scripts/pack-game.py pack ...` when a legacy Windows code page cannot print a game's title. With DBI MTP, use `put DEVICE STORAGE MTP_PATH LOCAL_PATH`. Remove an existing destination with `rm DEVICE STORAGE MTP_PATH` before sending its replacement.

## Development setup runbook

1. In WSL2 Ubuntu, go to the repository root and run `git config core.hooksPath .githooks`. Verify the setup with `git config --get core.hooksPath` and `git ls-files --eol`, and check new files' bytes separately. Run `make check-public`.
2. Install dependencies for the target. The Switch runtime needs devkitPro, devkitA64, libnx, deko3d, stock uam and switch-tools. The shader tools need Meson, Bison, Flex, Mako and the .NET 10 SDK. The desktop GUI needs SDL2 development files and working OpenGL through WSLg/Mesa. Video re-encoding needs FFmpeg. See `.github/workflows/release.yml` for additional AppImage dependencies.
3. Run `./scripts/bootstrap.sh`. It checks tools, fetches Borealis, creates `.env` from `.env.example` if needed, attempts to build hacBrewPack and patched uam, and runs `make app`. Edit the ignored `.env` as needed to set `O2N_KEYS`, the transfer method `O2N_VIA` and any corresponding FTP parameters, and the package output directory `O2N_OUTPUT`. In each new shell, run `source scripts/env.sh` from the repository root. To enable the upscaler, make sure `./scripts/build-shader-tools.sh --uam-only` or `make shader-tools` succeeds before running `make app`.
4. Run `make gui` or `make game PROFILE=games/<folder>` as needed. Use your own dumps and keys. Keep large files, output packages and shader work directories outside the repository, preferably on the WSL2 Linux file system. Set `O2N_OUTPUT` for package output and `O2N_WORK` for shader work.
5. Ubuntu 26.04.1 is suitable for local development. Official Linux x86-64 releases target Ubuntu 22.04 and use GitHub Actions. For local packaging tests on newer distributions, you can pass `--allow-libs` to `scripts/build-toolkit.py` and `scripts/build-appimage.sh`. This option skips release compatibility checks. Use the resulting artifacts only for local verification.
6. On Windows, build the desktop apps and host tools from a UCRT64 shell. Package with Switch artifacts from the same commit. Build the toolkit first, then build and verify the portable ZIP. See the [Windows build guide](docs/building.md#windows-msys2-ucrt64).

## Verification and CI

The matrix records the latest reported local checks and the earlier release CI run where applicable. Re-run affected checks after code changes.

| Check | Coverage | Status at handoff |
| --- | --- | --- |
| `make check-public`, `scripts/check-public-tree.sh` | Scan the public tree. The hook uses the same script | Passed in the latest reported checks. Previously checked in WSL2 Ubuntu |
| `py -3 -I -B scripts/check-i18n.py` / `make check-i18n` | Check translation keys, placeholders and literal lookup calls | Both UIs passed with both languages. Earlier desktop checks also matched the copied Borealis resources and project JSON to their sources |
| `py -3 -I -B -m unittest discover -s tests` | Seven modules covering Windows host tools, MTP, shader, movie, NUP, ZBIC and split RomFS workflows | 120 tests passed |
| Affected `tests/test_*.c` files | Build with `gcc -std=c11 -Wall -Wextra -Werror` and run with the needed project sources | Re-run the affected tests for the next runtime fix |
| `make -C app FRONT=game` | Build `build/o2n-game.nso`, template NPDM and linker map | Built `b4bdd27d05d501d1` in devkitA64 Docker with `uam-kind = o2n` |
| `make check-cave` | Assemble with devkitA64 and compare generated patch INI files | The earlier local run found nine public `.s` files and required the missing `aarch64-none-elf-as` |
| `external/xlate/o2n_xlate selftest` or `external/xlate/o2n_xlate.exe selftest` | Half-precision lane folding, all 256 PLOP3 truth tables and operand constraints | The Windows translator passed in the portable ZIP smoke test |
| `python3 -I scripts/collect-licenses.py --check-runtime-map app/build/game/o2n-game.map` | Check that the license inventory covers every statically linked library | Passed for the Docker runtime build and in the earlier GitHub Actions `switch` job |
| `scripts/test-appimage.sh <AppImage>` | Unpack and install with an isolated temporary HOME and PATH, then check tools, licenses, Python dependencies, selftest, a DKSH sample, the uam ID and shared libraries | Passed in the GitHub Actions `appimage` job. Verify window behavior separately |
| `python3 -I scripts/test-windows-bundle.py <Windows ZIP>` | Check installation, PE imports, licenses, doctor and tools in an isolated directory | Passed with the built Switch NSO and NRO in the GitHub Actions `windows` job |
| `python3 -I tools/shaders/o2n_uamcheck.py <old-uam> <new-uam> <work-dir>` | Compare output from two uam versions to find shaders missed by the `changes.json` rules | Pending both compiler versions and a GLSL work directory |
| `python3 -I tools/engine/o2n_engine.py --repo . doctor` | Report the current checkout's tools, payload and prerequisites for each step | Passed in the isolated installation of the Windows portable ZIP |
| `git diff --check`, byte inspection, `py -3 -I -B` and `bash -n` | Check UTF-8 without BOM, LF, final newlines, whitespace and changed Python, JSON, YAML and Bash syntax | Run the applicable checks before handoff or staging |
| `boot_stop=selftest` / `boot_stop=map` | On Switch 1, stop after the synthetic CPU self-test or at the end of mapping to isolate startup problems | Available for targeted hardware checks |
| `src/runtime/selftest.c`, `commit_boot.c`, `nvn_selftest.c` and `nvn_cstest.c` | Verify rewriting, mapping and the SVC gate, lazy memory fault recovery, NVN and compute shaders on hardware. Additional self-tests cover upscaling and YUV | The reported game run reached frame 2075. See [Switch 1 hardware status](#switch-1-hardware-status) for verified behavior and the active blocker |
| `O2N_LANG`, `O2N_UI_SCRIPT` and `O2N_UI_SHOTS` | Start the desktop UIs, verify the language, take screenshots and exit | Both Windows apps exited normally in `en-US` and `zh-Hans`. In isolated directories, both apps saved `zh-Hans` through the UI and restored it on restart from `desktop.ini` and `ui.ini` |

The release workflow, `.github/workflows/release.yml`, runs manually or when a `v*` tag is pushed. The `switch` job builds the runtime and NRO in a devkitA64 container and checks patched uam and linker map license coverage. The `linux` job builds the Linux x86-64 toolkit. The `appimage` job builds and tests the AppImage on Ubuntu 22.04, with additional smoke tests on Debian 12, Fedora 41 and Arch. The `windows` job reuses the `switch` artifacts, builds the native tools and GUI in UCRT64, produces the toolkit and portable ZIP, and runs smoke tests. A tag run collects the artifacts from both platforms and creates a draft release. Manual run 47878644765 for `bb9c6c2` passed `switch`, `linux`, `appimage` and `windows` with the built Switch NSO and NRO. The `release` job was skipped as expected for `workflow_dispatch`. [GitHub Actions run 47878644765](https://github.com/P4rfa1t/Ounce2NX/actions/runs/47878644765)

## Maintenance pitfalls

- **Patched uam and caching.** Game shader packs and runtime upscaling depend on the project's patched `o2n-uam`. `app/Makefile` records `uam-kind` and rebuilds the relevant shaders and `nvn_upscale.o` when switching between stock and patched uam. After changing the patch, update the last entry in `changes.json`. It uses source IDs and matching rules to decide whether to reuse cached output. Rules can match GLSL or constant data in an old module. An empty rule list means zero shaders are affected. Missing rules or an unknown compiler ID trigger a full rebuild.
- **Game threads and memory.** `GAME_THREAD_OBJS` uses `-mgeneral-regs-only -fno-tree-loop-distribute-patterns`. NVN, movie and vdec use per-object rules for FP/NEON. Game threads avoid newlib and libnx thread state and blocking locks. Return the appropriate error type for unimplemented operations and log each kind only once. The default `memory = lazy` reserves a larger virtual heap, commits memory on demand and reclaims zero-filled pages when eligible. Initialization or self-test failures fall back to the real heap. `memory = real` uses the available real heap directly.
- **FAT32 splitting and overlay precedence.** Large files in loose RomFS go in `<name>.o2n-parts/` with parts named `0`, `1` and so on. Each part is 4,294,901,760 bytes, and the final part may be shorter. Packed RomFS images use `romfs.o2n-img/manifest.ini` and the image chunks it describes. Keep that manifest and its chunks together when syncing. Shader packs use `shaders.pack` and `shaders.<n>.pack`, with a default split threshold of 3,584 MiB. `shaders.fix.pack` takes precedence over the main pack. A stale patch pack can override newer modules after a pack update.
- **Display and native video.** Keep the boot console lazy and reuse the swapchain only when the VI layer, dimensions and image count match. Native video uploads can be sampled across queues, so keep the per-queue image cache invalidation keyed to `g_native_tex_ver`.
- **Licenses and the public tree.** Both UIs use the MIT-licensed `src/borealis_notify/` to replace the GPL-3.0 notification manager. The standalone GPL-2.0 `hacBrewPack` links against Mbed TLS 2.16.12 and ships with the corresponding source. Release symbol ceilings are glibc 2.35 and `GLIBCXX_3.4.30`. `o2n-uam` must never link against `jemalloc`. The public-tree check rejects keys, game data, game icons, logs, specific private or generated directories, files larger than 4 MiB, machine-specific user paths and game `title_id` values outside allowed locations. See `scripts/check-public-tree.sh` and the [licenses guide](docs/licences.md).
- **Outdated documentation.** `third_party/deko3d/README.md` still mentions the removed `make check`/`check-build` targets. The header of `fetch-pfd.sh` incorrectly names bootstrap as the caller. The GUI build and packaging scripts call it. Use the root `Makefile`, the scripts and the release workflow to determine the current entry points.
- **WSL2 memory and cross-drive performance.** Large shader builds use both memory and disk bandwidth. Keep dumps and work directories on the WSL2 Linux file system when possible. If a build runs out of memory, check the WSL2 memory limit and build parallelism. Adjust `O2N_SHADER_JOBS` and `O2N_SHADER_MEM_GIB` as needed, and restart WSL if required after changing its settings.
