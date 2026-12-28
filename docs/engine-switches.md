# SD writes and memory packing

Set these keys in a game profile or its local overrides. `sdftp.py`
writes the effective values to `game.ini`. The runtime supplies defaults
for omitted keys. Fire Emblem and Persona 3 Reload both set `memory_pack_burst = auto`
and `gpu_cold = on`. See [Game keys](profile.md#game-keys) for cold GPU
backing eligibility and SD spill capacity.

| Key | Values | Default | Effect |
| --- | --- | --- | --- |
| `gpu_queue_scratch_kib` | 0 or 8 to 128 KiB | 0 | Caps scratch per warp on the first queue. Zero keeps the pack budget. A cap below the graphics maximum can cause missing draws. |
| `log_write_ms` | 0–30000 ms | 1000 | Interval for writing buffered log lines. A write is also due at 64 KiB pending. Zero writes and syncs each supervisor round when data is pending. |
| `log_sync_ms` | 0–120000 ms | 2000 | Interval for syncing log writes to the card. Zero syncs each write. |
| `memory_pack_card_mib` | 0–1024 MiB | 0 | SD spill capacity. Zero disables SD spill. |
| `memory_pack_card_below` | 0–512 MiB | 128 | Free-memory threshold for in-play SD spill. |
| `memory_pack_card_layout` | `log`, `scatter` | `log` | `log` writes store pages to consecutive slots at the write head. `scatter` gives each page its own fixed offset. |
| `memory_pack_card_read` | `blob` | `blob` | Reads the packed chunk. Both the generator and runtime reject `page`. |
| `memory_pack_card_readahead` | 0 | 0 | Keep this at zero. Runtime prefetch is scheduled separately from this key. |
| `memory_pack_card_heap` | `on`, `off` | `off` | Spill cold ordinary lazy-heap copies into the log layout when RAM compression and OOM waits are enabled. |
| `memory_pack_card_warm` | `on`, `off` | `on` | Recently restored chunks that returned within 30 seconds of packing can go into warm pages, which are spilled after other pages. |
| `memory_pack_burst` | `off`, `on`, `urgent`, `auto` | `off` | `on` allows a full burst after a failed map, during a fast drop in free memory, or below 96 MiB free. `urgent` uses the first two triggers. `auto` uses recent packing and card-read costs when low free memory is the only trigger. |

`cardlog.h` defines sequential swap slot allocation and host-tested read
planning. The runtime splits swap writes into 128 KiB pieces by default.
It merges same-page demand requests ahead of prefetch,
batches dirty-slot flushes,
and flushes before reading a dirty slot or closing the file. `logflush.h`
defines the log write and sync schedule. With SD swap configured, boot
tries to open a dedicated SD log session.

`packpolicy.h` defines the adaptive policy. It samples approximately every
10 seconds. For the young return rate, it halves the previous weighted
counts of packed chunks and chunks restored within 30 seconds of packing,
then adds the current window. It uses the rate once the weighted pack
count reaches 64. Card read time is measured against the current window's
duration.

A young return rate of at least 40% or card read time of at least 15% puts the policy into thrash. Two consecutive windows with both rates below 20% and 5%, respectively, clear that state.

In `auto`, low free memory alone starts a gentle burst up to a 160 MiB free target when the policy is calm. That burst uses steady packing ages and stays at background priority down to 64 MiB free. During thrash, the policy holds back that burst and raises the steady packing cold age to at least 10 seconds. A failed map, a fast drop in free memory, or a map failure in the past 60 seconds can still trigger a full burst.
