# Game profiles

A game profile holds everything specific to one game: its name, title ID,
the update it is made for, and its patches and settings rows. Each is a
folder in `games/`:

```
games/<folder>/
├─ profile.ini        name, title ID, version, memory, settings defaults
├─ patches/*.ini      patches and option sets, read in name order
├─ asm/*.s            cave code, turned into patches/*.ini (optional)
├─ prepare_shaders.py generates local replacements from translated shaders
├─ custom_shaders/    replacement shaders (optional)
├─ local.ini          your paths (git-ignored)
└─ copied.json        what the desktop app copied (git-ignored)
```

The files read as one: `profile.ini`, then `patches/*.ini` in name order,
then `local.ini`. A key in the wrong file stops the tools with the file and
line.

## Shader replacements

Use `shader_swap = @<option> <from> <to> [note]` for an optional replacement
or `shader_swap = <from> <to> [note]` for a required one. Both keys are
16 hexadecimal digits. If any rule requires a key, that key is required.

For every `shader_swap` or `shaders.fix.pack` optimization, include a
deterministic `prepare_shaders.py <glsl_dir> [--out <dir>]`. Derive replacements
from the user's own translated `<from>.glsl.gz` files. Check the inputs before
applying edits and write `<to>.glsl` to the requested directory. Include no
copyrighted game GLSL in the script. Keep generated sources and packs local.

The CLI and desktop app look for `custom_shaders/<to>.glsl` in the selected
`versions/<version>/` directory, the profile root and the work directory, in
that order. They also accept keys from the work directory's `shaders.fix.pack`.
If keys are still missing after translation, `o2n_shbuild.py` runs the version's
script if present, otherwise the profile's script. The desktop layout uses
`build/glsl` as input and writes to `custom_shaders` alongside `build`.

After preparation the builder checks all sources again, even if the script
failed. By default it warns on script failure and skips unresolved optional
swaps, keeping the original shaders. Missing required keys always stop the
build. Pass `--strict-swaps` to fail on script errors or any missing key.

The Fire Emblem profile uses `ibl:full` and `ibl:fast` for alternate
Queue 2 IBL compute variants. `spcf:ultra` also selects optimized
lighting and compute passes, and `ao:off` selects the ambient
occlusion stub. These are opt-in choices. Persona 3 Reload enables
`sfilter:fast`, `reflect:lite` and `gbuffer:fast` by default.
`sfilter:fast` reuses projected depth samples and weights in the
shadow and transmission filters. `dshadow:64` is an opt-in
dynamic shadow cap for Update 262144.

## A new profile

The desktop app makes no profiles: a game needs patches made for it. By
hand:

```bash
python3 -I scripts/pack-game.py new <dump>/updates/<version>/exefs "<Name>" <folder>
```

This writes `profile.ini` with a new title ID and `local.ini` with the dump
path. A new profile has no patches: whether the game runs is up to the
runtime.

## local.ini

Your own paths, never committed. Copy `games/local.ini.template` to
`games/<folder>/local.ini` and fill in what you need:

| Key | Meaning |
|---|---|
| `exefs` | the dump's `exefs` folder; the `romfs` folder beside it is used too |
| `icon` | the home-screen icon: a 256x256 baseline JPEG, at most 128 KiB |
| `shader_pack` | the game's shader pack |
| `movie_pack` | the game's movie pack |
| `ue_aes_key_file` | optional file for Unreal PAK and IoStore shader extraction, absolute or relative to `local.ini` |
| `handheld_clocks` | `retail` (default), `memory_1600` or `system` |
| `movie_size`, `movie_fps` | from older desktop apps, no longer read |
| `dlc` | a folder with the game's DLC, when they are not in `dlc/` of the dump folder |
| `dlc_off` | the IDs of the DLC not to copy, separated by spaces |

The dump must be the update the profile is made for. Its modules are
compared with the profile's `module_id` lines, and another update is
refused.

For encrypted Unreal archives, keep the key in a private file outside the
repository or in an ignored directory. The file can contain 32 binary bytes
or 64 hexadecimal digits with an optional `0x` prefix. Set only its path in
`local.ini`. The desktop app uses the profile automatically. For direct
extraction, pass `--ue-local-ini FILE` or `--ue-aes-key-file FILE` before the
three directory arguments.

