/* Repeated clears, for the NVN replay (nvn_dk.c, gpu_clear_skip): inside one
 * submit first, then across submits.
 *
 * A game may clear the same target twice with nothing drawn in between,
 * such as a depth shadow map cleared whole once per cascade. The second
 * clear changes nothing: the memory already holds those values.
 *
 * The replay reports each clear it is about to send, each render-target
 * bind, and every other record. A clear is left out only when all of these
 * hold:
 *  - the same targets are bound (byte-equal records, views included);
 *  - the clear values and masks are the same;
 *  - its scissor rectangle lies inside the one the armed clear used;
 *  - since the armed clear, only records came that write no memory and
 *    change nothing a clear depends on (the replay's list: viewports,
 *    scissors, barriers, some pipeline state, binds of the same targets).
 *    Every other record disarms it (default-deny).
 * A scissor with an edge past O2N_CS_EDGE_MAX is another rectangle on the GPU
 * than the numbers say: its clear is sent, and none is armed after it.
 * The start and the end of every submit disarm it too. Other queues, CPU
 * writes and texture uploads happen between the service thread's calls,
 * never inside the replay of one submit.
 *
 * Only one clear is armed at a time. A clear that is sent replaces it, so
 * a clear of another texture over the same memory cannot leave a stale
 * entry behind.
 *
 * Portable: it builds on the PC as is. Service thread only.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define O2N_CS_TARGETS_MAX 256u /* the bound targets, as the replay records them */
#define O2N_CS_VALUES_MAX 32u   /* the clear's kind, values and masks */
#define O2N_CS_EDGE_MAX 0xFFFFu /* a scissor's edges are 16 bits each in its register */

typedef struct {
    bool armed;
    uint32_t targets_size, values_size;
    uint8_t targets[O2N_CS_TARGETS_MAX];
    uint8_t values[O2N_CS_VALUES_MAX];
    uint64_t x0, y0, x1, y1; /* the armed clear's scissor; x1 and y1 exclusive */
} O2nClearSkip;

/* Nothing armed: the next clear is sent. */
void o2n_cs_reset(O2nClearSkip *s);

/* A render-target bind. The armed clear stays armed only if these targets
   are byte-equal to the ones it cleared. */
void o2n_cs_bind(O2nClearSkip *s, const void *targets, uint32_t size);

/* A clear the replay is about to send. targets: the bound targets (as for
   o2n_cs_bind). values: the clear's kind, values and masks. The scissor
   rectangle is (x, y, w, h); have_scissor false means it is unknown.
   Returns true when the clear repeats the armed one: leave it out.
   Otherwise the clear is to be sent, and it becomes the armed clear (none
   when the scissor is unknown or a size is too large). */
bool o2n_cs_clear(O2nClearSkip *s, const void *targets, uint32_t targets_size,
                  const void *values, uint32_t values_size, bool have_scissor, uint32_t x,
                  uint32_t y, uint32_t w, uint32_t h);

/* Clears that still stand, across submits.
 *
 * A game may clear a target at the start of every frame and never draw into
 * it (a framebuffer its framework made, while the game draws into its own).
 * Each of those clears but the first writes what the memory already holds.
 *
 * The replay keeps an entry for a texture whose last write was a clear it
 * sent (o2n_ck_sent). Any other write to the texture drops the entry
 * (o2n_ck_wrote), and so does a texture made or freed in the same pool
 * (o2n_ck_pool). A clear an entry covers (o2n_ck_covers: the same texture
 * and view, the same values and masks, a scissor inside the entry's) may be
 * left out, provided nothing but the replay's own commands can write that
 * memory. That is for the replay to know (nvn_dk.c ck_others).
 *
 * One entry a texture: a clear of another view of it takes the entry's
 * place. With O2N_CK_MAX textures kept, a further one takes the place of
 * one of them. Portable, service thread only, like the above.
 */
#define O2N_CK_MAX 16u

typedef struct {
    uint32_t tex, pool; /* tex 0: a free entry */
    O2nClearSkip c;     /* the clear; its targets: the view cleared */
} O2nClearKept;

typedef struct {
    uint32_t n;    /* entries in use: all of them are free at 0 */
    uint32_t next; /* the entry that makes room when none is free */
    O2nClearKept e[O2N_CK_MAX];
} O2nClearKeep;

void o2n_ck_reset(O2nClearKeep *k);

/* Something else wrote to texture tex, or may have (0: no texture). */
void o2n_ck_wrote(O2nClearKeep *k, uint32_t tex);

/* A texture was made in this pool or freed there: over whose memory is not
   known here. */
void o2n_ck_pool(O2nClearKeep *k, uint32_t pool);

/* Whether the memory still holds what this clear would write. view: the
   bytes that name the cleared view and which texture has the slot. */
bool o2n_ck_covers(const O2nClearKeep *k, uint32_t tex, const void *view, uint32_t view_size,
                   const void *values, uint32_t values_size, uint32_t x, uint32_t y, uint32_t w,
                   uint32_t h);

/* The clear was sent, and its whole effect is known: it stands from now on. */
void o2n_ck_sent(O2nClearKeep *k, uint32_t tex, uint32_t pool, const void *view,
                 uint32_t view_size, const void *values, uint32_t values_size, uint32_t x,
                 uint32_t y, uint32_t w, uint32_t h);
