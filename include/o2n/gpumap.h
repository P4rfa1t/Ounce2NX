/*
 * gpu_map_quick (src/runtime/nvn_dk.c gpu_commit): whether a GPU map of new
 * lazy memory that would cut into the headroom kept for the game's heap is
 * made at once instead of after the service thread's own reclaim pass and
 * up to 100 ms of waits. Portable: tested on the host.
 *
 * After 100 ms of waits a map keeps only `floor` (4 MiB) free and takes the
 * memory anyway. Those waits hold the graphics service thread, so every
 * other graphics call waits too, often for a small block that fits above
 * the floor all along.
 *
 * A block small next to the headroom (at most a quarter of it) that fits
 * above the floor is mapped at once: the same memory the wait would take
 * 100 ms later. A larger block, or one that does not fit above the floor,
 * still waits.
 */
#ifndef O2N_GPUMAP_H
#define O2N_GPUMAP_H

#include <stdbool.h>
#include <stdint.h>

/* Held reserve already protects the game. Virtual runs need at most
   16 MiB extra, even when the ordinary window budget is larger. */
static inline uint64_t o2n_gpu_map_keep(uint64_t room, uint64_t held, bool virtual_run)
{
    if (virtual_run && room > (16ull << 20)) {
        room = 16ull << 20;
    }
    return room > held ? room - held : 0;
}

static inline bool o2n_gpu_map_now(uint64_t used, uint64_t total, uint64_t need,
                                   uint64_t headroom, uint64_t floor)
{
    if (!need || used > total || need > total - used) {
        return false;
    }
    if (need > headroom / 4) {
        return false;
    }
    return total - used - need >= floor;
}

/* Reduce the admission threshold, not just the counter. A competing map
   can still win; retries must go through the full headroom path. */
static inline uint64_t o2n_gpu_map_admission(uint64_t used, uint64_t total, uint64_t need,
                                             uint64_t keep, uint64_t floor, bool eligible)
{
    return eligible && keep > floor && o2n_gpu_map_now(used, total, need, keep, floor) &&
           total - used - need < keep ? floor : keep;
}

/* Consecutive urgent passes on the graphics service thread can cover
   several blocks of a load. Leave the usual cushion after an idle gap. */
typedef struct {
    uint64_t last_ns;
    unsigned passes;
} O2nGpuMapBurst;

static inline uint64_t o2n_gpu_map_pass_more(O2nGpuMapBurst *burst, uint64_t now_ns,
                                             uint64_t first)
{
    if (now_ns - burst->last_ns >= 250000000ull) {
        burst->passes = 0;
    }
    burst->last_ns = now_ns;
    if (burst->passes < 3) {
        burst->passes++;
    }
    return burst->passes == 1 ? first : burst->passes == 2 ? 16ull << 20 : 32ull << 20;
}

/* gpu_map_first: a GPU map that must wait for memory holds the game's own
   maps of lazy memory back until it is made: until the tick in
   g_o2n_gpu_first, a fault's map in the exception entry, and a compressed
   chunk brought back for a fault, sleeps 1 ms at a time (commit_asm.s,
   zram.c), spending none of the tries the waits for memory count. What the
   reclaim passes give back meanwhile comes to the GPU map first, instead of
   to the loading threads that take each freed page while memory is full.
   Hold time builds up while no hold is open, as long as the time without
   one and to `max` at most, and a hold spends it: over time the game is
   held at most half the time, but maps that come one after another can
   each be held for. The hold time there is after `idle` ticks without a
   hold, with `left` there before. */
static inline uint64_t o2n_gpu_first_budget(uint64_t left, uint64_t idle, uint64_t max)
{
    return left >= max || idle >= max - left ? max : left + idle;
}

/* The hold time left after a hold of `held` ticks. */
static inline uint64_t o2n_gpu_first_spend(uint64_t left, uint64_t held)
{
    return held >= left ? 0 : left - held;
}

/* A map that has waited `waited` of the `limit` it may wait, without a hold
   open: whether it holds the game for the rest of that time whatever hold
   time is left (from half of it on). A hold may end before a pass gives
   anything back (a pass during a load takes about half a second), and the
   game then takes every page again; a refused block's users draw wrong for
   its pool's life, while a longer hold only slows a load. A hold that runs
   out while the map waits is closed, and another opens as hold time
   allows. */
static inline bool o2n_gpu_first_force(uint64_t waited, uint64_t limit)
{
    return waited >= limit / 2;
}

/* Runtime only: true while a hold is open at `now`. */
static inline bool o2n_gpu_first_holding(uint64_t now);

/* Runtime only: the open window's end (a system tick; 0 or past: none) and
   the 1 ms sleeps of the game's maps held in windows. Read by
   commit_asm.s. */
extern uint64_t g_o2n_gpu_first;
extern uint64_t g_o2n_gpu_first_held;

static inline bool o2n_gpu_first_holding(uint64_t now)
{
    uint64_t end = __atomic_load_n(&g_o2n_gpu_first, __ATOMIC_ACQUIRE);
    return end && now < end;
}

#endif
