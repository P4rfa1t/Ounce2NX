# SD writes and memory packing

Set these keys in a game profile or its local overrides. The packager copies supplied values to `game.ini`. Omitted keys use the runtime defaults.

| Key | Values | Default | Effect |
| --- | --- | --- | --- |
| `log_write_ms` | 0–30000 ms | 2000 | Interval for writing buffered log lines. A write is also due at 64 KiB pending. Zero writes and syncs each supervisor round when data is pending. |
| `log_sync_ms` | 0–120000 ms | 5000 | Interval for syncing log writes to the card. Zero syncs each write. |
| `memory_pack_card_layout` | `log`, `scatter` | `log` | `log` writes store pages to consecutive slots at the write head. `scatter` gives each page its own fixed offset. |
| `memory_pack_card_read` | `blob`, `page` | `blob` | `blob` reads the packed chunk. `page` can restore its whole pages to the store when memory allows. |
| `memory_pack_card_readahead` | 0–15 pages | 0 | Number of extra contiguous pages eligible for the same read in `page` mode. |
| `memory_pack_card_warm` | `on`, `off` | `on` | Recently restored chunks that returned within 30 seconds of packing can go into warm pages, which are spilled after other pages. |
| `memory_pack_burst` | `off`, `on`, `urgent`, `auto` | `off` | `on` allows a full burst after a failed map, during a fast drop in free memory, or below 96 MiB free. `urgent` uses the first two triggers. `auto` uses recent packing and card-read costs when low free memory is the only trigger. |

The adaptive policy samples approximately every 10 seconds. For the young return rate, it halves the previous weighted counts of packed chunks and chunks restored within 30 seconds of packing, then adds the current window. It uses the rate once the weighted pack count reaches 64. Card read time is measured against the current window's duration.

A young return rate of at least 40% or card read time of at least 15% puts the policy into thrash. Two consecutive windows with both rates below 20% and 5%, respectively, clear that state.

In `auto`, low free memory alone starts a gentle burst up to a 160 MiB free target when the policy is calm. That burst uses steady packing ages and stays at background priority down to 64 MiB free. During thrash, the policy holds back that burst and raises the steady packing cold age to at least 10 seconds. A failed map, a fast drop in free memory, or a map failure in the past 60 seconds can still trigger a full burst.
