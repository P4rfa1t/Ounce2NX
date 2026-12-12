# Ounce2NX development handoff

Snapshot as of 2026-12-12. Read [AGENTS.md](AGENTS.md) for development rules and run commands from the repository root.

`v0.1.4` points to `6f7e4c8` on `main` and includes Plan A and Plan B.
The Maxwell compiler fix (`7749df3`) and attachmentless image-store runtime
fix (`ca0583b`) landed after the tag. The follow-up needs the rebuilt runtime
and shader pack together.

Automatic HOME icon extraction, packaging and the standalone Settings NRO
release asset remain paused alongside other game profile work. The original
working files and ignored game settings have a verified local backup.

## Large module verification for v0.1.4.1-r1

The fork release tag uses the `-r1` suffix to distinguish it from upstream.
The runtime version stays at `0.1.4.1`. All 20 host C11 tests and 150
Python tests passed before packaging.

The patched devkitA64 build has GNU ID
`496b7c7a9b405dfc5876282484ace542d1c8e856` and a 24 MiB NPDM reservation.
The launcher heap remains 48 MiB. Compressed NSO segments use a 64 KiB
input window and decoded output for matches. Raw reads go to the arena.

The host loaded, hash-checked, scanned and rewrote all four Persona 3
Reload modules from update 262144. The images total 168.5625 MiB.
The two patch areas bound branch spans to 10.37, 96.70, 17.62 and
15.18 MiB in load order. The six Fire Emblem images retained their
offsets and trailing patch area. No geometry shaders appeared among
1,945 translated shaders, so the patch needs no folding sidecar.
Verify both titles on Switch 1 before claiming gameplay compatibility.

Use the Unreal archive extractor and translator format 4 for Persona 3
Reload, including TXQ `.b` depth queries. Fire Emblem defaults to a
250 MiB audio pool and also offers 192, 160 and 128 MiB. Check dialogue
and scene transitions when trying the smaller pools.

## Stage 2 runtime and shader optimizations

The `integrate/upstream-v0.1.4.1` branch carries four changes on top of
`648ca23`. Settings and the Fire Emblem profile offer FXAA 3.11 Console,
5-Tap Catmull-Rom and FSR 1 (EASU-only). EASU-only keeps edge analysis and
writes the upscaled result directly to its target, skipping RCAS. The
embedded SDR and HDR shaders compiled with patched `o2n-uam`.

`o2n_xlate glsl --relax-frag-precise` and the equivalent worker option
permit contraction in eligible fragment FP32 add and multiply chains.
The pass keeps precision for depth, integer and address dependencies,
and vertex and geometry stages. On a synthetic fragment shader compiled
with Windows `o2n-uam` `43e3240feb0a9a98`, strict and relaxed both used
4 GPRs and 6 SASS instructions, excluding scheduling words and padding.
The FFMA count changed from 0 to 1.

The scratch Fire Emblem run translated the same extracted jobs in strict
and opt-in modes and compiled both with Windows o2n-uam
`43e3240feb0a9a98`. Maxwell SASS counts omit NOP padding and scheduling
words. Every measured module used zero scratch bytes.

| Loaded fragment shader | GPRs, strict to opt-in | SASS instructions, strict to opt-in |
| --- | --- | --- |
| Deferred Lighting `483e0c58e2da6484` | 160 → 160 | 4511 → 4511 |
| Deferred Lighting `88d7f48d93663021` | 160 → 160 | 4488 → 4488 |
| Deferred Lighting `5d2e3e3ccfabc61b` | 160 → 160 | 4453 → 4453 |
| Deferred Lighting `173d95cb07426281` | 160 → 160 | 4038 → 4038 |
| Deferred Lighting `cbf185d2a91a6f42` | 160 → 160 | 3999 → 3999 |
| Deferred Lighting `5a58439ca7b47135` | 160 → 160 | 3999 → 3999 |
| HBAO `b6726be4afc44691` | 43 → 43 | 314 → 314 |

The 128-GPR Deferred Lighting and 40-GPR HBAO goals remain open.
The Windows translator self-test passed both the fragment precision and
Persona 3 Reload TXQ and computed bindless regressions. Format 4
invalidates cached translator output. Desktop shader jobs can use a pack
with individually reported failures after the pack and its geometry
folding sidecar are written successfully.

Packed RomFS uses one 256 KiB static read-ahead window. Sequential small
reads can refill or reuse it within the same chunk. Seeks, large reads,
contention and speculative-read failures use direct IPC as needed.

The NVN service can pre-map fully resident `0x24` pools under the
512 KiB default `O2N_NVN_PREMAP_CAP`. It skips managed returnable pages
and pools with cut mips, and checks available memory before mapping.
It admits up to eight attempts per frame within a 2 ms start budget,
with up to eight pending maps. Unclaimed maps age out after four frames
and can be discarded under pressure. Frame pacing logs report maps,
promotions, drops and skips. The 2.72 MiB repeat-map example exceeds
the default cap.

Pools flagged `0x21` at 32 MiB and up report their size, slot generation,
creation frame, most recent observed texture and draw or dispatch frames,
active mapped texture count, finalization frame and the reason they
remain live or were released. Snapshots run every 300 frames and on OOM
reclaim. A frame of -1 means the event has yet to be observed.
GPU-computed bindless accesses are outside the draw observations.
A seamless-transition replay on Switch 1 is pending.

The Switch build uses patched uam and a 24 MiB NPDM reservation.
The Settings NACP reports version 0.1.4.1. The Windows translator was
published self-contained with .NET 10.

The public-tree check, both UI translation checks, 16 caves, runtime
linker map license check, 18 host C11 tests, 149 Windows Python tests,
translator self-tests and byte-format checks passed.

## Stage 1 upstream integration

This branch merges upstream v0.1.4.1 with the fork's Maxwell compiler fix,
attachmentless graphics image stores, Fire Emblem AA and upscalers, and
six separately committed follow-ups for memory, reclaim, GPU and DSP
telemetry, Fire Emblem audio, bindless translation and Unreal extraction.
The HOME icon, standalone NRO release asset and other game profile work
remain paused in the original checkout.

The combined runtime keeps the 128 px setting and wide-texture rule from
upstream alongside the fork's power-of-two mip-cut guard. Command-memory
spills share the existing 160-byte object with callback enable flags and
skip counters. Cached swapchains honor the configured image count and
reuse a successful fallback for compatible reopens. Geometry shader
folding and render conditions share replay with attachmentless targets and
image-store writeback. The GPU span index records offsets for coalesced
blocks as well as ordinary blocks. The extractor cache uses format 5 so
existing format 4 extractions pick up loose GLSLC shaders and archive
fallbacks. The translator output remains format 3.

The devkitA64 Docker build produced the runtime NSO and 24 MiB NPDM
with `uam-kind = o2n`. The GNU build ID is
`b61c0b54afc00dfa580b1eb245b6bc022a9054f6`. The Borealis Settings NRO
built with `switch-glm`, and its NACP reports 0.1.4.1. The Windows
UCRT64 desktop GUI build also passed.

