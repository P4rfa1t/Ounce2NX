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

## Frame generation target

For a profile that offers frame generation, set `frame_generation_target` to
`60` (default), `45`, `30` or `auto`. The 45 FPS target uses three pictures
per four 60 Hz refreshes with a repeating 1, 1, 2 refresh hold cadence.
The phase continues between game presents. The player's settings can override
the profile default. It also supports `frame_generation_delay` and
`frame_generation_pace`.

Fixed `60` uses the game's present interval, as in upstream v0.1.8, in
both Performance and Quality. At interval 2 the normal path schedules one
intermediate picture and one game picture after warm-up, even if the game
runs below 30 FPS. It does not force 60 distinct pictures per second. GPU
budget estimates and missed refreshes do not disable it. Loading pauses,
UI exclusions, history resets, optional pacing and error handling still
apply. A slow GPU can reduce native throughput or increase latency. Counts
in the log do not measure panel flips.

`30` leaves interval 2 alone and selects every other refresh at intervals
3 and 4. `auto` targets 60 at interval 2 and 30 at intervals 3 and 4, not
an intermediate 45 based on GPU load. Interval-1 fill still uses timing
feedback. Check `presents with generated frames` and the counts of generated
and original pictures in the frame pacing log.

`45` is a separate extension. With fixed cadence, immediate mode keeps the
current original at the end of each steady interval 2 or 4; delay mode keeps
the previous original at the beginning instead. At interval 3 the four-refresh
cycle crosses input boundaries: nine pictures in twelve refreshes, not all
four original slots. Holds alternate between 16.67 and 33.33 ms on a 60 Hz
screen, not a uniform 22.22 ms.

## GPU replay and block reuse

- `gpu_block_reuse = on|off` lets the runtime retain pitch mappings of
  finalized CPU-accessible ranges in the lazy heap. The address, size and
  flags must match. A game with a zero-sized lazy heap cannot reuse blocks.
  The “made new” count records cache misses before allocation.
- `shader_2pass = original horizontal vertical` requests two blur passes.
  This enables `gpu_2pass_blur` by default. An explicit `gpu_2pass_blur = off`
  disables it regardless of line order. Set it to `on` to enable it explicitly.
- `shader_split = original pass1 pass2 ...` runs two to eight passes in order.
  An original can occur only once across both replacement directives.
- `gpu_unseen = on|off` enables checks for draws completely overwritten later.
  Each `unseen_cover_ps = pixel vertex` identifies a full-coverage shader pair.
  List each pixel key once. The runtime still checks draw state and dependencies.
- `gpu_quad_clear = on|off` defaults to `off`. Each `quad_clear_zero = pixel vertex`
  certifies a constant transparent-black fragment shader and a vertex-ID-only
  four-vertex triangle strip covering the full screen. Only list verified pairs.
  Without a pair the draw stays unchanged. The runtime requires a single RGBA8
  target, full viewport, scissor and write mask, no blending, depth or stencil,
  and no observable shader stores or queries. `gpu_quad_clear` counts clears.
- `gpu_present_direct = on|off` defaults to `off`. For a full, matching RGBA8
  image with no active postprocessing, skip self-copies (`gpu_present_direct`)
  or copy directly into separate swapchain storage (`direct_copies`). Other
  presents retain their ordinary filtering and synchronization.

Each of the four repeatable directives accepts up to 16 entries. Use nonzero
16-digit hexadecimal keys throughout.

`shader_skip = [@<option>] <key> [note]` tells replay to omit a draw when its
original vertex or pixel shader key matches, even if a `shader_swap` is active.
Write up to 64 entries with nonzero 16-digit hexadecimal keys. `write-ini`
preserves the option gate in `game.ini`, and the runtime resolves it against
the player's choice or the profile default at launch. An ungated entry is
always eligible. Use only keys whose every use is safe to omit, including any
shader stores or other draw effects. Active queries, render conditions,
transform feedback, diagnostic capture and UI mask capture preserve the draw.
The periodic `shader_skip_draws` counter counts omitted NVN draw commands.

