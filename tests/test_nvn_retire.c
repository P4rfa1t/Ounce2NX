#include <assert.h>

#include "nvn_range.h"
#include "o2n/giveback.h"
#include "o2n/spanset.h"
#include "o2n/texkeep.h"

#define CHUNK O2N_GB_CHUNK
#define BASE (16 * CHUNK)

static void texture_lifetime(void)
{
    const O2nNvnRangeBounds block = {2 * CHUNK, 5 * CHUNK};
    const O2nNvnRangeBounds textures[] = {
        {CHUNK, 2 * CHUNK + 1},
        {3 * CHUNK, 4 * CHUNK},
        {4 * CHUNK, 6 * CHUNK},
    };
    O2nNvnRangeUsers users = {0};
    O2nTexKeep keep = {0};
    for (uint32_t i = 0; i < 3; i++) {
        o2n_nvn_range_ref(&users, block, textures[i], true);
    }
    /* A neighbor touching the end and an empty entry add no references. */
    o2n_nvn_range_ref(&users, block, (O2nNvnRangeBounds){5 * CHUNK, 6 * CHUNK}, true);
    o2n_nvn_range_ref(&users, block, (O2nNvnRangeBounds){3 * CHUNK, 3 * CHUNK}, true);
    assert(users.textures == 3);
    assert(!o2n_nvn_range_unused(users));

    assert(o2n_tex_keep_add(&keep, 1) == 0);
    assert(o2n_tex_keep_add(&keep, 2) == 0);
    assert(o2n_tex_keep_add(&keep, 3) == 0);
    for (uint32_t i = 3; i < O2N_TEX_KEEP; i++) {
        assert(o2n_tex_keep_add(&keep, i + 1) == 0);
    }
    /* Finalization alone leaves the images available to earlier commands. */
    for (uint32_t i = 0; i < 3; i++) {
        assert(!o2n_nvn_range_unused(users));
        uint32_t evicted = o2n_tex_keep_add(&keep, O2N_TEX_KEEP + i + 1);
        assert(evicted == i + 1);
        o2n_nvn_range_ref(&users, block, textures[evicted - 1], false);
    }
    assert(o2n_nvn_range_unused(users));
    users.has_buf = true;
    assert(!o2n_nvn_range_unused(users));
}

static void buffer_bitmap(void)
{
    uint64_t bits[253] = {0};
    const uint64_t pool_size = 1008ull << 20;
    assert(o2n_nvn_range_chunk_words(BASE, 0, CHUNK) == 0);
    assert(o2n_nvn_range_chunk_words(BASE, 64 * CHUNK, CHUNK) == 1);
    assert(o2n_nvn_range_chunk_words(BASE + 1, 64 * CHUNK, CHUNK) == 2);
    assert(o2n_nvn_range_chunk_words(BASE, pool_size, CHUNK) == 252);
    assert(o2n_nvn_range_chunk_words(BASE + 1, pool_size, CHUNK) == 253);
    assert(!o2n_nvn_range_marked(NULL, BASE, (O2nNvnRangeBounds){0, CHUNK}, CHUNK));
    o2n_nvn_range_mark(bits, BASE, (O2nNvnRangeBounds){0, 1}, CHUNK);
    o2n_nvn_range_mark(bits, BASE, (O2nNvnRangeBounds){pool_size - 1, pool_size}, CHUNK);
    assert(o2n_nvn_range_marked(bits, BASE, (O2nNvnRangeBounds){1, CHUNK}, CHUNK));
    assert(o2n_nvn_range_marked(bits, BASE, (O2nNvnRangeBounds){pool_size - CHUNK, pool_size}, CHUNK));
    assert(!o2n_nvn_range_marked(bits, BASE, (O2nNvnRangeBounds){CHUNK, pool_size - CHUNK}, CHUNK));
    assert(!o2n_nvn_range_marked(bits, BASE, (O2nNvnRangeBounds){0, 0}, CHUNK));

    /* Both clipped pool edges and a buffer spanning several bitmap words. */
    uint64_t unaligned = BASE + 0x1000;
    uint64_t edge = CHUNK - 0x1000;
    uint64_t partial[4] = {0};
    o2n_nvn_range_mark(partial, unaligned, (O2nNvnRangeBounds){0, edge}, CHUNK);
    o2n_nvn_range_mark(partial, unaligned,
                       (O2nNvnRangeBounds){edge + 62 * CHUNK, edge + 130 * CHUNK + 1}, CHUNK);
    o2n_nvn_range_mark(partial, unaligned,
                       (O2nNvnRangeBounds){edge + 191 * CHUNK, edge + 191 * CHUNK + 1}, CHUNK);
    assert(partial[0] == ((1ull << 63) | 1));
    assert(partial[1] == UINT64_MAX);
    assert(partial[2] == 15);
    assert(partial[3] == 1);
    for (uint64_t i = 1; i <= 192; i++) {
        uint64_t lo = edge + (i - 1) * CHUNK;
        bool marked = (i >= 63 && i <= 131) || i == 192;
        assert(o2n_nvn_range_marked(partial, unaligned, (O2nNvnRangeBounds){lo, lo + 1}, CHUNK) ==
               marked);
    }
    assert(!o2n_nvn_range_marked(partial, unaligned,
                                 (O2nNvnRangeBounds){edge, edge + 62 * CHUNK}, CHUNK));
    assert(o2n_nvn_range_marked(partial, unaligned,
                                (O2nNvnRangeBounds){edge + CHUNK, edge + 100 * CHUNK}, CHUNK));
}

