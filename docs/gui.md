# The desktop app

The desktop app takes a game from your dump to a title on the console and
copies everything to the SD card. It runs on Linux x86-64 and native
Windows x64.

## AppImage

`Ounce2NX-x86_64.AppImage` needs nothing else installed: it carries the
source of its own version, that version's prebuilt tools and a Python for
the shader extractor. At its first start it installs them into
`~/.local/share/ounce2nx/` and runs from there.

It needs a graphics driver with OpenGL, glibc 2.35 or newer (Ubuntu 22.04
and later) and FUSE. Without FUSE, start it with
`--appimage-extract-and-run`. Optional: `ffmpeg` (movies), `gio` with
gvfs-mtp (USB copies), and zenity or kdialog for file dialogs (without one,
paths are typed; in WSL2 a Windows path works too).

The AppImage also runs in WSL2 with Ubuntu. See the
[README](../README.md#windows-wsl2) for the packages and memory settings.

## Windows portable ZIP

Extract `Ounce2NX-windows-x86_64.zip` and open `bin\ounce2nx-gui.exe`.
The ZIP includes its own Python, source checkout and prebuilt toolkit. On
first launch the app installs them into `%LOCALAPPDATA%\Ounce2NX\`.
It saves its settings in `%APPDATA%\Ounce2NX\desktop.ini`. The app needs a
graphics driver with OpenGL.

For the desktop build commands on either platform, see
[building.md](building.md).

## The pages

- **Setup**: what this PC has, and what is missing with how to get it. Choose
  your keyset here. Without a choice, the app looks for
  `~/.switch/prod.keys`. **Where files go** sets the output folder (titles and
  packs) and the work folder (where shader packs are built).
- **Games**: use **New game…** to create a profile from a dump folder or a
  NUP file. You still need to supply any game-specific patches. Each
  game shows the version its profile targets
  ("Version 1.1.1 (update 327680)"), under two headings: **Overclocking not
  required** and **Overclocking required**. Experimental profiles are
  shown by default. A game's page shows its steps:
  1. **Game dump**: your dump folder, holding `base/` and/or
     `updates/<version>/`, each with `exefs` and `romfs`. A dump of another
     update than the profile's is refused. For a game made for several
     updates, a list under the field shows the ones your dump holds:
     choose the one to build. **Extract a NUP…** writes a dump folder out
     of a `.nup` file, with the game's DLC in it.
  2. **Title (NSP)**: builds the title with the runtime. It needs building
     again when the runtime or another packaging input changes. **Choose an icon…** takes
     any picture and converts it.
  3. **Game modules**: only for games that load code at run time. Copy the
     game, install the title, let it run for a minute (without a shader pack
     the screen stays black), then **Fetch the modules**.
  4. **Shader pack**: extracts, translates and compiles the game's shaders.
     While it translates and compiles, the progress line says about how long
     is left.
     **Stop** and **Continue** pick up where it stopped. After an app update
     whose shader compiler changes some of the pack's shaders, the step
     opens again: the new build compiles only those. A pack you picked
     yourself gets the same check.
  5. **Copy to the console**: what was copied, and what changed since.
     **Copy what changed** sends only that.

  **DLC** (after the game dump) lists the game's DLC found in the dump
  folder's `dlc/`, or in a folder chosen with **Browse…**. Ticked DLC are
  copied with the game. The shader pack covers every DLC, ticked or not, so
  turning one on later needs no new pack. Some profiles, including Persona
  3 Reload, hide the DLC controls in Switch Settings.

  **Handheld clocks** (before the title) picks the clocks the game asks for
  in handheld mode. **Movie pack** (after the shader pack) re-encodes the
  movies that exceed your chosen limits using ffmpeg. Choose 1280x720,
  960x540 or 640x360, and 30 fps or **Original**. The progress line shows
  the estimated time left. **Continue** resumes an interrupted encode. The step checks that the pack holds every
  movie that needs it and says how many it lacks.

  The shader pack and the movie pack are needed for the game to run right:
  while one is missing, the game's page and the list say so in amber.

  **Remove…** at the top of a game's page deletes parts of the game on the
  SD card, such as one DLC or a version other than the one that starts, or
  all of them (**Uninstall game**), and what the app made for it
  on this PC: the title, its own shader pack, the shader work files and the
  movie pack. Cleaning up files keeps the game in the list. To remove a
  user-added game, also select **Remove from Games**. This deletes its
  profile, local settings and copy record. Your dump stays on disk.
  The option is unavailable for tracked profiles, linked directories,
  profiles with custom files and profiles whose origin cannot be verified.
  Without Git, only profiles added by this version of the app are marked
  for removal. When you keep the profile, the next copy restores parts
  removed from the card.
- **Console**: how files reach the SD card (Wi-Fi with an FTP app, USB, or a
  card folder), a connection test, fetching logs, and copying the settings
  app. To copy the files yourself: [usage.md](usage.md#copying-by-hand).
- **Activity**: what the tools printed. IP addresses, console serials and
  title IDs are hidden, so it can be shared.
- **Settings**: how shader packs are built, and which games are listed.
  - **Language** offers **Auto**, **English** and **简体中文**. Restart the
    app after changing it. **Auto** uses the system locale and accepts an
    `O2N_LANG=en-US` or `O2N_LANG=zh-Hans` environment override.
  - **Threads**: how many compiles run at once. Default: every CPU thread
    but two.
  - **Memory**: how many GiB the compiles may use. Default: the free memory
    minus 2 GiB.
  - **Best of two**: builds each shader two ways and keeps the faster one.
    The build takes much longer and the game gets only a little faster.
    Off by default.
  - **Rebuilds**: what happens when a pack is built again, for example
    after an update of the tools.
    - **Full pack** (default): the whole pack is written and copied again.
      Uses less space on the SD card. A successful full-pack transfer
      removes the obsolete fix pack when the local build has no fix pack.
    - **Fix pack**: only the changed shaders go into a small extra file,
      `shaders.fix.pack`, and only that file is copied. Copies faster, uses
      more space on the card.
  - **Experimental**: **Shown** (default) or **Hidden**: games whose
    profile is still being made.

After copying, install `sdmc:/switch/ounce2nx/install/<Name>.nsp` with an
NSP installer. A title with a new icon, name or version may keep the old
one on the home screen until the HOME menu cache is emptied (the settings
app, **System**).

On Linux, the app's settings are kept in `~/.config/ounce2nx/desktop.ini`
by default.

## Prebuilt tools

A release carries the AppImage, the Windows portable ZIP and prebuilt
toolkits for both. The toolkits include the Switch runtime and Settings NRO,
hacBrewPack, npdmtool, nacptool, uam and the shader translator with its own
.NET runtime. The release workflow (`.github/workflows/release.yml`) builds
the Linux packages on Ubuntu 22.04 and tests the AppImage there and on
Debian, Fedora and Arch Linux. The `windows` job builds the native tools
and smoke-tests the portable ZIP on Windows. The workflow runs by hand
and for a pushed `v*` tag, which creates a draft release. See
[building.md](building.md).