The public-tree and i18n checks passed, as did all 16 generated caves,
17 standalone C11 tests, 149 Windows Python tests, the translator
self-tests and the runtime linker map license check. The host texture
test covers the 128 px setting, elongated textures and the power-of-two
guard. Switch gameplay and hardware boot self-tests for the combined
runtime remain pending.

## Plan A runtime memory work

Plan A defers the 64 KiB interior of free game alias mappings from 1 MiB onward, or for smaller requests under memory pressure. The boot self-test enables the path before the game thread starts. The gate budgets 16 MiB for fault remaps, requests early reclaim below 64 MiB, and reports logical coverage separately from backing. Explicit unmap handles partial chunks and invalidates finalized-pool notes. Prior pool reuse still protects the data.

The host C11 regression models the two adjacent scene mappings and verifies they need only 72 KiB eagerly. The boot self-test covers deferred backing, a CPU fault and a partial unmap. The Plan A Switch runtime built in `devkitpro/devkita64:latest` with patched `o2n-uam`. The runtime linker map license check passed, and the v14 NSP was built and installed on Switch 1 through DBI MTP before the source version bump.

## Repository and build snapshot

| Item | Status at handoff |
| --- | --- |
| Branch and version | `main`. Source version `0.1.4` in `include/o2n/version.h`. The lighting fixes follow the `v0.1.4` tag. |
| Latest verified Switch runtime | `build/o2n-game.nso` is 1,244,151 bytes. The devkitA64 Docker build used patched `o2n-uam` `43e3240feb0a9a98` and `uam-kind = o2n`. |
| Latest Fire Emblem lighting test | Switch 1 ran runtime `04ddfc483537d641` and recompiled shader pack `a14cf17a6ea2d87d`. Indoor SSAO and Obelisk Sanctuary lighting passed. Extended gameplay testing is pending. |
| Prior Switch runtime (Plan A, v14) | `build/o2n-game.nso` was 1,235,873 bytes before the `0.1.4` bump. DBI MTP installed the v14 NSP for testing with the 256 px split RomFS and v13.2 `shaders.fix.pack`. |
| Latest Switch Settings (scene AA and upscale) | `build/Ounce2NX.nro` is 2,823,092 bytes. GNU build ID `b0d8b7e101244407544ca3db0ef21d580eca37f8`. SHA-256 `aac9385da63a5bac81378a5bd55f579503835b1aa0cd3be35c35b9d89b9f1fb9`. Built in devkitA64 Docker. |
| Prior Switch runtime (scene AA and upscale) | `build/o2n-game.nso` was 1,231,564 bytes. GNU build ID `dd457f5d62a67d6170863845ce8d8e9ad9e1bd08`. SHA-256 `e88450662bd7648771ff5335c6b1eed42fa2f5dc8859412cc59d082c058c3e49`. Built in devkitA64 Docker with `uam-kind = o2n`. |
| Prior Switch runtime (v11) | `build/o2n-game.nso` is 1,218,618 bytes. GNU build ID `0917e44f347e3e63a2deb637df9a49185980e828`. SHA-256 `b0161407cf81f32b4e376dc53c441d82b98f0b16cdde859e93261a083adaa91b`. Built in devkitA64 Docker with `uam-kind = o2n`. |
| Prior Switch Settings (v11) | `build/Ounce2NX.nro` is 2,822,884 bytes. GNU build ID `e47d81cea64d584ef5f579b378fc7892484791d2`. SHA-256 `6599de27161858c8fc8ad76fcbb4d37819dca0ace9667f432264c3a82d40dbd0`. Built with Borealis in devkitA64 Docker with the 128-swap parser and the `256` texture-size choice. |
| Fire Emblem NSP (v11) | `Fire Emblem Fortunes Weave.nsp` under the local `O2N_OUTPUT` titles directory is 1,346,776 bytes. SHA-256 `a7e87d07d5d5109dd74d532efd4ce898e8da9bc1a18c3257338d67ecc42b04d0`. The pack receipt matches v11 and all three local NCA payload hashes passed. DBI SD Card install returned exit code 0. |
| Switch 1 display-slimming run (v10) | Runtime log ID `99c739267cbc5db7`. The display-slimming self-test passed on Switch 1. |
| Remotes | `origin` is `https://github.com/P4rfa1t/Ounce2NX.git`. `upstream` is `https://github.com/traumzip/Ounce2NX.git` |
| Local PR branches | `pr/fix-bindless-txq-size` and `pr/shader-perf` |
| Runtime for earlier timeout reproductions | Build `b4bdd27d05d501d1` corresponds to the runtime source in `0270305`, with `uam-kind = o2n`. The local NSO was 1,180,135 bytes and its verified SHA-256 was `61ee010e00c0fa59134cc93ffa830275c71baa77dd9ede2710d79153b0e4b9b2`. Both Switch logs identify that runtime by build ID |
| Diagnostic runtime tested on Switch 1 | GNU build ID `f46e19e1090a8853cbbed0bdd9d4dedb25cdc57a` (log prefix `f46e19e1090a8853`). The 1,194,411-byte `build/o2n-game.nso` has SHA-256 `d6963b1d4254d1f88c436c64f524bf6dbf0452a55f185a125ef542c563839fe3`. Built from the uncommitted diagnostics on `dc6ee34` with `uam-kind = o2n` |
| Earlier runtime with tight mip mappings | The NSO was 1,195,064 bytes. GNU build ID `b61a092d7b459703f2128d551d5093a664c1c4f3`, SHA-256 `5afdc4f64ea06047285f82b35fd5751966425de47f792fedd43cfdf5824e727d`. Built in devkitA64 Docker with `uam-kind = o2n` and the Linux compiler stamped `9e21c614a274679b`. |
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
| `dc6ee34` | Update development guidelines and handoff for the runtime changes |
| `7022266`, `96ed2e9`, `6386453` | Add GPU timeout diagnostics, fix the `uam` `CFGIterator` epilogue, and record the game UBO texture binding findings |
| `97321ad`, `7cd1568` | Restrict `texture_size` mip cuts to power-of-two textures and top up failed-map reclaims with finalized-pool data |
| `7aacf49`, `42aebed` | Add scene anti-aliasing and upscalers, KPKA and UE Pak shader extraction, and host tooling updates |
| `26c0fdd`, `ce8a93a` | Add the tracked Fire Emblem profile and patches, then update the README and handoff |
| `221d46e`, `e8a5d4d`, `6f7e4c8` | Add lazy physical backing and offline BNTX trimming, then bump the source version to `0.1.4` |
| `7749df3`, `ca0583b` | Fix Maxwell signed multiply lowering and support attachmentless fragment image stores with cache writeback and boot readbacks |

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

Local WIP consists of `games/fire-emblem-fortune-s-weave/game.ini`, `games/pragmata/`, `games/stellar-blade-complete-edition/` and `games/the-legend-of-zelda-ocarina-of-time/`. Leave them unstaged and outside the release commits.

## Scene AA and upscaling

- SGSR 1, NIS and cubic B-spline upscaling run in one pass each. SMAA 1x
  uses scene-resolution edges and analytic coverage weights before
  neighborhood blending. The runtime checks RGBA8 and tone-mapped RGBA16F
  on first use of the respective format.
- The tracked Fire Emblem profile exposes SMAA 1x, FXAA and Off alongside
  six scale choices, with FXAA and Bilinear + sharpening as defaults.
  On-device timings for the new options are pending.
