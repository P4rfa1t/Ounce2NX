#include "o2n/layout.h"

#include <string.h>

#include "o2n/util.h"

void o2n_layout_add(O2nArenaLayout *l, const char *name, const O2nNsoHeader *hdr)
{
    if (l->count >= O2N_MAX_MODULES) {
        return;
    }
    uint64_t off = 0;
    if (l->count) {
        const O2nModuleLayout *p = &l->mod[l->count - 1];
        off = p->offset + p->size;
    }
    O2nModuleLayout *m = &l->mod[l->count++];
    o2n_strlcpy(m->name, name, sizeof(m->name));
    m->hdr = *hdr;
    m->offset = off;
    m->size = o2n_nso_image_size(hdr);
    m->patch_words = 0;
}

static uint64_t area_bytes(uint64_t words)
{
    /* Slack for alignment padding the scan cannot predict exactly. */
    return O2N_ALIGN_UP(words * 4 + 0x4000, 0x1000);
}

/* Where module k begins while they lie back to back (k = count: the end). */
static uint64_t edge(const O2nArenaLayout *l, uint32_t k)
{
    return k < l->count ? l->mod[k].offset : l->modules_end;
}

static uint64_t code_end(const O2nModuleLayout *m)
{
    return m->offset + m->hdr.seg[0].size;
}

/* Chooses the places of the areas, none larger than `size`: the first code
   word that no area reaches yet gets the last place that reaches it, and that
   area serves the code behind it too. */
static void place(O2nArenaLayout *l, uint64_t size)
{
    const uint64_t far = O2N_BRANCH_REACH - size;
    uint64_t done = 0; /* the code before here is served, or out of reach */
    uint32_t next = 0; /* the first place still free */
    l->area_count = 0;
    while (next <= l->count) {
        uint32_t m = 0;
        while (m < l->count && code_end(&l->mod[m]) <= done) {
            m++;
        }
        if (m == l->count && l->area_count) {
            return;
        }
        uint64_t from = done;
        if (m < l->count && l->mod[m].offset > done) {
            from = l->mod[m].offset;
        }
        uint32_t at = l->count + 1;
        for (uint32_t k = next; k <= l->count; k++) {
            const uint64_t e = edge(l, k);
            if (e >= from ? e - from <= far : from - e < far - 4) {
                at = k;
            }
        }
        if (at > l->count) {
            /* None: the next place behind it, and the code up to where that
               one reaches is left out. */
            at = next;
            while (at < l->count && edge(l, at) <= from) {
                at++;
            }
        }
        l->area[l->area_count++].before = at;
        done = edge(l, at) + far - 4;
        next = at + 1;
    }
}

/* The code an area reaches, both of its ends from both ends of a branch:
   [lo, hi) from the arena start. */
static void reach(const O2nPatchArea *a, uint64_t *lo, uint64_t *hi)
{
    const uint64_t end = a->offset + a->size;
    *lo = end > O2N_BRANCH_REACH ? end - O2N_BRANCH_REACH : 0;
    *hi = a->offset + O2N_BRANCH_REACH - 4;
}

/* Gives the areas their offsets with the sizes they have, and the modules
   theirs. `edges`: where the modules begin back to back, and end. */
static void lay_out(O2nArenaLayout *l, const uint64_t *edges)
{
    uint64_t up = 0;
    uint32_t a = 0;
    for (uint32_t k = 0; k <= l->count; k++) {
        if (a < l->area_count && l->area[a].before == k) {
            l->area[a].offset = edges[k] + up;
            up += l->area[a].size;
            a++;
        }
        if (k < l->count) {
            l->mod[k].offset = edges[k] + up;
        }
    }
    const O2nModuleLayout *last = &l->mod[l->count - 1];
    l->modules_end = last->offset + last->size;
    l->total_size = edges[l->count] + up;
}

/* Counts the code no area reaches. */
static void find_far(O2nArenaLayout *l)
{
    l->far_bytes = 0;
    for (uint32_t m = 0; m < l->count; m++) {
        uint64_t at = l->mod[m].offset;
        const uint64_t end = code_end(&l->mod[m]);
        for (uint32_t a = 0; a <= l->area_count && at < end; a++) {
            uint64_t lo = end, hi = end;
            if (a < l->area_count) {
                reach(&l->area[a], &lo, &hi);
            }
            if (lo > at) {
                const uint64_t gap = (lo < end ? lo : end) - at;
                if (!l->far_bytes) {
                    l->far_module = m;
                    l->far_offset = at - l->mod[m].offset;
                }
                l->far_bytes += gap;
                at += gap;
            }
            at = hi > at ? hi : at;
        }
    }
}

void o2n_layout_finish(O2nArenaLayout *l, uint64_t more_words)
{
    uint64_t edges[O2N_MAX_MODULES + 1] = {0};
    uint64_t words = more_words;
    l->area_count = 0;
    l->modules_end = l->total_size = l->far_bytes = 0;
    if (!l->count) {
        return;
    }
    for (uint32_t k = 0; k < l->count; k++) {
        edges[k] = l->mod[k].offset;
        words += l->mod[k].patch_words;
    }
    const O2nModuleLayout *last = &l->mod[l->count - 1];
    edges[l->count] = l->modules_end = last->offset + last->size;
    const uint64_t most = area_bytes(words);
    place(l, most);
    for (uint32_t a = 0; a < l->area_count; a++) {
        l->area[a].size = most;
    }
    lay_out(l, edges);
    if (l->area_count > 1) {
        /* Room only for the modules an area reaches. Smaller areas bring the
           modules closer together, by less than all of them together. */
        const uint64_t closer = l->area_count * most;
        uint64_t size[O2N_PATCH_AREAS_MAX];
        for (uint32_t a = 0; a < l->area_count; a++) {
            uint64_t lo, hi;
            reach(&l->area[a], &lo, &hi);
            words = more_words;
            for (uint32_t m = 0; m < l->count; m++) {
                if (l->mod[m].offset < hi + closer && code_end(&l->mod[m]) + closer > lo) {
                    words += l->mod[m].patch_words;
                }
            }
            size[a] = area_bytes(words);
        }
        for (uint32_t a = 0; a < l->area_count; a++) {
            l->area[a].size = size[a];
        }
        lay_out(l, edges);
    }
    find_far(l);
}

void o2n_layout_move(const O2nArenaLayout *l, uint8_t *base)
{
    /* From the last: each goes to where only later ones were. */
    uint64_t from = 0;
    for (uint32_t m = 0; m < l->count; m++) {
        from += l->mod[m].size;
    }
    for (uint32_t m = l->count; m-- > 0;) {
        from -= l->mod[m].size;
        if (l->mod[m].offset != from) {
            memmove(base + l->mod[m].offset, base + from, l->mod[m].size);
        }
    }
    for (uint32_t a = 0; a < l->area_count; a++) {
        memset(base + l->area[a].offset, 0, l->area[a].size);
    }
}