## Declarative shader recipes

Define replacements in `recipes/*.txt` with a header
`= <destination> vert|frag|geom|comp from <base|-> [registers N]`.
Use a translated base key or `-` for an empty source. Assemble zero-based
`start count` slices and literal `+line` additions in order. Without either,
the builder copies the whole base. Then use `@before line` or `@after line`
followed by additions, or `@replace old => new` for exact whole-line edits.
An empty replacement deletes the line. Reference the destination in
`shader_swap`. The replacement inherits the original bindings. The lowest
register cap wins. Recipes override cached sources and write generated GLSL
under the work directory’s `custom_shaders/recipes/`.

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

A `stock.tsv` row gives an original shader key and a register cap (zero
uses the compiler default). The builder asks the profile generator for
`--stock-only` keys and checks that each replacement retains the original
fragment or compute stage. Elliot guards four compute passes before any
indirect access or atomic update. Three tables begin at bank 3 word zero
and contain three, three and two rows. The fourth begins at word six,
after native handles, and contains fifteen rows. For nonempty buffers the
guard returns before accessing a base below the first GPU VA region
(64 MiB). Empty rows and valid 64-bit bases remain unchanged. Addresses
above the floor and native handles still require valid mappings. Skipping
a pass can leave output stale, so check the scene for missing draws.
The generator verifies normalized source digests before writing any
replacement. Original translations and bindings stay intact. An SD `shaders.fix.pack`
takes precedence over a wrapper's embedded patch.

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
| `icon_dir` | optional local directory of `icon_<NACP language>.dat` JPEGs for runtime-only wrappers; missing languages use `icon_AmericanEnglish.dat` or `icon` |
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
  `texture_size = full | 2048 | 1024 | 512 | 256 | 128`. Dynamic resolution and the
  FPS limit have runtime defaults and can be set in the player's
  `settings.ini`. The upscaler comes from the default option in the
  profile's upscale group.
  Runtime mip cuts apply only to eligible textures with power-of-two dimensions.
  A numeric limit selects a smaller existing mip level where possible.
  Short chains and long strips can remain above the selected limit.
  See the [texture proposal](texture-optimization.md) for examples and offline checks.
  The player's `settings.ini` can override this default.
- patches, options, scene sizes, up to 2048 shader swaps and GPU switches.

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

`tiled-uploads.txt` lists compute shaders using the raw copy-batch ABI.
The shader pack marks these modules so replay can convert aligned writes
from CPU staging to block-linear virtual textures. Fills, buffers and
ambiguous texture aliases keep their original bytes.

With `memory = lazy`, the following profile keys are copied to `game.ini`.

- `gpu_channel_entries = 2048 | 4096 | 8192 | 16384 | 32768` sets a game
  queue's driver command-list ring (default 32768). The runtime halves the
  request down to 2048 if the driver refuses.
- `gpu_queue_memory = fixed | x2 | x4 | x8 | x16` controls a game queue's
  initial deko3d command memory after heap sizing (default x8). Fixed uses
  2 MiB for the first queue and 256 KiB for the others. The multiplier is
  applied to the game's request, with those floors and an 8 MiB ceiling.
  The deko3d queue may still grow its command memory on demand.
- `gpu_ring_spill = on | off` controls adaptive command-ring spill slices
  (default on). When off, a busy submitted slice must retire before reuse.
  Recording a list larger than the ring fails instead of overwriting it.
- `gpu_queue_scratch_kib = 0 | 8..128` caps the first queue's scratch per
  warp in KiB. Zero (default) keeps the budget selected from the shader pack.
  Check the graphics and compute maxima in the NVN log before lowering the cap.
  Graphics shaders above it are skipped. Larger compute shaders can still use
  a separate queue within its supported limit.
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
  every 500 ms, or every 250 ms below 350 MiB. Below 200 MiB it can also
  pack eligible data from finalized pools. Urgent reclaim and pending card reads take
  priority. Use this for games with a long menu before a large allocation.
