# Runtime

Starts the game and runs beside it until it stops.

| Area | Main files |
|---|---|
| Start and stop | `boot.c`, `loader.c`, `layout.c`, `selftest.c` |
| Game code made to run on the Switch 1's CPU | `rewrite.c`, `hook.c` |
| System calls and services | `gate.c`, `ipc.c`, `iface.c`, `s2only.c`, `ro.c` |
| Memory | `commit_boot.c`, `heapalias.c`, `reclaim.c`, `zerofill.c`, `zram.c` |
| Game files from the SD card | `romfs_boot.c`, `romfs_io.c` |
| Graphics (NVN on deko3d) | `nvn.c`, `nvn_dk.c`, `nvn_vpool.c`, `gfx.c`, `gfx_service.c` |
| Upscaling and frame generation | `nvn_upscale.c`, `nvn_fg.c` |
| Movies | `movie.c`, `movie_vpx.c`, `vdec.c`, `vdec_vpx.c` |
| Logs and crash reports | `logfile.c`, `gamelog.c`, `crash.c`, `stall.c` |
| Frame rate for overlays | `saltynx.c` |
| Shaders | `shaders/` |

Code that runs on the game's threads uses no libnx thread state, no C library
calls that need it and no blocking locks. Values for a single game belong in
its profile, not here.
