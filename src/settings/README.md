# Settings app

The homebrew NRO (`build/Ounce2NX.nro`). It lists the games under
`sdmc:/switch/ounce2nx/games/` and edits each game's `settings.ini`. It also
checks and removes a game's files, shows the last run, ends a game that is
still running, installs titles, shows the SD card on the computer and refreshes the HOME menu's icons. It does not start games
and does not link the runtime.
How to use it: [`docs/usage.md`](../../docs/usage.md#settings-app).

A packed title (`include/o2n/packed.h`) opens the same NRO from its start
screen, in its own process, with `--title <folder>`
(`include/o2n/settings_start.h`): that game's screen is then the first one,
with System and About below its pages, and + leaves the app, after which the
title starts the game. Its + hint says "Start game": `main.cpp` sets the
locale `o2n-title` (else `o2n`), whose strings in `res/i18n/` come before
borealis's en-US ones. A folder that is not on the card opens Home.
A game whose card folder holds `packed.ini` is packed, in either mode: its
files are in its title, so it has DLC (those its card `packed.ini` lists,
turned off in `dlc-off.ini`) but no version to switch, its top `game.ini` is
never repaired from version folders, and Remove files offers what is on the
card.

The screens are C++17 on [borealis](https://github.com/xfangfang/borealis)
(xfangfang's fork, Apache 2.0), which `scripts/bootstrap.sh` clones to
`external/borealis` at a fixed commit. `scripts/build-settings.sh` builds it
with CMake. The `switch` target uses deko3d. The `desktop` target uses SDL2
and enables AddressSanitizer by default outside Windows.

| File | Contents |
|---|---|
| `main.cpp` | start-up: borealis, the system font, the style |
| `kit.*` | colours, screens, the sidebar, rows, lists, dialogs and pages |
| `home.cpp` | Home (the games list) and the ways between the screens |
| `games.*` | the game list, paths, the running application |
| `game_icon.*` | a game's icon |
| `game_tab.cpp` | one game's settings, version, DLC and reset |
| `check_page.cpp` | Check files |
| `remove_page.cpp` | Remove files and Remove all files |
| `install_page.cpp` | Install a title: from the computer (USB, network) or the card's `install/` |
| `install.h`, `install_switch.c` | the console's content services and address for it, and what a title holds beside its icon (the version that built it, for the games list) |
| `transfer_page.cpp` | Transfer files: the SD card as an MTP device of the computer |
| `usb.h`, `usb_switch.c` | the USB port for both |
| `console_tab.cpp` | System (Install a title, Transfer files, last run, running game, HOME menu icons, logs) and About |
| `platform.h`, `platform_switch.c` | the console services the app uses |
| `platform_desktop.c`, `script.cpp` | stand-ins for running it on a PC |
| `res/` | the app's own romfs files; `icon.jpg` is the NRO icon |

Which rows a game shows is decided in `src/common/settings_model.c`; the
screens only draw them.