For Unreal v11 PAKs, `tools/host/o2n_ue_config.py` writes a separate
configuration patch and verifies it. Choose a new output path and repeat
`--set MEMBER SECTION CVAR=VALUE` for each change. Use the archive's INI
member and section names. For encrypted input, pass `--ue-aes-key-file FILE`.
For example, `r.Shadow.TexelsPerPixelPointlight` and
`r.Shadow.TexelsPerPixelSpotlight` accept values above 0 through 2.
`r.Shadow.MaxNumPointShadowCacheUpdatesPerFrame` and
`r.Shadow.MaxNumSpotShadowCacheUpdatesPerFrame` accept integers from 1 to 64.

## Title keys

These go into the title (NSP). After a change, build and install it again.

| Key | Meaning |
|---|---|
| `name` | the home-screen name |
| `folder` | the game's folder on the SD card (letters, digits, `._-`) |
| `title_id` | the title's ID, `0100xxxxxxxxx000`. Keep it: save data follows it |
| `version` | the update the patches are made for (`0` for the base game) |
| `module_id` | `<module> <build ID>`: the code the patches are made for |
| `name.<language>` | Optional HOME title override (1–511 UTF-8 bytes). Use en-US, en-GB, ja, fr, de, es-419, es, it, nl, fr-CA, pt, ru, ko, zh-Hant, zh-Hans or pt-BR. Other slots use the default title. |
| `author`, `display_version` | shown in the title's details |
| `game_version` | the game's own name of that update (`1.1.1`), shown in the desktop app |
| `experimental = 1` | a profile still being made: the desktop app lists it only when asked |
| `overclocking = required` | the game needs the console overclocked to play well; the desktop app lists it apart (default `not_required`) |
| `save_size`, `save_journal_size` | save data sizes in bytes |

For example, `name.ja` changes only the Japanese HOME title. The packer
fills empty NACP entries with the default title and publisher before
applying overrides, so even `name.en-US` affects only its own slot.
It sets `SupportedLanguageFlag` at `0x302C` to `0x0000FFFF` for all 16
languages. Override values cannot contain a NUL byte.

## Game keys

Everything else goes to the console in `game.ini` (`sdftp.py push-ini`, no
new title needed). A key `sdftp.py` does not know stops the write, so none
is left out:

- memory: `memory = lazy | real`, `lazy_heap_mib`, `lazy_chunk_kib`;
- `hide_dlc_settings = on | off` (default `off`) hides the DLC switches in
  Settings. Version selection remains available when multiple versions are
  switchable. This leaves installed DLC and its enabled state unchanged.
- settings defaults: `performance_profile`, `render`, `dynamic_floor` and
  `texture_size = full | 2048 | 1024 | 512 | 256`. Dynamic resolution and the
  FPS limit have runtime defaults and can be set in the player's
  `settings.ini`. The upscaler comes from the default option in the
  profile's upscale group.
  Mip cuts apply only to eligible textures with power-of-two dimensions.
  A numeric texture limit drops larger mip levels from eligible textures to save memory.
  The player's `settings.ini` can override this default.
- patches, options, scene sizes, up to 256 shader swaps and GPU switches.

`audio_output_stream = on` routes one event-driven 48 kHz planar float
stream to Switch 1 stereo AudioOut. It accepts mono, stereo and six
channels. A second virtual output without an event is timed silently.
Gain stays at unity and statistics return zero. The default is off.
`tex_bind_convert = on` checks for late CPU texture writes at bind time.
`gpu_event_release = ordered` publishes bottom-of-pipe GPU event signals
after waiting for producer work and writing back its cache. Wait
comparisons and top and rasterizer releases keep their NVN semantics.
The default is `native`.

The optional `push-buffers.json` shader profile file maps compute shader
keys to `[block, count]`. Use it for verified bank 24 blocks whose first
`count` rows contain a 64-bit buffer address and a 64-bit byte extent.
The shader pack carries the layout so the runtime can map the buffer
while staging push constants. Blocks are numbered 0 through 7.

`push_buffer_rows = on` supports clients that use compute push block 1
and graphics stage blocks 1–5 for arrays of 64-bit addresses and 64-bit byte
extents. A complete block-prefix write qualifies only when each nonempty
row names a known GPU or CPU pool range. The resolver runs when a shader
binds bank 24. Other clients use the default `off`.