- Mesa software readback passed the runtime checks for SGSR 1, NIS,
  Bicubic and SMAA in both formats. SMAA blended 28 RGBA8 and 24 RGBA16F
  texels with no wrong pixels, including an offset crop. The three C11
  tests, 132 Python unit tests, 11 cave checks, translations, public-tree
  check, runtime license map and embedded build ID checks passed.

## Display and dynamic resolution (v9–v10)

- Switch 1 testing of Fire Emblem Update 1.1.1 on v9 confirmed that `display.w/h` reduced pool 4's first four GPU blocks from 127 MiB to 15 MiB, saving 112 MiB. The game reached at least 11,065 frames and 5,584 MiB cumulatively mapped without a crash or GPU error.
- In v9 the live controller recorded 12 down steps and 51 up steps, moving from 1280×720 to 416×234 and back up to 1152×648. DLSS network 3 kept its 1280×720 input and output. The previous hook was at the final initialization call. The NSO registers `main+0x64a660` through the function pointer loaded at `main+0x1812840` for `Gfx->PostUpdate`. Profile 5 supplies the renderer's `+0x40e8` pointer.
- v10 hooks `main+0x64a684` inside the renderer routine before it compares the pending and current sizes. The cave restores the displaced load and branches to `main+0x64a688`. Both branches fit the actual ExeFS layout, with 15.36 MiB of reach remaining after the rewrite scan and a 1 MiB reserve for boot hooks.
- The v9 display self-test mapped under 8 MiB and read back `0xffbf7f40` after drawing. Its color check stopped the test before promotion. v10 accepts one LSB of rounding in RGB, checks the deferred clear outside the slim area, requires promotion to preserve the original drawn pixel exactly, and checks that one full GPU block remains. Successful slimming and promotion messages now use info level.
- All 12 standalone C11 tests, 123 Python tests, both UI translation checks, 10 cave sources, the build-ID check and the runtime map license check passed. The INI and NSP were deployed and read back in full over FTP. The 2,998-byte `game.ini` has SHA-256 `ed143b03ae6a6027dc1be3f6d1fd4c05bb03242459f2bb7d8bd8b831fcdcae9c`.
- The v10 log pulled through DBI confirms the display-slimming self-test used under 8 MiB and passed the 4K clear, 720p draw and readback, and 4K promotion and readback with zero GPU errors.

## Fire Emblem v12 test build history

- v11 ran at 960×540 with dynamic resolution disabled. At frame 8,571 it
  failed a 3,032 KiB physical allocation with about 1 MiB free. v12 lets a
  failed-map pass top up a partial zero-page yield with finalized data,
  using one cumulative target of up to 32 MiB and the existing pause,
  resource and lock limits.
- The first v11 finalized-data report counted 33 reuse skips. The final
  cumulative count was 363 skip events, with 138 runs and 47 MiB reclaimed.
  Recreating a pool over a noted chunk marks it reused until unmap.
  A later pool can read unchanged bytes without uploading them again.
  Earlier removal of finalized data led to 45 textures reading zeros.
- NPOT mip cuts remain disabled. v11 identifies both map chains as
  `0x49` (BC4), with 13 levels each. For 5150×4840 and 5196×2776, deko3d
  level 1 starts at 13,189,120 and 8,011,776 bytes respectively, with
  81 and 82 GOBs across and a 16-GOB block height. With that height
  inherited, deko3d's cut chain has identical per-level layout. At level 5
  of a 5150×4840 BC7 image, 160×151 rounds to 40×38 blocks. The inherited
  height is 8 GOBs, while NVN's standalone size heuristic gives 4.
  Both layouts consume 40,960 bytes for that mip. At byte x=64, row 0
  they address 4,096 and 2,048 bytes respectively. The runtime inherits
  the full-chain height. The Switch 2 source mip offsets and the cause of
  the v10 seams still need a hardware or source-data check.
- The v12 Performance mode replaced the clustered-light and local-probe
  blocks with their existing empty-list paths in all 25 centered deferred shaders.
  Directional lighting, global environment, material inputs, emissive
  and fog stay active. The 30 forward entries reuse the centered 1-tap
  shaders. The hot deferred shaders go from 42,496 bytes and 166/167 GPRs
  to 17,920/18,176 bytes and 68/66 GPRs. Both contact-shadow passes swap
  to a white RGBA mask (256 bytes, 4 GPRs).
- The updated runtime, Settings and host generator support 256 shader
  swap rows. The v12 profile generated 167 rows targeting 136 unique
  replacements. Its 157-entry fix pack retained the 21 image conversions
  byte-for-byte. The profile sets 960×540, a 640×360 floor, 256 textures
  and the GPU bind cache. The runtime defaults to dynamic resolution and
  30 FPS, and the upscale group defaults to sharp.
- The per-installation `local.ini` explicitly selects
  `handheld_clocks = system`. The generator writes it to `game.ini`, so
  boot leaves the handheld APM configuration alone. The IPC bridge
  forwards Switch 2 FastLoad mode 2 as Switch 1 mode 1. v11 measured
  1964 MHz while loading and 714–918 MHz during gameplay, with memory at
  2400 MHz. These are consistent with external clock control. The log
  records the actual rates and leaves the clock tool's policy unknown.

## Fire Emblem quality settings and v11 validation

- Shadow map sizes are 1536, 768 (default), 512 and 256. The patch changes Profile 5's shadow-map side length at initialization, which both the target allocation and the texel-offset calculations use.
- At `texture_size = 256` the old mip cut could reduce the 5150×4840 world map to 160×151, exposing seams in its block-compressed mip layout. The retained v8 log reports two NPOT world-map textures totaling 27 MiB and two 1920×1080 backgrounds totaling 6 MiB. The runtime now keeps both dimensions of NPOT textures at full resolution and continues cutting eligible power-of-two textures.
- The old shadow variants kept samples from the far left of the Poisson disk and rotated those offsets per pixel. Fast now uses a fixed four-tap grid centered at the projected UV in each deferred block. Both Fast and Sharp use a centered tap in the forward blocks, and Sharp uses one centered tap in the deferred blocks as well. The existing depth comparisons and cascade selection are preserved. The verified 2D shadow lookups have zero noise-driven rotation. Deferred cubemap shadows retain their original filtering.
- The v11 profile used 110 of the 128 shader-swap slots for 25 deferred and 30 forward shaders, with 55 swaps per mode. The forward list included the four supplied keys plus 26 matches selected from retained hardware logs and the warm list because the raw v9 log was unavailable. All 110 variants compiled with zero diagnostics and valid DKSH headers. The v11 patch pack contained all 110 replacement keys and all 21 original image entries byte-for-byte.
- Profile 5's field at `+0x30` sets the character shadow map scale. The code at `main+0xc09dfc` and `main+0xc0a04c` derives allocation dimensions from the scale. The calculation at `main+0xc0a918` stores the same per-slot dimensions. The cave preserves the adjacent field and retains Half (1024) as the default. The profile enables the per-queue graphics bind cache, which omits unchanged bindings within a submission and clears at submission and device-reset boundaries.
- The two v10 GPU candidates require different changes. `6125d3ebdbf8ca8b` blends material samples and writes G-buffer outputs. `50461cd65da128e6` jitters a ray along screen-space depth for contact shadows. Neither has the Poisson cascade sampling pattern.
- DBI `s10001` full readbacks matched the new Settings NRO, `game.ini` (13,528 bytes, SHA-256 `fedbadabb4e57f9d4a467d8edd1e1dbee83ecfb3ff3c156022c6df4e2cd750d5`) and `shaders.fix.pack` (4,331,944 bytes, SHA-256 `a85af9cf0fd349a3f869bcd130d5e01ab1b4de483cb6562806b9d718cbefe045`). The v11 NSP was sent through `s10005` with exit code 0. DBI listed the installed title, then disconnected during the optional installed-NSP export.

