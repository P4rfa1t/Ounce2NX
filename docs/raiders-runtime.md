# Raiders runtime notes

Thanks to [bl3ff0/Ounce2NX](https://github.com/bl3ff0/Ounce2NX) for the
[Raiders reference port](https://github.com/bl3ff0/Ounce2NX/tree/5bccd710f8f3e70477d7078f3411eb0eb1f37f9c)
and the loading and memory reports that informed this work.

The main runtime uses the same early packing, burst reclaim, GPU cold
pools, 512 MiB SD swap, memory-wait wakeups and shader RAM compaction
used elsewhere in Ounce2NX. The reference port's audio lending and newer
swap and eviction policies are not part of this change. Live allocations
still need physical memory, even with unused space in the swap file.

Diagnostic snapshots use the native pause try-lock. High-frequency
samples skip a busy lock. A full stall report waits up to 50 ms for
that lock and can still report RomFS I/O when it skips the snapshots.
The first data abort with a valid fault address also records the kernel's
mapping metadata and free physical memory, without touching that address.

Raiders offers Performance frame generation with an automatic target
when the player's local network pack is available. The player's saved
choice overrides that default. Use native 30 FPS for first-load and
long-run memory comparisons; test frame generation separately.
The standalone A6 reference build and the main runtime use different
memory configurations and should not be treated as the same build.