`bc5_block_views = on` allows a single-level 2D BC4 or BC5 UNORM surface to be used
as an RGBA16_UINT or RGBA32_UINT render or copy view, respectively. Each integer texel addresses one
complete 4×4 compressed block. The default is `off`.

`emulator_compat = on` is for playing a title on an emulator instead of a
Switch, for example Eden on Android. The runtime then loads shader programs
in forms that emulators' shader recompilers take: early returns from main
become branches to the epilogue (no `PRET`), surface loads and stores get the
`.CG` cache hint, and a barrier's zero register becomes the immediate 0. In a
compute shader, the uniform-buffer words that its global memory accesses
use as addresses are read from a constant bank instead of through global
memory, at a free binding, so that a recompiler which traces an address to
a constant bank binds the buffer it points at. Without lazy memory, which an
emulator may not support, the runtime also keeps a range at the top of the
alias region for its GPU arena and video memory and hides it from the game.
The runtime does not read the GPU driver's memory status (nvdrv GetStatus),
which an emulator may not fill in. A samples-passed counter report writes a
count that says "in view", each one larger than the one before, instead of
the GPU's count: Eden on Qualcomm, ARM and Turnip drivers writes these
counts late or drops them, and objects in view then flash. No object is then
culled by an occlusion query. A cached boot GPU test (`selftest_cache`)
still opens and closes a graphics device of its own, as a full test does:
on Eden with a Qualcomm driver, a game whose device was the first of the
process lost it some seconds into its first frames.
The default is `off`. Leave it off on a Switch.

`tiled-uploads.txt` lists compute shaders using the raw copy-batch ABI.
The shader pack marks these modules so replay can convert aligned writes
from CPU staging to block-linear virtual textures. Fills, buffers and
ambiguous texture aliases keep their original bytes.

With `memory = lazy`, the following profile keys are copied to `game.ini`.
Both experimental switches default to `off`.

- `shader_memory_compact = on | off` defaults to off. It compresses raw shader
  prefetch entries in RAM, starts code storage at 512 KiB and uses the small
  queue scratch allocation. Larger graphics shaders on the main queue request
  a separate work area on demand. Compute uses the existing dispatch tiers.
  If allocation fails the affected draw is skipped and logged. Disable this
  option to restore the pack-sized queue at startup. No SD pack change is needed.
- `zram_store_mib = 32 | 64` sets the lazy heap compression store limit (default 32 MiB).
  Pages are backed as chunks compress. With early packing and hot backoff enabled,
  the direct heap may also hold up to four chunks (256 KiB maximum) in the unused
  tail for failed restore mappings. This leaves the physical mapping reserve and SD
  swap sizes unchanged.
- `memory_pack_early = on | off` starts background LZ4 packing of cold
  `MapPhysicalMemory` chunks below 2048 MiB free. The supervisor samples
  at most once per 500 ms. Urgent reclaim and pending card reads take
  priority. Use this for games with a long menu before a large allocation.
- `gpu_cold = on | off` allows the supervisor to pack resident lazy-heap
  chunks in partially backed read-only texture pools below 192 MiB free.
  Pools must be at least 32 MiB and idle for 300 frames. Render targets,
  retained textures, unknown or live descriptors, and GPU-visible windows
  are excluded. A `backing` diagnostic alone does not establish eligibility.
  The next CPU access or GPU window map restores the needed chunks.
  Direct physical pools remain pinned. Check the periodic `gpu_cold:`
  counts and maximum chunk restore time on hardware. The runtime
  default is `off`. Fire Emblem and Persona 3 Reload set `on`
  explicitly.

With `memory_pack_early = on`, setting `reclaim_urgent_below_mib` also
allows recent physical pages below that free-memory threshold to enter
the two-sample compression check. The supervisor revisits candidates
every 250 ms under pressure. Live pool and SVC exclusions still apply.

`ram_compression = on | off` supplies the player's default for ordinary
lazy-heap compression. The supervisor waits for a nonempty heap, then
uses a separate 32 MiB address range with 8–64 KiB chunks. It packs
unchanged chunks below 512 MiB free and stops packing if system resource
headroom reaches 4 MiB. This uses direct heap mappings and the existing
unpin trampoline. The log reports startup or fallback. Physical-memory
compression keeps its independent store, compaction below 48 MiB and
optional SD spill (`memory_pack_card_mib`, default 0, threshold
`memory_pack_card_below`, default 128 MiB).