- `shader_code_giveback = on | off` defaults to `on`. Set it to `off` to
  keep the original shader bytes when a game reuses its code storage.
  Even with `on`, pools cached by both CPU and GPU keep their contents if
  larger than 64 MiB or once used for other data. Lossless reclaim still applies.
- `gpu_cold = on | off` allows the supervisor to pack resident lazy-heap
  chunks in partially backed read-only texture pools below 192 MiB free.
  Pools must be at least 16 MiB and idle for 300 frames. Render targets,
  retained textures, unknown or live descriptors, and GPU-visible windows
  are excluded. A `backing` diagnostic alone does not establish eligibility.
  The next CPU access or GPU window map restores the needed chunks.
  Eligible physical pools can also supply generation-checked cold chunks.
  Check the periodic `gpu_cold:` counts and maximum chunk restore time on
  hardware. The runtime default is `off`. Persona 3 Reload sets `on`
  explicitly; Fire Emblem sets `off`.
- `gpu_cold_pools = on | off` defaults to `off` and requires `gpu_cold = on`.
  For eligible GPU-only physical pools of at least 256 KiB with a single-level
  first texture, the runtime reserves a sparse GPU address and maps the
  textures in 64 KiB runs on use. Below 768 MiB free, idle pools can shed
  their mappings after all queues complete. Under pressure the supervisor
  prioritizes full unmapped chunks for compression and SD swap. Both
  sparse paths accept generic block-linear assets in `0x21` pools. In
  `0xa1` pools they also exclude renderable formats and storage images.
  Compressible textures and depth targets keep ordinary mappings.
  The `NVN: cold pools` log separates mapped GPU bytes from cumulative
  `net_reclaimed_mib` after compression slab costs. Restores can cause stalls.
- `gpu_late_textures = on | off` defaults to `off`. Other eligible pools,
  including small and mipmapped textures up to 16 MiB per image, can defer
  block creation until first use or idle graphics service time. Idle work
  requires normal pressure and free memory at or above both 512 MiB and
  `reclaim_urgent_below_mib`. Their GPU
  addresses stay stable across descriptor copies. Once mapped, these blocks
  stay until pool retirement. The `NVN: late textures` log counts texture
  creations and pool warm-ups separately.

Both options need lazy memory, physical RAM compression and successful
GPU page mapping, give-back and image mapping self-tests. Linear, display,
video and compressible layouts use the existing paths. The Adventures of
Elliot enables both options. Verify scene transitions and memory logs on hardware.

With `memory_pack_early = on`, setting `reclaim_urgent_below_mib` also
allows recent physical pages below that free-memory threshold to enter
the two-sample compression check. The supervisor revisits candidates
every 250 ms under pressure. Live pool and SVC exclusions still apply.

`vibration = on | half | low | soft | off` supplies the player's default for
the Vibration setting (on without the line). With vibration off, the Nx hid
commands (200, 201, 206) go straight to the kernel instead of the runtime's
vibration filter.

`ram_compression = on | off` supplies the player's default for ordinary
lazy-heap compression. The supervisor waits for a nonempty heap, then
uses a separate 32 or 64 MiB address range with 8–64 KiB chunks. It packs
unchanged chunks below 512 MiB free and stops packing if system resource
headroom reaches 4 MiB. This uses direct heap mappings and the existing
unpin trampoline. The log reports startup or fallback. Physical-memory
compression keeps its independent store, compaction below 48 MiB and
optional SD spill (`memory_pack_card_mib`, default 0, threshold
`memory_pack_card_below`, default 128 MiB). All shipped profiles that enable
SD spill use 512 MiB (16384 half-slots in the packed log). Each profile keeps its own pressure
threshold. Omitted or zero capacity leaves spill disabled. Existing SD
configurations keep their saved value until `game.ini` is updated.

`raw_spill_rate = auto | 1 | 2 | 4 | 8` limits how quickly stable,
incompressible cold pages enter staging when SD spill is enabled. Values
are in MiB/s. Each window lasts 250 ms and each chunk is 64 KiB.

