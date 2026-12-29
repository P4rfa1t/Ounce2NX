# Command line

The desktop app ([gui.md](gui.md)) does all of this for you. These are the
same steps by hand, for a build from source ([building.md](building.md)).
Run `source scripts/env.sh` first in every new shell.

## Set up a game

A dump is a folder with `exefs` and `romfs` side by side, for example
`<dump>/updates/<version>/exefs` and `<dump>/updates/<version>/romfs`.

For a game that already has a profile in `games/`:

```bash
cp games/local.ini.template games/<folder>/local.ini
# edit it: exefs = <dump>/updates/<version>/exefs
```

The dump must be the update the profile names (`version` in
`games/<folder>/profile.ini`, or a folder in `versions/` for a game made
for several updates); another one is refused.

For a game without a profile:

```bash
python3 -I scripts/pack-game.py new <dump>/updates/<version>/exefs "<Name>" <folder>
```

Then:

1. [Build the shader pack](#shader-pack), and the [movies](#movies) if the
  game needs them.
2. [Build and install the title](#title).

### A dump in a NUP file

```bash
python3 -I tools/host/o2n_nup.py info <game>.nup
python3 -I tools/host/o2n_nup.py extract <game>.nup <dump> [--version <version>]
```

`extract` writes one update (the newest by default; `0` is the base game) to
`<dump>/updates/<version>/`, and the game's DLC in the file to
`<dump>/dlc/<id>/<version>/romfs`. A file with two programs gives the
Switch 2 one; `--title-id` picks another. zstd needs Python 3.14 or the
`backports.zstd` package (the extractor's Python from `make shader-tools`
has it). Raw and LZ4B members work without zstd. The optional Python
`lz4` module speeds up LZ4B decoding.

### DLC

DLC dumps go in `dlc/` of the dump folder (`<dump>/dlc/<id>/<version>/romfs`,
as `extract` writes them), or in another folder that `dlc` in `local.ini`
names. They go into the title, or with `push-dlc` to the SD card for a
title of the runtime only.

The IDs in `local.ini`'s `dlc_off` (separated by spaces) are left out. Use only
DLC you own, dumped from your console.

## Shader pack

The Switch 1 GPU cannot run Switch 2 shaders, so each one is translated
ahead of time into the game's shader pack. The time, disk space and memory
this takes depend on the game. Keep the outputs outside the checkout.

1. Games that load code at run time (such as Mario Tennis Fever) keep
  shaders in those modules. The module dump saves them on the console:

  ```bash
  python3 -I scripts/pack-game.py pack games/<folder> --module-dump
  ```

  Install it like a title and start it. When its screen says it is done:

  ```bash
  python3 -I scripts/sdftp.py pull-modules games/<folder>
  ```

  The modules land in `modules/` next to the dump's `exefs`. Fetch them
  again after a game update.

2. For Oodle-compressed Unreal archives, build the optional
  [host decoder](../tools/shaders/ooz/README.md) first with
  `bash scripts/build-ooz.sh`. Extract the shaders:

  ```bash
  external/shader-venv/bin/python3 -I tools/shaders/o2n_shextract.py \
       <dump>/updates/<version>/exefs <dump>/updates/<version>/romfs <extract dir>
  ```

  With DLC, put `--romfs dlc<index>=<dump>/dlc/<id>/<version>/romfs`
  before the folders for each one (`dlc2` for an ID ending in `002`), so a
  DLC turned on later needs no new pack.

3. Translate, compile and pack them:

  ```bash
  python3 -I tools/shaders/o2n_shbuild.py --profile games/<folder> \
       --pack <pack dir>/shaders.pack <extract dir> <work dir>
  ```

  A rerun continues where it stopped. Options: `-j N` processes at once
  (default: every CPU thread but two), `--mem-gib N` memory for compiles
  (default: the free memory minus 2 GiB, at least half of it), `--best-of-two`
  builds each shader a second way and keeps the better one (much slower, very
  small gain). Shaders that failed are listed in `<work dir>/failed.txt`.

  After an update of Ounce2NX, a rerun compiles only the shaders its new
  compiler changes, plus the ones that failed. With
  `--fix-pack`, a rerun writes only the shaders that differ from the pack
  already there, to `shaders.fix.pack` next to it, and leaves the pack as
  it is. The fix pack holds every change since the pack was written. Once
  the changes pass a quarter of the pack, the whole pack is written again
  and the fix pack removed. Without `--fix-pack`, the whole pack is written
  and a fix pack next to it removed.

  Each build writes `shaders.uam.json` next to the pack. Keep the two
  together: the desktop app reads it to tell when the pack needs building
  again.

4. Set `shader_pack = <pack dir>/shaders.pack` in
  `games/<folder>/local.ini`.

A shader pack holds code made from your dump. Do not share it.

## Movies

Some games ship movies larger than the Switch 1 can decode smoothly. This
re-encodes them to at most 1280x720 (needs `ffmpeg` with libvpx):

```bash
python3 -I tools/host/o2n_movies.py --list <dump>/updates/<version>/romfs <work dir>
python3 -I tools/host/o2n_movies.py [--max 960x540] [--fps 30] \
    <dump>/updates/<version>/romfs <work dir>     # writes <work dir>/movies.pack
```

For a game that loads code at run time, fetch its modules first (as for the
shader pack). Then set `movie_pack = <work dir>/movies.pack` in
`local.ini`.

## Menu pictures

Smaller menu pictures save memory and space. What to convert is in the game's
`profile.ini`: each `picture_files` pattern is a `--files`, and
`picture_table`, if there is one, is the `--table`:

```bash
scripts/build-astc.sh                                    # once
python3 -I tools/host/o2n_pictures.py --files "<pattern>" [--table <file>] \
    <dump>/updates/<version>/romfs <work dir>     # writes <work dir>/pictures.pack
```

Then set `pictures = <work dir>/pictures.pack` in `local.ini`.

## Frame generation

The target can be 60, 45, 30 or Auto. At 45 FPS, a 60 Hz display shows
three pictures per four refreshes, with repeating holds of 1, 1 and 2
refreshes (22.22 ms per picture on average).

Frame generation makes extra frames between a game's own when its profile
supports it, including Pokopia and Donkey Kong Bananza. It needs a file
made from the `Lossless.dll` of your own copy of
Lossless Scaling 3.2.2 or 3.3 (needs `make shader-tools`):

```bash
python3 third_party/limitlessnx/tools/lsfg_convert.py \
    --dll "<Lossless Scaling folder>/Lossless.dll" --out limitlessnx-network.pack
```

Put it into the title with `--network` ([Title](#title)), or on the SD card with
`sdftp.py push-fg-pack limitlessnx-network.pack`. With the file available, the
profile default applies unless you override it in the [settings app](#settings-app).
The tool refuses a `Lossless.dll` of any other version. After an update of Ounce2NX you
may have to make the file again. Do not share it.

## Title

```bash
make                                                     # once, and after an update
python3 -I scripts/pack-game.py pack games/<folder>      # build/games/<Name>.nsp
```

The title holds the whole game: code, data, DLC and packs. Add
`--network limitlessnx-network.pack` for frame generation.

The console needs the settings app once (`sdftp.py push-settings`, over FTP or
with a card reader). Open **Ounce2NX** in the homebrew menu, **System**,
**Install a title**, then send the title:

```bash
python3 -I scripts/o2n_nspinstall.py usb "build/games/<Name>.nsp"
python3 -I scripts/o2n_nspinstall.py lan "build/games/<Name>.nsp" --console <console address>
```

USB needs libusb and [access to the console](gui.md#usb). Other installers take
the same NSP: [The NSP file](gui.md#the-nsp-file).

When only Ounce2NX changed since the last build, a small update is enough. The
console can make it itself ([Updating](gui.md#updating)). Or build it here and
install it over the title:

```bash
python3 -I scripts/pack-game.py pack games/<folder> --update   # build/games/<Name> Update.nsp
```

To keep the game's files on the SD card instead, build a title of the runtime
only and copy the rest:

```bash
python3 -I scripts/pack-game.py pack games/<folder> --runtime-only
python3 -I scripts/sdftp.py push-settings
python3 -I scripts/sdftp.py push-game games/<folder>
python3 -I scripts/sdftp.py push-romfs games/<folder>
python3 -I scripts/sdftp.py push-dlc games/<folder>      # with DLC
```

Then install it on the console: open **Ounce2NX** in the homebrew menu, **System**,
**Install a title**, and choose it under **On the SD card**.

## Copying to the console

`scripts/sdftp.py` writes only under `sdmc:/switch/ounce2nx/`. It uses FTP
by default (`O2N_FTP_HOST` in `.env`). Put `--via usb` before the command for
the USB cable, with **System**, **Transfer files** open in the settings app (on
Linux: `gio` and gvfs-mtp), or
`--via <folder>` for a card reader. A copy that stopped can be run again.

| Command | What it does |
|---|---|
| `push-game <profile>` | the game's code, `game.ini`, shader pack, movie pack and title |
| `push-romfs <profile>` | the game's data (only what differs) |
| `push-dlc <profile>` | the game's DLC (only what differs) |
| `push-nsp <profile>` | the title only |
| `push-pack <profile>` | the shader pack only (with its fix pack; unchanged files are skipped) |
| `push-movies <profile>` | the movie pack only |
| `push-ini <profile>` | the game's `game.ini` only (after a profile change) |
| `push-settings` | the settings app |
| `push-keys [<prod.keys>]` | the console keys that updating titles on the console needs |
| `push-fg-pack <file>` | the frame generation file |
| `pull-modules <profile>` | the modules the runtime saved |
| `pull-logs [dir] [--game <profile>]` | the logs, into `private/logs/` by default |
| `ls [path]`, `rm <path>` | list or delete under `sdmc:/switch/ounce2nx/` |
| `rm-game <profile> <part> ... [--yes]` | delete parts of a game on the card, or `all` (lists only without `--yes`) |

After a new title (`push-nsp`), install it again. Settings and save data
stay as long as the title ID stays the same.

## Copying by hand

This is only for a title of the runtime only. The simplest way is a card reader:
choose the SD card on the desktop app's **Console** page, or put
`--via <card folder>` before each `sdftp.py` command.

To copy every file yourself, first write the game's `game.ini`:

```bash
python3 -I scripts/sdftp.py write-ini games/<folder> build/game.ini
```

Then copy these to the SD card. `<folder>` is the `folder` key in the
game's `profile.ini`; `<version>` is the dump's update number, such as
`655360` (a base game dump goes into `base/` instead of
`updates/<version>/`).

| On the PC | On the SD card |
|---|---|
| `build/Ounce2NX.nro` | `/switch/ounce2nx/Ounce2NX.nro` |
| `build/games/<Name>.nsp` | `/switch/ounce2nx/install/<Name>.nsp` |
| `build/game.ini` (written above) | `/switch/ounce2nx/games/<folder>/game.ini` |
| from `<dump>/updates/<version>/exefs/`: `main`, `main.npdm`, `rtld`, `sdk` and `subsdk0` to `subsdk9` (those there) | `/switch/ounce2nx/games/<folder>/updates/<version>/exefs/` |
| everything in `<dump>/updates/<version>/romfs/` | `/switch/ounce2nx/games/<folder>/updates/<version>/romfs/` |
| a DLC: everything in `<dump>/dlc/<id>/<version>/romfs/` | `/switch/ounce2nx/games/<folder>/dlc/<id>/romfs/` |
| `shaders.pack` and its parts `shaders.1.pack`, `shaders.2.pack`, ... | `/switch/ounce2nx/games/<folder>/` |
| `movies.pack` (if you made one) | `/switch/ounce2nx/games/<folder>/movies.pack` |
| `limitlessnx-network.pack` (if you made one) | `/switch/ounce2nx/limitlessnx-network.pack` |

The runtime creates `rewrite-plan.bin` beside `game.ini` on the SD card.
Leave it there for faster starts. A missing or stale plan triggers a fresh
scan. To measure the difference, compare the scan and cache-hit times in
two consecutive boot logs for the same build and update. These timings
cover the rewrite scan alone.

A pack built by the desktop app is in `packs/<folder>/` of the output folder
you chose, or else in the game's work folder (the Shader pack step names
it). Titles are in `titles/` of the output folder, or else `build/games/`.
The AppImage's checkout, with `build/` and `scripts/`, is in
`~/.local/share/ounce2nx/checkouts/`.

FAT32 cannot store a file of 4 GiB or more. Put such a RomFS file on the
card as a folder `<name>.o2n-parts` holding parts `0`, `1`, ... of
4294901760 bytes each (the last one shorter), at most 10 parts with the
command below. The game sees them as one file:

```bash
mkdir "<name>.o2n-parts"
split -b 4294901760 -d -a 1 "<name>" "<name>.o2n-parts/"
```

Then install it on the console: open **Ounce2NX** in the homebrew menu, **System**,
**Install a title**, and choose it under **On the SD card**.

The other direction, also by hand:

- Game modules (for the shader pack): copy
  `/switch/ounce2nx/games/<folder>/modules/*.nro` from the card into
  `<dump>/updates/<version>/modules/`.
- Logs: `/switch/ounce2nx/games/<folder>/logs/` (each game's own).

## Settings app

Start **Ounce2NX** from the homebrew menu, or press + or − on a game's start
screen. Choose a game to change its settings. A change applies at the game's next
start.

| Page | What is there |
|---|---|
| **Graphics** | render resolution, upscaling, FPS limit, frame generation, texture size |
| **Game** | the game's own options, its language, version and DLC |
| **Performance** | console mode, clocks in handheld mode, memory |
| **Extras** | start screen, status overlay, video recording |
| **Files** | update the title, check the game's files, remove them |
| **Advanced** | logs, tools for finding problems, reset all settings |

**System** installs titles, updates Ounce2NX and your installed titles
([Updating](gui.md#updating)), shows the SD card on your computer over USB,
refreshes the icons on the home screen and deletes logs.

Back up your save before you switch to an older version of a game: it may not
load a newer save.

The settings are saved per game in
`sdmc:/switch/ounce2nx/games/<folder>/settings.ini`
(`config/settings.ini.example`):

| Setting | Values | Meaning |
|---|---|---|
| `render` | `1280x720` or a smaller 16:9 size | the size the game draws at |
| `upscaling` | `none` or one of the game's methods | how a smaller picture is brought to 1280x720 |
| `fps_limit` | `off`, `20` to `60` | the highest frame rate (default 30) |
| `frame_generation` | `off`, `quality`, `performance` | make extra frames, for games that support it (default `quality` with the frame generation file, else `off`) |
| `frame_generation_target` | `60`, `45`, `30`, `auto` | the frame rate frame generation shows (default `60`) |
| `dynamic` | `off`, `on` | lower the resolution when the game cannot hold the limit |
| `dynamic_floor` | a size below `render` | how far dynamic resolution may go |
| `texture_size` | `full`, `2048`, `1024`, `512`, `256`, `128` | the longest side of eligible textures in pixels. Smaller limits save memory by dropping larger mip levels |
| `fourth_core` | `off`, `service`, `on` | use the console's fourth core: `service` for Ounce2NX's graphics thread, `on` also for game threads that ask for it |
| `ram_compression` | `off`, `on` | when memory runs short, pack away memory the game is not using |
| `console_mode` | `handheld`, `docked`, `auto` | the mode the game is told (default `handheld`) |
| `language` | `console` or a code such as `en-US` | the language the game is told (default `console`) |
| `performance_profile` | `0x92220007`, `0x92220008`, `0x00020004`, `0x00010000` | the clocks in handheld mode (default `0x92220007`) |
| `option` | `<name> on` or `<name> off` | one of the game's options |
| `start_screen` | `on`, `off` | the screen before the game starts (default `on`) |
| `overlay` | `off`, `on` | a status strip at the bottom of the screen |
| `video_capture` | `off`, `on` | allow video recording (sets 96 MiB aside) |
| `log_level` | `off`, `error`, `info`, `debug`, `trace` | how much goes into the log (default `info`) |
| `diagnostics` | `off`, `on` | rendering dumps; slow, leave off to play |

## Logs

Logs are on by default. **Advanced**, **Log detail** in the game's settings
turns them off or up. To fetch them:

```bash
python3 -I scripts/sdftp.py pull-logs --game <profile>
```

Each game keeps its logs in `games/<folder>/logs/` on the SD card.
`last.log` is the latest start, `prev.log` the one before. After a crash, the
next start keeps that log as `crash.log`, and it stays there until the next
crash.
Runtime log writes and SD syncs are batched. Profile overrides and defaults
are listed in [SD writes and memory packing](engine-switches.md).
