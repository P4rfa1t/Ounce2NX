# Changes

What each release fixes, adds, improves or removes.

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