`memory_pack_burst = auto` uses recent refault and SD-read costs to
moderate low-memory packing. Failed maps and rapid drops in free memory
still allow urgent bursts. The runtime default is `off`, and the
Fire Emblem and Persona 3 Reload profiles set `auto`. See
[SD writes and memory packing](engine-switches.md) for the other modes,
swap layout and read options, and log write/sync intervals.

With SD spill enabled, the runtime accepts only
`memory_pack_card_read = blob` and `memory_pack_card_readahead = 0`.
The runtime schedules its own prefetch. Diagnostics flushes and reads back each spill to
verify its compressed bytes. Normal runs batch flushes, check the
compressed CRC on read, and check the decoded contents before restoring
the page.

With `memory = lazy`, `memory_budget` and `memory_budget_shadow` each accept
`0` (default, disabled) or 512–16384 MiB. Once the game has mapped 256 MiB
itself, `memory_budget` caps the free memory it sees at the remaining budget,
down to zero. GetInfo totals (6 and 21) stay unchanged. Used values (7 and
22) can increase so the game trims caches earlier. Allocations remain
allowed. `memory_budget_shadow` only logs what would change. When enabled,
it also supplies the logged minimum free memory.

Virtual GPU pool runs cap the normal lazy mapping headroom at 16 MiB.
`gpu_map_buffer_headroom_mib` accepts 0–1024 MiB. At `0` (default), buffers
use the usual window and stand-in behavior. A positive value lets a buffer
whose window still fails after reclaim use a dedicated block covering its
256 KiB grains, up to 256 blocks per run. The value specifies how much
memory to keep for the game, including any held reserve. Later lookups
reuse the block. The graphics service returns zero pages synchronously
and leaves compression to the supervisor.

The profiles in `games/` show them in use, each with a comment. Some of
the GPU and timing keys:

| Key | What it does |
|---|---|
| `gpu_mapped_buffers = on \| off` | The wrapper carries the profile default (normally `off`, returning GPU addresses) for older SD configurations. An explicit `game.ini` setting takes precedence. Enable only for clients that dereference ordinary mapped buffer addresses on the CPU. Each bind must then translate the pointer back to a GPU address. |
| `gpu_render_condition = on \| off` | the game's occlusion tests reach the GPU, so hidden objects are not drawn (default `on`) |
| `gpu_target_barrier = on \| off \| alternate \| smart` | Defaults to on. Off omits extra target barriers. Alternate toggles them each pacing window. Smart tracks up to 32 written storage ranges per queue and waits on overlaps, unknown reads, transfers, compute, overflow and list completion. The pacing log reports extra barriers and savings. |
| `gpu_half_rate_shader = <16 hex digits>` | Repeat up to eight times, one nonzero pixel shader key per line. Omit to disable. Matching offscreen draws run on even frames and are skipped on odd frames, counting from zero at startup. Use only for persistent secondary targets. Clears, copies and other draws still run and can erase the previous result. Window targets are excluded. |
| `gpu_bind_cache = off \| on \| alternate` | Reuse unchanged graphics bindings within a submit and merge adjacent ordinary target binds within a list. The default is off. Use alternate to compare frame pacing windows. |
| `gpu_tiled_cache = off \| on \| alternate \| mrt` | Default `off` ignores game cache actions. `on` follows them and `alternate` switches each frame pacing window. Experimental `mrt` forces caching on eligible 2D passes with at least two color targets. Check the forced pass count in the frame pacing summary. |
| `gpu_gs_fold = on \| off` | geometry shaders that only copy a triangle into several layers, such as a shadow map's, run as plain draws, which is much faster (default `on`). It uses the list `shaders.gsfold` the shader build writes next to the pack |
| `present_pacing = on \| off` | the game starts its next frame later when it would only wait for the screen, so input shows up sooner (default `off`) |
| `gpu_swapchain_images = game \| 2 \| 3 \| 4` | how many screen images the game gets (default `game`, its own count). Fewer means less input lag, and a late frame shows the last picture once more |
| `nvn_command_min = 512 \| 1024 \| 2048 \| 4096 \| 8192` | the smallest piece of command memory the game asks for at a time (default `512`) |
| `frame_steps = <module>+0x<offset> 0x<word> x<n> [max<k>]` | at a frame limit below the game's own rate, the game runs several steps of play in each frame instead of drawing frames nobody sees. It needs a hook in the game's code and changes the order of the game's logic, so it can stop a game mode; no profile uses it now (Mario Tennis Fever's frames not shown run the game's logic only instead) |

