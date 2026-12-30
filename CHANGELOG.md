# Changes

What each release fixes, adds, improves or removes.

## 0.1.8-r3

### Fixed & improved

- NVN: preserved active memory pool boundaries when compacting physical
  lifetimes. This fixes false stale pool errors (`0x1759`) and the black
  screens they caused. `cold_opaque_ready()` skips permanently stale units.
  Added a regression test for the unmapped `0x525000` TIC placeholder.
- GPU memory: added dedicated compressed render targets with
  `gpu_own_compression`, tightened overlap checks and added `cpu_rt_own`
  counters. Tuned block reuse (`gpu_block_reuse`), early cuts (`gpu_cut=early`)
  and barrier elision (`gpu_barrier_elide`) by game. `tiled_data=use` defers
  tiled texture conversion until first use.
- Memory reclaim: expanded SD swap to 16,384 slots. `memory_pack_card_heap`
  allows cold heap copies to spill to SD. Under memory pressure, raw pages
  can spill directly even when no compression slabs remain.
- Loading and compatibility: accelerated supported loads with hardware AES
  and 16 preallocated libdeflate decoders. Added libdeflate 1.24 and its
  MIT license to the runtime inventory. Fixed conflicts between patches
  and cached NSO rewrite plans. Older Switch firmware can fall back to
  audio renderer revision 15 when it rejects a newer revision.
- Persona 3 Reload: tuned the 64-bit UE4 build (v262144) with `targets_floor`,
  `bloom_kernel`, `prepass_opt`, `tartarus_cull`, `no_decals` and `rhi_trim`.
  Split out detached Joy-Con support. The CPU trim patch checks light
  overlaps immediately and offers optional curve and animation changes.
  The profile uses 356 of 512 deterministic shader swaps, including four-tap
  motion blur (`eae86558`) and faster decal tests and material loads in two
  six-target G-buffer shaders (`3d956b66`, `c0b1c975`). Added spill-free
  register caps in `maxregs.txt`.
- Fire Emblem: Fortune's Weave: raised `O2N_SHADER_SWAP_MAX` to 512. The
  profile uses 466 swaps. No Shadows (`spcf:noshadow`) now covers all 149
  Ultra lighting variants. Reduced clustered light mask work (`35d12d6f`)
  and cut fast specular environment lighting to 32 samples (`8f207704`).
  Both bilateral AO passes (`fa399bea`, `c3ff6328`) support three taps or
  full visibility. Vertical Gaussian filters (`08f389f5`, `9679185a`) keep
  half the tap pairs and preserve brightness. Added spill-free register
  caps and lighter post-processing options. `mblur:off` and `dof:fast` are
  the defaults. `mfilter:fast` and `fog:fast` are optional.
- The Adventures of Elliot: added recommended `settings.ini` values for
  stock clocks. `texpool:224`, `pakcache:16` and `gpu_own_compression=16`
  leave 64 MiB more RAM available during map loads.
- PRAGMATA: enabled bind caching, smart render target barriers, Z-cull
  retention and quick GPU mapping in the RE Engine profile.
- Shader tools: `o2n_shaudit.py` reports DKSH registers, estimated resident
  warps, scratch memory and instruction counts. `o2n_shbuild.py` supports
  declarative shader recipes and discards stale replacements when a recipe
  or its input changes.

## 0.1.8-r2

### Fixed & improved

- NVN: fixed black screens and GPU page faults caused by replaying interned
  `OP_VATTRIB` and `OP_VSTREAM` records. Atomic per-slot lifecycle state
  removes the spinlock contention behind observed 200–664 ms texture teardown
  stalls in `tex_fini` and `raw_release`. Switch 2 tiled `raw_swap` runs
  outside `g_raw_lock` and busy native images are torn down later.
- NVN: reduced replay CPU work with fast UBO, SSBO, vertex-buffer and vertex
  state binding, a shared GPU span cache, descriptor slot hints, interned
  vertex state deduplication, and a cached fault journal with constant-time
  `fault_sample_ubo`. Fixed signed net memory accounting for frame generation.
- Packaging and Settings: runtime-only title updates stage the current version
  in the Control NCA at `control/ounce2nx/version`. Fixed the legacy
  `settings.ini` and `settings.ext.ini` merge for diagnostics, draw timing,
  log level and video capture.
- Memory reclaim: strengthened ZRAM backoff for warm regions and pages that
  refault soon after eviction. Urgent reclaim can bypass that backoff.
- Persona 3 Reload: tuned for 614 MHz without overclocking, with a 960x540
  dynamic resolution floor. Disabled the unused sparse GPU cold pools and
  late texture mapping. Added default `scull:006`, optional `scull:008`
  and an optional 512-pixel cascaded shadow map. Added 11 deterministic
  shader swaps and 18 spill-free register caps, including 12 in the initial
  tuning pass, for shadow depth, G-buffer, fog, translucency and compute.
- Fire Emblem: Fortune's Weave: tuned for 614 MHz without overclocking.
  Ultra lighting (`spcf:ultra`) is the default and the optimized Performance 2
  preset remains selectable. The optional No Shadows preset
  (`spcf:noshadow`) covers 111 lighting variants and has English and
  Simplified Chinese labels. Skinning, lighting and post-processing shader
  swaps and register caps cover 127 pack entries with zero scratch.

## 0.1.8-r1

Integrates upstream 0.1.8, including Pokopia events and frame generation,
on-console app and title updates, and external `patches.ini` support.
Retains the 45 FPS frame generation target, vibration levels, LAN pairing,
DBI MTP direct install, complete Simplified Chinese (zh-Hans) localization,
the desktop app's "Add game..." entry and console keys copy.

### Fixed & improved

- Shader tools: guarded UAM `IADD.PO` integer folding and restored the upstream
  default `assignBarriers()`, plus `lz4_pack` and `glslc_places` in
  `o2n_shextract.py`. Unified deflate and LZ4 shader packs in `o2n_shpack.py`
  (`O2NSHPK2`).
- Runtime memory: reclaimed live alias-heap pages into ZRAM through
  `commit_live` without pausing all game threads. Fixed error handling in
  `run_unmap()`.
