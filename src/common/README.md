# Common

Code shared by the game title, the settings app and the runtime. It has no
console dependencies, so it also builds on a PC.

| Area | Main files |
|---|---|
| Settings and game profiles | `config.c`, `settings_model.c`, `patch.c`, `patch_file.c` (a player's own patches) |
| Dumps, versions and DLC on the SD card | `dump.c`, `content.c`, `dlc.c`, `romfs.c`, `remove.c` |
| Game code files | `nso.c`, `nro.c`, `npdm.c`, `codec.c` |
| Memory | `commit.c`, `slab.c`, `giveback.c`, `heapfree.c`, `ztail.c` |
| Graphics commands, formats and memory pools | `nvn_cmd.c`, `nvn_fmt.c`, `nvn_vmap.c`, `nvn_state.c` |
| Shaders and upscaling | `dksh_edit.c`, `gsfold.c`, `upscale.c` |
| Frame generation and frame rate overlays | `fgpace.c`, `fgsched.c`, `fgfill.c`, `fpsblock.c` |
| Movies | `movie_core.c`, `vdec_core.c`, `yuv.c` |
| Packed titles and the start screen | `packed.c`, `hbnro.c`, `settings_start.c`, `splash.c` |
| File check of a game on the SD card | `filecheck.c` |
| Screen of the module dump title | `dumpscreen.c` |
| Log and text | `log.c`, `util.c`, `textdraw.c` |

Files listed under `GAME_THREAD_OBJS` in `app/Makefile` also run on the
game's threads. They use no C library calls and no floating point.