### Boot and console mode

- `selftest_cache = on|off` defaults to `on`. A successful boot GPU test
  saves its capability results in `sdmc:/switch/ounce2nx/selftest-ok.txt`.
  The full runtime build ID, firmware, output and scaling settings must
  match. Diagnostics and explicit passthrough tests always run. Geometry
  folding still runs its layer probes, and with `emulator_compat = on` a
  cached test still opens and closes a graphics device. Set this to `off`
  in either `settings.ini` or the profile to force a fresh test.
- `docked_as_handheld = on|off` defaults to `off`. Enabling it in either
  file gives the game handheld operation mode and normal performance mode
  through appletOE. The runtime still uses the real mode for output and
  clocks. The game chooses its own resolution for that mode.
- `fourth_core = service` pins the graphics service to core 3 at priority
  24 when permitted. Pending presents check again after 125 microseconds
  or when work arrives. The game stays on cores 0 to 2.

## Patches

A patch replaces one 32-bit word in the game's code or read-only data. The
old word is checked first; a mismatch stops the boot with the reason.

```
patch = <module>+0x<offset> 0x<old word> 0x<new word> [note]
```

`<module>` is `main`, `rtld`, `sdk`, `subsdk0` to `subsdk9`, or `nro<n>` for
a module the game loads later. Code that does not fit in place goes into the
code cave, module `cave`:

```
patch = main+0x<offset> 0x<old word> b:cave+0x<offset> [note]
patch = cave+0x<offset> 0x0 0x<new word> [note]
```

Longer cave code is written as `asm/<name>.s` and turned into
`patches/<name>.ini` with `scripts/o2n_cave.py`. `make check-cave` checks
that the two match.

```bash
python3 -I scripts/o2n_cave.py games/<folder>/asm/<name>.s
```

For a scene-size patch, `display.w` and `display.h` select the maximum output set by
`docked_output`. They give 1280×720 at `720` and 1920×1080 at `1080`. Use them for
allocation ceilings that must stay large enough for the display across render choices.

### Record diagnostics

A main-module `probe` note of `diag:<32 lowercase hex module ID> <label>`
selects a diagnostics-only register snapshot. Boot checks the module ID and
instruction before installing the probe. The first 256 hits per site log
thread, frame, caller and selected registers before the original instruction.
Use these standalone, without `probe_if` or `probe_values`.
For a bounded, non-nested request trace, `begin21` samples a printable path
at x21 and `bind21` associates x21 as the handle on that thread. Labels
starting with `watch19-` sample four words only when x19 matches the bound
handle. `end21` closes the matching x21 scope. The first 64 requests get
unique slots. Unrelated hits do not consume the watch limit. Large or failed
maps sample saved stack words for exact handle or resource matches.
`watch19-dispatch` captures the pointer at handle +8. `watch19-decide` logs
w9 and samples the flags at resource +12 before cleanup. `work19-in` and
`work19-out` bracket a function with x19 as resource and x29 as a stable
frame pointer. `map-worker` identifies an active frame on the mapping stack.
`init19-in/out` additionally sample the virtual target at [x8 + 0x58] on
entry and w0/w9 on exit, with x20 as object. `map-active` records the same
thread's open calls even if the frame walk is incomplete. Map scans include
request size. Compare the resource with the dispatch snapshot. A saved word alone is a clue,
not proof of ownership, and a missing match does not exclude a dependency.

`record_trace` is optional and version-specific. With Diagnostics on, the
runtime checks the ExeFS update version, the first 16 bytes of the `main` module ID and all three
instruction signatures before rewriting. Two spare probe slots are required.
An older runtime can ignore this key. Confirm both installation lines and the
`zram audit` startup message before using the results.

```
record_trace = <main-id-32hex> <put-offset> <word> <read-offset> <word> <fault-offset> <word> <index> <dest> <source> <root> <data> <cursor> <bytes> <object> <table-offset> <node-sp-offset> <inline-bytes> <stride> <exefs-version> [hold]
```