| Rate | Chunks per window | Pending limit | Minimum cold age |
| --- | --- | --- | --- |
| `auto` (default) | 4 / 8 / 16 | 8 / 12 / 16 | 15 / 10 / 6 s |
| `1` | 4 | 4 | 15 s |
| `2` | 8 | 8 | 15 s |
| `4` | 16 | 16 | 15 s |
| `8` | 32 | 32 | 15 s |

Automatic mode raises the ceiling as pressure rises. During rapid refaults
it keeps the 15-second minimum, with higher tiers available when SD load and
free space permit. Manual rates ignore RAM churn. Demand reads have priority,
and synchronous RomFS reads pause manual admission. Unused quota expires at
the window boundary. Manual spill requires an aligned pair on packed logs
and stops at 75% occupancy including reservations. Smaller staging layouts
cap the pending limit at their available cold slots. Writes still use at
most 16 records per batch. Actual throughput depends on SD and game activity.

An explicit rate, including `auto`, overrides `raw_spill_adaptive = on | off`.
Settings take precedence over the game profile. An unmarked `settings.ini`
can inherit a missing rate from `settings.ext.ini`. If all omit the rate,
`on` or omission selects automatic mode. Legacy `off` in either the effective
settings or the game profile fixes the quota at four chunks with eight
pending and a 15-second minimum. Unsupported rates produce a diagnostic.

The packed log fills isolated 32 KiB holes before splitting
another aligned pair. `free_pairs` counts the remaining full 64 KiB slots
in that layout, not the total number of free half-slots.

Temporary synchronous IPC buffers spanning at most 4 MiB after 64 KiB
alignment can restore already allocated memory down to 4 MiB free. The
allowance does not extend to persistent mappings, GPU backing or new
physical allocations. Those retain the 16 MiB fault reserve.

Both lazy-heap store sizes allow ordinary CPU copies to share the last
4 KiB page in 512-byte units. The length header is included. GPU-tagged
copies keep private pages. The final 256 KiB remains available for four
restore slots. If the extra tables and restore input buffer cannot be
allocated, compression continues with private pages. The supervisor
verifies the stored bytes before unmapping the source. Restores retain
the copy on failure. A returned unit frees physical memory only after
the supervisor successfully unmaps its empty page.

On a waiting map request the supervisor can finish a reclaim pass once it
has returned 16 MiB net since the last new wait. Another adaptive pass
within two seconds doubles the target up to 64 MiB. After two seconds
it resets to 16 MiB. GPU pressure, rapid drops and active pool forecasts
keep the existing urgent policy. Retry deadlines and the fault reserve
are unchanged.

`memory_pack_burst = auto` uses recent refault and SD-read costs to
moderate low-memory packing. Failed maps and rapid drops in free memory
still allow urgent bursts. The runtime default is `off`, and the
Fire Emblem and Persona 3 Reload profiles set `auto`. See
[SD writes and memory packing](engine-switches.md) for the other modes,
swap layout and read options, and log write/sync intervals.

The generator and runtime accept only `memory_pack_card_read = blob` and
`memory_pack_card_readahead = 0`. Omit both to use these defaults. Replace
`page` and nonzero read-ahead in old profiles before generating `game.ini`.
These options do not change the choice between `log` and `scatter` layouts.

- `lazy_alias = on | off` defaults to `off`. Enable it per game for a separate
  game-visible alias heap, including large-page first-touch mapping with
  `lazy_block_free_mib`. The runtime falls back to the direct heap if alias
  setup fails. Pokopia and Bananza explicitly enable aliases.
- `zram_pools = on | off` defaults to `on`. With an active alias heap and
  `ram_compression = on`, ordinary heap compression may reclaim CPU-side
  chunks inside NVN pools outside GPU-held backing. Pending mappings, pins
  and in-flight SVCs still veto reclaim.
- `gpu_cold = on` independently enables conventional cold texture candidates
  and fine-grained GPU backing protection, including on the direct heap.
  `gpu_cold_pools = on` additionally enables sparse cold pool eviction only
  when `gpu_cold = on`. Neither alias mode nor `zram_pools` enables GPU cold
  reclaim.

