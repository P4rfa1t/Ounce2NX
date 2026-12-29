/* The frame bench: one frame of the game replayed many times in a row on the
 * console, each time with one change, timed pass by pass on the GPU
 * (nvn_dk.c fb_*). Every variant runs on the same work, so the differences
 * show what a kind of command, a group of draws, a shader build or a
 * hardware register costs in a real frame.
 *
 * This part reads the request and keeps and prints the results. The request
 * is a text file in the game's folder on the card (O2N_FRAMEBENCH_NAME),
 * one item a line, "#" starts a comment:
 *
 *   on sticks       a bench when both sticks are pressed in at once
 *   after N         or one at present N
 *   times N         how many benches the sticks can start (default 4)
 *   repeats N       runs of each variant, in turns (default 3)
 *   seconds N       the longest the game stands still in one go (default 8);
 *                   the variants left go on two seconds later
 *   each N P        for the N pairs of shaders with the most draws in pass P,
 *                   a variant without the pair's draws
 *   NAME: ITEM...   a variant; items:
 *     in=P            what it leaves out or sets counts in pass P only (1: the
 *                     pass that takes the most GPU time, 2: the second, ...);
 *                     default all; no meaning for cache, targets, compute, alt
 *                     and registers @start
 *     drop=KIND,...   records left out: barrier, clear, vbuf, vattr, state,
 *                     or ubo, tex, each alone, with a stage (.v .f .g) or with
 *                     a stage and a slot (ubo.f.1); a binding left out in a
 *                     pass stays as it is until the game binds there again
 *     draw=none       every draw's state is sent, the draw is not
 *     upto=N          only the pass's first N draws
 *     skip=KEY,...    without the draws of these vertex or pixel shaders
 *     only=KEY,...    without all others
 *     ps=const        a pixel shader that only writes a constant
 *     scissor=1       a scissor of one pixel
 *     cache           bindings that are bound already are not sent again
 *     targets=free    without the barriers gpu_target_barrier adds
 *     compute=KEY,... the dispatches of these compute shaders run too (see
 *                     below)
 *     alt=N           the shaders of alternate pack N (0: the pack's)
 *     reg=R:V:B[@draw|@start]  3D engine method R (its address / 4) set to V
 *                     after each change of shaders or fixed state (@draw:
 *                     before every draw, @start: at each submit's start) and
 *                     back to B, what it is without the variant, when the
 *                     pass (the submit) ends; all in hex
 *
 * A repeat leaves out what the frame's first run has done for good: signals
 * and waits between queues, the game's counter reports, copies into and out
 * of buffers, clears of whole textures and buffers, and the dispatches: their
 * results are still in memory. "compute" is for shaders that write the same
 * again when they run again, not for ones that add to a list or a count.
 * Portable: it builds on the PC as is.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define O2N_FB_VARIANTS 128u
#define O2N_FB_NAME 24u
#define O2N_FB_KEYS 8u
#define O2N_FB_REGS 6u
#define O2N_FB_EACH 4u
#define O2N_FB_PASSES 6u /* passes with columns of their own, by GPU time */
#define O2N_FB_STAGES 3u /* vertex, pixel, geometry */

enum {
    O2N_FB_DROP_BARRIER = 1u << 0,
    O2N_FB_DROP_CLEAR = 1u << 1,
    O2N_FB_DROP_VBUF = 1u << 2,
    O2N_FB_DROP_VATTR = 1u << 3,
    O2N_FB_DROP_STATE = 1u << 4,
};

enum { O2N_FB_AT_STATE, O2N_FB_AT_DRAW, O2N_FB_AT_START };

typedef struct {
    uint32_t reg, value, back;
    uint8_t at; /* O2N_FB_AT_* */
} O2nFbReg;

typedef struct {
    char name[O2N_FB_NAME];
    uint8_t in; /* 0: every pass */
    uint8_t alt; /* 1 + the alternate pack, 1 or 0: the pack itself */
    uint8_t nskip, nonly, ncompute, nreg;
    bool no_draw, const_ps, scissor, cache, targets_free;
    uint32_t drop; /* O2N_FB_DROP_* */
    uint32_t ubo[O2N_FB_STAGES], tex[O2N_FB_STAGES]; /* slots left out */
    uint32_t upto; /* 0: every draw */
    uint64_t skip[O2N_FB_KEYS], only[O2N_FB_KEYS], compute[O2N_FB_KEYS];
    uint64_t pair_vs, pair_ps; /* without this pair's draws ("each"; both 0: none) */
    O2nFbReg reg[O2N_FB_REGS];
} O2nFbVariant;

typedef struct {
    bool sticks;
    uint32_t after, times, repeats, seconds;
    uint32_t neach;
    struct {
        uint32_t n, pass;
    } each[O2N_FB_EACH];
    uint32_t n; /* v[0] is the frame as it is, "base" */
    O2nFbVariant v[O2N_FB_VARIANTS];
} O2nFbPlan;

/* Reads a request. False: it is wrong, with the reason and the line in err. */
bool o2n_fb_parse(const char *text, O2nFbPlan *out, char *err, size_t err_size);

/* Adds "without the draws of vs and ps in pass `pass`". False: no room. */
bool o2n_fb_without(O2nFbPlan *p, uint32_t pass, uint64_t vs, uint64_t ps);

/* Whether variant v leaves out a draw of shaders vs and ps, the k-th (from
   0) of its pass. */
bool o2n_fb_skips(const O2nFbVariant *v, uint64_t vs, uint64_t ps, uint32_t k);

/* Whether variant v runs the dispatches of compute shader cs. */
bool o2n_fb_computes(const O2nFbVariant *v, uint64_t cs);

/* What the runs of one variant took, in GPU ticks (total: the submits from
   start to end; pass: the passes with columns) and in CPU ticks (replay);
   what one run drew in the pass its changes count in (pass 1 for all). */
typedef struct {
    uint32_t n;
    uint64_t sum, min, max, pass[O2N_FB_PASSES], cpu;
    uint64_t draws, verts, pixels;
} O2nFbResult;

typedef struct {
    uint64_t total, pass[O2N_FB_PASSES], cpu, draws, verts, pixels;
} O2nFbRun;

void o2n_fb_add(O2nFbResult *r, const O2nFbRun *run);

/* The log line of a variant: its mean time in ms, the fastest and slowest
   run, the difference to the base's mean, the mean of each of the first
   npass passes, the counts, and the replay's CPU time. cpu_khz: CPU ticks a
   millisecond. */
void o2n_fb_line(const O2nFbVariant *v, const O2nFbResult *r, const O2nFbResult *base,
                 uint32_t npass, uint64_t cpu_khz, char *out, size_t size);