### Windows portable bundle (v11)

The refreshed portable ZIP bundles the v11 NSO and NRO, the UCRT64 GUI and the public v11 working-tree source changes, including the host-side 128-swap limit. The isolated bundle test passed installation, PE imports, licenses, Python, doctor and the native tools. The desktop portable installation was updated and all 1,543 replacement files matched the ZIP by SHA-256. The ZIP SHA-256 is `111cb671b82f0c8a22b52e5b3dcae13da3ecfe7067c72617e8644d87ca44538e`.

## Switch 1 hardware status

The December 9–11 reports cover *Fire Emblem: Fortune's Weave* with Update 1.1.1.

### Verified on hardware

| Change | Observed result |
| --- | --- |
| VP9 opening cutscene, build `ee72b05369542f98` or later | Held 30.0 FPS over 600/600 frames at 33.3 ms per frame, with zero black frames and zero deko3d errors. |
| Wrapper language selection, build `258c20124d4a727f` or later | `GetDesiredLanguage` returned `"zh-Hans"` automatically without a manual language override. |
| Startup flash, build `3f0e7e8f5eb19f72` or later | The user confirmed the flash was gone. `window 1` reused the cached swapchain across a window reopen. |
| Post-dialogue 147 MiB allocation failure | With per-game `texture_size = 512` in `settings.ini`, the runtime skipped 554 MiB of larger mip levels and returned 239 MiB. It loaded pools 463–486 and reached frame 2075 with 106 MiB free and zero failed maps. |
| v13.2 `shaders.fix.pack` | Deployed to Switch 1, 754 entries and 29,850,632 bytes. Dynamic shadow-bias scaling (`1536 / textureSize(cascade0)`) eliminated black shadow-acne blotches at `Shadow map: 512` on hardware. The rebuilt non-black `spcf:perf` keeps clustered dynamic lights and local probes and skips only point and spot shadow-map taps. |
| Indoor and dungeon SSAO lighting | Runtime `04ddfc483537d641` and recompiled shader pack `a14cf17a6ea2d87d` restored the lighting in Obelisk Sanctuary and the tested indoor scenes. |

### Perceived loading time

Measured startup times were comparable before and after the flash fix.

| Interval | Before (`258c2012`) | After (`3f0e7e8f`) |
| --- | --- | --- |
| Self-test to `rtld` | 2.89 s | 2.91 s |
| `rtld` to present 1 | 4.40 s | 4.51 s |
| `rtld` to present 64 | 9.35 s | 9.41 s |
| `rtld` to present 512 | 24.66 s | 24.69 s |

Removing the boot and layer-swap flashes merged startup and the game's first 60-plus pure-black frames into one continuous black screen. The separate 4.51 s wait after dialogue in earlier runs came from the GPU timeout resolved below.

### Resolved post-dialogue GPU timeout in `uam`

On diagnostic build `f46e19e1090a8853`, per-draw checkpoints isolated `q1 list 7537 #1437623` (`DRAW prim 5 count 4`, program slot `1931`, VS `04c5d3efd8a12f18`, FS `04865110b5bd18b8`, `front 0x2010`, `CROP 0x1558`). `q2` advanced through lists `2646..2650` only after the `q1` channel fault released its fences.

Disassembly of `04865110b5bd18b8` showed `PRET 0x0000` at `0x0008`, `BRA 0x0008` at `0x1ef8`, `RET` at `0x2568` and zero `EXIT` instructions. Every fragment entered an unconditional infinite loop. This was the only shader among all 16,888 in the pack with the missing `EXIT`, `PRET 0` and `BRA 8` pattern.

In `mesa-imported/codegen/nv50_ir_graph.cpp`, `CFGIterator::search()` uses `incidentCountFwd()`, which counts all non-`BACK` incoming edges (`TREE`, `FORWARD` and `CROSS`). When the normal `END` (`TREE`) predecessor reached the exit before the early `RET` (`CROSS`) predecessor, the `TREE` edge incremented `cfgExit->tag` to `1`, below `incidentCountFwd()`. The `CROSS` edge then incremented it to `2`, failing the `tag == 1` test. The iterator skipped `cfgExit`, omitting `exportOutputs()` and `OP_EXIT` and leaving `binPos == 0`.

