# Changes

What each release fixes, adds, improves or removes.

## 0.1.7.1

Donkey Kong Bananza: make the menu pictures again with this version, then
build the full title. Its shader pack and movies stay valid.

### Fixed

- Donkey Kong Bananza: the game no longer crashes in the closet and the
  Status tab.
- Windows app: no more "Access is denied" error after it was once started as
  administrator.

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

### Changed

- Desktop app: movies are always re-encoded to at most 1280x720 and 30
  fps, and the size and frame rate choices are gone. A movie pack made
  with other options is marked for re-encoding.
- Desktop app: the handheld clock choices are System Default and Default
  RAM 1600.

### Removed

- Desktop app: the New game button. Every game needs patches made for it,
  which the app cannot make.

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

- New **Texture detail** setting for Pokopia, Fast Fusion and Mario Tennis
  Fever: how sharp the game's textures are. Lower settings leave more
  memory free. Pokopia was stuck with blurry textures before and can now go
  up to Full. Pokopia starts at 128, the other two at 512.
- The shader extractor can read games made with Capcom's RE Engine and with
  Unreal Engine (P4rfa1t).
- Games that check whether an object is hidden behind others can now skip
  drawing it. Before, everything was drawn, which cost graphics time.
- Mario Tennis Fever keeps full game speed at any frame rate. At 30 fps it
  no longer draws an extra hidden frame each time, which cost a lot.
- Mario Tennis Fever: shadows are drawn much faster.
- Mario Tennis Fever: lower input lag. Each frame starts just in time
  instead of early, and fewer finished pictures wait in line for the
  screen, so your button presses show up sooner.

### Fixed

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