The generator emits explicit `lazy_alias` and `zram_pools` choices in
`game.ini`. The direct heap uses a serialized restore path. `zram_parallel`
and `zalias_probe` remain legacy settings.

`memory_pack_card_heap = on` also allows ordinary lazy-heap copies to use the
same file. It defaults to `off` and requires `ram_compression = on`, the log
layout and a nonzero OOM wait. The writer checks the flushed copy before
releasing RAM. Recently restored chunks need five idle observations instead
of two. GPU-tagged copies and the restore reserve stay in RAM.

Ordinary heap writes stop at 75% slot occupancy. A map or GPU pressure
request with at most 16 MiB free permits a heap batch of up to four eligible
copies through 87.5% occupancy. At 512 MiB the two packed-log limits are
12288 and 14336 half-slots. A pending read or busy writer defers the request. Memory recovery
above 16 MiB cancels it. An early scan cannot increment page age. This
preserves the 3 GiB cumulative heap write limit and leaves the final eighth
of the log available to other spill paths. Count RAM released only after verification.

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
| `gpu_own_compression = 0..128` | MiB for dedicated compressed targets. Default `0`. Requires `gpu_compression = on`. |
| `gpu_compression = off \| on` | Default `off`. Allow Maxwell lossless compression for dedicated GPU-only render targets. See the restrictions below. |
| `gpu_cut = off \| early` | Default `off`. Submit and flush at most once per frame when leaving three or more color targets for fewer than three after at least 96 draws in the current list. |
| `gpu_barrier_elide = off \| on` | Default `off`. Reuse a game barrier across register changes in the same command list when its wait and cache flags cover the request. |
| `gpu_zcull_keep = off \| on` | Default `off`. Reuse identical render target bindings when depth storage and views are unchanged. Does not enable ZCull on queues disabled by `gpu_zcull`. |
| `tiled_data = init \| use` | Default `init` converts packaged and block-compressed assets during texture creation. With `use`, first descriptor registration, command recording, address export or texel access triggers conversion. |
| `gpu_tiled_cache = off \| on \| alternate \| mrt` | Default `off` ignores game cache actions. `on` follows them and `alternate` switches each frame pacing window. Experimental `mrt` forces caching on eligible 2D passes with at least two color targets. Check the forced pass count in the frame pacing summary. |
| `gpu_shader_warm = off \| on` | Default `off` retains prefetch on registration. `on` reads the first 2,048 distinct keys in the game's `shaders-warm.txt` in first-use order. The supervisor appends new loads periodically and at shutdown. The background reader gets up to two entries and 256 KiB at device creation and per present, leaves 12 MiB of heap free and yields to demand reads. A draw can load a missing entry immediately. |
| `gpu_point_fold = off \| on` | Default `off`. Enable six direct triangle draws for depth-only six-layer targets with a validated pass-through `shaders.gsfold` recipe, relative layers starting at zero and viewport mask `0x3f`. Works with `gpu_gs_fold = off`. When both are on, these targets use the stricter point checks. Unrecognized face transforms, unsafe shader stores and incompatible viewports keep the geometry stage. |
| `gpu_gs_fold = on \| off` | geometry shaders that only copy a triangle into several layers, such as a shadow map's, run as plain draws, which is much faster (default `on`). It uses the list `shaders.gsfold` the shader build writes next to the pack |
| `present_pacing = on \| off` | the game starts its next frame later when it would only wait for the screen, so input shows up sooner (default `off`) |
| `gpu_swapchain_images = game \| 2 \| 3 \| 4` | how many screen images the game gets (default `game`, its own count). Fewer means less input lag, and a late frame shows the last picture once more |
| `nvn_command_min = 512 \| 1024 \| 2048 \| 4096 \| 8192` | the smallest piece of command memory the game asks for at a time (default `512`) |
| `caller_priority = current` | after a wait for the graphics thread, a game thread keeps the priority it has then instead of getting back the one the game gave it. Only for a game that runs worse without this line |