The `nv50_ir_graph.cpp` fix in `tools/shaders/uam/o2n-uam.patch` restores the epilogue. The rebuilt `o2n-uam` (`77016ace85149b0c`) has a matching `changes.json` rule. `tests/test_shader_perf.py` adds an early-return regression with five GLSL lines after `#version`. See [Verification and CI](#verification-and-ci) for the test and shader comparison results.

On Switch 1, deploying the minimal 10,048-byte `shaders.fix.pack` containing the rebuilt `04865110b5bd18b8` (SHA-256 `88e84ce525d33fca769175507aec6538b189bf651541662402b37ecd393f0b5c`) eliminated the post-dialogue timeout. The game passed dialogue and ran for 3,000+ frames into 3D scenes and the world map with zero GPU timeouts and zero deko3d errors.

### 3D and world-map rendering fix pending Switch 1 verification

Switch 1 screenshots show crisp, full-color 2D UI and portraits, dark 3D character silhouettes over a black background, and incorrect world-map textures. The map shows a black-and-white noise or foam texture and an orange 6×3 particle cloud flipbook sheet.

The original shader metadata and TGSI showed 23,303 regular sampler bindings from game UBOs across 1,945 shaders. The affected banks were 4, 5, 6, 7, 11, 14, 15 and 16. The packer skipped those bindings because the runtime can bind regular samplers from NVN's bank-2 driver table. The draws therefore read zero descriptors or descriptors left over from earlier draws.

The Windows translator now emits native bindless pool handles for game UBO reads, including handles encoded directly in Ampere texture instructions. Translator output version 2 invalidates older translation caches. All 22 sampled Fire Emblem shaders translated and compiled with patched uam. `04865110b5bd18b8` and `c38fb87f76956273` each have zero residual non-pool UBO sampler bindings and retain their original bank-2 bindings 0, 1 and 2. A synthetic compute shader confirmed that a handle loaded through compute's uniform address table is read from the original SSBO.

From about frame 2,700 in the same run with `texture_size = 512`, `MapPhysicalMemory(204800 KiB)` calls failed with `0x10801` as free memory fell to about 41 MiB. Reclaim subsequently stabilized free memory around 130 MiB.

### Post-world-map allocation failure

The latest Switch 1 report for `f46e19e1090a8853` with `shaders.fix.pack` found zero GPU timeouts across 3,000–4,200 frames. Around frame 2,246, both 200 MiB physical allocations failed after their reclaim waits. The log reported 554 MiB of mip levels left out, 239 MiB returned and 295 MiB pinned by GPU blocks.

The runtime now maps kept mip chains in partial GPU blocks aligned to the backing chunk, with a 64 KiB minimum. Adjacent textures and buffers use tight blocks if their normal windows intersect a recorded cut or would recommit extra memory. Reclaim checks every overlapping block, and the GPU address fallback covers all partial blocks in a window. The boot mip self-test now copies from a cut texture mapped in one chunk of a larger pool. WSL2 C11 checks passed for `test_nvn_range`, `test_nvn_fault`, `test_nvn_cmd_cb` and `test_log_and_nvn_info`. The Docker build and runtime license map check passed.

### Physical RAM exhaustion after skipping dialogue

The hardware report for `6f88bcb19b1bf45a` verified the cubemap TIC and folded affinity fixes. Skipping dialogue increased the game's mapped physical memory by 472 MiB to 4,440 MiB. Process use reached 3,276 of 3,285 MiB with 0–12 MiB free. Eight physical maps failed with `0x10801` and 128 consecutive nvdrv submissions failed with `0xd5c`. The game aborted at `sdk+0x1a5500` with `0x2f5e02`. Pool 4 held 584 MiB in partial GPU blocks and retired none. Earlier runs also recorded reuse of discarded finalized-pool data. The log reports that loss when a later pool or texture reads it.

Pool buffer reservations now mark exact 64 KiB physical chunks in a lazy bitmap. The graphics service can evict finalized partial-pool textures after four frames or one second, or after one frame or 100 ms under pressure. A failed map permits a forced pass if the urgent pass returns no physical bytes. Eviction checks bound render targets and waits for GPU fences. Retirement removes GPU block lookups and image mappings before returning whole originally empty chunks that no remaining block or live pool shares. The service logs evicted textures, retired blocks and recovered KiB.

The supervisor rings the graphics service before pausing game threads for CPU reclaim. For an OOM pass that returns less than 32 MiB from CPU reclaim, it waits up to 150 ms for GPU progress and counts returned GPU bytes before marking the pass empty. Partial GPU block creation can retry after urgent reclaim with the requested span protected. The CPU-inaccessible texture table holds 16,384 entries. Its linked BSS symbol grew from 96 to 384 KiB, an increase of 288 KiB.

The Fire Emblem ZBIC `main` NSO shows that `main+0x18102a4` and `main+0x18102b4` build the 3840×2160 pair. The constructor stores it in globals at `main+0x6467f0` and `main+0x6467f8`. `main+0x648098` and `main+0x64809c` load those globals for the two swapchain textures. `main+0x5e06c` loads the descriptor size for their texture builder, `main+0x5e19c` reloads the loop count after initialization, and `main+0x5e324` passes the texture array to the window builder. The other texture constructor reads the descriptor at `main+0x53e8c` and `main+0x53ea0`. `main+0x54058` follows the texture initialization call. One caller at `main+0x647514` uses the global dimensions. The nearby calls at `main+0x6475a8` and `main+0x647640` build their descriptors from renderer fields.

The present wrapper at `main+0x5d1c8` passes the window and a texture index to `nvnQueuePresentTexture`. The crop calls at `main+0x6498f0` and `main+0x64991c` select dimensions from two renderer field pairs. The DLSS output builder at `main+0x1913c10` takes dimensions from its own descriptor. The existing sites at `main+0xaa97ac` through `main+0xaa97cc` build and store the separate profile-5 1280×720 output and 640×360 render sizes. The disassembly did not establish that the viewport, crop and DLSS dimensions would follow a 720p allocation across all four targets. The render-size patch file and installed `game.ini` were left as they were.

### Graphics and compute push constants

The packer now retains bank 24 bindings for existing DKSH modules. The runtime records inline graphics and compute pushes for index 0, replays partial writes into separate 1 KiB banks per queue, and binds them at the slots declared in the pack. Graphics stages share one command-ordered block. Compute uploads use the shared constant ring and invalidate cached bindings on wrap. Repack the affected modules with their binding JSON to add bank 24 metadata.

The packer regression and native GCC checks passed, including a host harness with mocked deko3d calls for recording, replay, graphics uploads, and compute ring reuse. The latest Switch runtime build includes the bank 24 changes. Hardware verification is pending.

### deko3d cubemap face views

The runtime builds `o2n_dk_tic.o` from deko3d 0.5.0's TIC generator with `o2n-deko3d-tic.patch`. The patch applies the view's `layerOffset` to the descriptor address for a 2D view of a cubemap face. The NVN startup check `dk_tic_check` compares the TIC addresses for faces 0 and 2 of a 16×16 cubemap. A native GCC harness with stubbed memory and layout calls confirmed that the original generator aliases face 0 and the patched one passes the check.

The Docker build applied the patch and compiled the replacement. The linker map shows `o2n_dk_tic.o` provides `dkImageDescriptorInitialize` and excludes `libdeko3d.a(tic_generate.o)`. The runtime map license check passed. The hardware run of `6f88bcb19b1bf45a` verified the TIC fix.

### Horizon OS single-core thread starvation

`o2n_gate_fold_mask` lets workers folded from Switch 2-only cores run on multiple Switch 1 application cores, addressing starvation when equal-priority workers share a single core. The default mask uses the spare cores for equal, higher, or unknown worker priorities and all application cores for known lower-priority workers. The SVC gate uses it for folded `CreateThread` affinity and `SetThreadCoreMask` requests. The C11 affinity regression passed in WSL2. The hardware run of `6f88bcb19b1bf45a` verified the battle transition.

### v5 hardware findings and Step 2

The v5 `last.log` read back from Switch 1 identifies runtime `3d4771ef9307964d`. The pool 4 overhaul retired more than 600 MiB of churned render targets. The game reached full 3D combat and 7,618 presents before a data abort.

Step 1 is deployed on `s10001`. `shaders.fix.pack` contains the 21 shaders reported in `shader-images.txt` rebuilt with their bound `R11G11B10Float`, `RGBA16Float` and `R16Float` formats. The pack is 162,600 bytes and `shaders-warm.txt` is 17,404 bytes with 916 shader entries. Pre- and post-transfer SD readbacks of both files and the 68-byte `settings.ini` match by SHA-256. The settings readback confirms `texture_size = 512`.

| v5 observation | Step 2 change |
| --- | --- |
| `O2nGbKeep` returned 48 MiB of finalized-pool data. Later pool reuse read zeros in 45 textures. | Reclaim falls back to `O2nGbKeep` only after a failed map and an uninterrupted zero-yield CPU pass. It stops requesting fallback batches when one returns memory. |
| At 0–10 MiB free, a CPU prescan read 753 MiB across 2,357 memory queries and yielded zero. Core 0 frame spikes reached 230–242 ms. | Track CPU zero-page yield separately from GPU and finalized-pool bytes. After a yield below 32 MiB, prescan at priority `0x3B` on application cores `0x7`, even for urgent passes. Keep the urgent batch pause schedule. |
| Nine texture initializations took 1,013–1,033 ms with no reclaim progress. | Retry `o2n_gb_back` immediately when reclaim returns memory. Bound failed-map polling to nine 5 ms waits and skip the second `gpu_commit` when GPU reclaim returns zero. |
| Eight 510–796-entry submissions with flags `0x104` failed with `0xd5c` at about 486 MiB free. One present call took 559 ms. | Submit at most 256 entries at a time, route waiting to the first chunk and fence output to the last, and use scratch fence storage on earlier chunks. Retry `0xd5c` at 2 ms intervals with 16 retries per kickoff. Libnx 4.12.0 maps the logged result to `LibnxNvidiaError_Timeout`. If a chunk fails after earlier chunks landed, compact the pending entries so libnx can submit the remaining commands without replaying the accepted prefix. |

DBI installed Step 2 through `5: SD Card install` (`s10005`). A readback of the 1,332,952-byte base NSP from `4: Installed games` (`s10004`) matched every PFS0 entry name and all three NCA payloads byte-for-byte against the packaged NSP. DBI's exported NSP has its own container SHA-256 `fc4755bd9f92fb3c824b7ef39d482e464d170c8a92df2d5d80c714a96af99afb`. The v6 run below verified Step 2 in gameplay.

### v6 hardware findings and v7

The v6 `last.log` from Switch 1 identifies runtime `a77eb479f190f1d0`. It recorded 20,381 presents with zero `0xd5c` errors, zero one-second `NC_TEX_INIT` freezes and 28 frames at or above 200 ms. Retirement freed 1,378.5 MiB across 1,168 GPU blocks. The game loaded 20 of the 21 shaders in `shaders.fix.pack`.

| v6 observation | v7 runtime change |
| --- | --- |
| At log lines 1936–1943, fragment shaders `d3e4e8759508cdf9` and `22e1069408ac5b9e` read unbound bank 7 for the Volcano Eruption particle alpha fade. Stale constants could turn the blend alpha into NaN or a large value, producing opaque black quads or a white HDR blast. | Bind a single lazily allocated 64 KiB zero-initialized block for empty game UBO and storage slots, including storage bindings sourced from a UBO. Both bindings use the existing graphics bind cache and preserve missing-slot logs. |
| Log lines 1321–1933 show unordered image dispatches, including successive `ff282a018acabdf9` HDR mip passes and a draw after `6f7220a5132ba132` with only a fragment wait. | Track outstanding image dispatches per queue. Before the next image dispatch or draw, emit `DkBarrier_Full` with `DkInvalidateFlags_Image` when a compute-waiting barrier is missing. Game ordering diagnostics still run, and SSBO-only dispatches add no wait. An existing game compute wait also invalidates the image cache when an image dispatch is pending. |
| At frame 20,380 the chapter transition added about 215 MiB in `0x21` pools. Log line 16327 shows 1,046 MiB of larger mip levels omitted, 533 MiB returned and 183 MiB of whole chunks still pinned. `MapPhysicalMemory` and pool 4 recommits later failed with `0x10801` at 0–2 MiB free. | Use 256 KiB windows in CPU-inaccessible, non-virtual, non-shader pools with `texture_size` enabled and no `range_gb`. Cut textures keep their 64 KiB chunk alignment in this game. The 2 MiB lookup slots still cache one covering block, with a service-thread range-list lookup on a miss. |

The Docker deko3d 0.5.0 header at `libnx/include/deko3d.h` defines full ordering and image cache invalidation independently. The implementation prevents command prefetch across a full wait and treats L2 writeback and system-memory invalidation as separate operations. The new automatic wait uses image invalidation for GPU consumers on the same queue. [deko3d barrier implementation](https://github.com/devkitPro/deko3d/blob/v0.5.0/source/maxwell/gpu_base.cpp#L49)

The GPU span index now holds 8,192 entries with 96 KiB more static storage and retains binary-search reads. The host tests fill the index, find and remove the last span, and show that an earlier 256 KiB block leaves 11 full neighboring mip chunks available for giveback in the regression case. The v6 `nvdrv` status near the transition showed about 20 MiB available in the existing 24 MiB transfer memory. The smaller windows can increase the number of live GPU mappings, so measure driver usage and the pinned-mip total on the v7 replay.

DBI installed the v7 NSP through `s10005`. Its runtime build ID was `966d8b6bd9fb5d34edb7925576c69abda042bd5f`. After MTP reconnected, the base NSP exported through `s10004` matched all three packaged PFS0 entry names and NCA payloads byte-for-byte. The 1,332,952-byte DBI export has SHA-256 `782d4bc588cb5d7d5eed14247756c141c84566b5b3b59f9790d833c5375b9766`.

Pre- and post-install reads from `s10001` matched byte-for-byte for `settings.ini`, `shaders.fix.pack` and `shaders-warm.txt`. The settings specify `texture_size = 512` and the fix pack is 162,600 bytes. The warm file preserves the 17,404-byte prefix containing the original 916 entries, followed by 273 entries that v6 appended before the v7 install. The full 22,045-byte file has SHA-256 `18b8f1ec7ea00acd36d915602acb9a2818d67a66c5f566aa930cfcaafa454284`.

### v8 texture limit and Fire Emblem camera jitter

The runtime and Settings share the `full`, `2048`, `1024`, `512`, `256` choices. The existing mip-cut logic uses `256` directly as the longest-side limit for eligible textures. The local Fire Emblem profile defaults to `256`, and the regenerated `game.ini` includes the limit and five jitter patches. Its SHA-256 is `6dd5df991e59c5e32cefe589ec0d93ae9ee06e5ba55f701e0444a34127736432`.

The retained v6 hardware log shows DLSS network 2 evaluating at 960×540 with 1280×720 output. The single-frame stand-in used FXAA, bilinear filtering and sharpening while the 3D render size remained at 960×540. In Update 1.1.1, `main+0xab0500` computes Halton(2, 3) jitter and stores the current pair at camera offsets `+0x4c4` and `+0x4c8`. It keeps the previous pair at `+0x4cc` and `+0x4d0`. At `main+0xab085c` it subtracts the pair scaled by `(2/width, -2/height)` from the projection. The pass at `main+0xbc39a0` reads the same pair for `SetJitterOffset` at `main+0xb71130`, then `EvaluateDlss` at `main+0xb711e0`.

The tracked `37-jitter.ini` zeroes both components before their stores and projection use on the Halton and negative-phase paths. All five expected words were checked against the hash-verified, decompressed `main`. The patch retains the phase update, viewport dimensions and projection operations. Its visual effect and memory usage at `256` await Switch 1 verification.

## Immediate next steps

- Continue extended gameplay on the verified lighting runtime and rebuilt
  shaders with Plan B's 256 px trimmed RomFS. Record memory headroom, frame
  times, map seams and shadow quality, including the chapter transition
  that exhausted memory in v11.
- If more RAM headroom is needed later, investigate trimming BNTX textures
  embedded in BFRES files.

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
| `games/fire-emblem-fortune-s-weave/` (Fire Emblem: Fortune's Weave) | Yes | 2 `.s` files | 9 `.ini` files | None | None |
| `games/mariotennis/` (Mario Tennis Fever) | Yes | None | 8 `.ini` files | None | None |
| `games/pokopia/` (Pokopia) | Yes | 1 `.s` file | 12 `.ini` files | 9 `.glsl` files | None |

The table lists tracked profiles. For the local WIP profiles, see [Local untracked workspace files](#local-untracked-workspace-files).

`games/local.ini.template` lists paths for the local ExeFS, game icon, shader pack and video pack, along with clock and video preferences. Copy it into the matching profile directory as the ignored `local.ini`. The public `patches/*.ini` files load in filename order. Multi-version profiles support `versions/<version>/version.ini` and per-version `patches/`, `asm/` and `custom_shaders/` directories. Each tracked profile targets a single version. Module build IDs and expected original patch values constrain the target code. See the [profile guide](docs/profile.md).

### PC tools and scripts

`o2n_shextract.py` scans Capcom RE Engine KPKA v4 archives for SDF NVN2,
GLSLC and BNSH shaders. It also reads v2 shader archives in Unreal Engine v11
paks for LSLGS* NVN2, GLSLC and BNSH shaders. Large archives use parallel entry
ranges. Extraction cache version 3 rebuilds older indexes to pick up graphics
shaders with stage-specific LSLGS prefixes. The engine also retries extraction
when the cached shader index has only its header or is empty.

| Location | Contents and responsibilities |
| --- | --- |
| `tools/shaders/` | `o2n_cra.py` reads CRA, `o2n_shextract.py` extracts NVN2, `o2n_shbuild.py` translates, compiles and packs shaders, and `o2n_uamcheck.py` verifies incremental rules. `requirements.txt` pins `lz4` and, for Python versions earlier than 3.14, `backports.zstd`. `LICENSE-nxnative.txt` records the source. `uam/` contains `o2n-uam.patch` and `changes.json` |
| `tools/shaders/xlate/` | `Program.cs` supports GLSL or SPIR-V output and binding JSON. `o2n_xlate.csproj` defines a `net10.0` executable, enables unsafe code, disables nullable analysis and references the vendored Ryujinx code. `selftest` includes `HalfLaneTest.cs` and `PredLutTest.cs` |
| `tools/host/` | `o2n_nup.py` validates and unpacks NUP files. `o2n_movies.py` re-encodes video and builds overlay packs. `o2n_shpack.py` writes the main DKSH pack, split volumes, patch packs and storage-buffer correction tables. `o2n_bntx_trim.py` trims standalone BNTX mip chains, and `o2n_romfs_pack.py` builds split RomFS images with optional `--override` directories. `o2n_zbic.c` and `o2n_zbic.py` provide standalone ZBIC decoding and NSO preparation |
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
| `make check-public` and `git diff --check` | Scan the public tree and check patch whitespace | `git diff --check` and a fallback scan of 1,097 Git-visible paths passed. The Windows sandbox blocks Git Bash, MSYS2 Bash and WSL. |
| `py -3 -I -B scripts/check-i18n.py` / `make check-i18n` | Check translation keys, placeholders and literal lookup calls | Both UIs passed with both languages. Earlier desktop checks also matched the copied Borealis resources and project JSON to their sources |
| `py -3 -I -B -m unittest discover -s tests` | Ten modules covering Windows host tools, MTP, shader extraction and compilation, movies, NUP, ZBIC, BNTX and split RomFS | All 145 passed during Plan B validation. The release-prep Windows sandbox blocks temporary-directory and process operations needed by the full suite. All 11 BNTX and RomFS tests passed with inherited permissions on temporary test directories. |
| Standalone host C11 tests | Build with `gcc -std=c11 -Wall -Wextra -Werror` and run with the needed project sources | The lazy physical memory, reclaim and gate affinity tests passed in release preparation. The RomFS C fixture passed in the Windows Python suite. |
| `make -C app FRONT=game` and `scripts/check-build-id.py` | Build the runtime and verify the ID the boot log reads | Plan A built in devkitA64 Docker with `uam-kind = o2n`. The release rebuild follows the version bump. The earlier v11 build-ID check passed for `0917e44f347e3e63`. |
| `scripts/build-settings.sh switch` | Build the Settings NRO | Passed for v11 in devkitA64 Docker. The embedded build ID matches the linked ELF and the installed SD readback matches the local SHA-256. |
| `make check-cave` | Assemble with devkitA64 and compare generated patch INI files | All 11 cave sources matched in Docker, including the two tracked Fire Emblem caves. |
| `external/xlate/o2n_xlate selftest` or `external/xlate/o2n_xlate.exe selftest` | Half-precision lane folding, all 256 PLOP3 truth tables and operand constraints | The Windows translator passed in the portable ZIP smoke test |
| `python3 -I scripts/collect-licenses.py --check-runtime-map app/build/game/o2n-game.map` | Check that the license inventory covers every statically linked library | Passed for the pre-bump Plan A runtime. |
| `scripts/test-appimage.sh <AppImage>` | Unpack and install with an isolated temporary HOME and PATH, then check tools, licenses, Python dependencies, selftest, a DKSH sample, the uam ID and shared libraries | Passed in the GitHub Actions `appimage` job. Verify window behavior separately |
| `python3 -I scripts/test-windows-bundle.py <Windows ZIP>` | Check installation, PE imports, licenses, doctor and tools in an isolated directory | Passed for the v11 Windows portable ZIP. |
| `python3 -I tools/shaders/o2n_uamcheck.py <old-uam> <new-uam> <work-dir>` | Compare output from two uam versions to find shaders missed by the `changes.json` rules | Zero misses in a 300-shader sample for `77016ace85149b0c` |
| `python3 -I tools/engine/o2n_engine.py --repo . doctor` | Report the current checkout's tools, payload and prerequisites for each step | Passed in the isolated installation of the Windows portable ZIP |
| Byte inspection and `python3 -I -B` with `ast.parse` | Check UTF-8 without BOM, LF, final newlines, whitespace and changed Python syntax | Passed for the 19 release files, including syntax checks for three Python files. |
| `boot_stop=selftest` / `boot_stop=map` | On Switch 1, stop after the synthetic CPU self-test or at the end of mapping to isolate startup problems | Available for targeted hardware checks |
| `src/runtime/selftest.c`, `commit_boot.c`, `nvn_selftest.c` and `nvn_cstest.c` | Verify rewriting, mapping and the SVC gate, lazy memory fault recovery, NVN and compute shaders on hardware. Additional self-tests cover upscaling and YUV | The v10 display-slimming self-test passed on Switch 1. Check the v14 deferred physical memory self-test and gameplay logs during the combined hardware replay. |
| `O2N_LANG` and `O2N_UI_SCRIPT` | Verify Settings choices through the desktop test build | Native UCRT64 Settings selected `256` from `512` and saved it in `en-US`, then reloaded and displayed `256` in `zh-Hans`. |

The release workflow, `.github/workflows/release.yml`, runs manually or when a `v*` tag is pushed. The `switch` job builds the runtime and NRO in a devkitA64 container and checks patched uam and linker map license coverage. The `linux` job builds the Linux x86-64 toolkit. The `appimage` job builds and tests the AppImage on Ubuntu 22.04, with additional smoke tests on Debian 12, Fedora 41 and Arch. The `windows` job reuses the `switch` artifacts, builds the native tools and GUI in UCRT64, produces the toolkit and portable ZIP, and runs smoke tests. A tag run collects the artifacts from both platforms and creates a draft release. Manual run 47878644765 for `bb9c6c2` passed `switch`, `linux`, `appimage` and `windows` with the built Switch NSO and NRO. The `release` job was skipped as expected for `workflow_dispatch`. [GitHub Actions run 47878644765](https://github.com/P4rfa1t/Ounce2NX/actions/runs/47878644765)

## Plan B offline BNTX trimming

`tools/host/o2n_bntx_trim.py` trims standalone Switch 2 and Switch 1 archives in a
loose RomFS tree. It copies retained block-linear mip data verbatim, rewrites
BRTD image offsets and relocations, and publishes only files that shrink. Give
each run a new or empty output directory. Use `trim-dir --dry-run --verify` to
measure recompressed sizes and verify retained bytes without creating an output
tree. The `verify` command checks an existing file or tree. Zstd uses Python 3.14's
standard library or the optional `zstandard` package.

```sh
python3 -I tools/host/o2n_bntx_trim.py trim-dir romfs --out romfs-256 --max-size 256 --verify
python3 -I tools/host/o2n_romfs_pack.py romfs romfs.o2n-img --override romfs-256
```

Repeated `--override` directories replace matching base paths in order. The
last match supplies the file and size. Keep the dump, overrides and split image
in separate directories.

In Fire Emblem Update 1.1.1, all 4,564 standalone `.bntx.zst` archives passed
validation, covering 8,052 textures across 13 formats. The 256 px sparse
override trimmed 5,921 textures across 245 archives, saving 2.90 GiB compressed
and 5.01 GiB uncompressed. The repacked split RomFS image `3f14beac2a30b4d8`
contains 252,686 files in 13 chunks and occupies 24.17 GiB. The original image
occupied 27.06 GiB in 14 chunks. The new image was deployed and size-verified
on Switch 1 through DBI MTP. The existing `movies.pack` remains compatible.

## RG16F array image stores and vertex remainder

`ca0583b` binds a null color target for attachmentless draws and writes back
pending graphics image stores before dependent work. Its boot readbacks
exercise fragment stores without attachments as well as four-layer RG16F
stores, sampling and primitive IDs.

Switch 1 read back all four layers in the B store, B sample and C primitive
ID boot checks. The expected red half words now match the hardware's
truncation. In the game, Deinterleave's four R32F layers contained -20000
while HBAO's RG16F layers stayed zero even with the byte-identical B store
fragment module.

The HBAO vertex module used `ISCADD.PO` for the signed product in its vertex
ID remainder. That encoding computed `5*q + 1` in place of `-3*q`. Each of
the four resulting triangles touched the clip rectangle at one corner, with
zero covered pixels. The capture recorded the same raster state in both
passes and a different fragment image handle in slot 0. The image-store
readback ran after writeback on the same queue. The temporary register and
live array probes have been removed.

In `7749df3`, patched uam `43e3240feb0a9a98` keeps the sign on the full
product and falls back to multiplication when `ISCADD` cannot encode both
negations. Recompiling the captured vertex module changed one bit in the
DKSH. The `changes.json` entry invalidates all cached modules because the
optimizer can introduce the affected multiplication. Existing shader packs
need recompilation with that compiler, including any active patch pack.
`app/Makefile` tracks the patched compiler binary for embedded upscaler
and image-store self-test shaders as well as the `uam-kind` stamp.
Boot test D uses the same signed remainder path in a synthetic 12-vertex
draw and verifies primitive IDs in all four layers.

Switch 1 hardware verification passed. Lighting in Obelisk Sanctuary and
indoor SSAO rendered correctly with runtime `04ddfc483537d641` and the
recompiled shader pack `a14cf17a6ea2d87d`.

The devkitA64 Docker build produced a 1,244,151-byte `build/o2n-game.nso`
with GNU build ID `04ddfc483537d641fce416655438058e5dfe6aa0`.
The embedded ID, runtime linker map license inventory and `uam-kind = o2n`
checks passed. The old/new uam comparison covered 349 unique sources,
with two changed modules and zero cache-rule misses.

## Maintenance pitfalls

- **Patched uam and caching.** Game shader packs and runtime upscaling depend on the project's patched `o2n-uam`. `app/Makefile` records `uam-kind` and rebuilds the relevant shaders and `nvn_upscale.o` when switching between stock and patched uam. After changing the patch, update the last entry in `changes.json`. It uses source IDs and matching rules to decide whether to reuse cached output. Rules can match GLSL or constant data in an old module. An empty rule list means zero shaders are affected. Missing rules or an unknown compiler ID trigger a full rebuild.
- **Game threads and memory.** `GAME_THREAD_OBJS` uses `-mgeneral-regs-only -fno-tree-loop-distribute-patterns`. NVN, movie and vdec use per-object rules for FP/NEON. Game threads avoid newlib and libnx thread state and blocking locks. Return the appropriate error type for unimplemented operations and log each kind only once. The default `memory = lazy` reserves a larger virtual heap, commits memory on demand and reclaims zero-filled pages when eligible. Initialization or self-test failures fall back to the real heap. `memory = real` uses the available real heap directly.
- **FAT32 splitting and overlay precedence.** Large files in loose RomFS go in `<name>.o2n-parts/` with parts named `0`, `1` and so on. Each part is 4,294,901,760 bytes, and the final part may be shorter. Packed RomFS images use `romfs.o2n-img/manifest.ini` and the image chunks it describes. Keep that manifest and its chunks together when syncing. Shader packs use `shaders.pack` and `shaders.<n>.pack`, with a default split threshold of 3,584 MiB. `shaders.fix.pack` takes precedence over the main pack. A stale patch pack can override newer modules after a pack update.
- **Display and native video.** Keep the boot console lazy and reuse the swapchain only when the VI layer, dimensions and image count match. Native video uploads can be sampled across queues, so keep the per-queue image cache invalidation keyed to `g_native_tex_ver`.
- **Licenses and the public tree.** Both UIs use the MIT-licensed `src/borealis_notify/` to replace the GPL-3.0 notification manager. The standalone GPL-2.0 `hacBrewPack` links against Mbed TLS 2.16.12 and ships with the corresponding source. Release symbol ceilings are glibc 2.35 and `GLIBCXX_3.4.30`. `o2n-uam` must never link against `jemalloc`. The public-tree check rejects keys, game data, game icons, logs, specific private or generated directories, files larger than 4 MiB, machine-specific user paths and game `title_id` values outside allowed locations. See `scripts/check-public-tree.sh` and the [licenses guide](docs/licences.md).
- **Outdated documentation.** The header of `fetch-pfd.sh` incorrectly names bootstrap as the caller. The GUI build and packaging scripts call it. Use the root `Makefile`, the scripts and the release workflow to determine the current entry points.
- **WSL2 memory and cross-drive performance.** Large shader builds use both memory and disk bandwidth. Keep dumps and work directories on the WSL2 Linux file system when possible. If a build runs out of memory, check the WSL2 memory limit and build parallelism. Adjust `O2N_SHADER_JOBS` and `O2N_SHADER_MEM_GIB` as needed, and restart WSL if required after changing its settings.
