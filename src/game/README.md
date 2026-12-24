# Game title

`main.c` is the program inside every game's installed title. It finds the
game's folder on the SD card by the title's ID, reads its settings and starts
the game. When a game cannot start, it shows the reason and where the log is.

It is the same for every game. What is specific to one game comes from its
profile in [`games/`](../../games/).

| File | Contents |
|---|---|
| `main.c` | start-up; a packed title also installs its settings files on the SD card |
| `start_screen.c` | the start screen, where + or - opens the settings app |
| `hbnro_launch.c`, `hbnro_entry.s` | run the settings app inside the title |
| `title_log.c` | the log of a run that does not start the game |
