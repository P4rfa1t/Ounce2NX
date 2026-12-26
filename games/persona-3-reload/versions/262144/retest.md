# P3R 262144 on firmware 20.5.0

Use the rebuilt `v0.1.6.3-r2` runtime and regenerated `game.ini` together.
The profile now enables `gpu_cold = on` and `memory_pack_burst = auto`.
Record the effective memory and shader options with each run.
See the [current verification status](../../../../handoff.md#v0163-r2-status). Back up both
settings files. Keep the same save, route, pool, rendering settings and
overlay for every run. Restart the game between runs.

## P0

Enable Diagnostics and repeat the failing route with the original texture
setting. Check the boot log for ExeFS 262144, six ordinary probes and
`record_trace: verified main` with all three signatures. The two extra
record hooks watch the first publication and a null object. The faulting
instruction stays intact. With Diagnostics off these two hooks are absent.
Ordinary probes and map logging remain active.

Repeat the 40-byte list crash route. Look for `render40 pass reset`,
`render40 stack reset` and `render40 growth`. A reset discards prior items
in the affected inline list, so note any missing geometry. A probe hit at
`main+0x2b0c38c` means a first allocation still exceeded 128 KiB. Retain
the registers and 16-byte header dump even if play continues.

Compare the first four matching hits per site at `main+0x198e69c`
(low 32 bits of x1, allocator x0) and `main+0x198e79c` (aligned x20,
allocator x19). Both include 32 MiB. Use lr and the saved frame chain
to identify callers. Alignment can make only the second site qualify.
Compare with `MapPhysicalMemory large:` and `MapPhysicalMemory watermark:`.
Sizes are bytes except for the MiB mark. For a null read, retain the
`record_trace` history and `zram audit` lines, including any missed samples.

## P1

In `sdmc:/switch/ounce2nx/games/persona-3-reload/settings.ini`, replace
the existing keys for run A with

```ini
diagnostics = on
texture_size = full
```

For run B change only the texture limit to

```ini
texture_size = 512
```

Run A, B, A, B. Check for `texture_size 0` or `texture_size 512` in each
boot log. The parser uses `full` for zero. A literal `0` is invalid.
If B loads 128 or 256, check for a saved limit in `settings.ext.ini`
and select 512 in Settings. Repeat any run with the wrong effective limit.

Save last.log and any crash report before each restart. Label each capture
with the run, effective limit, presents and outcome. Compare the same
scene and duration, including minimum free memory, peak mapping and failure
site. Restore the original settings after testing.
