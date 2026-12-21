# Runtime

Everything from the title's start to the game's stop.

| File | Responsibility |
|---|---|
| `boot.c` | Boot sequence, cleanup on failure, supervisor loop, final report |
| `selftest.c` | Self-test of the rewrite, map and gate path on synthetic code |
| `rewrite.c` | Cortex-A57 in-place rewrites and per-site stubs, including CAS and scaled ticks |
| `rewrite_cache.c` | Validates and stores per-module rewrite sites in `rewrite-plan.bin` |
| `layout.c` | Arena layout: modules in load order, then the patch area |
| `loader.c` | Own process handle, heap sizing, permissions, unmapping |
| `gate.c`, `gate_asm.s` | SVC gate: trampoline, dispatcher, real-SVC table, game entry |
| `ipc.c`, `iface.c` | Service trace, Switch 2 command handling, local objects and their tables |
| `s2only.c` | Hooks for Switch 2-only SDK features (no guest, no sensor) |
| `crash.c` | CPU exception handler for every thread |
| `logfile.c` | Drains the log ring to SD, batches writes and syncs with `o2n/logflush.h` |
| `stall.c` | Stall report: thread registers and call chains when the game stops presenting |
| `gamelog.c` | The game's debug print and probes |
| `commit_boot.c`, `commit_asm.s` | Lazy memory: setup, self-test, the fault entry |
| `zram_fault.c` | Restores compressed heap chunks on faults and before device access |
| `reclaim.c` | Reclaims zero pages, packs cold chunks, services SD swap, and adapts packing bursts with `o2n/packpolicy.h` |
| `zerofill.c` | Zero fills of lazy memory |
| `romfs_boot.c`, `romfs_io.c` | Serves loose or packed RomFS, v2 compressed images and matching sparse overlays. Mounts DLC images and serves reads on game threads |
| `hook.c`, `hook_asm.s` | Single-pass catalog of requested exports and hook veneers |
| `gfx.c`, `gfx_service.c` | Graphics hooks (nv, vi) and the graphics service thread |
| `nvn.c` | NVN entry points on game threads: objects, command buffer recording |
| `nvn_dk.c` | deko3d service: memory, textures, shader loads, draw replay, queue fences, copy batching and presents |
| `nvn_vpool.c` | NVN virtual memory pools: GPU ranges, page mappings, textures in them |
| `nvn_selftest.c`, `nvn_cstest.c` | NVN self-test and console compute shader tests |
| `saltynx.c` | Frame rate and resolutions for SaltyNX overlays: finds the NX-FPS block, updates it at each present |
| `movie.c`, `movie_vpx.c` | The SDK's movie decoder, taken over: methods and the libvpx worker |
| `movie_avc.c` | H.264 decoding with adaptive speed tiers and optional 1080p output scaling |
| `shaders/` | The runtime's own test shaders (compiled with uam at build time) |

The service uses `o2n/dksh_edit.h` to classify potential Maxwell shader
writes at load time. Genuine image stores still require visibility before
consumers. Independent 2D copies can share an exit barrier, and a later
copy can reuse certified synchronization when it covers the same work.

See [SD writes and memory packing](../../docs/engine-switches.md) for
the swap and logging keys.

- Code that runs on game threads (see `GAME_THREAD_OBJS` and the NVN and movie
  notes in `app/Makefile`) uses no newlib or libnx thread state and no
  blocking locks.
- Every unimplemented operation returns a typed error and logs once.
- No title IDs, fixed addresses or per-game values in this directory.