typedef struct {
    uint32_t frame;
    uint64_t elapsed;
    bool range_ref, bound;
} Kept;

typedef struct {
    bool urgent, forced, idle;
    uint32_t dropped;
} Drop;

static bool drop_aged(uint32_t slot, void *arg)
{
    static const Kept kept[] = {
        {6, 1000000000, false, false}, /* regular pool */
        {6, 1000000000, true, true},   /* bound */
        {6, 0, true, false},          /* four frames old */
        {10, 1000000000, true, false}, /* time elapsed with no presents */
        {9, 0, true, false},          /* one frame old */
        {10, 100000000, true, false},  /* urgent time threshold */
        {10, 0, true, false},         /* just finalized */
    };
    const Kept *e = &kept[slot - 1];
    Drop *d = arg;
    if (!e->range_ref || e->bound || !d->idle ||
        (!d->forced && !o2n_nvn_range_keep_expired(d->urgent, 10, e->frame, e->elapsed))) {
        return false;
    }
    d->dropped |= 1u << slot;
    return true;
}

static void selective_retirement(void)
{
    O2nTexKeep keep = {0};
    for (uint32_t slot = 1; slot <= 7; slot++) {
        assert(o2n_tex_keep_add(&keep, slot) == 0);
    }
    Drop d = {0};
    assert(o2n_tex_keep_drop(&keep, drop_aged, &d) == 0);
    d.idle = true;
    assert(o2n_tex_keep_drop(&keep, drop_aged, &d) == 2);
    assert(d.dropped == ((1u << 3) | (1u << 4)));
    d.urgent = true;
    assert(o2n_tex_keep_drop(&keep, drop_aged, &d) == 2);
    assert(d.dropped == 0x78);
    d.forced = true;
    assert(o2n_tex_keep_drop(&keep, drop_aged, &d) == 1);
    assert(d.dropped == 0xf8);
    assert(o2n_tex_keep_drop(&keep, drop_aged, &d) == 0);
    assert(keep.n == 7);
    assert(keep.slot[0] == 1 && keep.slot[1] == 2);
    for (uint32_t i = 7; i < O2N_TEX_KEEP; i++) {
        assert(o2n_tex_keep_add(&keep, i + 1) == 0);
    }
    assert(o2n_tex_keep_add(&keep, O2N_TEX_KEEP + 1) == 1);
    assert(o2n_tex_keep_add(&keep, O2N_TEX_KEEP + 2) == 2);
    assert(o2n_tex_keep_add(&keep, O2N_TEX_KEEP + 3) == 0);

    assert(!o2n_nvn_range_keep_expired(false, 1, UINT32_MAX - 1, 999999999));
    assert(o2n_nvn_range_keep_expired(false, 2, UINT32_MAX - 1, 0));
    assert(!o2n_nvn_range_keep_expired(true, 5, 5, 99999999));
    assert(o2n_nvn_range_keep_expired(true, 0, UINT32_MAX, 0));
}

