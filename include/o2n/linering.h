/*
 * Lines handed from one thread to another for a file: a ring of bytes with one
 * writer and one reader, which takes a line whole or not at all.
 *
 * The graphics service thread lists the shaders it loads (shaders-loaded.txt,
 * shaders-warm.txt for the next run's prefetch, shader-images.txt,
 * shaders-missing.txt). It wrote them itself, a card write every KiB of lines
 * (newlib's buffer) and a flush every 16 to 64 lines; such a write waits behind
 * the card's other writes (the log, the pack store), so a scene's first frames
 * waited for it: EVT217's frame 1581 spent 191 ms in 3 shader loads that read
 * nothing while the supervisor had been in its log write for 414 ms. Now the
 * service thread puts the lines here and the supervisor writes them with the
 * log (src/runtime/nvn_dk.c o2n_nvn_lists_write). A line that finds no room is
 * counted, not waited for.
 *
 * Portable (tested on the host, tests/linering.c).
 */
#ifndef O2N_LINERING_H
#define O2N_LINERING_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char *buf;
    uint32_t size;   /* a power of two */
    uint32_t head;   /* the writer's: bytes put so far */
    uint32_t tail;   /* the reader's: bytes taken so far */
    uint32_t lines;  /* lines put */
    uint32_t dropped; /* lines that found no room */
} O2nLineRing;

/* The writer: n bytes at s, all or none. */
static inline bool o2n_linering_put(O2nLineRing *r, const char *s, uint32_t n)
{
    if (!r) {
        return false;
    }
    const uint32_t h = __atomic_load_n(&r->head, __ATOMIC_RELAXED);
    const uint32_t t = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
    if (!s || !r->buf || !r->size || (r->size & (r->size - 1)) || h - t > r->size ||
        n > r->size - (h - t)) {
        __atomic_add_fetch(&r->dropped, 1u, __ATOMIC_RELAXED);
        return false;
    }
    for (uint32_t i = 0; i < n; i++) {
        r->buf[(h + i) & (r->size - 1u)] = s[i];
    }
    __atomic_store_n(&r->head, h + n, __ATOMIC_RELEASE);
    __atomic_add_fetch(&r->lines, 1u, __ATOMIC_RELAXED);
    return true;
}

/* The reader: the bytes waiting, in at most two spans (*bn 0 when one does). */
static inline uint32_t o2n_linering_peek(const O2nLineRing *r, const char **a, uint32_t *an,
                                         const char **b, uint32_t *bn)
{
    if (!a || !b || !an || !bn) {
        return 0;
    }
    *a = *b = 0;
    *an = *bn = 0;
    if (!r || !r->buf || !r->size || (r->size & (r->size - 1))) {
        return 0;
    }
    const uint32_t t = __atomic_load_n(&r->tail, __ATOMIC_RELAXED);
    const uint32_t n = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE) - t;
    if (n > r->size) {
        return 0;
    }
    const uint32_t at = t & (r->size - 1u);
    const uint32_t first = n < r->size - at ? n : r->size - at;
    *a = r->buf + at;
    *an = first;
    *b = r->buf;
    *bn = n - first;
    return n;
}

/* The reader: n bytes of those peeked are written. */
static inline void o2n_linering_take(O2nLineRing *r, uint32_t n)
{
    if (!r || n > r->size || n > __atomic_load_n(&r->head, __ATOMIC_ACQUIRE) -
                                    __atomic_load_n(&r->tail, __ATOMIC_RELAXED)) {
        return;
    }
    __atomic_store_n(&r->tail, __atomic_load_n(&r->tail, __ATOMIC_RELAXED) + n, __ATOMIC_RELEASE);
}

#endif
