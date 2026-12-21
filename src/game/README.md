# Game title

`main.c` is the main of every game's installed title (the ExeFS `main`, built as
`build/o2n-game.nso`). It finds its game files and boots the game directly, as
the game's own title would.

- The title's program ID comes from `svcGetInfo(ProgramId)`. The folder under
  `sdmc:/switch/ounce2nx/games/` whose `game.ini` names that ID is the game.
- Settings come from that folder's `settings.ini` (`include/o2n/config.h`).
- The boot is `o2n_boot` in `src/runtime/boot.c`. The entry point loads
  profile defaults after reading user settings. It opens the boot console
  on a startup error or configured early stop to display the reason and
  log path.
- No title IDs or game-specific values here. They come from the selected game profile through
  `scripts/pack-game.py` and `scripts/sdftp.py push-game`.
