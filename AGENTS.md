# Ounce2NX development guidelines

## Project and repository layout

Ounce2NX runs AArch64 code from your own Switch 2 game dumps natively on a Switch 1. The runtime adapts instructions for Cortex-A57 and handles SVC, IPC, memory, RomFS and NVN graphics. The PC tools convert shaders offline, re-encode video as needed and package a separate NSP for each game.

| Directory | Purpose |
| --- | --- |
| `src/game/` | Entry point for installed titles. `main.c` looks up the game configuration by Program ID and calls `o2n_boot` |
| `src/runtime/` | Loads, rewrites and starts games. Adapts system services, memory, graphics and decoding, and provides diagnostics |
| `src/common/` | Portable C for configuration, the settings model, file formats, DKSH inspection, patches and memory management |
| `src/settings/` | Borealis Settings NRO, desktop test build and Switch service adapters |
| `src/gui/` | Borealis/SDL2 desktop app that runs the Python backend as a subprocess |
| `src/mtp/` | Windows Portable Devices helper for USB MTP transfers |
| `src/borealis_notify/` | MIT-licensed replacement notification manager shared by both UIs |
| `include/o2n/` | C interfaces and ABI, including SD swap layout (`cardlog.h`), packing policy (`packpolicy.h`), DKSH inspection (`dksh_edit.h`) and log flush scheduling (`logflush.h`) |
| `app/` | devkitA64/libnx runtime Makefile |
| `config/` | NPDM template and example user settings |
| `games/` | Game profiles, options, patches, cave assembly and custom GLSL |
| `scripts/` | Build, packaging, verification, license collection and SD card transfer |
| `tools/shaders/` | NVN2 extraction, the C# translator, patched uam and incremental compilation |
| `tools/host/` | NUP unpacking (`o2n_nup.py`), shader packs (`o2n_shpack.py`), video overlays (`o2n_movies.py`), offline BNTX mip trimming (`o2n_bntx_trim.py`), split RomFS packing with `--override` (`o2n_romfs_pack.py`) and standalone host ZBIC decoding (`o2n_zbic.c` / `o2n_zbic.py`) |
| `tools/engine/` | Desktop workflow backend and download and payload installation helpers |
| `tests/` | 44 Python unittest modules and 80 standalone `test_*.c` programs run by `scripts/test-host-c11.py`. The release workflow runs both suites on Linux and Python discovery on Windows. |
| `third_party/` | Tracked third-party source, patches and licenses |
| `docs/` | Build, usage, profile, GUI, FAQ and license documentation |

## Environments and text format

- Use Linux x86-64 or WSL2 Ubuntu for the Switch runtime, Settings NRO and Linux releases. Use native MSYS2 UCRT64 for the Windows desktop app, host tools and portable bundle. In each new shell, run `source scripts/env.sh` from the repository root.
- When local Linux or WSL2 lacks devkitPro, use a devkitA64 Docker container with the patched `external/bin/o2n-uam` on `PATH`. Run `make -C app FRONT=game` to build `build/o2n-game.nso` and the template NPDM.
- In Windows shells with legacy code pages such as GBK, use Python's `-X utf8` for scripts that print Unicode game titles, for example `py -3 -I -X utf8 scripts/pack-game.py pack ...`.
- Use UTF-8 without a BOM, LF line endings, a final newline and no trailing whitespace. Indent by four spaces by default and two spaces in Markdown, JSON, YAML, TSV and TOML. End files with one LF and no trailing blank lines. Use tabs in `Makefile`. On Windows, `core.autocrlf=true` can leave new files or files saved by an editor with CRLF line endings. Follow `eol=lf` in `.gitattributes` and the rules in `.editorconfig`, and check the bytes on disk.
- During setup, run `git config core.hooksPath .githooks` so `.githooks/pre-commit` runs the public-tree check.
- Keep large dumps, output packages and large intermediate files outside the repository. Set `O2N_OUTPUT` for package output and `O2N_WORK` for shader work. Builds that write to fixed locations such as `build/`, `app/build/` or `external/` can run in a separate checkout. In WSL2, keep large files and work directories on the Linux file system to reduce cross-drive I/O.