static void shared_chunks(void)
{
    O2nNvnRangeBounds retired = {BASE + 0x1000, BASE + 5 * CHUNK + 0x1000};
    const O2nNvnRangeBounds neighbors[] = {
        {BASE, BASE + CHUNK + 0x1000},
        {BASE + 3 * CHUNK - 0x1000, BASE + 3 * CHUNK + 0x1000},
        {BASE + 5 * CHUNK, BASE + 6 * CHUNK},
    };
    O2nNvnRangeBounds whole = o2n_nvn_range_full_chunks(retired, CHUNK);
    assert(whole.lo == BASE + CHUNK);
    assert(whole.hi == BASE + 5 * CHUNK);
    for (uint64_t a = whole.lo; a < whole.hi; a += CHUNK) {
        O2nNvnRangeBounds chunk = {a, a + CHUNK};
        bool pinned = false;
        for (unsigned i = 0; i < sizeof(neighbors) / sizeof(*neighbors); i++) {
            pinned |= o2n_nvn_range_overlaps(chunk, neighbors[i]);
        }
        assert(pinned == (a != BASE + 4 * CHUNK));
    }
    whole = o2n_nvn_range_full_chunks((O2nNvnRangeBounds){BASE + 1, BASE + CHUNK}, CHUNK);
    assert(whole.lo == whole.hi);
}

static void remove_one_gpu_span(void)
{
    static O2nSpanSet spans;
    uint32_t slot;
    assert(o2n_spanset_add(&spans, 10, 20, 4, 0));
    assert(o2n_spanset_add(&spans, 20, 30, 4, 0));
    assert(o2n_spanset_add(&spans, 30, 40, 5, 8));
    assert(o2n_spanset_add(&spans, 60, 70, 9, 0));
    assert(o2n_spanset_add(&spans, 40, 50, 9, 1));
    assert(o2n_spanset_add(&spans, 50, 60, 10, 2));
    assert(o2n_spanset_drop(&spans, 9) == 2);
    assert(spans.peak == 6);
    assert(spans.n == 4 && spans.e[3].lo == 50 && spans.e[3].aux == 2);
    assert(o2n_spanset_drop(&spans, 10) == 1);
    assert(!o2n_spanset_remove(&spans, 20, 5));
    assert(!o2n_spanset_remove(&spans, 21, 4));
    assert(o2n_spanset_remove(&spans, 20, 4));
    assert(o2n_spanset_find(&spans, 15, &slot) == 1 && slot == 4);
    assert(o2n_spanset_find(&spans, 20, &slot) == 0);
    assert(o2n_spanset_find(&spans, 30, &slot) == 1 && slot == 5);
    O2nSpan span;
    assert(o2n_spanset_find_span(&spans, 35, &span) == 1);
    assert(span.lo == 30 && span.hi == 40 && span.tag == 5 && span.aux == 8);
    assert(!o2n_spanset_remove(&spans, 20, 4));
    assert(spans.hint == 2);
    assert(o2n_spanset_add(&spans, 0, 10, 6, 9));
    assert(!spans.hint);
    /* A racing reader may publish an old hint after an insertion. */
    spans.hint = 2;
    assert(o2n_spanset_find_span(&spans, 35, &span) == 1 && span.aux == 8);
    assert(spans.hint == 3);
    assert(o2n_spanset_drop(&spans, 5) == 1 && !spans.hint);
    assert(o2n_spanset_find_span(&spans, 35, &span) == 0);
    assert(o2n_spanset_add(&spans, 30, 40, 7, 123));
    assert(o2n_spanset_find_span(&spans, 30, &span) == 1 && span.tag == 7 && span.aux == 123);
    assert(o2n_spanset_find_span(&spans, 40, &span) == 0);
    assert(!o2n_spanset_add(&spans, 32, 36, 8, 0));
    assert(!spans.hint && o2n_spanset_find_span(&spans, 30, &span) == -1);
    o2n_spanset_clear(&spans);
    assert(!spans.n && !spans.lost && !spans.hint && spans.peak == 6);
    assert(o2n_spanset_find_span(&spans, 30, &span) == 0);
    assert(o2n_spanset_find_span(NULL, 0, &span) == -1);
    assert(o2n_spanset_find_span(&spans, 0, NULL) == -1);
    assert(o2n_spanset_find(&spans, 0, NULL) == -1);
    assert(!o2n_spanset_add(NULL, 1, 2, 3, 4));
    assert(!o2n_spanset_remove(NULL, 1, 3));
    assert(!o2n_spanset_drop(NULL, 3));
    o2n_spanset_clear(NULL);
    spans.n = O2N_SPANSET_CAP + 1;
    assert(o2n_spanset_find_span(&spans, 0, &span) == -1);
    assert(!o2n_spanset_add(&spans, 1, 2, 3, 4));
    assert(!o2n_spanset_remove(&spans, 1, 3));
    assert(!o2n_spanset_drop(&spans, 3));
    o2n_spanset_clear(&spans);
}