### GPU surface options

With `gpu_compression = on`, in-place compression requires a dedicated,
GPU-cached, CPU-inaccessible block with room for deko3d's 64 KiB pages.
Only single-level, single-sample, block-linear 2D render or depth targets
in the verified format table qualify. Display, storage and packaged images
are excluded.

`gpu_own_compression` allows separate GPU-only blocks for targets of at
least 65,536 pixels when size, mapping or alignment prevents in-place
compression. The pool must deny CPU access. The original pool stays allocated. The budget includes
blocks waiting for queue completion. Allocation requires at least 128 MiB
of remaining process memory and available mapping capacity. Known aliases
and mixed pools prevent relocation. Use only for targets initialized by GPU
work or texel writes. The game must never access the original bytes directly,
create later aliases, register storage views or reinterpret the format beyond
the RGBA8 linear/sRGB pair. Texel reads and writes use GPU staging.
Check `HwCompression` for per-format enabled counts, cumulative
`own_compressed`, `in_place` and `own_budget_skip`, and live `own_MiB`.
`cpu_rt_candidates` counts observed CPU-pool targets. `cpu_rt_touched`
counts targets seen by texel calls or mapped range flushes and invalidations.
Direct pointer access can bypass these hooks. `cpu_rt_own` counts successful
private allocations from CPU-accessible pools and should stay zero.

A smaller viewport does not shrink a color clear. The game scissor still
applies. For example, a 960x540 viewport in a 1280x720 target can leave
border pixels visible to temporal filtering or upscaling if the runtime
clips a full clear to that viewport.

`gpu_zcull_keep = on` checks both storage and image addresses, the texture
generation, view and pool ownership. Color changes still use the ordinary
deko3d bind. Its GPU macro checks the depth address. The runtime adds
invalidation for changed views, aliases and possible external writes.

`tiled_data = use` moves CPU conversion to the first observable use of an
asset. Registration counts as use because a bindless shader can sample a
descriptor without a later bind. Registering all assets during loading
can therefore leave the loading cost unchanged. Physical and virtual pools
and video surfaces retain their existing paths. Check `deferred`,
`converted_on_use` (including reused spans), `skipped_unused` and cumulative
`raw_swap` time. The old flush and late-page paths still handle later data.

### Dynamic scene control

Two independent controls for dynamic resolution default to `on`. Set either
one to `off` in a profile or in `settings.ini` to disable it on the next
launch. Both files must allow a feature for it to run.

- `live_model = on|off` applies to the runtime's `scene_size` live width
  and height. After two clean frames at a new size, it estimates fixed and
  pixel-dependent costs. Repeated errors above 25% discard the fit. Two
  frames at 112% of budget can trigger a drop. Milder overload needs three.
  If fixed work alone exceeds the aim and shrinking saves less than 1.5%
  of the budget per step, the controller keeps the current size. `off`
  restores the width-squared estimate and three-frame threshold.
- `live_fg_budget = on|off` reserves time for active frame generation in
  the load used by live size and `scene_gpu_time`. The reserve tracks
  measured GPU work and recent repeated refreshes. The controller takes
  the larger of that reserve and filtered non-GPU delay, capped at a
  quarter of the frame budget. Paused or inactive generation reserves zero.

The frame pacing report shows fixed and full-size pixel costs on the
normalized 60 Hz scale, cumulative `fast_downs` and `fixed_stops`, average
`fg_reserve_us` and combined headroom, and GPU-late repeats (`fg_late`)
for the reporting window.

`dyn_ctl = OFFSET` selects an eight-byte-aligned pointer slot relative to
`main`. Zero or omission disables the controller. Pair this key with the
matching version's patches that read the runtime scale at entry offset
`+20`. The controller uses completed GPU submit times and frame times
without display waits. It moves in steps of 1/40, with a ceiling of 39/40,
using the entry's minimum scale at `+44`. This interface assumes the
matching controller layout and a 30 fps budget.

