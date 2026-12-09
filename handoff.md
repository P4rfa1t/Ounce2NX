# Ounce2NX development handoff

Snapshot as of 2026-12-10. Read [AGENTS.md](AGENTS.md) for development rules and run commands from the repository root.

## Repository and build snapshot

| Item | Status at handoff |
| --- | --- |
| Branch and version | `main`. Source version `0.1.3` in `include/o2n/version.h` |
| Latest Switch runtime (v10) | `build/o2n-game.nso` is 1,218,463 bytes. GNU build ID `99c739267cbc5db721590ccb0825b3ebaa797741`. SHA-256 `0fd7436f7be376060de979158b247ba30110b914602ec32cc2d22bc2af661b13`. Built in devkitA64 Docker with `uam-kind = o2n`. |
| Switch Settings (v8) | `build/Ounce2NX.nro` is 2,818,788 bytes. GNU build ID `f2d8e4c30e6293e70ee6b6a265f9dfb19f2b94eb`. SHA-256 `d25cee9d81b03aa8ced810e80f559a005da401b31280d77b69ec6ddd25469950`. Built with Borealis in devkitA64 Docker. |
| Fire Emblem NSP (v10) | `Fire Emblem Fortunes Weave.nsp` is 1,346,776 bytes. SHA-256 `d94e37d82a1cc13ac9f79ed80ced54c832abcbde9ebb93a86acab2506a234764`. The pack receipt matches v10, and full FTP readback matched the local package. |
| Last verified Switch 1 run (v9) | GNU build ID `77ae0a79a49ac8ce16bcbe3c9ab0c530f4744b10`. The 1,217,986-byte NSO had SHA-256 `69c78c14fa791670908a7704da8975ccead2eada200e84ceba1b47dce02de3f1`. |
| Remotes | `origin` is `https://github.com/P4rfa1t/Ounce2NX.git`. `upstream` is `https://github.com/traumzip/Ounce2NX.git` |
| Local PR branches | `pr/fix-bindless-txq-size` and `pr/shader-perf` |
| Runtime for earlier timeout reproductions | Build `b4bdd27d05d501d1` corresponds to the runtime source in `0270305`, with `uam-kind = o2n`. The local NSO was 1,180,135 bytes and its verified SHA-256 was `61ee010e00c0fa59134cc93ffa830275c71baa77dd9ede2710d79153b0e4b9b2`. Both Switch logs identify that runtime by build ID |
| Diagnostic runtime tested on Switch 1 | GNU build ID `f46e19e1090a8853cbbed0bdd9d4dedb25cdc57a` (log prefix `f46e19e1090a8853`). The 1,194,411-byte `build/o2n-game.nso` has SHA-256 `d6963b1d4254d1f88c436c64f524bf6dbf0452a55f185a125ef542c563839fe3`. Built from the uncommitted diagnostics on `dc6ee34` with `uam-kind = o2n` |
| Earlier runtime with tight mip mappings | The NSO was 1,195,064 bytes. GNU build ID `b61a092d7b459703f2128d551d5093a664c1c4f3`, SHA-256 `5afdc4f64ea06047285f82b35fd5751966425de47f792fedd43cfdf5824e727d`. Built in devkitA64 Docker with `uam-kind = o2n` and the Linux compiler stamped `9e21c614a274679b`. |
| Upstream release | [Author's GBAtemp release thread](https://gbatemp.net/threads/release-ounce2nx-play-your-switch-2-game-dumps-natively-on-a-switch-1.687303/) |

GitHub links for checking remote status. [Repository](https://github.com/P4rfa1t/Ounce2NX) · [Tags](https://github.com/P4rfa1t/Ounce2NX/tags) · [Releases](https://github.com/P4rfa1t/Ounce2NX/releases) · [Open issues](https://github.com/P4rfa1t/Ounce2NX/issues?q=is%3Aissue+is%3Aopen) · [Open pull requests](https://github.com/P4rfa1t/Ounce2NX/pulls?q=is%3Apr+is%3Aopen)

| Commit | Change |
| --- | --- |
| `0c37579` | Initial codebase |
| `9ff2870` | Marked the game support list as a work in progress in the README |
| `e78d1a6` | Fixed a GPU crash caused by depth textures and bumped the version to `0.1.1` |
| `9054027` | Fixed `dFdy` in the shader compiler, added support for recompiling only affected shaders and bumped the version to `0.1.2` |
| `bb9c6c2`, `538f425` | Added Windows releases and bilingual UIs, then wrote the development and handoff docs in English |
| `b13b241`, `77a4656` | Added Windows MTP, fixed bundles and host compatibility, sped up shader processing and fixed prebuilt tool discovery in release CI |
| `e671189`, `afe23d2` | Released upstream `0.1.3` with anti-aliasing, more render sizes and game removal. Merged it while preserving Windows, internationalization and shader changes |
| `2de2294`, `db03e55` | Fixed standalone update NUP profile versioning and added the standalone host ZBIC decoder and NSO normalization |
| `a2ea9a9`, `e747047` | Sped up shader extraction from loose RomFS files and added a dynamic memory budget and bilingual shader ETA |
| `26bb7fe` | Fixed bindless `TextureQuerySize` operand type lookup |
| `f1bbeca`, `e5ad903` | Sped up movie pack builds, added encoding speed controls and retried oversized encodes to fit original slots |
| `eaca3cd`, `8e595af` | Added split RomFS images on SD and removed duplicate host scripts from the toolkit archive |
| `365b767` | Translated `PACGA` using QARMA5-64 |
| `0270305` | Harden runtime, add VP9 native bridge, fix startup flash, and bracket GPU faults |
| `1146fca` | Populate all NACP language slots in game wrapper |
| `dc6ee34` | Update development guidelines and handoff for the runtime changes |
| `7022266`, `96ed2e9`, `6386453` | Add GPU timeout diagnostics, fix the `uam` `CFGIterator` epilogue, and record the game UBO texture binding findings |

## Recent runtime and wrapper changes (0270305, 1146fca)

The runtime changes landed in `0270305` and the wrapper language change landed in `1146fca` on `main`.

| Group | Files and behavior |
| --- | --- |
| Reference runtime adaptations | `src/runtime/gate.c` and the new `src/runtime/gate_affinity.h` adapt thread affinity and the SVC gate. `src/runtime/ipc.c` and `include/o2n/ipc.h` adapt Switch 2 `IAudioDevice` IPC for Switch 1. |
| Logging and stalls | `src/runtime/logfile.c`, `src/common/log.c`, `src/runtime/stall.c`, `src/runtime/boot.c`, `include/o2n/boot.h` and `include/o2n/log.h` cover logging, the play-time log writer and stall reporting. |
| NVN and memory hardening | `src/common/nvn_cmd.c`, `include/o2n/nvn_cmd.h`, `src/common/nvn_fmt.c`, `src/runtime/nvn.c`, `src/runtime/nvn_dk.c` and `src/runtime/nvn_vpool.c` cover command-buffer handling, NVN info, binding and virtual-pool mapping. `src/runtime/reclaim.c` and `include/o2n/reclaim.h` harden reclaim. The hook limit also changes in `include/o2n/hook.h`, `src/common/nro.c` and `src/runtime/boot.c`. |
| New runtime host tests | `tests/test_gate_affinity.c`, `tests/test_ipc_audio_device.c`, `tests/test_log_and_nvn_info.c` and `tests/test_nvn_cmd_cb.c`. |
| VP9 native video bridge | `vdec → NVNnativeImage → NVNtexture` spans the new `include/o2n/vdec_native.h`, `include/o2n/vdec.h`, `src/runtime/vdec_priv.h`, `src/runtime/vdec.c`, `src/runtime/vdec_vpx.c`, `include/o2n/nvn_abi.h`, `src/runtime/nvn_priv.h`, `src/runtime/nvn.c` and `src/runtime/nvn_dk.c`. `src/runtime/boot.c` selects compatible decoder hooks and defers decoder startup. The new `tests/test_vdec_native.c` covers the native image bridge. |
| Wrapper language | `fix_nacp` in `scripts/pack-game.py` sets the 16-language mask and fills empty title and publisher slots. `tests/test_windows_compat.py` covers it. |
| Startup display | `app/Makefile` wraps `__nx_win_init` and `__nx_win_exit`. `config/game.npdm.json` grants `vi:u`. `include/o2n/gfx.h`, `src/game/main.c`, `src/runtime/gfx.c`, `src/runtime/gfx_service.c`, `src/runtime/boot.c`, `src/runtime/nvn_priv.h` and `src/runtime/nvn_dk.c` defer the boot console, manage VI lifetime and retain a compatible swapchain in `g_sc_cache` across same-layer reopens. |
| GPU fault and timeout diagnostics | In `src/runtime/nvn_dk.c`, `gpu_channel_log()` returns the NV error type. Both `gpu_error_report()` and `gpu_error_poll()` use `gpu_fault_bracket_dump()` to log the failed and sibling queue list tables. On a type 4 timeout with a known last completed list, the dump prioritizes full records for the first unpassed list within the retained record range. |

### Local untracked workspace files

The three local WIP profile directories `games/fire-emblem-fortune-s-weave/`, `games/pragmata/` and `games/the-legend-of-zelda-ocarina-of-time/` remain untracked. Leave them unstaged and out of runtime commits unless their inclusion is intended.

## Display and dynamic resolution (v9–v10)

- Switch 1 testing of Fire Emblem Update 1.1.1 on v9 confirmed that `display.w/h` reduced pool 4's first four GPU blocks from 127 MiB to 15 MiB, saving 112 MiB. The game reached at least 11,065 frames and 5,584 MiB cumulatively mapped without a crash or GPU error.
- In v9 the live controller recorded 12 down steps and 51 up steps, moving from 1280×720 to 416×234 and back up to 1152×648. DLSS network 3 kept its 1280×720 input and output. The previous hook was at the final initialization call. The NSO registers `main+0x64a660` through the function pointer loaded at `main+0x1812840` for `Gfx->PostUpdate`. Profile 5 supplies the renderer's `+0x40e8` pointer.
- v10 hooks `main+0x64a684` inside the renderer routine before it compares the pending and current sizes. The cave restores the displaced load and branches to `main+0x64a688`. Both branches fit the actual ExeFS layout, with 15.36 MiB of reach remaining after the rewrite scan and a 1 MiB reserve for boot hooks.
- The v9 display self-test mapped under 8 MiB and read back `0xffbf7f40` after drawing. Its color check stopped the test before promotion. v10 accepts one LSB of rounding in RGB, checks the deferred clear outside the slim area, requires promotion to preserve the original drawn pixel exactly, and checks that one full GPU block remains. Successful slimming and promotion messages now use info level.
- All 12 standalone C11 tests, 123 Python tests, both UI translation checks, 10 cave sources, the build-ID check and the runtime map license check passed. The INI and NSP were deployed and read back in full over FTP. The 2,998-byte `game.ini` has SHA-256 `ed143b03ae6a6027dc1be3f6d1fd4c05bb03242459f2bb7d8bd8b831fcdcae9c`.
- v10 awaits a Switch 1 boot with `diagnostics = on` to verify promotion readback and observe DLSS input sizes changing during gameplay.

## Fire Emblem local quality settings

- Shadow map sizes are 1536, 768 (default), 512 and 256. The patch changes Profile 5's shadow-map side length at initialization, which both the target allocation and the texel-offset calculations use.
- The environment atlas choices are Full (2048) and Half (1024, default). The half-size cave changes Profile 5's atlas scale at `+0x30` to 0.5 and preserves the adjacent field at `+0x2c`. The smaller atlas has one-quarter of the pixels.
- The deferred shadow filter choices are Full, Fast (4-tap, default) and Sharp (1-tap). The fix pack includes 50 compiled variants for 25 shaders and retains all 21 original image fixes byte-for-byte. The v10 profile uses its 16 shader-swap slots for two variants of eight shaders, including all seven matching shaders observed in the hardware log. Other matching shaders retain their original filtering on v10.
- Full FTP readback matched `game.ini` (5,678 bytes, SHA-256 `c9707c07d15cfd029a4f0e9f4e52b99774b8d889a7313486adb690a3d5ede499`) and `shaders.fix.pack` (2,256,264 bytes, SHA-256 `9e47d9eb09a2c97fbf632dbdb5e032ae29e13ad790f0dac389f099427e241e8d`). The local profile remains untracked. The settings are ready for a hardware run on v10.

## Switch 1 hardware status

The December 9 hardware report covers *Fire Emblem: Fortune's Weave* with Update 1.1.1.

### Verified on hardware

| Change | Observed result |
| --- | --- |
| VP9 opening cutscene, build `ee72b05369542f98` or later | Held 30.0 FPS over 600/600 frames at 33.3 ms per frame, with zero black frames and zero deko3d errors. |
| Wrapper language selection, build `258c20124d4a727f` or later | `GetDesiredLanguage` returned `"zh-Hans"` automatically without a manual language override. |
| Startup flash, build `3f0e7e8f5eb19f72` or later | The user confirmed the flash was gone. `window 1` reused the cached swapchain across a window reopen. |
| Post-dialogue 147 MiB allocation failure | With per-game `texture_size = 512` in `settings.ini`, the runtime skipped 554 MiB of larger mip levels and returned 239 MiB. It loaded pools 463–486 and reached frame 2075 with 106 MiB free and zero failed maps. |

### Perceived loading time

Measured startup times were comparable before and after the flash fix.

| Interval | Before (`258c2012`) | After (`3f0e7e8f`) |
| --- | --- | --- |
| Self-test to `rtld` | 2.89 s | 2.91 s |
| `rtld` to present 1 | 4.40 s | 4.51 s |
| `rtld` to present 64 | 9.35 s | 9.41 s |
| `rtld` to present 512 | 24.66 s | 24.69 s |

Removing the boot and layer-swap flashes merged startup and the game's first 60-plus pure-black frames into one continuous black screen. The separate 4.51 s wait after dialogue in earlier runs came from the GPU timeout resolved below.

### Resolved post-dialogue GPU timeout in `uam`

On diagnostic build `f46e19e1090a8853`, per-draw checkpoints isolated `q1 list 7537 #1437623` (`DRAW prim 5 count 4`, program slot `1931`, VS `04c5d3efd8a12f18`, FS `04865110b5bd18b8`, `front 0x2010`, `CROP 0x1558`). `q2` advanced through lists `2646..2650` only after the `q1` channel fault released its fences.

Disassembly of `04865110b5bd18b8` showed `PRET 0x0000` at `0x0008`, `BRA 0x0008` at `0x1ef8`, `RET` at `0x2568` and zero `EXIT` instructions. Every fragment entered an unconditional infinite loop. This was the only shader among all 16,888 in the pack with the missing `EXIT`, `PRET 0` and `BRA 8` pattern.

In `mesa-imported/codegen/nv50_ir_graph.cpp`, `CFGIterator::search()` uses `incidentCountFwd()`, which counts all non-`BACK` incoming edges (`TREE`, `FORWARD` and `CROSS`). When the normal `END` (`TREE`) predecessor reached the exit before the early `RET` (`CROSS`) predecessor, the `TREE` edge incremented `cfgExit->tag` to `1`, below `incidentCountFwd()`. The `CROSS` edge then incremented it to `2`, failing the `tag == 1` test. The iterator skipped `cfgExit`, omitting `exportOutputs()` and `OP_EXIT` and leaving `binPos == 0`.

The `nv50_ir_graph.cpp` fix in `tools/shaders/uam/o2n-uam.patch` restores the epilogue. The rebuilt `o2n-uam` (`77016ace85149b0c`) has a matching `changes.json` rule. `tests/test_shader_perf.py` adds an early-return regression with five GLSL lines after `#version`. See [Verification and CI](#verification-and-ci) for the test and shader comparison results.

On Switch 1, deploying the minimal 10,048-byte `shaders.fix.pack` containing the rebuilt `04865110b5bd18b8` (SHA-256 `88e84ce525d33fca769175507aec6538b189bf651541662402b37ecd393f0b5c`) eliminated the post-dialogue timeout. The game passed dialogue and ran for 3,000+ frames into 3D scenes and the world map with zero GPU timeouts and zero deko3d errors.

### 3D and world-map rendering fix pending Switch 1 verification

Switch 1 screenshots show crisp, full-color 2D UI and portraits, dark 3D character silhouettes over a black background, and incorrect world-map textures. The map shows a black-and-white noise or foam texture and an orange 6×3 particle cloud flipbook sheet.

The original shader metadata and TGSI showed 23,303 regular sampler bindings from game UBOs across 1,945 shaders. The affected banks were 4, 5, 6, 7, 11, 14, 15 and 16. The packer skipped those bindings because the runtime can bind regular samplers from NVN's bank-2 driver table. The draws therefore read zero descriptors or descriptors left over from earlier draws.

The Windows translator now emits native bindless pool handles for game UBO reads, including handles encoded directly in Ampere texture instructions. Translator output version 2 invalidates older translation caches. All 22 sampled Fire Emblem shaders translated and compiled with patched uam. `04865110b5bd18b8` and `c38fb87f76956273` each have zero residual non-pool UBO sampler bindings and retain their original bank-2 bindings 0, 1 and 2. A synthetic compute shader confirmed that a handle loaded through compute's uniform address table is read from the original SSBO.

From about frame 2,700 in the same run with `texture_size = 512`, `MapPhysicalMemory(204800 KiB)` calls failed with `0x10801` as free memory fell to about 41 MiB. Reclaim subsequently stabilized free memory around 130 MiB.

### Post-world-map allocation failure

The latest Switch 1 report for `f46e19e1090a8853` with `shaders.fix.pack` found zero GPU timeouts across 3,000–4,200 frames. Around frame 2,246, both 200 MiB physical allocations failed after their reclaim waits. The log reported 554 MiB of mip levels left out, 239 MiB returned and 295 MiB pinned by GPU blocks.

The runtime now maps kept mip chains in partial GPU blocks aligned to the backing chunk, with a 64 KiB minimum. Adjacent textures and buffers use tight blocks if their normal windows intersect a recorded cut or would recommit extra memory. Reclaim checks every overlapping block, and the GPU address fallback covers all partial blocks in a window. The boot mip self-test now copies from a cut texture mapped in one chunk of a larger pool. WSL2 C11 checks passed for `test_nvn_range`, `test_nvn_fault`, `test_nvn_cmd_cb` and `test_log_and_nvn_info`. The Docker build and runtime license map check passed.

### Physical RAM exhaustion after skipping dialogue

The hardware report for `6f88bcb19b1bf45a` verified the cubemap TIC and folded affinity fixes. Skipping dialogue increased the game's mapped physical memory by 472 MiB to 4,440 MiB. Process use reached 3,276 of 3,285 MiB with 0–12 MiB free. Eight physical maps failed with `0x10801` and 128 consecutive nvdrv submissions failed with `0xd5c`. The game aborted at `sdk+0x1a5500` with `0x2f5e02`. Pool 4 held 584 MiB in partial GPU blocks and retired none. Earlier runs also recorded reuse of discarded finalized-pool data. The log reports that loss when a later pool or texture reads it.

Pool buffer reservations now mark exact 64 KiB physical chunks in a lazy bitmap. The graphics service can evict finalized partial-pool textures after four frames or one second, or after one frame or 100 ms under pressure. A failed map permits a forced pass if the urgent pass returns no physical bytes. Eviction checks bound render targets and waits for GPU fences. Retirement removes GPU block lookups and image mappings before returning whole originally empty chunks that no remaining block or live pool shares. The service logs evicted textures, retired blocks and recovered KiB.

The supervisor rings the graphics service before pausing game threads for CPU reclaim. For an OOM pass that returns less than 32 MiB from CPU reclaim, it waits up to 150 ms for GPU progress and counts returned GPU bytes before marking the pass empty. Partial GPU block creation can retry after urgent reclaim with the requested span protected. The CPU-inaccessible texture table holds 16,384 entries. Its linked BSS symbol grew from 96 to 384 KiB, an increase of 288 KiB.

The Fire Emblem ZBIC `main` NSO shows that `main+0x18102a4` and `main+0x18102b4` build the 3840×2160 pair. The constructor stores it in globals at `main+0x6467f0` and `main+0x6467f8`. `main+0x648098` and `main+0x64809c` load those globals for the two swapchain textures. `main+0x5e06c` loads the descriptor size for their texture builder, `main+0x5e19c` reloads the loop count after initialization, and `main+0x5e324` passes the texture array to the window builder. The other texture constructor reads the descriptor at `main+0x53e8c` and `main+0x53ea0`. `main+0x54058` follows the texture initialization call. One caller at `main+0x647514` uses the global dimensions. The nearby calls at `main+0x6475a8` and `main+0x647640` build their descriptors from renderer fields.

The present wrapper at `main+0x5d1c8` passes the window and a texture index to `nvnQueuePresentTexture`. The crop calls at `main+0x6498f0` and `main+0x64991c` select dimensions from two renderer field pairs. The DLSS output builder at `main+0x1913c10` takes dimensions from its own descriptor. The existing sites at `main+0xaa97ac` through `main+0xaa97cc` build and store the separate profile-5 1280×720 output and 640×360 render sizes. The disassembly did not establish that the viewport, crop and DLSS dimensions would follow a 720p allocation across all four targets. The render-size patch file and installed `game.ini` were left as they were.

### Graphics and compute push constants

The packer now retains bank 24 bindings for existing DKSH modules. The runtime records inline graphics and compute pushes for index 0, replays partial writes into separate 1 KiB banks per queue, and binds them at the slots declared in the pack. Graphics stages share one command-ordered block. Compute uploads use the shared constant ring and invalidate cached bindings on wrap. Repack the affected modules with their binding JSON to add bank 24 metadata.

The packer regression and native GCC checks passed, including a host harness with mocked deko3d calls for recording, replay, graphics uploads, and compute ring reuse. The latest Switch runtime build includes the bank 24 changes. Hardware verification is pending.

### deko3d cubemap face views

The runtime builds `o2n_dk_tic.o` from deko3d 0.5.0's TIC generator with `o2n-deko3d-tic.patch`. The patch applies the view's `layerOffset` to the descriptor address for a 2D view of a cubemap face. The NVN startup check `dk_tic_check` compares the TIC addresses for faces 0 and 2 of a 16×16 cubemap. A native GCC harness with stubbed memory and layout calls confirmed that the original generator aliases face 0 and the patched one passes the check.

The Docker build applied the patch and compiled the replacement. The linker map shows `o2n_dk_tic.o` provides `dkImageDescriptorInitialize` and excludes `libdeko3d.a(tic_generate.o)`. The runtime map license check passed. The hardware run of `6f88bcb19b1bf45a` verified the TIC fix.

### Horizon OS single-core thread starvation

`o2n_gate_fold_mask` lets workers folded from Switch 2-only cores run on multiple Switch 1 application cores, addressing starvation when equal-priority workers share a single core. The default mask uses the spare cores for equal, higher, or unknown worker priorities and all application cores for known lower-priority workers. The SVC gate uses it for folded `CreateThread` affinity and `SetThreadCoreMask` requests. The C11 affinity regression passed in WSL2. The hardware run of `6f88bcb19b1bf45a` verified the battle transition.

### v5 hardware findings and Step 2

The v5 `last.log` read back from Switch 1 identifies runtime `3d4771ef9307964d`. The pool 4 overhaul retired more than 600 MiB of churned render targets. The game reached full 3D combat and 7,618 presents before a data abort.

Step 1 is deployed on `s10001`. `shaders.fix.pack` contains the 21 shaders reported in `shader-images.txt` rebuilt with their bound `R11G11B10Float`, `RGBA16Float` and `R16Float` formats. The pack is 162,600 bytes and `shaders-warm.txt` is 17,404 bytes with 916 shader entries. Pre- and post-transfer SD readbacks of both files and the 68-byte `settings.ini` match by SHA-256. The settings readback confirms `texture_size = 512`.

| v5 observation | Step 2 change |
| --- | --- |
| `O2nGbKeep` returned 48 MiB of finalized-pool data. Later pool reuse read zeros in 45 textures. | Reclaim falls back to `O2nGbKeep` only after a failed map and an uninterrupted zero-yield CPU pass. It stops requesting fallback batches when one returns memory. |
| At 0–10 MiB free, a CPU prescan read 753 MiB across 2,357 memory queries and yielded zero. Core 0 frame spikes reached 230–242 ms. | Track CPU zero-page yield separately from GPU and finalized-pool bytes. After a yield below 32 MiB, prescan at priority `0x3B` on application cores `0x7`, even for urgent passes. Keep the urgent batch pause schedule. |
| Nine texture initializations took 1,013–1,033 ms with no reclaim progress. | Retry `o2n_gb_back` immediately when reclaim returns memory. Bound failed-map polling to nine 5 ms waits and skip the second `gpu_commit` when GPU reclaim returns zero. |
| Eight 510–796-entry submissions with flags `0x104` failed with `0xd5c` at about 486 MiB free. One present call took 559 ms. | Submit at most 256 entries at a time, route waiting to the first chunk and fence output to the last, and use scratch fence storage on earlier chunks. Retry `0xd5c` at 2 ms intervals with 16 retries per kickoff. Libnx 4.12.0 maps the logged result to `LibnxNvidiaError_Timeout`. If a chunk fails after earlier chunks landed, compact the pending entries so libnx can submit the remaining commands without replaying the accepted prefix. |

DBI installed Step 2 through `5: SD Card install` (`s10005`). A readback of the 1,332,952-byte base NSP from `4: Installed games` (`s10004`) matched every PFS0 entry name and all three NCA payloads byte-for-byte against the packaged NSP. DBI's exported NSP has its own container SHA-256 `fc4755bd9f92fb3c824b7ef39d482e464d170c8a92df2d5d80c714a96af99afb`. The v6 run below verified Step 2 in gameplay.

### v6 hardware findings and v7

The v6 `last.log` from Switch 1 identifies runtime `a77eb479f190f1d0`. It recorded 20,381 presents with zero `0xd5c` errors, zero one-second `NC_TEX_INIT` freezes and 28 frames at or above 200 ms. Retirement freed 1,378.5 MiB across 1,168 GPU blocks. The game loaded 20 of the 21 shaders in `shaders.fix.pack`.

| v6 observation | v7 runtime change |
| --- | --- |
| At log lines 1936–1943, fragment shaders `d3e4e8759508cdf9` and `22e1069408ac5b9e` read unbound bank 7 for the Volcano Eruption particle alpha fade. Stale constants could turn the blend alpha into NaN or a large value, producing opaque black quads or a white HDR blast. | Bind a single lazily allocated 64 KiB zero-initialized block for empty game UBO and storage slots, including storage bindings sourced from a UBO. Both bindings use the existing graphics bind cache and preserve missing-slot logs. |
| Log lines 1321–1933 show unordered image dispatches, including successive `ff282a018acabdf9` HDR mip passes and a draw after `6f7220a5132ba132` with only a fragment wait. | Track outstanding image dispatches per queue. Before the next image dispatch or draw, emit `DkBarrier_Full` with `DkInvalidateFlags_Image` when a compute-waiting barrier is missing. Game ordering diagnostics still run, and SSBO-only dispatches add no wait. An existing game compute wait also invalidates the image cache when an image dispatch is pending. |
| At frame 20,380 the chapter transition added about 215 MiB in `0x21` pools. Log line 16327 shows 1,046 MiB of larger mip levels omitted, 533 MiB returned and 183 MiB of whole chunks still pinned. `MapPhysicalMemory` and pool 4 recommits later failed with `0x10801` at 0–2 MiB free. | Use 256 KiB windows in CPU-inaccessible, non-virtual, non-shader pools with `texture_size` enabled and no `range_gb`. Cut textures keep their 64 KiB chunk alignment in this game. The 2 MiB lookup slots still cache one covering block, with a service-thread range-list lookup on a miss. |

The Docker deko3d 0.5.0 header at `libnx/include/deko3d.h` defines full ordering and image cache invalidation independently. The implementation prevents command prefetch across a full wait and treats L2 writeback and system-memory invalidation as separate operations. The new automatic wait uses image invalidation for GPU consumers on the same queue. [deko3d barrier implementation](https://github.com/devkitPro/deko3d/blob/v0.5.0/source/maxwell/gpu_base.cpp#L49)

The GPU span index now holds 8,192 entries with 96 KiB more static storage and retains binary-search reads. The host tests fill the index, find and remove the last span, and show that an earlier 256 KiB block leaves 11 full neighboring mip chunks available for giveback in the regression case. The v6 `nvdrv` status near the transition showed about 20 MiB available in the existing 24 MiB transfer memory. The smaller windows can increase the number of live GPU mappings, so measure driver usage and the pinned-mip total on the v7 replay.

DBI installed the v7 NSP through `s10005`. Its runtime build ID was `966d8b6bd9fb5d34edb7925576c69abda042bd5f`. After MTP reconnected, the base NSP exported through `s10004` matched all three packaged PFS0 entry names and NCA payloads byte-for-byte. The 1,332,952-byte DBI export has SHA-256 `782d4bc588cb5d7d5eed14247756c141c84566b5b3b59f9790d833c5375b9766`.

Pre- and post-install reads from `s10001` matched byte-for-byte for `settings.ini`, `shaders.fix.pack` and `shaders-warm.txt`. The settings specify `texture_size = 512` and the fix pack is 162,600 bytes. The warm file preserves the 17,404-byte prefix containing the original 916 entries, followed by 273 entries that v6 appended before the v7 install. The full 22,045-byte file has SHA-256 `18b8f1ec7ea00acd36d915602acb9a2818d67a66c5f566aa930cfcaafa454284`.

### v8 texture limit and Fire Emblem camera jitter

The runtime and Settings share the `full`, `2048`, `1024`, `512`, `256` choices. The existing mip-cut logic uses `256` directly as the longest-side limit for eligible textures. The local Fire Emblem profile defaults to `256`, and the regenerated `game.ini` includes the limit and five jitter patches. Its SHA-256 is `6dd5df991e59c5e32cefe589ec0d93ae9ee06e5ba55f701e0444a34127736432`.

The retained v6 hardware log shows DLSS network 2 evaluating at 960×540 with 1280×720 output. The single-frame stand-in used FXAA, bilinear filtering and sharpening while the 3D render size remained at 960×540. In Update 1.1.1, `main+0xab0500` computes Halton(2, 3) jitter and stores the current pair at camera offsets `+0x4c4` and `+0x4c8`. It keeps the previous pair at `+0x4cc` and `+0x4d0`. At `main+0xab085c` it subtracts the pair scaled by `(2/width, -2/height)` from the projection. The pass at `main+0xbc39a0` reads the same pair for `SetJitterOffset` at `main+0xb71130`, then `EvaluateDlss` at `main+0xb711e0`.

The local `37-jitter.ini` zeroes both components before their stores and projection use on the Halton and negative-phase paths. All five expected words were checked against the hash-verified, decompressed `main`. The patch retains the phase update, viewport dimensions and projection operations. Its visual effect and memory usage at `256` await Switch 1 verification.

## Immediate next steps

With DBI MTP connected, install the v8 NSP on `s10005` and verify the exported NCA payloads on `s10004`. Replace the existing Settings NRO on `s10001` and verify its SHA-256. Send the regenerated `game.ini` and change the installed game's `settings.ini` to `texture_size = 256`, preserving `shaders.fix.pack` and `shaders-warm.txt`.

Confirm runtime log ID `45ca68ad3c32fe1c` and the selected texture limit. Replay a 3D scene for camera jitter, then Volcano Eruption and the chapter transition past frame 20,380. Check the blast, rotated smoke billboards, frame pacing, `nvdrv` status and how many cut mip chunks remain pinned.

## Main workflows

1. **Offline PC builds, shaders and video.** Use the ExeFS and RomFS from your own game dump, or restore the dump directory from a `.nup` with `o2n_nup.py`. `pack-game.py` reads the profile, generates a per-title NPDM and NACP, and packages the shared `o2n-game.nso` into an NSP. With `exefs` configured, the packer verifies the dump's module build ID. Deploy ExeFS, RomFS and resource packs separately on the SD card. `o2n_romfs_pack.py` can package loose RomFS files as a split image. `o2n_shextract.py` extracts NVN2 programs, `o2n_xlate` translates Ampere instructions to GLSL using vendored Ryujinx code, and patched `o2n-uam` compiles GLSL to Maxwell DKSH. `o2n_shbuild.py` manages caching, parallel compilation and custom shaders. `o2n_shpack.py` collects DKSH and binding metadata. The optional `o2n_movies.py` uses FFmpeg and libvpx VP9 to re-encode larger WebM files and keeps overlay entries at the original file lengths.
2. **Switch 1 game runtime.** The installed title's `src/game/main.c` reads the current Program ID, locates the matching `game.ini` on the SD card, loads `settings.ini` and calls `o2n_boot`. The runtime verifies the NPDM, NSO and module build ID, loads, rewrites and maps modules, sets up SVC and IPC adapters, RomFS and memory, then starts the game thread. The game's AArch64 code runs natively. The game thread records commands through the NVN compatibility layer. The graphics service thread uses deko3d to manage resources, submit work and present frames. It loads Maxwell shaders from the offline pack. The supervisor loop handles exits, crashes, stalls and diagnostics.
3. **Settings NRO and desktop management.** Use `Ounce2NX.nro` to edit each game's `settings.ini`, check runtime status, stop titles that are still running and clear the HOME icon cache. The desktop GUI launches `tools/engine/o2n_engine.py` through `engine.cpp`/`proc.cpp` and reads progress, logs, results and errors over the JSON Lines protocol. The Python backend reuses the CLI implementation to select dumps, build NSPs, start or track shader jobs, prepare video packs and transfer files. `o2n_fetch.py` ships with the GUI, resolves GitHub refs, installs a toolkit for the matching commit and verifies the payloads bundled in the AppImage and Windows portable ZIP.

## Architecture and entry points

### Native modules

| Location | Key files and responsibilities |
| --- | --- |
| `src/game/` | `main.c` is the entry point for installed titles. It opens the boot console on error or early stop and displays the reason |
| `src/runtime/` | `boot.c` manages startup and cleanup. `layout.c`, `loader.c`, `rewrite.c` and `ro.c` handle module layout, mapping, Cortex-A57 adaptation and dynamic modules. `gate.c`/`gate_asm.s`, `ipc.c`, `iface.c`, `hook.c`/`hook_asm.s` and `s2only.c` handle system calls and SDK services. `commit_boot.c`/`commit_asm.s`, `reclaim.c` and `zerofill.c` handle lazy memory. `romfs_boot.c`/`romfs_io.c` handle RomFS. `gfx_service.c`, `nvn.c`, `nvn_dk.c`, `nvn_vpool.c` and `nvn_upscale.c` handle graphics. `movie*` and `vdec*` handle media. `crash.c`, `stall.c` and `logfile.c` provide diagnostics. `shaders/` contains built-in GLSL |
| `src/common/` | `config.c` and `settings_model.c` handle configuration and settings. `dump.c`, `nso.c`, `nro.c`, `npdm.c`, `codec.c`, `patch.c` and `romfs.c` handle file formats and validation. `commit.c`, `slab.c` and `spanset.c` manage memory. `nvn_cmd.c`, `nvn_fmt.c`, `nvn_state.c` and `nvn_vmap.c` provide portable graphics logic. `movie_core.c`, `vdec_core.c` and `yuv.c` provide core video logic |
| `src/settings/` | `main.cpp`, `game_tab.cpp`, `console_tab.cpp`, `kit.*` and `games.*` implement the UI. `platform_switch.c` uses Switch services, and `platform_desktop.c` provides test data driven by environment variables. `script.cpp` supports scripted desktop UI actions and screenshots |
| `src/gui/` | `main.cpp`, `app.cpp` and `*_tab.cpp` organize the screens. `engine.*`, `proc.*`, `json.*` and `tasks.*` handle subprocesses and the protocol. `desk.*`, `widgets.*`, `pick.*` and `icon.*` provide shared UI, file selection and icon conversion |
| `src/mtp/` | Implements the Windows Portable Devices helper used for USB MTP transfer |
| `src/borealis_notify/` | Contains `notification_manager.cpp`, its header and `notification_manager.cmake`. CMake replaces the upstream notification manager for both UIs |
| `include/o2n/` | `boot.h`, `gate.h`, `loader.h` and `rewrite.h` define runtime interfaces. `config.h`, `settings_model.h` and `patch.h` handle configuration. `nvn_abi.h`, `nvn_pack.h`, `nvn_cmd.h`, `romfs.h` and `movie_core.h` define ABI and data formats. `vdec_native.h` defines the native image bridge |
| `app/Makefile` | Builds with devkitA64/libnx using `-std=gnu11`, `-march=armv8-a -mtune=cortex-a57 -mtp=soft -fPIE`, `-O2 -g` and section flags. Produces the runtime NSO, template NPDM and linker map. Builds the deko3d replacement objects separately with `-std=gnu++17 -fno-rtti -fno-exceptions` |
| `src/settings/CMakeLists.txt` and `src/gui/CMakeLists.txt` | Require CMake 3.20 or later. Settings uses C11/C++17, with deko3d on Switch and SDL2 for desktop tests. ASan is off by default on Windows. The GUI uses C++17 and SDL2, defaults to Release and uses bundled SDL2 for the Windows portable ZIP |
| `src/settings/i18n.*` and both UIs' `res/i18n/` | The UIs share language resolution for `en-US` and `zh-Hans` and CJK font fallback. CMake copies the built-in Borealis resources, then adds each UI's translation JSON |
| `config/` | `game.npdm.json` is the 64-bit application metadata template. It defines threads, service access, memory and kernel capabilities. The packer fills in each title's Program ID. `settings.ini.example` shows version 3 of the user settings, including diagnostics, rendering, upscaling, dynamic resolution and frame rate |

### Game profiles

| Directory | `profile.ini` | `asm/` | `patches/` | `custom_shaders/` | `versions/` |
| --- | --- | --- | --- | --- | --- |
| `games/fast-fusion/` (Fast Fusion) | Yes | 8 `.s` files | 15 `.ini` files | None | None |
| `games/mariotennis/` (Mario Tennis Fever) | Yes | None | 8 `.ini` files | None | None |
| `games/pokopia/` (Pokopia) | Yes | 1 `.s` file | 12 `.ini` files | 9 `.glsl` files | None |

The table lists tracked profiles. For the local WIP profiles, see [Local untracked workspace files](#local-untracked-workspace-files).

`games/local.ini.template` lists paths for the local ExeFS, game icon, shader pack and video pack, along with clock and video preferences. Copy it into the matching profile directory as the ignored `local.ini`. The public `patches/*.ini` files load in filename order. Multi-version profiles support `versions/<version>/version.ini` and per-version `patches/`, `asm/` and `custom_shaders/` directories. The three tracked profiles each target a single version. Module build IDs and expected original patch values constrain the target code. See the [profile guide](docs/profile.md).

### PC tools and scripts

| Location | Contents and responsibilities |
| --- | --- |
| `tools/shaders/` | `o2n_cra.py` reads CRA, `o2n_shextract.py` extracts NVN2, `o2n_shbuild.py` translates, compiles and packs shaders, and `o2n_uamcheck.py` verifies incremental rules. `requirements.txt` pins `lz4` and, for Python versions earlier than 3.14, `backports.zstd`. `LICENSE-nxnative.txt` records the source. `uam/` contains `o2n-uam.patch` and `changes.json` |
| `tools/shaders/xlate/` | `Program.cs` supports GLSL or SPIR-V output and binding JSON. `o2n_xlate.csproj` defines a `net10.0` executable, enables unsafe code, disables nullable analysis and references the vendored Ryujinx code. `selftest` includes `HalfLaneTest.cs` and `PredLutTest.cs` |
| `tools/host/` | `o2n_nup.py` validates and unpacks NUP files. `o2n_movies.py` re-encodes video and builds overlay packs. `o2n_shpack.py` writes the main DKSH pack, split volumes, patch packs and storage-buffer correction tables. `o2n_romfs_pack.py` builds split RomFS images. `o2n_zbic.c` and `o2n_zbic.py` provide standalone ZBIC decoding and NSO preparation |
| `tools/engine/` | `o2n_engine.py` connects the local CLI to the GUI. `o2n_fetch.py` fetches source and a toolkit for the matching commit or installs the payload bundled in a desktop release |
| `scripts/bootstrap.sh`, `env.sh` and `build.sh` | Set up a new checkout and check tools, load the environment, and forward to `make`, respectively |
| `scripts/build-settings.sh`, `build-gui.sh`, `build-shader-tools.sh` and `build-hacbrewpack.sh` | Build Settings, the desktop GUI, the offline shader tools and the standalone NSP packer, respectively |
| `scripts/build-switch-tools.sh`, `build-windows-bundle.py`, `test-windows-bundle.py` and `o2n_pe.py` | Build Windows host tools in UCRT64, assemble the portable ZIP and verify isolated installation and PE dependencies |
| `scripts/build-mtp.sh` | Builds the UCRT64 USB MTP helper at `external/bin/o2n-mtp.exe` |
| `scripts/build-zbic.sh` | Builds the standalone host ZBIC decoder. The root Makefile exposes it as `make zbic` |
| `scripts/fetch-borealis.sh`, `fetch-fonts.sh` and `fetch-pfd.sh` | Fetch pinned versions of Borealis, IBM Plex and portable-file-dialogs, respectively |
| `scripts/build-toolkit.py`, `build-appimage.sh` and `test-appimage.sh` | Assemble prebuilt tools with matching source, package the AppImage and run isolated smoke tests, respectively |
| `scripts/pack-game.py`, `o2n_profile.py` and `o2n_cave.py` | Create profiles and package NSPs, parse profiles, and generate and validate patch INI files from cave assembly, respectively |
| `scripts/o2n_card.py` and `sdftp.py` | Wrap FTP, mounted directories and USB MTP through Windows Portable Devices or Linux GIO. Provide commands for generating configuration, syncing to the SD card and downloading logs |
| `scripts/collect-licenses.py` and `check-public-tree.sh` | Generate the license inventory and check the linker map, and scan the public tree for privacy and distribution violations, respectively |
| `tests/` | Python unittest modules cover movies (`test_movies.py`), NUP (`test_nup.py`), split RomFS (`test_romfs_pack.py`), shader performance (`test_shader_perf.py`), WPD MTP (`test_win_mtp.py`), Windows workflows (`test_windows_compat.py`) and ZBIC preparation (`test_zbic_preparation.py`). Standalone C11 tests cover split RomFS reads (`romfs_image.c`), `PACGA` (`test_pacga.c`) and the runtime changes listed above |

`third_party/` contains a subset of the deko3d 0.5.0 source and two patches, the VP8/VP9 decoding subset of libvpx 1.17.0, the Ryujinx 1.3.2 Shader/Common/Spv.Generator projects with nxnative and Ounce2NX changes, stb image headers and license texts. The ignored `external/` holds downloaded or built copies of Borealis, portable-file-dialogs, IBM Plex, hacBrewPack, Mbed TLS and uam, along with translator output and the shader Python virtual environment. devkitPro supplies the remaining runtime deko3d objects, libnx, stock uam and switch-tools. See the [build guide](docs/building.md), [command-line guide](docs/usage.md), [desktop GUI guide](docs/gui.md), [profile guide](docs/profile.md), [FAQ](docs/faq.md) and [licenses](docs/licences.md).

## Windows builds and internationalization

- MSYS2 UCRT64 builds the native `build/gui/ounce2nx-gui.exe`, `build/settings-desktop/Ounce2NX.exe`, `npdmtool.exe` and `nacptool.exe`, as well as hacBrewPack, patched uam and the self-contained translator. The portable ZIP bundles SDL2 and Python and installs the payload to `%LOCALAPPDATA%\Ounce2NX` on first launch. The GUI writes its settings to `%APPDATA%\Ounce2NX\desktop.ini`.
- Both UIs support `en-US` and `zh-Hans` and use the system language by default. Choose a language manually under **Settings** in the desktop GUI or **System** in the Settings NRO, then restart the app. For desktop tests, `O2N_LANG` can override the system language in **Auto** mode. The Settings NRO reads `ui.ini` from the Ounce2NX directory on the SD card. Set `O2N_SD_ROOT` to use an isolated directory in the desktop test build.
- Use WSL2 Ubuntu for Linux builds and public-tree checks. For a runtime-only build without local devkitPro, use a devkitA64 Docker container with the patched `external/bin/o2n-uam` on `PATH`, then run `make -C app FRONT=game`. Switch runtime and NRO builds, cave verification and linker map coverage checks need the corresponding devkitPro tools or build outputs.
- Use `py -3 -I -X utf8 scripts/pack-game.py pack ...` when a legacy Windows code page cannot print a game's title. With DBI MTP, use `put DEVICE STORAGE MTP_PATH LOCAL_PATH`. Remove an existing destination with `rm DEVICE STORAGE MTP_PATH` before sending its replacement.

## Development setup runbook

1. In WSL2 Ubuntu, go to the repository root and run `git config core.hooksPath .githooks`. Verify the setup with `git config --get core.hooksPath` and `git ls-files --eol`, and check new files' bytes separately. Run `make check-public`.
2. Install dependencies for the target. The Switch runtime needs devkitPro, devkitA64, libnx, deko3d, stock uam and switch-tools. The shader tools need Meson, Bison, Flex, Mako and the .NET 10 SDK. The desktop GUI needs SDL2 development files and working OpenGL through WSLg/Mesa. Video re-encoding needs FFmpeg. See `.github/workflows/release.yml` for additional AppImage dependencies.
3. Run `./scripts/bootstrap.sh`. It checks tools, fetches Borealis, creates `.env` from `.env.example` if needed, attempts to build hacBrewPack and patched uam, and runs `make app`. Edit the ignored `.env` as needed to set `O2N_KEYS`, the transfer method `O2N_VIA` and any corresponding FTP parameters, and the package output directory `O2N_OUTPUT`. In each new shell, run `source scripts/env.sh` from the repository root. To enable the upscaler, make sure `./scripts/build-shader-tools.sh --uam-only` or `make shader-tools` succeeds before running `make app`.
4. Run `make gui` or `make game PROFILE=games/<folder>` as needed. Use your own dumps and keys. Keep large files, output packages and shader work directories outside the repository, preferably on the WSL2 Linux file system. Set `O2N_OUTPUT` for package output and `O2N_WORK` for shader work.
5. Ubuntu 26.04.1 is suitable for local development. Official Linux x86-64 releases target Ubuntu 22.04 and use GitHub Actions. For local packaging tests on newer distributions, you can pass `--allow-libs` to `scripts/build-toolkit.py` and `scripts/build-appimage.sh`. This option skips release compatibility checks. Use the resulting artifacts only for local verification.
6. On Windows, build the desktop apps and host tools from a UCRT64 shell. Package with Switch artifacts from the same commit. Build the toolkit first, then build and verify the portable ZIP. See the [Windows build guide](docs/building.md#windows-msys2-ucrt64).

## Verification and CI

The matrix records the latest reported local checks and the earlier release CI run where applicable. Re-run affected checks after code changes.

| Check | Coverage | Status at handoff |
| --- | --- | --- |
| `make check-public` and `git diff --check` | Scan the public tree and check patch whitespace | Passed in WSL2 Ubuntu for the current working tree |
| `py -3 -I -B scripts/check-i18n.py` / `make check-i18n` | Check translation keys, placeholders and literal lookup calls | Both UIs passed with both languages. Earlier desktop checks also matched the copied Borealis resources and project JSON to their sources |
| `py -3 -I -B -m unittest discover -s tests` | Seven modules covering Windows host tools, MTP, shader, movie, NUP, ZBIC and split RomFS workflows | All 123 tests passed for v8, including `game.ini` generation at `256`. |
| Standalone host C11 tests | Build with `gcc -std=c11 -Wall -Wextra -Werror` and run with the needed project sources | Eight passed for v8 in WSL2. These covered the `256` config round trip, NVN range, retirement, kickoff, fault reporting, command buffers, logging and NVN info, and gate affinity. The Python suite also passed its RomFS C fixture. |
| `make -C app FRONT=game` and `scripts/check-build-id.py` | Build the runtime and verify the ID the boot log reads | Passed for `45ca68ad3c32fe1c` in devkitA64 Docker with `uam-kind = o2n`. `o2n_dk_tic.o` owns `dkImageDescriptorInitialize` and the map excludes `tic_generate.o`. |
| `scripts/build-settings.sh switch` | Build the Settings NRO | Passed for v8 in devkitA64 Docker. Both binaries contain the four numeric texture limits, and the NRO exposes five choices including Full. |
| `make check-cave` | Assemble with devkitA64 and compare generated patch INI files | All nine public cave sources matched in Docker |
| `external/xlate/o2n_xlate selftest` or `external/xlate/o2n_xlate.exe selftest` | Half-precision lane folding, all 256 PLOP3 truth tables and operand constraints | The Windows translator passed in the portable ZIP smoke test |
| `python3 -I scripts/collect-licenses.py --check-runtime-map app/build/game/o2n-game.map` | Check that the license inventory covers every statically linked library | Passed for `45ca68ad3c32fe1c` |
| `scripts/test-appimage.sh <AppImage>` | Unpack and install with an isolated temporary HOME and PATH, then check tools, licenses, Python dependencies, selftest, a DKSH sample, the uam ID and shared libraries | Passed in the GitHub Actions `appimage` job. Verify window behavior separately |
| `python3 -I scripts/test-windows-bundle.py <Windows ZIP>` | Check installation, PE imports, licenses, doctor and tools in an isolated directory | Passed with the built Switch NSO and NRO in the GitHub Actions `windows` job |
| `python3 -I tools/shaders/o2n_uamcheck.py <old-uam> <new-uam> <work-dir>` | Compare output from two uam versions to find shaders missed by the `changes.json` rules | Zero misses in a 300-shader sample for `77016ace85149b0c` |
| `python3 -I tools/engine/o2n_engine.py --repo . doctor` | Report the current checkout's tools, payload and prerequisites for each step | Passed in the isolated installation of the Windows portable ZIP |
| Byte inspection and `python3 -I -B` with `ast.parse` | Check UTF-8 without BOM, LF, final newlines, whitespace and changed Python syntax | Passed for all 13 v8 text files and both changed Python files |
| `boot_stop=selftest` / `boot_stop=map` | On Switch 1, stop after the synthetic CPU self-test or at the end of mapping to isolate startup problems | Available for targeted hardware checks |
| `src/runtime/selftest.c`, `commit_boot.c`, `nvn_selftest.c` and `nvn_cstest.c` | Verify rewriting, mapping and the SVC gate, lazy memory fault recovery, NVN and compute shaders on hardware. Additional self-tests cover upscaling and YUV | v6 reached 20,381 presents. The installed v7 runtime is awaiting the Switch 1 gameplay replay. |
| `O2N_LANG` and `O2N_UI_SCRIPT` | Verify Settings choices through the desktop test build | Native UCRT64 Settings selected `256` from `512` and saved it in `en-US`, then reloaded and displayed `256` in `zh-Hans`. |

The release workflow, `.github/workflows/release.yml`, runs manually or when a `v*` tag is pushed. The `switch` job builds the runtime and NRO in a devkitA64 container and checks patched uam and linker map license coverage. The `linux` job builds the Linux x86-64 toolkit. The `appimage` job builds and tests the AppImage on Ubuntu 22.04, with additional smoke tests on Debian 12, Fedora 41 and Arch. The `windows` job reuses the `switch` artifacts, builds the native tools and GUI in UCRT64, produces the toolkit and portable ZIP, and runs smoke tests. A tag run collects the artifacts from both platforms and creates a draft release. Manual run 47878644765 for `bb9c6c2` passed `switch`, `linux`, `appimage` and `windows` with the built Switch NSO and NRO. The `release` job was skipped as expected for `workflow_dispatch`. [GitHub Actions run 47878644765](https://github.com/P4rfa1t/Ounce2NX/actions/runs/47878644765)

## Maintenance pitfalls

- **Patched uam and caching.** Game shader packs and runtime upscaling depend on the project's patched `o2n-uam`. `app/Makefile` records `uam-kind` and rebuilds the relevant shaders and `nvn_upscale.o` when switching between stock and patched uam. After changing the patch, update the last entry in `changes.json`. It uses source IDs and matching rules to decide whether to reuse cached output. Rules can match GLSL or constant data in an old module. An empty rule list means zero shaders are affected. Missing rules or an unknown compiler ID trigger a full rebuild.
- **Game threads and memory.** `GAME_THREAD_OBJS` uses `-mgeneral-regs-only -fno-tree-loop-distribute-patterns`. NVN, movie and vdec use per-object rules for FP/NEON. Game threads avoid newlib and libnx thread state and blocking locks. Return the appropriate error type for unimplemented operations and log each kind only once. The default `memory = lazy` reserves a larger virtual heap, commits memory on demand and reclaims zero-filled pages when eligible. Initialization or self-test failures fall back to the real heap. `memory = real` uses the available real heap directly.
- **FAT32 splitting and overlay precedence.** Large files in loose RomFS go in `<name>.o2n-parts/` with parts named `0`, `1` and so on. Each part is 4,294,901,760 bytes, and the final part may be shorter. Packed RomFS images use `romfs.o2n-img/manifest.ini` and the image chunks it describes. Keep that manifest and its chunks together when syncing. Shader packs use `shaders.pack` and `shaders.<n>.pack`, with a default split threshold of 3,584 MiB. `shaders.fix.pack` takes precedence over the main pack. A stale patch pack can override newer modules after a pack update.
- **Display and native video.** Keep the boot console lazy and reuse the swapchain only when the VI layer, dimensions and image count match. Native video uploads can be sampled across queues, so keep the per-queue image cache invalidation keyed to `g_native_tex_ver`.
- **Licenses and the public tree.** Both UIs use the MIT-licensed `src/borealis_notify/` to replace the GPL-3.0 notification manager. The standalone GPL-2.0 `hacBrewPack` links against Mbed TLS 2.16.12 and ships with the corresponding source. Release symbol ceilings are glibc 2.35 and `GLIBCXX_3.4.30`. `o2n-uam` must never link against `jemalloc`. The public-tree check rejects keys, game data, game icons, logs, specific private or generated directories, files larger than 4 MiB, machine-specific user paths and game `title_id` values outside allowed locations. See `scripts/check-public-tree.sh` and the [licenses guide](docs/licences.md).
- **Outdated documentation.** The header of `fetch-pfd.sh` incorrectly names bootstrap as the caller. The GUI build and packaging scripts call it. Use the root `Makefile`, the scripts and the release workflow to determine the current entry points.
- **WSL2 memory and cross-drive performance.** Large shader builds use both memory and disk bandwidth. Keep dumps and work directories on the WSL2 Linux file system when possible. If a build runs out of memory, check the WSL2 memory limit and build parallelism. Adjust `O2N_SHADER_JOBS` and `O2N_SHADER_MEM_GIB` as needed, and restart WSL if required after changing its settings.