- NVN: converged queue and replay handling, allowed white placeholder texture
  sampling while blocking image stores, restored upstream pass timing
  (`passtime`) and loaded upscaler shaders on demand.
- Asset tools: restored `backports.zstd` support in `o2n_bntx_trim.py` and
  corrected the BNTX-only asset slimming audit.
- Desktop app: ordinary Windows MTP transfers default to raw WPD. Unified
  Windows toolkit packaging. Kept movie resolution presets and removed the
  unused WebM hardware encoder and original frame rate selectors.

## 0.1.8

Build the shader packs and titles of Pokopia, Mario Tennis Fever and Donkey Kong
Bananza again with this version.

### New

- Pokopia: in-game events now work. They open by the console's date. To run any
  event or contest right away, for example Delibird's Gift Swap or More Spores
  for Hoppip, pick it in the settings app under Game > Event.
- Pokopia: optional frame generation. To use it, choose your own Lossless.dll
  from Lossless Scaling 3.2.2 or 3.3 in the desktop app.
- Patches made by others, for example a cheat overlay's, can go in a patches.ini
  next to a game's game.ini. If they don't fit your version of the game, they
  are skipped and the game starts normally.
- Settings app: the games list shows in orange when a game was built with an
  older Ounce2NX. The version of every installed game is under Files > Details.
- Settings app: it can now update itself, under System > Update Ounce2NX. With
  Automatic update check on, it asks you when there is a new version.
- Settings app: when there is a new Ounce2NX version, you can now update your
  installed games to it right on the console. Before, you had to build and
  install each game again from your computer. Use Files > Update title for one
  game or System > Update titles for all of them. It needs the prod.keys of your
  console on the SD card. The desktop app can copy them, under Console > Console
  keys.
- Settings app: a game shows "Rebuild recommended" when its shader pack, movies
  or menu pictures are worth a new build on your computer. Files says which
  ones.

### Improved

- Pokopia: runs better in handheld mode without overclocking, at a fixed 960x540.
  Quiet places reach 30 FPS. In busy places like the town, the frame rate can
  still drop because the processor is the limit.
- Pokopia: new custom shaders for lighting, grass, anti-aliasing, brightness,
  shadows and sharpening.
- Pokopia: about 60 of the game's own shaders do less work, for example for
  fog, water, glass, effects and menus.
- Pokopia: sound, daylight and loading new areas need less of the processor.
- Donkey Kong Bananza: runs about 10% faster in busy places.
- Games start a bit faster, most of all games with loose files on the SD card.
- The log of the last crash is now kept as crash.log.
- Settings app: "Uninstall game" is now called "Remove all files". It deletes the
  game's files on the SD card, the installed title stays.
- Settings app: the choices of "4th CPU core" are now called Ounce2NX and
  Ounce2NX + game.

### Fixed

- Mario Tennis Fever: the 3D grass is now drawn.
- Pokopia: FSR 1 and Bilinear + sharpening now also work with dynamic resolution
  off. Before, they did nothing there and the picture was only stretched.
- Windows app: shader packs for Donkey Kong Bananza were missing a speed-up,
  so the game ran slower, most of all on the map.
- Donkey Kong Bananza: fixed a crash while loading after a long session.
- Donkey Kong Bananza: frame generation now also works at 1280x720 and with
  Upscaling set to None.
- Fixed black flicker in some games.
- Fixed a crash in games that use the console's built-in fonts for their text.
- Fixed a crash in some games when leaving an area.
- Fixed a crash with error 2011-0301 in games that check for a controller with
  Switch 2 vibration.
- Fixed crashes in games that use some CPU instructions the Switch 1 doesn't
  have or handles differently.
- When the GPU driver runs out of memory, the game closes before the whole
  console can crash.
- Games with very large program files no longer stop at boot.
- Some games no longer hang at the start.
- Games that save temporary files or check their memory use no longer stop at
  the start.
- Fixed a freeze in games that send a lot of work to the GPU at once.
- Fixed a freeze after about a minute in some games with Diagnostics on.
- Fixed a rare case where a game showed as corrupted after installing a newer
  update.
- Games with more than 32 DLC now get up to 128. Build the title again for it.
- A game that had an update and is installed again as a full title no longer
  asks for a software update. Install it again with the new settings app.
- Settings app: "Delete logs" now says "Close the game first" while a game is
  running. Before, it failed and told you to check the SD card.
- Settings app: removing a game's files no longer deletes its NSP in the install
  folder of the SD card.
- Desktop app: the shader step no longer stops with "Dictionary mismatch" on
  some games.
- Desktop app: the movie step also works with ffmpeg versions before 5.1.
- Desktop app: Extract now accepts NUP files that have the update packed into
  the base game.
- Desktop app: Extract now also accepts NUP files packed with LZ4.

## 0.1.7.1-r4

Rebuild shader packs when multiple control variants share the same code.
Update the desktop app and console together for LAN installs.

### Added

- Frame generation: added native frame generation and a 45 FPS target that
  presents three frames every four refreshes on a 60 Hz display.
- Game profiles: added memory and rendering options for The Adventures of
  Elliot: The Millennium Tales, including texture streaming, GPU memory
  trimming and 720p output.
- Desktop app: paired LAN installations now require confirmation for each
  title. Interrupted title builds can be recovered.

### Improved