static void keep_neighboring_cut_chunks_free(void)
{
    const uint64_t pool = 1ull << NVN_RANGE_SHIFT;
    const uint32_t flags = NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_CACHED;
    const uint64_t window = o2n_nvn_range_window(flags, false, 512);
    /* The first texture maps before the neighboring mip cut is known. */
    O2nNvnRangeBounds old = o2n_nvn_range_bounds(0, pool, CHUNK, 0x1000, pool);
    O2nNvnRangeBounds small = o2n_nvn_range_bounds(0, pool, CHUNK, 0x1000, window);
    O2nNvnRangeBounds kept = o2n_nvn_range_bounds(BASE, pool, 16 * CHUNK, 0x1000, CHUNK);
    O2nNvnRangeBounds cut = o2n_nvn_range_full_chunks(
        (O2nNvnRangeBounds){4 * CHUNK + 0x1000, 16 * CHUNK}, CHUNK);
    assert(cut.hi - cut.lo == 11 * CHUNK);
    for (uint64_t lo = cut.lo; lo < cut.hi; lo += CHUNK) {
        O2nNvnRangeBounds chunk = {lo, lo + CHUNK};
        assert(o2n_nvn_range_overlaps(old, chunk));
        assert(!o2n_nvn_range_overlaps(small, chunk));
        assert(!o2n_nvn_range_overlaps(kept, chunk));
    }
}

static void index_many_gpu_spans(void)
{
    static O2nSpanSet spans;
    uint32_t slot;
    for (uint32_t i = 0; i < O2N_SPANSET_CAP; i++) {
        uint64_t lo = BASE + i * CHUNK;
        assert(o2n_spanset_add(&spans, lo, lo + CHUNK, i + 1, 0));
    }
    assert(!spans.lost && spans.n == O2N_SPANSET_CAP && spans.peak == O2N_SPANSET_CAP);
    uint64_t last = BASE + (O2N_SPANSET_CAP - 1) * CHUNK;
    assert(o2n_spanset_find(&spans, last, &slot) == 1 && slot == O2N_SPANSET_CAP);
    assert(o2n_spanset_remove(&spans, last, slot));
    assert(o2n_spanset_find(&spans, last, &slot) == 0);
}

int main(void)
{
    texture_lifetime();
    buffer_bitmap();
    selective_retirement();
    shared_chunks();
    remove_one_gpu_span();
    keep_neighboring_cut_chunks_free();
    index_many_gpu_spans();
    return 0;
}