## Build and verification

| Command | Purpose |
| --- | --- |
| `./scripts/bootstrap.sh` | Set up a new checkout. Checks tools, prepares `.env`, fetches dependencies, enables the hook and builds the apps |
| `source scripts/env.sh` | Load local configuration and toolchain paths in the current shell |
| `./scripts/build-shader-tools.sh --uam-only` | Build only the patched `o2n-uam` |
| `make shader-tools` | Build patched uam and the translator, and set up the extractor's Python environment |
| `make` / `make app` | Build `build/o2n-game.nso`, the template NPDM and `build/Ounce2NX.nro` |
| `make -C app FRONT=game` | Build only the runtime NSO and template NPDM |
| `make zbic` | Build the standalone host ZBIC decoder using `bash scripts/build-zbic.sh` |
| `make gui` | Build `build/gui/ounce2nx-gui` |
| `make game PROFILE=games/<folder>` | Package an NSP using the selected profile |
| `make clean` | Remove local build output |

On Windows, run these commands in a UCRT64 shell. See the [build guide](docs/building.md#windows-msys2-ucrt64) for dependencies and the full workflow.

| Command | Purpose |
| --- | --- |
| `O2N_GUI_SYSTEM_SDL2=OFF ./scripts/build-gui.sh` | Build `build/gui/ounce2nx-gui.exe` with bundled SDL2 |
| `./scripts/build-settings.sh desktop` | Build `build/settings-desktop/Ounce2NX.exe` |
| `./scripts/build-switch-tools.sh` | Build Windows versions of `npdmtool.exe` and `nacptool.exe` |
| `./scripts/build-mtp.sh` | Build the Windows USB transfer helper at `external/bin/o2n-mtp.exe` |
| `./scripts/build-hacbrewpack.sh` | Build the Windows version of `hacbrewpack.exe` |
| `O2N_XLATE_SELF_CONTAINED=1 ./scripts/build-shader-tools.sh` | Build the Windows shader tools and bundle .NET with the translator |
| `python3 -I scripts/build-toolkit.py --out dist` | Package the host tools with the Switch NSO and NRO from the same version |
| `python3 -I scripts/build-windows-bundle.py --toolkit dist --out out` | Assemble the portable ZIP with Python and the toolkit |
| `python3 -I scripts/test-windows-bundle.py out/Ounce2NX-windows-x86_64.zip` | Check installation, dependencies and tools in an isolated directory |
| `python3 -I scripts/build-toolkit.py --check build/gui build/settings-desktop external/bin/o2n-mtp.exe` | Check Windows PE imports and DLL dependencies using `scripts/o2n_pe.py` |

The Windows MTP helper takes `put DEVICE STORAGE MTP_PATH LOCAL_PATH`. It refuses to overwrite an existing destination. Remove the file first with `rm DEVICE STORAGE MTP_PATH`.

Run `./scripts/build-shader-tools.sh --uam-only` or `make shader-tools` before building the runtime. Building the runtime with stock uam disables the upscaler. `uam-kind` tracks switches between stock and patched uam. The embedded upscaler and image-store self-test shaders also depend on the patched compiler binary so they rebuild when it changes.

Use `o2n_bntx_trim.py trim-dir --verify` to build a sparse replacement tree from standalone `.bntx` or `.bntx.zst` files. Pass it to `o2n_romfs_pack.py --override DIR` with the base RomFS. Overrides replace matching paths, and the last directory wins when repeated.

| Changes | Required checks |
| --- | --- |
| All changes, including documentation | `make check-public`, `git diff --check` and byte-level checks for UTF-8 without a BOM, LF line endings, a final newline and no trailing whitespace |
| UI translations or lookup calls | `make check-i18n`, or `py -3 -I -B scripts/check-i18n.py` on Windows |
| Profile cave assembly or generated files | `make check-cave` |
| Translator or its dependencies | `external/xlate/o2n_xlate selftest` or `dotnet external/xlate/o2n_xlate.dll selftest` |
| Runtime link inputs or static libraries | After building, run `python3 -I scripts/collect-licenses.py --check-runtime-map app/build/game/o2n-game.map` |
| Python or Bash | Check changed Python files with `python3 -I -B` and `ast.parse`. Run `bash -n` on each changed Bash script |
| Runtime or common logic covered by host C11 tests | Build and run the affected `tests/test_*.c` files with `gcc -std=c11 -Wall -Wextra -Werror` and the needed include paths and sources |
| Python host tools, MTP, shader, movie, NUP, ZBIC, BNTX or RomFS workflows | `py -3 -I -B -m unittest discover -s tests` |
| Desktop release, payload or packaging workflow | After building, run `scripts/test-appimage.sh <AppImage>` or `python3 -I scripts/test-windows-bundle.py <Windows ZIP>` on the corresponding platform |

If the toolchain or hardware is unavailable, report the blocked commands, the reasons and the checks you ran when you deliver the change.

## Engineering invariants

- **SD swap and logging.** Keep the demand queue ahead of prefetch. Flush
  dirty slots before reading them and during shutdown. Keep the log
  session alive through file close. Fire Emblem and Persona 3 Reload
  opt in to `gpu_cold = on` and `memory_pack_burst = auto`. Preserve
  urgent reclaim for failed maps and rapid drops in free memory.

- **Large modules (v0.1.4.1).** Keep the launcher heap at 48 MiB and the NPDM system reservation at 24 MiB. Stream NSO input through 64 KiB and keep the decoded arena as LZ4 history. Test both ends of each text span against its assigned executable area, including return branches. Keep hooks, alias cleanup, RX permissions and hidden ranges in sync with the layout.
- **Profile checks.** Exercise FXAA 3.11 Console, 5-Tap Catmull-Rom, FSR 1 (EASU-only) and the 250/192/160/128 MiB Fire Emblem audio pools when editing presets. For Persona 3 Reload, cover Unreal archive extraction and the TXQ `.b` depth query in translator self-tests. Keep local key files outside the tree.
- **Public tree.** Never commit keys, game code or data, game icons, logs, `.env`, `private/`, `data/`, `external/`, `games/*/local.ini`, `games/*/copied.json`, files larger than 4 MiB or machine-specific user paths. Game `title_id` values may appear only in `games/` and in unmodified upstream files under `third_party/`. See `scripts/check-public-tree.sh` for the checks. Keep hard-coded `title_id` values, fixed game addresses and game-specific parameters out of `src/runtime/` and `src/game/`.
- **Game threads.** Keep `GAME_THREAD_OBJS` and the NVN, movie and vdec game-thread paths independent of newlib and libnx thread state and blocking locks. Keep `-mgeneral-regs-only -fno-tree-loop-distribute-patterns` for `GAME_THREAD_OBJS` as set in `app/Makefile`. Preserve the per-object flags for the NVN and media FP/NEON paths. Return the appropriate error type for unimplemented operations and log each kind of operation only once.
- **Lazy physical memory.** Keep the `o2n_gb` 16 MiB fault-remap reserve when backing deferred `svcMapPhysicalMemory` allocations. Partial unmaps must preserve the surviving pages and invalidate overlapping finalized-pool notes. Keep protection for reused backing until a full chunk is unmapped.
- **Display and VI lifecycle.** Keep the `__nx_win_init` and `__nx_win_exit` wrappers in `app/Makefile` so launch does not open a premature VI layer. Open the boot console lazily on error or early stop. Keep `vi:u` in `config/game.npdm.json` and reuse the compatible `DkSwapchain` in `nvn_dk.c` (`g_sc_cache`) across same-layer window reopens to avoid startup flashes.
- **Wrapper NACP and native video bridge.** Keep `fix_nacp` in `scripts/pack-game.py` widening `SupportedLanguageFlag` at `0x302C` to `0x0000FFFF` and filling empty title and publisher slots so the wrapper inherits the console language. Keep cross-queue texture cache invalidation for vdec native images (`include/o2n/vdec_native.h`) through `g_native_tex_ver` and `DkInvalidateFlags_Image`.
- **Licenses.** Keep the MIT-licensed implementation in `src/borealis_notify/` for Settings and the GUI, and exclude Borealis's upstream GPL-3.0 notification manager. The GPL-2.0 `hacBrewPack` uses Mbed TLS 2.16.12 and runs as a standalone tool. When adding or changing a statically linked library, update the inventory in `scripts/collect-licenses.py` and the license coverage in `third_party/licenses/`.
- **Internationalization.** Keep the keys and format placeholders in the `en-US` and `zh-Hans` JSON files in sync for both UIs. Keep translation lookups and formatting in the C++ UI layer so `src/common/` remains portable C, free of Borealis and C++ internationalization dependencies. In desktop `zh-Hans` mode, try the system Simplified Chinese fonts first, then other CJK fonts and the Borealis fonts. On Switch, prefer the system Simplified Chinese fonts and their extensions in `zh-Hans` mode.
- **Shaders.** When changing `tools/shaders/uam/o2n-uam.patch`, update the last entry in `tools/shaders/uam/changes.json` and its rules for which shaders are affected. Compare old and new compiler output with `o2n_uamcheck.py`. Keep the all-module cache invalidation for the Maxwell `ISCADD.PO` signed-product fix (`43e3240feb0a9a98`), since optimization can introduce the affected multiply. The runtime checks `shaders.fix.pack` first. When updating the main pack, verify that the old patch pack has been removed.
  - For every `shader_swap` or `shaders.fix.pack` optimization, provide a deterministic `prepare_shaders.py <glsl_dir> [--out <dir>]` with no copyrighted game GLSL. Generate replacements locally from the user's own translated dump. Keep generated files private. After translation, `o2n_shbuild.py` runs the script for unresolved replacements and writes to the work directory. Missing `@option` swaps warn and skip unless `--strict-swaps` is set. Missing unconditional swaps always fail.
- **Attachmentless image stores.** Keep the patched deko3d null color target for draws without color or depth attachments. Preserve graphics image-store cache writeback before dependent work. Use `dksh_edit` to classify possible Maxwell image and global stores at shader load. Reuse `copy_barrier` synchronization only when its completion and cache effects cover the next operation. The NVN boot checks cover array-layer stores and sampling, primitive IDs and the signed vertex remainder used by HBAO.
- **Game profiles and caves.** Follow `docs/profile.md` when adding keys to `profile.ini`, `patches/*.ini` or an ignored `local.ini`. Put version-specific changes in `versions/<version>/`. After editing `asm/*.s`, regenerate the matching INI with `python3 -I scripts/o2n_cave.py <source.s>` and run `make check-cave`.
- **Releases.** Before tagging a `v*` release, add the matching `## <version>` section to `CHANGELOG.md` and run `scripts/release-notes.sh v<version>`. Linux x86-64 releases target Ubuntu 22.04, with symbol version ceilings of glibc 2.35 and `GLIBCXX_3.4.30`. `o2n-uam` must never link against `jemalloc`. You can use `--allow-libs` for local packaging tests on newer distributions.

## Code, Git and session handoff conventions

- Use GNU11 for runtime C and C11 for Settings C. Keep the `o2n_` function, `O2n` type and `O2N_` macro prefixes, and `#pragma once` in headers. Use C++17 and keep the `o2n::gui`, `o2n::ui` and `o2n::desk` namespaces. Keep `-fno-rtti -fno-exceptions` on Switch runtime C++ objects. Run Python CLI tools with `python3 -I`. The C# translator targets `net10.0`, enables `AllowUnsafeBlocks` and disables nullable analysis.
- If older documentation disagrees with the build, follow the root `Makefile`, `scripts/` and `.github/workflows/release.yml`. The current tree has removed the `make check` and `check-build` targets mentioned in `third_party/deko3d/README.md`.
- Never run `git commit` or push automatically. Run `make check-public` before committing. Write commit subjects in English in the imperative mood, following the project's existing style.
- At session start, read [handoff.md](handoff.md) for the working-tree state, latest hardware results and active blockers. Keep the handoff current and compliant with `scripts/check-public-tree.sh`. Omit machine-specific paths and game `title_id` values.
