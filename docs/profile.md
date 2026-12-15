# Game profiles

A game profile holds everything specific to one game: its name, title ID,
the update it is made for, and its patches and settings rows. Each is a
folder in `games/`:

```
games/<folder>/
├─ profile.ini        name, title ID, version, memory, settings defaults
├─ patches/*.ini      patches and option sets, read in name order
├─ asm/*.s            cave code, turned into patches/*.ini (optional)
├─ custom_shaders/    replacement shaders (optional)
├─ local.ini          your paths (git-ignored)
└─ copied.json        what the desktop app copied (git-ignored)
```

The files read as one: `profile.ini`, then `patches/*.ini` in name order,
then `local.ini`. A key in the wrong file stops the tools with the file and
line.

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
- settings defaults: `render`, `dynamic_floor` and
  `texture_size = full | 2048 | 1024 | 512 | 256`. Dynamic resolution and the
  FPS limit have runtime defaults and can be set in the player's
  `settings.ini`. The upscaler comes from the default option in the
  profile's upscale group.
  Mip cuts apply only to eligible textures with power-of-two dimensions.
  A numeric texture limit drops larger mip levels from eligible textures to save memory.
  The player's `settings.ini` can override this default.
- patches, options, scene sizes, up to 256 shader swaps and GPU switches.

The profiles in `games/` show them in use, each with a comment. Some of
the GPU and timing keys:

| Key | What it does |
|---|---|
| `gpu_render_condition = on \| off` | the game's occlusion tests reach the GPU, so hidden objects are not drawn (default `on`) |
| `gpu_bind_cache = off \| on \| alternate` | Reuse unchanged graphics bindings within a submit and merge adjacent ordinary target binds within a list. The default is off. Use alternate to compare frame pacing windows. |
| `gpu_gs_fold = on \| off` | geometry shaders that only copy a triangle into several layers, such as a shadow map's, run as plain draws, which is much faster (default `on`). It uses the list `shaders.gsfold` the shader build writes next to the pack |
| `present_pacing = on \| off` | the game starts its next frame later when it would only wait for the screen, so input shows up sooner (default `off`) |
| `gpu_swapchain_images = game \| 2 \| 3 \| 4` | how many screen images the game gets (default `game`, its own count). Fewer means less input lag, and a late frame shows the last picture once more |
| `nvn_command_min = 512 \| 1024 \| 2048 \| 4096 \| 8192` | the smallest piece of command memory the game asks for at a time (default `512`) |
| `frame_steps = <module>+0x<offset> 0x<word> x<n> [max<k>]` | at a frame limit below the game's own rate, the game runs several steps of play in each frame instead of drawing frames nobody sees. It needs a hook in the game's code and changes the order of the game's logic, so it can stop a game mode; no profile uses it now (Mario Tennis Fever's frames not shown run the game's logic only instead) |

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