The eight register numbers denote X0 through X30. Offsets are in bytes.
The put site follows the record stores and captures index zero. The read site
follows the object load and reports a zero object. The fault site is checked
and left intact. The node array at root + table-offset has a pointer and
32-bit length. Each node ends in an external pointer, count and capacity.
Samples use the original SP. A missing header, a busy owner, an evicted sample
or a moved array can leave an incomplete history. The first publication is
keyed by address, so it cannot prove object identity across a move or reuse.

For a paired run keep Diagnostics on in both runs. The optional final `hold`
excludes chunks with retained first records from physical compression only.
`hold_skips` counts eligibility checks, not distinct chunks. Zero-page reclaim
and ordinary release still apply. Remove `hold` after the comparison. A changed
failure rate alone cannot establish data loss, since the control changes memory
pressure. Compare the publication pair, save, decode, copy, resume and current
values at matching block and event IDs. `full=0` retains only the original
16-bit check. The bounded history may no longer contain a matching restore.

## Options

An option is a row in the settings app that turns patches on or off:

```
option = <name> <on|off> <Label>
patch = @<name> main+0x<offset> 0x<old word> 0x<new word> [note]
```

A name `<group>:<value>` makes the option one choice of a row, and a label
`<Row>: <Choice>` names both. At most one choice of a group is on:

```
option = shadow:full off Shadow map: 2048 (the game's)
option = shadow:half off Shadow map: 1024
option = shadow:off on Shadow map: Off
```

For games without an upscale group, set `upscaling` in settings.ini to
`catmull_rom` for the original five-tap filter, `catrom_sharp` for the
same five taps with clamped adaptive sharpening, or `cas` for single-pass
AMD CAS scaling. CAS switches to `catrom_sharp` whenever the output area
exceeds four times the current source crop area. Exactly 4× still uses CAS.
To expose these filters in a scene upscale group, add the corresponding
choices alongside the existing options, keeping the group's default.

```
option = up:catmull_rom off Upscaling: 5-Tap Catmull-Rom
option = up:catrom_sharp off Upscaling: 5-Tap Catmull-Rom + Sharp
option = up:cas off Upscaling: AMD CAS
```

With scene upscaling or scene anti-aliasing enabled, the runtime also
recognizes the EVT166 neural compute shaders across scale presets. Direct
dispatches with verified full 2D input and output images use the scene
filter when supported. Other dispatches keep the original compute shader.

The runtime can apply FXAA, FXAA 3.11 Console, SMAA 1x or SMAA 1x Fast
before scaling. Fast searches two texels per direction instead of four.
The DLSS stand-in also applies the selected filter to a 1:1 copy. Each
filter accepts one line, optionally gated by a previously declared choice:

```
option = aa:smaa off Anti-aliasing: Forced SMAA 1x
option = aa:smaa_fast off Anti-aliasing: Forced SMAA 1x Fast
option = aa:fxaa on Anti-aliasing: Forced FXAA
option = aa:fxaa_console off Anti-aliasing: FXAA 3.11 Console
option = aa:off off Anti-aliasing: Off
scene_smaa = @aa:smaa on
scene_smaa_fast = @aa:smaa_fast on
scene_fxaa = @aa:fxaa on
scene_fxaa_console = @aa:fxaa_console on
```

If multiple lines are active, SMAA 1x wins, followed by SMAA 1x Fast, FXAA Quality and
FXAA 3.11 Console. If the game has an
anti-aliasing pass of its own, patch it off for those choices.

## Thread priorities after a graphics wait

Over a long session, a game's background threads could end up with a higher
priority than the game gave them, as high as the threads that draw each
frame. They then took CPU time from that work, and frames got slower. So
after a thread waits for the runtime's graphics helper, the runtime now
gives it back the priority the game gave it. While a background thread uses
the helper, it runs just above the game's main thread, so the main thread
never waits behind it.

If a game runs worse with this, this line in its profile brings back the
old behaviour:

```
caller_priority = current
```

## Several updates

A profile can cover more than one update of a game. Each update gets a
folder `versions/<version>/` with its own `version.ini` (its `module_id`
lines) and `patches/`; `profile.ini` then has no `version` and no
`module_id`. The update in use is the one of the chosen dump.

## What a profile may hold

Names, title IDs, offsets, patch words, shader keys, option labels and short
comments. Never the game's code or data, its icon or other art, or logs.
`make check-public` refuses images under `games/`, a committed `local.ini`
and local paths.