- Game defaults: enabled Performance frame generation for Fire Emblem:
  Fortune's Weave and Quality for Persona 3 Reload. Enabled RAM compression
  (`ram_compression = on`) for Pokopia (PR #28).
- Splatoon Raiders: tuned GPU mapping and reduced memory use for reflections
  and collection pictures. Enabled Performance frame generation when the
  local network pack is available.
- Runtime memory & SD card reads:
  - Staged audio from up to four pools using 1, 2 or 12 MiB buffers and
    extended sequential read-ahead to four streams.
  - Lowered the `gpu_cold` threshold to 16 MiB for pools with flags `0x21`.
    Separated `oom_waits` from SD card restore waits and clarified the
    `lazy-heap pools` log entry.
- NVN & graphics: made GPU fence polling non-blocking, expanded the GPU
  report timestamp ring from 256 to 1,024 entries and limited the fence
  wait in `fg_free()` to 500 ms. Handled device queries `0x74` and `0x7a`
  explicitly and shared shader control-header and registration-key helpers.
- Video: reduced H.264 input slots to 1 MiB, saving 12 MiB. Added up to
  16 retries for video memory mapping under memory pressure and a fallback
  to the launcher heap for decoder output.
- Logging: writes now default to every 1 s and SD card syncs to every 2 s.
  GPU hang detection runs whenever logging is enabled.
- Packaging & CI: included converted files in SD transfers, bundled the
  matching Switch decoder source and Windows helper tools, and expanded
  CI checks. Publication checks now inspect the exact staged Git blobs.

### Fixed

- Runtime memory: released leaked ZRAM pins so pages can be reclaimed.
- NVN replay: guarded `OP_COPY_*` and `OP_CLEAR_BUF` against null or invalid
  GPU addresses and protected cross-queue bindings and presentation command
  slots. Fixed a GPU queue wait that could stall Splatoon Raiders.
- Start screen: initialized the boot window before creating the framebuffer
  to fix error `0x1759`.
- Video decoder: handled backpressure and deferred resource retirement until
  the decoder finished using the buffers.
- Packed titles & RomFS: respected the `IStorage` base offset (PR #27),
  fixed cache-key collisions between parts and clamped read-ahead to the
  end of each part.

## 0.1.7.1-r3

Build your games and their shader packs again if upgrading from `0.1.6.x`.

### Improved

- Memory reclaim, ZRAM bootstrap & critical RT recovery (`include/o2n/reclaim.h`,
  `include/o2n/zram.h`, `src/runtime/reclaim.c`, `src/runtime/nvn_dk.c`):
  - Allowed one bootstrap ZRAM slab above a 2 MiB floor when RAM holds zero
    slabs and SD card swap has room, preventing compressible-store deadlocks
    below the 16 MiB fault reserve after a full trim.
  - Shortened the graphics-requested packing interval from 100 ms to 20 ms
    below 64 MiB free, immediately waking the supervisor while still yielding
    to active SD demand reads, and trimming ZRAM slabs during emergency reclaim
    before compaction.
  - Expanded critical render-target backing retries (20 tries / 120 ms),
    rate-limited `map 0x10801` lifecycle snapshots to once per frame, and
    prioritized critical degraded textures at the head of the healing queue
    with per-frame recovery.
- Game profiles & configuration defaults (`include/o2n/config.h`,
  `src/common/config.c`, `src/runtime/boot.c`, `scripts/sdftp.py`):
  - Added `game.ini` default support for `log_level`, `console_mode`, and
    `vibration`, and restored `gpu_event_release` and `gpu_mapped_buffers`
    export in `sdftp.py` (with full tracked-profile regression coverage in
    `tests/test_runtime_wiring.py`).
  - Updated default settings and patch presets for Fire Emblem: Fortune's Weave
    (`960x540`, `texture_size = 256`, `log_level = info`, `frame_generation = off`, `spcf:perf2`, `audiopool:192`, `aa:fxaa_console`,
    `up:catmull_rom`) and Persona 3 Reload (`1280x720`, `dynamic = on`,
    `dynamic_floor = 960x540`, `texture_size = 512`, `vibration = soft`,
    `log_level = info`, `frame_generation = off`, `texpool:640`,
    `dshadow:128`, `aa:fxaa`, `up:catmull_rom`).
- Desktop app & MTP installer (`src/gui/`, `tools/engine/`, `src/mtp/`):
  defaulted newly built titles to SD card copy mode (`packed = off`) and fixed
  Windows DBI MTP commit stalls.

### Fixed

- NVN replay (`src/runtime/nvn_dk.c`): added null GPU buffer-address skip
  guards to `OP_DRAW_IDX`, `OP_DRAW_INDIRECT`, `OP_DRAW_IDX_INDIRECT`, and
  `OP_MULTI_DRAW_COUNT` so a transient OOM pool backing failure skips the draw
  instead of submitting `0x0` and faulting the GPU channel (`PROP 1`).
- Settings app (`src/settings/game_tab.cpp`): restored the Controller vibration
  (`手柄振动`) selector in Extras and the `hide_dlc_settings` behavior for
  profiles that hide DLC toggles (such as Persona 3 Reload).

## 0.1.7.1-r2

Build your games and their shader packs again if upgrading from `0.1.6.x`.

### New

- Desktop app & MTP helper: added direct NSP installation over DBI's MTP
  responder (`Install over MTP (DBI)`) with live progress reporting in
  `o2n-mtp`, `scripts/o2n_nspinstall.py`, `tools/engine/o2n_engine.py`, and
  the desktop UI (`src/gui/`), plus unit coverage in
  `tests/test_mtp_install.py`.

### Improved

- Memory / SD swap (`include/o2n/zram.h`, `src/common/zram_pool.c`):
  doubled `O2N_CARD_BATCH` from 8 to 16 (1 MiB) and raised the raw SD swap
  spill threshold from 64 MiB to 128 MiB free; incompressible chunks whose
  staging batch is temporarily full are no longer penalized with skip
  counters or 60–1800 s cooldowns, eliminating `incompressible skips`
  avalanches under sustained pressure in Fire Emblem: Fortune's Weave and
  Persona 3 Reload.
- Audio staging (`src/runtime/ipc.c`): expanded `AUD_STAGE_SIZE` from 8 MiB
  to 12 MiB so Fire Emblem's Pool 3 stays in compact staging with zero
  direct fallbacks; if a direct fallback does occur, the runtime now safely
  detaches the compact staging slot via `AUD_DETACH` after `full_ack` and
  immediately returns the 12 MiB buffer via `g_stage_free`.
- CI release workflow (`.github/workflows/release.yml`): restricted the
  `macos` job to manual `workflow_dispatch` runs so tag releases publish
  without waiting on Apple Silicon runners.

### Fixed

- Fire Emblem: Fortune's Weave (`games/fire-emblem-fortune-s-weave/`):
  fixed overbright blown-out indoor rooms under `spcf:perf2` by updating
  the 24 secondary deferred lighting shaders in `prepare_shaders.py` and
  `patches/21-shadow-filter.ini` to preserve indoor reflection probes and
  local lights instead of falling back to global sky IBL.

## 0.1.7.1-r1

Build your games and their shader packs again if upgrading from `0.1.6.x`.

### Improved

- Completed Simplified Chinese (`zh-Hans`) localization across all Ounce2NX
  Settings NRO pages and desktop settings screens (`583/583` keys in sync).
- Persona 3 Reload: optimized G-buffer foliage/material fragment shaders
  (`21c9106e641e10e9`, `e6c19d809ec7109b`, `7befb43a6ed4ebdc`) and velocity
  skinning vertex shader (`44a60258fce4d0b2`) in `prepare_shaders.py` and
  `patches/40-gbuffer.ini`, lifting Playground performance by 63%+ and
  improving Monorail pacing on Switch 1.

### Fixed

- Merged upstream `v0.1.7.1` (Donkey Kong Bananza closet/Status tab crash
  fix and Windows post-admin "Access is denied" fix).
- Restored 7 fork startup setup calls dropped in `v0.1.7-r1`
  (`o2n_reclaim_card_setup`, `o2n_reclaim_pack_setup`,
  `o2n_reclaim_set_reserve_mib`, `o2n_nvn_set_pool_share_kib`,
  `o2n_nvn_set_tex_bind_convert`, `o2n_nvn_set_push_buffer_rows`, and
  `o2n_nvn_set_bc5_block_views` in `src/runtime/boot.c`), re-enabling
  512 MiB SD swap and adaptive memory packing.
- Rate-limited `mixed pool ... skipping shader code give-back` log lines
  in `src/runtime/nvn.c` and added `tests/test_runtime_wiring.py` to guard
  against silent merge wiring drops in CI.
- Removed a duplicate `bind_ubo()` call before unaligned UBO staging in
  `src/runtime/nvn_dk.c`, and restored `gpu_target_barrier = smart` support
  in `scripts/sdftp.py`.

## 0.1.7.1

Donkey Kong Bananza: make the menu pictures again with this version, then
build the full title. Its shader pack and movies stay valid.

### Fixed

- Donkey Kong Bananza: the game no longer crashes in the closet and the
  Status tab.
- Windows app: no more "Access is denied" error after it was once started as
  administrator.

## 0.1.7-r1

Build your games and their shader packs again with this version.

### New

- Merged upstream Ounce2NX `v0.1.7` while preserving all fork runtime,
  memory, audio, video, shader compiler, and profile extensions.
- Enabled opt-in `limitlessNX` frame generation (`frame_generation = off` by
  default) for Persona 3 Reload, Fire Emblem: Fortune's Weave, PRAGMATA, and
  Splatoon Raiders.
- Allowed `lsfg_convert.py` to proceed when all 46 baked LSFG3 GLSL sources
  match the reference byte-for-byte under the fork's optimized `o2n-uam`.

### Improved

- Restored desktop app movie acceleration settings (`movie_speed` /
  `O2N_MOVIE_SPEED` and `movie_encoder` / `--hwaccel`) in the `v0.1.7` UI
  layout and engine `cmd_movies` dispatch.

### Fixed

- Restored SaltyNX / StatusMonitor FPS and resolution overlay updates on
  non-frame-generation presents (`shown_one()` in `src/runtime/nvn_dk.c`).
- Fixed wake-from-sleep crashes where a 20 s scoped graphics service timeout
  permanently latched the mailbox stuck (`src/runtime/gfx.c`), even when the
  operation completed cleanly on resume with no GPU fault.
- Restored `display.w` and `display.h` support in `scripts/sdftp.py`
  `SCENE_RE` so Splatoon Raiders packs cleanly.
- Fixed `movie_options()` argument handling in `tools/engine/o2n_engine.py`,
  `o2n_log_drain()` in `src/game/title_log.c`, `SDL_main.h` in
  `src/settings/main.cpp`, and `ST_URL`/`ST_COMMIT` parsing in
  `scripts/build-toolkit-msys.py`.

## 0.1.7

Build your games and their shader packs again with this version.

### New

- Donkey Kong Bananza: the frame rate mode "Unlocked", the new default. The
  game runs at any frame rate up to the FPS limit, at the right speed.
- Donkey Kong Bananza: the FPS limit can be any number from 20 to 60.
- Donkey Kong Bananza: frame generation. Choose your own Lossless.dll from
  Lossless Scaling 3.2.2 or 3.3 in the desktop app.
- Desktop app: versions for Windows and for Macs with Apple silicon (beta).
- Titles hold the game's files. "Runtime only" keeps them on the SD card, as
  before.
- Titles: when only Ounce2NX changed, the app builds a small update that
  installs over the title on the console.
- Desktop app: install a title over USB or the network. The Console page
  features a standalone NSP installer for Ounce2NX titles and normal games.
- Desktop app: checks your dump for missing files before a title is built or
  copied.
- Settings app: Install a title, from your computer or the SD card. It takes
  Ounce2NX titles and normal games, updates and DLC, and removes the old
  version completely.
- Settings app: Transfer files shows the SD card on your computer over USB.
- Settings app: a Language setting for each game.
- Settings app: Check files finds missing and damaged files of a game.
- Every title shows a start screen while the game loads. A setting turns it
  off.

### Improved

- Desktop app and settings app: a new, clearer layout.
- Desktop app: ffmpeg and .NET are included, so you no longer install them
  yourself.
- Shader packs build faster, especially on computers with little free memory.
- Games take less space on the console: shader packs are compressed, and
  converted movies, menu pictures and shaders replace the originals.
- Donkey Kong Bananza: a higher and steadier frame rate.
- Donkey Kong Bananza: fewer stutters when memory gets low.
- Donkey Kong Bananza: the render resolution and upscaling settings also
  apply to the map.

### Fixed

- Donkey Kong Bananza: the game stayed at 20 fps after a heavy scene.
- Some crashes when a game ran out of memory or started too many threads.
- Desktop app: titles you had built were missing after updating the app.

### Removed

- Donkey Kong Bananza: the frame rate mode "Hold 30 fps". "Unlocked" replaces
  it.

## 0.1.6.3-r2

### New

- SD swap can use a sequential log layout (`cardlog`) with configurable
  read granularity, read-ahead and warm-page ordering.
- `memory_pack_burst = auto` adapts packing bursts to compression,
  recent refaults and SD read time. Fire Emblem: Fortune's Weave and
  Persona 3 Reload enable it by default.
- Persona 3 Reload: `@sfilter:fast` shares depth samples and weights
  between the projected shadow and transmission filters. The v262144
  profile also offers an optional 64-pixel dynamic shadow cap.

### Improved

- NVN classifies potential image and global-memory writes once when it
  loads a Maxwell shader (`dksh_edit.c`). Read-only SSBOs and attachmentless
  draws without stores no longer trigger unnecessary `img_barrier` waits.
- NVN batches eligible 2D `Tex2Tex` copies across scissor and depth-range
  changes. Copy-engine-only runs can skip the full exit wait, and depth copies
  and 2D batches can reuse synchronization already covered by `copy_barrier`.
- NVN defers and deduplicates `rt_bind`. During `OP_WAIT` and `OP_FENCE`
  replay, producer prefixes flush early and consumers skip redundant
  cross-queue waits when completion or a prior acquire covers the signal.
- NVN throttles Queue 2 `oq_end()` probes, breaks down time spent outside
  draws, and reports cross-queue waits by producer and consumer.
- NVN reduces CPU replay work for direct and indexed draws, uniform
  buffers, program and vertex buffer binds, and caches recent mapping
  lookups in `o2n_spanset_find_span`.
- Shortened the emulated compare-and-swap and tick-scaling stubs. SVC
  diagnostics use sharded counters to reduce contention.
- SD swap batches dirty-slot flushes and merges duplicate demand reads
  ahead of prefetches. Runtime logging batches SD writes and syncs
  (`logflush`) and uses a dedicated session when available. Regular
  reclaim limits peer pauses to 2 ms slices.
- Fire Emblem: Fortune's Weave: optimized Queue 2 async compute shaders
  for diffuse and specular IBL, spherical occlusion masks, cubemap
  relighting and the auto-exposure histogram under `@ibl:full`,
  `@ibl:fast` and `@spcf:ultra`.
- Fire Emblem: Fortune's Weave: added an `@ao:off` stub and optimized
  `@gbuf:fast` G-buffer and vertex passes and `@spcf:ultra` forward and
  full-screen deferred lighting hotspots. The new replacements use no
  scratch memory, including the Queue 2 compute shaders.
- Persona 3 Reload: enabled `gpu_cold = on` and expanded `@reflect:lite`,
  `@gbuffer:fast` and `@contact:off` hotspot coverage. The updated
  shaders and the new `@sfilter:fast` replacements use no scratch memory.
- Settings localizes option groups, labels and notes for Fire Emblem:
  Fortune's Weave and Persona 3 Reload in English and Simplified Chinese.
  Persona 3 Reload hides its DLC switches.
- Shader builds account for translation options and program links in
  incremental work and validate shader headers and translator job inputs.

### Fixed

- Added null and bounds checks across runtime, NVN, memory management
  and Settings. NVN validates replay records, checks texture generations
  before reusing slots, and keeps borrowed service arguments alive until
  timed-out requests finish.
- Persona 3 Reload (v262144): hardened render-list growth by checking
  both resize paths and recomputing reserve counts from worker headers.

## 0.1.6.3-r1

### New

- H.264 playback adapts decoding speed across three tiers, `NORMAL`, `FAST`
  and `TURBO`. `TURBO` uses `AVDISCARD_ALL`.
- H.264 playback can scale 720p video to 1080p when the decoder configuration
  or `movie_h264_scale_1080p` requests it. `o2n_i420_to_nv12_scaled` uses
  AArch64 NEON to accelerate scaling and format conversion.
- Stall diagnostics sample active game threads at 300 ms to help identify
  the cause of half-second stalls.

### Improved

- Merged upstream releases v0.1.6.1 through v0.1.6.3 from `traumzip/Ounce2NX`
  and ported the P0 runtime improvements from `arthur-moebios/Ounce2NX`
  with additional null checks.
- SD reads take priority over ZRAM pack-store writes. The runtime batches
  log flushes and loads shader lists on a background thread.
- `nvroom` keeps spare nvmap handles available and shares texture window
  blocks. It checks the allocation category before sharing a block.
- Shader code block allocation no longer blocks when free memory hits zero.
- When memory is low, `MapPhysicalMemory` reduces the zero-page scan size
  in stages from 64 to 32, 16 and 8 MiB. It still runs a full scan if
  memory runs out or a mapping fails.
- ZRAM throttles reclaim when free memory is plentiful and applies a
  30-second cooldown when a reclaimed page faults back in quickly.
- NVN caches mapping ranges to avoid repeated lookups.
- Persona 3 Reload (v262144): optimized the Velvet Room's 6-MRT G-buffer
  and shadow dithering. Reducing atomic operations in the compute shader
  cuts instructions and waits by 38%.
- Persona 3 Reload (v262144): `movie_h264_scale_1080p = on` is now the
  default so offline 720p USM videos play fullscreen without stride or
  UV artifacts.
- Fire Emblem: Fortune's Weave: optimized multiple 5-MRT G-buffer passes
  and `@spcf:ultra` deferred lighting shaders. The shaders use no scratch
  memory and preserve local lighting in caves and character shading.

### Fixed

- Persona 3 Reload (v262144): added bounds checks when inline render lists
  grow to accommodate more 40-byte entries.
- H.264 playback could incorrectly drop from `TURBO` to `FAST` when packets
  took 22–26 ms to decode.
- Pokopia: saving in DLC areas could fail with a free storage error, and
  the game could crash right after saving.
- Donkey Kong Bananza: banana icons in text could appear as red balloons
  or flat shapes. The game could also crash at the menu.

## 0.1.6.3

Build your games again with this version.

### Fixed

- Donkey Kong Bananza: the game crashed at its menu with 0.1.6.1 and
  0.1.6.2.

## 0.1.6.2

Build your games and their shader packs again with this version.

### Fixed

- Donkey Kong Bananza: banana icons in text showed as red balloons or flat
  shapes.

## 0.1.6.1

Build your games again with this version.

### Fixed

- Pokopia: saving in the DLC areas failed with "not enough free storage
  space".
- Pokopia: the game could crash right after saving.

## 0.1.6-r1

### New

- Persona 3 Reload (v262144): a balanced preset and new shadow options.
  `scull:004` culls small dynamic shadow casters globally. All three paths
  that read the radius threshold clamp it against device profile overrides.
  `dshadow:128` and `dshadow:256` cap dynamic shadow resolution.
- Persona 3 Reload: `camp_rt:540` scales down the Camp SceneCapture target.
  `PostLoad`, `InitCustomFormat`, `InitAutoFormat` and `ResizeTarget` now
  keep capped render targets from reverting to 1080p.
- Persona 3 Reload: UE4 settings for half-resolution Capsule Shadows
  (`r.CapsuleShadowsFullResolution=0`), `r.TranslucencyLightingVolumeDim=24`
  and `r.StaticMeshLODDistanceScale=1.15`. Both mode commands are patched
  to keep the lighting volume at 24.
- Physical page restore diagnostics count waits on `pause_lock`,
  `peer_pause` and `phys_owner`, report the last peer handle and result
  and count priority demotions for starvation relief (`demotes`).
- `scripts/sdftp.py` writes explicitly configured `handheld_clocks` to
  `game.ini`, including the official `retail` profile (460.8 MHz).

### Improved

- Persona 3 Reload: offline optimization across the full shader library
  brings `gbuffer:fast` to 288 variants. All 317 shader swaps fit within
  the runtime limit and use no scratch memory.
- Persona 3 Reload: 4-tap `ao:fast` uses 27.8% fewer instructions.
  `reflect:lite` skips unnecessary work early in the second pass,
  `contact:off` covers 17 variants and `post:fast` simplifies post-processing.
- Fire Emblem: Fortune's Weave: `spcf:ultra` now covers all 25 deferred
  shaders and more forward variants. With expanded `gbuf:fast` coverage,
  the profile uses 380 of 384 shader swaps and no scratch memory.
- Kept the fork's runtime memory, NVN upload, shader packing and game
  profile extensions when merging upstream v0.1.6.

### Fixed

- Games could stall at 0% GPU usage when threads competed to restore
  physical pages. Starvation relief now lowers thread priority to 59
  within NPDM limits without taking a lock or sleeping with `g_pause_lock`
  held.
  Pauses use interruptible 1 ms slices and non-urgent background reclaim
  yields. Other threads stay isolated throughout each ZRAM restore.
- Games could run out of memory with ZRAM swap on the SD card. Normal
  spills now keep 512 KiB of spare ZRAM slabs and preserve `freed_chunks`
  so allocation guards cannot stall compression under memory pressure.
  The 16 MiB fault-remap reserve stays intact.
- Fire Emblem: Fortune's Weave: character faces looked too dark indoors.
  All 89 `ultra_forward()` shaders now use local environment probes and
  honor special character lighting modes (`fp_c6.data[19].w`) again.
- Fire Emblem: Fortune's Weave: cave walls could turn black. All 127
  `spcf:ultra` shaders (25 deferred and 102 forward) now use local dynamic
  lights and local environment probes again in caves and indoor scenes.
  The 25 deferred shaders still skip shadow map sampling for local point
  lights and spotlights.

## 0.1.6

Build your games again with this version.

### New

- Experimental Mewgenics support.
- Pokopia 3.0.0 support.
- DLC support: DLC from your own dump, a folder or a NUP file, goes to the
  SD card with the game.
- Settings app: Console mode tells a game it is in handheld or docked mode,
  whatever mode the console is in. Handheld is the default, also on a
  docked console.
- Settings app: Performance profile picks each game's clocks in handheld
  mode.

### Improved

- Donkey Kong Bananza: the ground draws faster.
- Desktop app: the shader step finishes sooner when a game is built again.

### Fixed

- Donkey Kong Bananza: the game crashed or loaded forever on the way to
  the next layer.
- Donkey Kong Bananza: 4GB consoles ran out of memory after moving to the
  next layer.
- Games started in English on consoles set to Portuguese, Korean or
  Chinese.
- Desktop app: building the NSP failed with key files from newer dump
  tools.
- Desktop app: copying a large game over FTP could fail with a time-out.

### Removed

- Desktop app: the Handheld clocks choice. Performance profile in the
  settings app replaces it.

## 0.1.5-r2

### New

- Inline 3D fullscreen depth copy and nearest-neighbor scaling shader for `ZF32`
  (`0x34`) depth textures with Zcull coherence across 1:1, 1/2 and 3/4 ratios
  (boot self-test gated).
- Dual-file fork settings protection (`settings.ini` + `settings.ext.ini`) so
  saving with an official or third-party `Ounce2NX.nro` does not reset
  fork-extended vibration, upscaler, texture size or AA options.
- Deterministic local shader preparation (`prepare_shaders.py`) for Persona 3
  Reload (27/27 zero-spill swaps) and automatic post-translation execution in
  `o2n_shbuild.py`, with graceful warning/skip for missing optional `@option`
  swaps unless `--strict-swaps` is passed.

### Improved

- Bypass Copy Engine handoffs for eligible standalone 2D color format-converting
  blits (`RGBA16F -> R11G11B10F`) and accept base views with zero counts and
  linear/sRGB `RGBA8` aliases.
- Enable `gpu_target_barrier = smart` in Fire Emblem: Fortune's Weave and
  Persona 3 Reload profiles, deduplicate missing vertex buffer warnings and trim
  replay CPU checks.
- Wire Persona 3 Reload Wave 2 zero-spill shader swaps (`reflect:lite`,
  `contact:off`, `gbuffer:fast`) and update `README.md` with verified `v0.1.5`
  Switch 1 results.

## 0.1.5-r1

### New

- Experimental game profiles for Orbitals and PRAGMATA.
- Fire Emblem: Fortune's Weave shows its Japanese, Simplified Chinese or
  Traditional Chinese title on the HOME Menu. New graphics options are
  `spcf:ultra`, `gbuf:fast`, `ibl:fast`, `ao:off` and `temporal:off`.
- Persona 3 Reload: updated patches and a choice of 600 or 640 MiB for
  streaming textures (`texpool:600` or `texpool:640`). New graphics
  options are `reflect:lite`, `gbuffer:fast`, `post:fast` and `trans:fast`.
- Settings NRO: Half, Low and Fitted Soft controller vibration settings.
  Fitted Soft reduces strong pulses and fades out lingering vibration.
- Desktop app: check how much space smaller textures could save, limit
  their size in the next copy and choose an H.264 hardware encoder.
- Games can use a local `hwopus` audio client. GameChat and virtual
  display requests now have offline stubs.
- Game profiles can set `gpu_mapped_buffers = on` for games that use
  mapped buffer addresses as CPU pointers.

### Improved

- Maxwell 2D `SrcCopy` avoids Copy Engine waits for whole-image copies
  that do not overlap. At startup the runtime copies and reads back
  RGBA8, RGBA8_SRGB, R16F, R8 and ZF32 depth images separately.
  Formats that fail the check still use the Copy Engine.
- Fewer repeated requests to look up buffers in shared memory pools.
  Each window can pin up to 128 ranges without locks, including whole
  blocks checked for overlap with display memory.
- Dynamic resolution is less likely to stay at its lowest setting.
  Only consecutive late frames add to the overhead estimate, up to an
  eighth of the frame budget. Each timely frame halves it. Resolution
  rises one step after 8 frames below 89% of the budget and targets 91%
  when it drops.
- NVN frees texture slots in constant time with an atomic bitmap and
  delays splitting command lists during Copy Engine batches. Replay
  reuses validated shader and graphics storage buffer (SSBO) bindings.
- Game profiles can swap up to 384 shaders. The Ryujinx translator and
  `o2n-uam` handle packed 16-bit floating-point maths more efficiently.
- The runtime uses LZ4 on the CPU to reclaim RAM and reads ahead when
  games stream files from packed RomFS images.
- Updated English and Simplified Chinese menus in the Settings NRO and
  desktop app.

## 0.1.5

Build your games again with this version.

### New

- Experimental Donkey Kong Bananza support, overclocking required.
- Mario Tennis Fever: the reworked fps limiter is back.
- Dynamic resolution recovers faster after a heavy scene.
- A 4th CPU core setting for every game: the runtime, or the runtime and
  the game, can use the console's fourth core.
- RAM compression setting: when memory runs short, memory the game is not
  using is packed away, so large games fit in the Switch 1's memory.
- Games with tens of thousands of data files are packed into a few big
  files on the SD card, so copying them is much faster.
- Desktop app: the movie pack is checked for missing movies.
- Desktop app: missing shader packs and movie packs are shown as a
  warning.
- Desktop app: games show their version, such as "Version 1.1.1".
- Desktop app: games that need overclocking are listed separately.
- Desktop app: the shader pack build shows how long it has left.
- Desktop app: the movie pack build shows how long it has left.
- Desktop app: movie re-encoding picks up where it left off.
- Desktop app: experimental games are shown by default and can be hidden in
  Settings.

### Improved

- Less CPU work for every frame, and the CPU and GPU wait on each other
  less.
- Fewer hitches while a game streams in data or runs low on memory.
- Shaders load faster from the SD card.

### Fixed

- Mario Tennis Fever: game work queued in a frame that was not shown was
  lost. After Play again, this made the talking flower in the corner of a
  match too big for its box.
- Dynamic resolution got stuck at the lowest resolution.
- Crash reports were garbled when several threads crashed at the same
  time.
- Stray effects and wrong colours where a game draws only some colour
  channels.
- Several freezes and crashes when memory runs out during loading.
- Textures that could turn white when a game loads a large area.
- A rare freeze while a game loads.
- More Switch 2 graphics features work, where they used to do nothing or
  crash a game.
- Desktop app: pressing Stop showed an empty error message.
- Desktop app: tasks started together could show the wrong busy state.
- Desktop app: Stop could be ignored while a task was starting.
- Desktop app: Setup showed outdated runtime info after switching
  checkouts.

### Fork features retained

- **New game…** creates a profile from a dump or NUP. Game-specific
  patches still need to be written by hand.
- Movie checks and resumed encodes use the selected size and frame rate.
  The default is 1280x720 at 30 fps.

## 0.1.4.1-r1

Rebuild the runtime and recompile existing shader packs with the updated
`o2n-uam`. Refresh or remove an older `shaders.fix.pack` when installing
the rebuilt pack.

### Fixed

- The v0.1.4.1 fork streams compressed NSO segments through a 64 KiB
  buffer and reads raw segments directly into the arena. Allocation and
  SD read failures have separate diagnostics.
- Large module sets can use executable stub areas on either side of the
  images or next to individual modules. Small layouts keep the original
  trailing area. Host checks cover Persona 3 Reload and Fire Emblem.
- Persona 3 Reload shader preparation handles Unreal archives and TXQ
  `.b` depth queries with computed bindless handles. Translator cache
  format 4 invalidates older output.
- The Maxwell `ISCADD.PO` lowering in `o2n-uam` now preserves the sign of
  integer products by negative constants near powers of two. The compiler
  change invalidates cached shader modules. Embedded upscaler and image-store
  self-test shaders rebuild when the patched compiler changes.
- Fragment `imageStore` works in draws without color or depth attachments.
  The runtime binds a null color target and writes back pending graphics
  image stores before dependent work. Boot readbacks cover array layers,
  primitive IDs and signed vertex remainders.
- Switch 1 hardware testing verified the indoor and dungeon SSAO lighting
  fix in Fire Emblem: Fortune's Weave, including Obelisk Sanctuary.

### New

- Fire Emblem: Fortune's Weave offers 250, 192, 160 and 128 MiB audio
  pools. The allocator probe reports live and peak use, and the wrapper
  handles a missing sound archive before dereferencing it.
- Settings and Fire Emblem offer FXAA 3.11 Console, 5-Tap Catmull-Rom
  and FSR 1 (EASU-only) for lower-cost AA and upscaling.
- Shader extraction reads encrypted Unreal PAK v11 and UE 4.27 IoStore v3
  archives with a key file referenced by the local profile.

### Changed

- The wrapper uses a 24 MiB system reservation and a 48 MiB launcher heap.
  VP9 decoder buffers use short-lived mappings, and shader packs with no
  reported graphics scratch use a 2 MiB scratch allocation.
- The boot reclaim probes report failures before entering the game. Sparse
  physical unmaps skip holes and preserve surviving boundary pages.
- Resident GPU blocks can be coalesced. The frame log distinguishes backing
  from nvmap time and records depth and overwritten render targets.
- The Audio DSP probe reports pool acknowledgements and voice spans for
  both the legacy and 0x188-byte voice layouts.

## 0.1.4.1

Build your titles again for this version.

### Fixed

- Mario Tennis Fever: in a tower stage the next opponent could stop coming
  in, and the stage could not go on. The reworked 30 fps limiter caused it.

### Changed

- Mario Tennis Fever: the reworked 30 fps limiter is turned off, so no game
  mode can get stuck from it.
- Mario Tennis Fever: **Nearby shadow map** now starts at Off again.
- Mario Tennis Fever: **Texture detail** now starts at 512 colour.

## 0.1.4

Build your titles again for this version.

### New

- Experimental Fire Emblem: Fortune's Weave profile for Update 1.1.1.
  It includes live dynamic resolution, shadow map sizing, shadow filter
  and Performance lighting options, character shadow atlas scaling, a
  contact-shadow toggle and a camera jitter patch.
- SMAA 1x scene anti-aliasing and single-pass SGSR 1, NIS and Bicubic
  upscaling alongside Bilinear + sharpening, FSR 1 and Bilinear.
- Offline BNTX mip trimming for standalone Switch 2 and Switch 1
  `.bntx` and `.bntx.zst` archives. The split RomFS image packer accepts
  `--override` directories with replacement files.
- Shader extraction from KPKA v4 and Unreal Engine v11 Pak archives,
  native bindless UBO sampler translation and a standalone host ZBIC
  decoder (`o2n_zbic`).
- New **Texture detail** setting for Pokopia, Fast Fusion and Mario Tennis
  Fever: how sharp the game's textures are. Lower settings leave more
  memory free. Pokopia was stuck with blurry textures before and can now go
  up to Full. Pokopia starts at 128, the other two at 512.
- Games that check whether an object is hidden behind others can now skip
  drawing it. Before, everything was drawn, which cost graphics time.
- Mario Tennis Fever keeps full game speed at any frame rate. At 30 fps it
  no longer draws an extra hidden frame each time, which cost a lot.
- Mario Tennis Fever: shadows are drawn much faster.
- Mario Tennis Fever: lower input lag. Each frame starts just in time
  instead of early, and fewer finished pictures wait in line for the
  screen, so your button presses show up sooner.

### Fixed

- Game wrappers inherit the console language by filling all supported
  NACP language slots.
- The `o2n-uam` `CFGIterator` preserves the epilogue on early returns.
- The runtime removes startup display flashes and uses the native VP9
  bridge to supply decoded frames to game textures.
- Runtime `texture_size` mip cuts now apply only to power-of-two textures.
- Pokopia: blocky clouds in the sky and blocky cloud shadows on the ground.
- Desktop app: some typed paths to the keys or game folders were not found,
  such as paths in quotes, paths starting with ~, or Windows paths in WSL2.
- Shader packs: some shaders could not be translated and were missing from
  the pack (P4rfa1t).
- Shader packs: shaders stored as separate files in a game's data were not
  found, so some games' packs missed them.
- Building from source: the setup check now asks for devkitPro's switch-glm
  package. Without it the settings app did not build.

### Changed

- Large `svcMapPhysicalMemory` allocations are backed on demand. The
  runtime reserves 16 MiB for fault remaps, triggers reclaim below 64 MiB
  and can top up a reclaim with finalized-pool data while protecting
  reused backing.
- Oversized 4K display targets start at 720p and promote automatically
  when needed. Profiles can use up to 256 shader-swap slots.
- Faster movie re-encoding with speed controls, split RomFS image support
  and improvements to the Windows portable bundle and WPD MTP transfers.
- Mario Tennis Fever: **Nearby shadow map** now starts at 512 instead of
  Off.

## 0.1.3

Build your titles again for this version.

### New

- FXAA for games that use DLSS. The Switch 1 can't run DLSS, so the
  runtime replaces it with a plain upscale, and these games had no
  anti-aliasing. A game's profile can now turn on the runtime's FXAA
  there, as an Anti-aliasing setting.
- Fast Fusion: new setting **Anti-aliasing**, with Forced FXAA (the
  default) or Off.
- New render resolutions 704x396, 576x324 and 448x252, also for Lowest
  resolution.
- Settings app: **Reset to defaults** on each game's page.
- Remove a game's files from the SD card, or uninstall it, from the
  settings app or the desktop app.
- Each game keeps its own logs.

### Fixed

- Mario Tennis: **Forced FXAA** now stays on when the resolution drops.
  **Off** turns FXAA off everywhere.
- Continuing a stopped shader build no longer translates every shader
  again.

### Changed

- New defaults: Lowest resolution 704x396 in all three games, and
  Upscaling Bilinear + sharpening in Mario Tennis and Pokopia. They apply
  to a new install or after **Reset to defaults**.
- The desktop app asks you to build a title again only when the
  runtime's code changed, not after every update.
- The desktop app says when a shader pack you picked yourself needs
  building again.

## 0.1.2

### Fixed

- Some shaders drew wrong in every game. In Fast Fusion the desert track
  covered the race track.

### New

- Building a shader pack again after an update builds only the shaders
  that changed.
- New setting **Rebuilds**: write the whole pack again, or only a small fix
  pack.

### Removed

- Fast Fusion: the Parallax depth setting.

## 0.1.1

### Fixed

- Fast Fusion: a crash after a race.

## 0.1.0

- First release.
