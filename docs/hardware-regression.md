# Hardware regression snapshots

Use one console, SD card, power mode, game version, save point, patch set,
clock profile, graphics settings and capture method per comparison. Keep
`93d1a9a`, the original local port and each rebuilt runtime separate. Record
the route revision, save label and settings in `--config`. Change that label
if any input changes. A build comparison changes only the runtime.

## Standard routes, revision 1

Start each run from a fresh launch. Record time to first picture separately.
Use the same prepared save and camera heading. Leave loading screens in the
log. Time each action from the first controllable frame of its segment.

| Scene | Repeatable sequence | Inspect during each run |
| --- | --- | --- |
| `raiders` | Wait 30 s at camp, enter the same large island, replay a fixed 60 s ink and swimming route, return to camp for 30 s, reload the island and repeat the 60 s route. | Reflections, ink seams, area and score, failed 64 KiB maps, pool restores, occupied slots and actual heap release. |
| `elliot` | Wait 30 s before the known map boundary. Cross, stay for 60 s, return for 30 s and cross again for 60 s. | Missing characters or terrain, texture setting, first GPU fault and first incomplete dispatch, pool remaps. |
| `fe` | Load the same battle, hold the initial view for 30 s, pan between the same two units for 60 s, replay the same combat animation, then leave the map view still for 60 s. | Lighting and audio, long gaps, supervisor progress, CPU and pause deltas. Keep audio pool presets separate. |
| `p3r` | Play the same three clips without skipping. Load the same save, hold the view for 30 s, walk the same 60 s path and retrace it for 60 s. | Audio sync, white textures, scene size changes, GPU time and long frames. |

Request a normal exit after the route. Copy logs before relaunching. Record
aborts, missing final reports and visual defects even when timing looks good.
Alternate baseline and candidate for three pairs. Compare each pair, report
all failures and the median of each metric over completed runs. The script
checks one pair at a time. It cannot verify the route, inputs, visual output,
full shader pack or exit method. Require three completed pairs, no visual
regressions and no failed comparisons for route acceptance. These are
proposed regression criteria, independent of runtime tuning.

## Local import and comparison

Collect `last.log`, `last-summary.txt` and any `freeze-report.txt` together.
Keep `freeze-memory.txt`, `freeze-gpu.txt` and `gpu-fault.bin` for manual
investigation. Store all inputs and JSON results privately. The importer
reads local files only and refuses to overwrite a snapshot. On Windows use
`py -3 -I -B -X utf8` in place of `python3 -I -B`.

```sh
python3 -I -B scripts/hardware_regression.py import /path/to/run --scene raiders --config camp-v1-saveA-512 --out /path/to/baseline.json
python3 -I -B scripts/hardware_regression.py import /path/to/new-run --scene raiders --config camp-v1-saveA-512 --out /path/to/current.json
python3 -I -B scripts/hardware_regression.py compare /path/to/baseline.json /path/to/current.json --allow-build-change
```

Use `--build BUILD_ID` on import to require the expected runtime. The importer
checks the game folder, rejects mixed boots in freeze reports, and compares
stop reason, site and codes when a summary accompanies a logged stop.
An exit summary alone cannot certify a completed run. Overlapping or missing
frame windows and inconsistent histogram counts invalidate input.

`compare` requires matching scene, label, firmware, game version, logged
rendering and performance options, Swap capacity and spill threshold. Build
IDs must match unless `--allow-build-change` is explicit. Reusing the same
run, missing boot or frame data, a GPU page fault, an unconfirmed exit or
missing required metrics fail comparison. Absence of a final report leaves
the outcome unknown. This can happen when the application is closed.

Default relative limits allow a 10% increase in mean frame time or share of
frames at least 34 ms, a 10% drop in minimum free memory and no increase in
card I/O or flush errors. A zero baseline allows no deterioration. To replace
the default rules, pass `--thresholds FILE` with a nonempty JSON object.

```json
{
  "frame_mean_ms": {"direction": "increase", "percent": 5},
  "free_min_mib": {"direction": "decrease", "percent": 10},
  "pool_remap_failures": {"direction": "increase", "percent": 0}
}
```

Exit status 0 means a successful import or passing pair. Status 1 signals a
failed pair and 2 indicates invalid input or a mismatch.

## Reading the results

Frame p50, p95 and p99 are histogram bounds. A null upper bound means at
least 200 ms. The mean weights rounded window averages by their sample counts.
GPU timing covers only timed scene frames. Resolution step totals come from
the last complete status report and can miss later changes. They do not tell
how quickly a change reversed. Compare matching routes and durations.

The last reported counters cover compression, card writes, heap release,
physical ownership and cold GPU eligibility when logged. Cold blockers
overlap. An occupied 64 KiB slot can contain a much shorter payload. Separate
heap and physical read P95 values are bucket upper bounds, with `_p95_over_ms`
for overflow. A watchdog gap measures elapsed time between samples. Inspect
CPU and supervisor round deltas before attributing it to a reclaim pause.
A checkpoint identifies unfinished work and cannot by itself prove causality.

For Raiders, check `heap_pressure_requests` and `heap_pressure_deferred`
against `heap_emergency_scans`, `heap_emergency_queued` and
`heap_emergency_published`. `full`, `budget` and `empty` distinguish the
slot limit, write limit and a scan ending without work. Compare verified
`heap_released_kib` and the original failed map. Passing 6144 slots alone
does not prove the 64 KiB allocation recovered.

For the ordinary heap, compare `tail_live` copies with `tail_mapped` shared
4 KiB pages and `tail_units` occupied 512-byte units. `tail_opened` and
`tail_reused` count placements including rolled-back attempts. Only a successful
empty-page unmap increases `tail_reclaimed`. Do not add these pages to the
reported store size or count them again as SD releases. Compare store map
failures, refaults and frame times on the same route.

`oom_spare_stops` counts logged adaptive passes that reached the net target
since the latest wait. Compare with `oom_adaptive_passes`, `oom_max_spare_kib`
and the signed `oom_last_net_kib` and `oom_last_baseline_kib`. An absent
counter can mean the path never ran or the log predates it.

For Elliot, confirm both compute keys use the new fix pack when exercised.
Check `pool_pressure_retries` and `pool_pressure_recovered` together with
`pool_remap_failures`. Verify transitions, geometry, particles and visibility
on screen. The shader guard may omit output from a pass with invalid input.
Check for a new GPU error even if both previous checkpoints finish.