### Boot and console mode

- `selftest_cache = on|off` defaults to `on`. A successful boot GPU test
  saves its capability results in `sdmc:/switch/ounce2nx/selftest-ok.txt`.
  The full runtime build ID, firmware, output and scaling settings must
  match. Diagnostics and explicit passthrough tests always run. Geometry
  folding still runs its layer probes. Set this to `off` in either
  `settings.ini` or the profile to force a fresh test.
- `docked_as_handheld = on|off` defaults to `off`. Enabling it in either
  file gives the game handheld operation mode and normal performance mode
  through appletOE. The runtime still uses the real mode for output and
  clocks. The game chooses its own resolution for that mode.
- `fourth_core = service` pins the graphics service to core 3 at priority
  24 when permitted. Pending presents check again after 125 microseconds
  or when work arrives. The game stays on cores 0 to 2.

### Submission diagnostics and fast loading

With `diagnostics = on`, `gpu_cut` counts early flushes, `barriers_emitted`
counts physical barriers and `barriers_elided` counts skips by the new
coverage check. Work, descriptor changes and command list boundaries
invalidate reuse. Copy transitions, pending compute, image-store
writebacks, L2 operations and draw timing keep their synchronization.

Version-specific memory hooks default to `off`. Use them only with verified
function entry points and matching calling conventions in the selected `main`.
Both thresholds are in MiB, from 1 to 999.

- `page_cache = on main+<hook_off> <expected_word> <flush_off> <min_free_mib>`
  forwards `void ensure_room(uintptr_t cache, uint64_t want)` unchanged.
  The legacy helper offset and threshold remain accepted for compatibility.
  The runtime leaves eviction and byte accounting to the original routine.
  Its helper takes a sub-arena, byte count and pointer to an arena index,
  and returns the number of bytes freed. `page_cache_flushes` stays zero.
- `collect_calm = on main+<gc_enter_off> <old1> main+<gc_try_off> <old2> [min_free_mib]`
  wraps `void conditional(uintptr_t engine)` and `void force(uintptr_t engine,
  uint64_t full)`. The second wrapper always forwards the request. Bit zero
  of `full` forces the next conditional check through. Other conditional
  checks may be deferred for up to five seconds after the last forwarded
  check during active presentation. A frame gap of at least 250 ms, a failed
  memory query or free memory below the threshold (default 256 MiB) bypasses
  deferral. `collect_calm_deferred` counts skipped checks.

The `fastload:` frame pacing line reports cumulative attempts and fallbacks
when the counters change. Bytes count successful accelerated calls only.
Subtract successive byte counts and divide by elapsed time for throughput.

Fast loading is disabled by default. Put the following entries in the
matching update's `version.ini` alongside its `module_id`. The SD transfer
tool includes them in that version's `game.ini`. Use only verified main
text offsets. A changed entry word leaves the original function in place.

- `fast_unlock = main+<hex_offset> 0xd503237f` replaces an in-place
  AES-256-ECB decryptor taking a buffer, a 32-bit byte count and a
  reference to a fixed 32-byte key. It returns void. Partial blocks
  use the original function. Boot checks AES before installing the hook.
- `fast_unpack = main+<hex_offset> 0xd503237f` replaces a Boolean
  decompression dispatcher taking a 64-bit format name, destination,
  signed 32-bit output length, source, signed 32-bit input length,
  flags and signed window bits.
- `fast_unpack_format = main+<hex_offset> <hex_word> <index>` identifies
  the game's name comparison function and decimal zlib name index
  (0–999). This entry is required to accelerate unpacking. The helper
  compares the low name word with the indexed name at runtime.

Only unnumbered zlib names with window bits 0 or 15 (zlib) or −15
(raw DEFLATE) qualify. Sixteen decoder slots are allocated at boot. Busy
slots, other formats, overlapping buffers, decode errors and output size
mismatches fall back to the original dispatcher with all arguments.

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

A profile can declare up to 96 options across all its files. Each choice
in a group counts as one option. Options can turn patches on or off.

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
