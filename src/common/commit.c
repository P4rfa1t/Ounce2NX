/* Lazy memory bookkeeping. See o2n/commit.h. Portable; runs on game threads
   (GAME_THREAD_OBJS: no libc, no SIMD). */

#include "o2n/commit.h"

O2nCommit g_o2n_commit;

size_t o2n_commit_bitmap_words(uint64_t cap, uint32_t shift)
{
    uint64_t chunks = cap >> shift;
    return (size_t)((chunks + 63) / 64);
}

static void clear_pcs(O2nCommit *c)
{
    c->pc_other = 0;
    c->retired_other = 0;
    c->other_seen = 0;
    c->oom_want = 0;
    c->oom_waits = 0;
    for (uint32_t k = 0; k < O2N_COMMIT_TOP_PCS; k++) {
        c->pcs[k] = (O2nCommitPc){0, 0, 0, 0};
        c->retired[k] = (O2nCommitPc){0, 0, 0, 0};
    }
}

bool o2n_commit_init(O2nCommit *c, uint64_t base, uint64_t cap, uint32_t shift,
                     uint64_t *bitmap, O2nCommitMapFn map)
{
    if (shift < O2N_COMMIT_MIN_SHIFT || shift > O2N_COMMIT_MAX_SHIFT || !bitmap || !map) {
        return false;
    }
    uint64_t mask = (1ULL << shift) - 1;
    if ((base & mask) || (cap & mask) || cap == 0 || base + cap < base) {
        return false;
    }
    __atomic_store_n(&c->enabled, 0, __ATOMIC_RELEASE);
    c->base = base;
    c->limit = 0;
    c->bitmap = bitmap;
    c->shift = shift;
    c->chunks = c->faults = c->repeats = 0;
    c->fail_rc = c->fail_count = 0;
    c->fail_addr = 0;
    c->pc_other = 0;
    c->repeat_far = 0;
    c->repeat_run = c->gave_up = c->restore_gave_up = 0;
    c->restore_fail_far = 0;
    clear_pcs(c);
    c->cap = cap;
    c->pre = 0;
    c->map = map;
    c->holes = 0;
    c->reclaimed = 0;
    c->zrec = 0;
    c->filling = 0;
    c->cutting = 0;
    c->map_again = 0;
    c->dropping = 0;
    c->block = 0;
    c->map_block = 0;
    c->blocks = c->blocks_ahead = 0;
    return true;
}

void o2n_commit_set_holes(O2nCommit *c, uint64_t *holes)
{
    c->holes = holes;
}

bool o2n_commit_inside(const O2nCommit *c, uint64_t addr)
{
    uint64_t limit = __atomic_load_n(&c->limit, __ATOMIC_ACQUIRE);
    return addr >= c->base && addr - c->base < limit;
}

static bool bit_set(const O2nCommit *c, uint64_t idx)
{
    uint64_t w = __atomic_load_n(&c->bitmap[idx / 64], __ATOMIC_ACQUIRE);
    return (w >> (idx % 64)) & 1;
}

bool o2n_commit_mapped(const O2nCommit *c, uint64_t addr)
{
    return o2n_commit_inside(c, addr) && bit_set(c, (addr - c->base) >> c->shift);
}

static bool hole_set(const O2nCommit *c, uint64_t idx)
{
    return c->holes && ((__atomic_load_n(&c->holes[idx / 64], __ATOMIC_ACQUIRE) >> (idx % 64)) & 1);
}

static void mark_hole(O2nCommit *c, uint64_t idx)
{
    __atomic_fetch_or(&c->holes[idx / 64], 1ULL << (idx % 64), __ATOMIC_ACQ_REL);
}

bool o2n_commit_has_holes(const O2nCommit *c, uint64_t addr)
{
    return o2n_commit_inside(c, addr) && hole_set(c, (addr - c->base) >> c->shift);
}

bool o2n_commit_mark(O2nCommit *c, uint64_t idx)
{
    uint64_t bit = 1ULL << (idx % 64);
    uint64_t old = __atomic_fetch_or(&c->bitmap[idx / 64], bit, __ATOMIC_ACQ_REL);
    if (old & bit) {
        return false;
    }
    __atomic_fetch_add(&c->chunks, 1, __ATOMIC_RELAXED);
    return true;
}

void o2n_commit_blocks(O2nCommit *c, O2nCommitMapFn map)
{
    __atomic_store_n(&c->map_block, map, __ATOMIC_RELEASE);
}

#define BLOCK_SIZE (1ULL << O2N_COMMIT_BLOCK_SHIFT)

bool o2n_commit_block_free(const O2nCommit *c, uint64_t addr)
{
    const uint64_t at = addr & ~(BLOCK_SIZE - 1);
    const uint64_t limit = __atomic_load_n(&c->limit, __ATOMIC_ACQUIRE);
    if (c->shift >= O2N_COMMIT_BLOCK_SHIFT || at < c->base || at - c->base + BLOCK_SIZE > limit) {
        return false;
    }
    const uint64_t first = (at - c->base) >> c->shift, n = BLOCK_SIZE >> c->shift;
    for (uint64_t idx = first; idx < first + n;) {
        const uint64_t bit = idx % 64, left = first + n - idx;
        const uint64_t span = left < 64 - bit ? left : 64 - bit;
        const uint64_t mask = (~0ULL >> (64 - span)) << bit;
        if (__atomic_load_n(&c->bitmap[idx / 64], __ATOMIC_ACQUIRE) & mask) {
            return false;
        }
        idx += span;
    }
    return true;
}

bool o2n_commit_map_block(O2nCommit *c, uint64_t addr, bool ahead)
{
    const O2nCommitMapFn map = __atomic_load_n(&c->map_block, __ATOMIC_ACQUIRE);
    if (!map || !o2n_commit_block_free(c, addr)) {
        return false;
    }
    const uint64_t at = addr & ~(BLOCK_SIZE - 1);
    uint64_t none = 0;
    if (!__atomic_compare_exchange_n(&c->block, &none, at, false, __ATOMIC_SEQ_CST,
                                     __ATOMIC_RELAXED)) {
        return false;
    }
    /* From here no chunk of the block is given back or taken by RAM
       compression. One that another thread maps and marks meanwhile stays as
       it is: the map adds only what is missing. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    const bool done = !__atomic_load_n(&c->dropping, __ATOMIC_SEQ_CST) &&
                      o2n_commit_block_free(c, addr) && !map(at, BLOCK_SIZE);
    if (done) {
        const uint64_t first = (at - c->base) >> c->shift, n = BLOCK_SIZE >> c->shift;
        const uint64_t own = ahead ? (addr - c->base) >> c->shift : UINT64_MAX;
        for (uint64_t idx = first; idx < first + n; idx++) {
            if (idx != own) {
                o2n_commit_mark(c, idx);
            }
        }
        __atomic_fetch_add(&c->blocks, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&c->blocks_ahead, ahead, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&c->block, 0, __ATOMIC_SEQ_CST);
    return done;
}

bool o2n_commit_block_held(const O2nCommit *c, uint64_t idx)
{
    const uint64_t at = __atomic_load_n(&c->block, __ATOMIC_SEQ_CST);
    return at && (c->base + (idx << c->shift)) - at < BLOCK_SIZE;
}

/* Around a give-back: no block is mapped whole from drop_begin on, except one
   that o2n_commit_block_held names from there on. */
static void drop_begin(O2nCommit *c)
{
    __atomic_fetch_add(&c->dropping, 1, __ATOMIC_SEQ_CST);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static void drop_end(O2nCommit *c)
{
    __atomic_fetch_sub(&c->dropping, 1, __ATOMIC_SEQ_CST);
}

void o2n_commit_note_fail(O2nCommit *c, uint64_t chunk, uint32_t rc)
{
    uint32_t zero = 0;
    if (__atomic_compare_exchange_n(&c->fail_rc, &zero, rc, false, __ATOMIC_ACQ_REL,
                                    __ATOMIC_RELAXED)) {
        c->fail_addr = chunk;
    }
    __atomic_fetch_add(&c->fail_count, 1, __ATOMIC_RELAXED);
}

uint32_t o2n_commit_range(O2nCommit *c, uint64_t addr, uint64_t size)
{
    uint64_t chunk = 0;
    uint32_t rc = o2n_commit_try_range(c, addr, size, &chunk);
    if (rc) {
        o2n_commit_note_fail(c, chunk, rc);
    }
    return rc;
}

static uint32_t range_chunk(O2nCommit *c, uint64_t idx)
{
    uint64_t chunk = c->base + (idx << c->shift);
    if (o2n_commit_cutting(c, idx)) {
        return O2N_COMMIT_RC_LOCK;
    }
    if (bit_set(c, idx)) {
        if (o2n_commit_zrec(c, idx)) {
            return c->zin(chunk); /* compressed: brought back */
        }
        if (!hole_set(c, idx)) {
            /* Another thread may be filling a hole here: its bit is
               clear before its map is done, and the kernel must not
               get a page that is still missing. */
            if (__atomic_load_n(&c->filling, __ATOMIC_ACQUIRE)) {
                return c->map(chunk, 1ULL << c->shift);
            }
            return 0;
        }
        /* Cleared first: a reclaim that unmaps pages meanwhile marks the
           chunk again after its unmap. Counted as filling before. */
        uint64_t bit = 1ULL << (idx % 64);
        __atomic_add_fetch(&c->filling, 1, __ATOMIC_SEQ_CST);
        if (o2n_commit_cutting(c, idx)) {
            __atomic_sub_fetch(&c->filling, 1, __ATOMIC_RELEASE);
            return O2N_COMMIT_RC_LOCK;
        }
        __atomic_fetch_and(&c->holes[idx / 64], ~bit, __ATOMIC_ACQ_REL);
        uint32_t rc = c->map(chunk, 1ULL << c->shift);
        if (rc) {
            mark_hole(c, idx);
        }
        __atomic_sub_fetch(&c->filling, 1, __ATOMIC_RELEASE);
        return rc;
    }
    uint32_t rc = c->map(chunk, 1ULL << c->shift);
    if (rc) {
        return rc;
    }
    if (o2n_commit_mark(c, idx)) {
        __atomic_fetch_add(&c->pre, 1, __ATOMIC_RELAXED);
    }
    return 0;
}

/* A chunk RAM compression took while the range looked at it (the map's
   O2N_COMMIT_RC_AGAIN) is brought back or waited for (zin), then looked at
   again, this many times at most. */
#define RANGE_AGAIN_MAX 8u

uint32_t o2n_commit_try_range(O2nCommit *c, uint64_t addr, uint64_t size, uint64_t *failed)
{
    uint64_t limit = __atomic_load_n(&c->limit, __ATOMIC_ACQUIRE);
    if (!size || !limit) {
        return 0;
    }
    uint64_t end = addr + size;
    if (end < addr) {
        end = UINT64_MAX;
    }
    uint64_t lo = addr > c->base ? addr : c->base;
    uint64_t hi = end < c->base + limit ? end : c->base + limit;
    if (lo >= hi) {
        return 0;
    }
    uint64_t first = (lo - c->base) >> c->shift;
    uint64_t last = (hi - 1 - c->base) >> c->shift;
    const uint64_t in_block = BLOCK_SIZE >> c->shift;
    for (uint64_t idx = first; idx <= last; idx++) {
        uint64_t chunk = c->base + (idx << c->shift);
        /* The range has every chunk of a block nothing is mapped in. */
        if (!(chunk & (BLOCK_SIZE - 1)) && last - idx + 1 >= in_block &&
            o2n_commit_map_block(c, chunk, false)) {
            __atomic_fetch_add(&c->pre, in_block, __ATOMIC_RELAXED);
            idx += in_block - 1;
            continue;
        }
        uint32_t rc = range_chunk(c, idx);
        for (uint32_t t = 0; rc == O2N_COMMIT_RC_AGAIN && t < RANGE_AGAIN_MAX; t++) {
            rc = c->zin ? c->zin(chunk) : 0;
            if (!rc) {
                rc = range_chunk(c, idx);
            }
        }
        if (rc) {
            *failed = chunk;
            return rc;
        }
    }
    return 0;
}

uint32_t o2n_commit_map_owned(O2nCommit *c, uint64_t addr, uint64_t size, O2nCommitMapFn map)
{
    uint32_t *z = __atomic_load_n(&c->zrec, __ATOMIC_ACQUIRE);
    uint64_t limit = __atomic_load_n(&c->limit, __ATOMIC_ACQUIRE);
    uint64_t end = addr + size;
    if (!z || !size || addr < c->base || end < addr || end - c->base > limit) {
        return map(addr, size);
    }
    for (uint64_t a = addr; a < end;) {
        uint64_t idx = (a - c->base) >> c->shift;
        uint64_t next = c->base + ((idx + 1) << c->shift);
        next = next < end ? next : end;
        uint32_t zero = 0;
        if (!__atomic_compare_exchange_n(&z[idx], &zero, O2N_ZREC_BUSY, false, __ATOMIC_SEQ_CST,
                                         __ATOMIC_ACQUIRE)) {
            __atomic_fetch_add(&c->map_again, 1, __ATOMIC_RELAXED);
            return O2N_COMMIT_RC_AGAIN;
        }
        uint32_t rc = map(a, next - a);
        __atomic_store_n(&z[idx], 0, __ATOMIC_RELEASE);
        if (rc) {
            return rc;
        }
        a = next;
    }
    return 0;
}

uint64_t o2n_commit_unmapped(const O2nCommit *c, uint64_t addr, uint64_t size)
{
    uint64_t limit = __atomic_load_n(&c->limit, __ATOMIC_ACQUIRE);
    if (!size || !limit) {
        return 0;
    }
    uint64_t end = addr + size;
    if (end < addr) {
        end = UINT64_MAX;
    }
    uint64_t lo = addr > c->base ? addr : c->base;
    uint64_t hi = end < c->base + limit ? end : c->base + limit;
    if (lo >= hi) {
        return 0;
    }
    uint64_t first = (lo - c->base) >> c->shift;
    uint64_t last = (hi - 1 - c->base) >> c->shift;
    uint64_t n = 0;
    for (uint64_t idx = first; idx <= last; idx++) {
        uint32_t z = o2n_commit_zrec(c, idx);
        /* on probation: a touch shows it again, no memory needed */
        n += !bit_set(c, idx) || hole_set(c, idx) || (z && z != O2N_ZREC_PROBE);
    }
    return n << c->shift;
}

/* A concurrent pre-map may have succeeded against the old backing. If the
   repair fails, the next range must go through map again, not the resident
   fast path. Prefer a hole: a concurrent fill can only make it conservative. */
static void repair_remark(O2nCommit *c, uint64_t idx)
{
    if (!bit_set(c, idx) || !c->map(c->base + (idx << c->shift), 1ULL << c->shift)) {
        return;
    }
    if (c->holes) {
        mark_hole(c, idx);
    } else {
        uint64_t bit = 1ULL << (idx % 64);
        if (__atomic_fetch_and(&c->bitmap[idx / 64], ~bit, __ATOMIC_ACQ_REL) & bit) {
            __atomic_fetch_sub(&c->chunks, 1, __ATOMIC_RELAXED);
        }
    }
}

static void restore_mark(O2nCommit *c, uint64_t idx)
{
    uint64_t bit = 1ULL << (idx % 64);
    if (__atomic_fetch_or(&c->bitmap[idx / 64], bit, __ATOMIC_ACQ_REL) & bit) {
        /* A racing pre-map counted the same chunk while its bit was clear. */
        __atomic_fetch_sub(&c->chunks, 1, __ATOMIC_RELAXED);
    }
}

static uint32_t drop_one(O2nCommit *c, uint64_t idx, O2nCommitMapFn unmap)
{
    if (o2n_commit_block_held(c, idx)) {
        return O2N_COMMIT_RC_AGAIN;
    }
    uint64_t bit = 1ULL << (idx % 64);
    if (o2n_commit_zrec(c, idx)) {
        c->zdrop(idx); /* its content is not needed: the copy goes */
    }
    uint64_t old = __atomic_fetch_and(&c->bitmap[idx / 64], ~bit, __ATOMIC_ACQ_REL);
    if (!(old & bit)) {
        return 0;
    }
    /* RAM compression may have marked the chunk busy before the mark was
       cleared (it checks the mark after its busy mark, o2n/zram.h): waited
       for, so that its memory is not given back under it. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (o2n_commit_zrec(c, idx)) {
        c->zdrop(idx);
    }
    uint64_t chunk = c->base + (idx << c->shift);
    uint32_t rc = unmap(chunk, 1ULL << c->shift);
    if (rc) {
        restore_mark(c, idx);
        return rc;
    }
    __atomic_fetch_sub(&c->chunks, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&c->dropped, 1, __ATOMIC_RELAXED);
    /* o2n_commit_range on another thread may have seen the bit clear while
       the chunk was still mapped: its map then succeeded without mapping
       anything (the kernel skips mapped pages) and it marked the chunk.
       Map it again, so a marked chunk is a mapped one. */
    repair_remark(c, idx);
    return 0;
}

uint32_t o2n_commit_drop(O2nCommit *c, uint64_t addr, O2nCommitMapFn unmap)
{
    if (!o2n_commit_inside(c, addr)) {
        return 0;
    }
    drop_begin(c);
    uint32_t rc = drop_one(c, (addr - c->base) >> c->shift, unmap);
    drop_end(c);
    return rc;
}

/* o2n_commit_drop_range for the chunks w * 64 + k, k the bits set in bits. The
   steps are o2n_commit_drop's, each done for all the chunks before the next. */
static void drop_word(O2nCommit *c, uint64_t w, uint64_t bits, O2nCommitMapFn unmap,
                      O2nCommitWantFn want, void *ctx, O2nCommitDrops *out)
{
    const uint64_t size = 1ULL << c->shift, at = c->base + ((w * 64) << c->shift);
    uint64_t *marks = &c->bitmap[w];
    uint64_t mine = 0;  /* marks cleared here */
    uint64_t there = 0; /* of these, the chunks that may have memory */
    uint64_t whole = 0; /* of these, the chunks shown from end to end: they go together */
    uint64_t holes = 0;
    for (uint64_t left = bits; left; left &= left - 1) {
        const uint64_t bit = left & -left, idx = w * 64 + (uint64_t)__builtin_ctzll(left);
        if (o2n_commit_block_held(c, idx) || (want && !want(ctx, idx))) {
            out->kept++;
            continue;
        }
        /* The fork's compressed records can belong to an in-flight
           restore. Never wait or dispose of them on a game free. */
        if (o2n_commit_zrec(c, idx)) {
            out->kept++;
            continue;
        }
        if (!(__atomic_fetch_and(marks, ~bit, __ATOMIC_ACQ_REL) & bit)) {
            continue;
        }
        mine |= bit;
        there |= bit;
        whole |= bit;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (uint64_t left = mine; left; left &= left - 1) {
        const uint64_t bit = left & -left, idx = w * 64 + (uint64_t)__builtin_ctzll(left);
        if (o2n_commit_zrec(c, idx)) {
            if (__atomic_fetch_or(marks, bit, __ATOMIC_ACQ_REL) & bit) {
                __atomic_fetch_sub(&c->chunks, 1, __ATOMIC_RELAXED);
            }
            mine &= ~bit;
            whole &= ~bit;
            there &= ~bit;
            out->kept++;
            continue;
        }
        if (hole_set(c, idx)) {
            __atomic_fetch_and(&c->holes[w], ~bit, __ATOMIC_ACQ_REL);
            whole &= ~bit;
            holes |= bit;
        }
    }
    uint64_t refused = 0;
    for (uint64_t left = there; left;) {
        const uint32_t k = (uint32_t)__builtin_ctzll(left);
        uint32_t n = 1;
        while (((whole >> k) & 1) && k + n < 64 && ((whole >> (k + n)) & 1)) {
            n++;
        }
        const uint64_t run = (~0ULL >> (64 - n)) << k, chunk = at + ((uint64_t)k << c->shift);
        left &= ~run;
        if (!unmap(chunk, (uint64_t)n << c->shift)) {
            continue;
        }
        if (n == 1) {
            refused |= run;
            continue;
        }
        for (uint32_t i = 0; i < n; i++) {
            if (unmap(chunk + ((uint64_t)i << c->shift), size)) {
                refused |= 1ULL << (k + i);
            }
        }
    }
    uint64_t less = 0;
    for (uint64_t left = refused; left; left &= left - 1) {
        const uint64_t bit = left & -left, idx = w * 64 + (uint64_t)__builtin_ctzll(left);
        if (holes & bit) {
            mark_hole(c, idx);
        }
        if (__atomic_fetch_or(marks, bit, __ATOMIC_ACQ_REL) & bit) {
            less++; /* another thread marked it meanwhile and counted it too */
        }
        out->refused++;
    }
    for (uint64_t left = mine & ~refused; left; left &= left - 1) {
        const uint64_t bit = left & -left, idx = w * 64 + (uint64_t)__builtin_ctzll(left);
        /* As in o2n_commit_drop: marked again meanwhile means mapped. One
           whose memory was gone already was really mapped then. */
        if (there & bit) {
            repair_remark(c, idx);
        }
        less++;
        out->dropped++;
    }
    __atomic_fetch_sub(&c->chunks, less, __ATOMIC_RELAXED);
}

/* The bits of bitmap word w for the chunks first to last - 1. */
static uint64_t word_part(uint64_t w, uint64_t first, uint64_t last)
{
    const uint64_t at = w * 64;
    if (last <= at || first >= at + 64 || first >= last) {
        return 0;
    }
    const uint64_t from = first > at ? first - at : 0, to = last - at < 64 ? last - at : 64;
    return (~0ULL >> (64 - (to - from))) << from;
}

void o2n_commit_drop_range(O2nCommit *c, uint64_t addr, uint64_t size, O2nCommitMapFn unmap,
                           O2nCommitWantFn want, void *ctx, O2nCommitDrops *out)
{
    *out = (O2nCommitDrops){0, 0, 0};
    uint64_t limit = __atomic_load_n(&c->limit, __ATOMIC_ACQUIRE);
    uint64_t end = addr + size < addr ? UINT64_MAX : addr + size;
    if (addr < c->base) {
        addr = c->base;
    }
    if (end > c->base + limit) {
        end = c->base + limit;
    }
    if (addr >= end) {
        return;
    }
    /* The chunks from first to last - 1 lie whole in it. */
    uint64_t first = (addr - c->base + (1ULL << c->shift) - 1) >> c->shift;
    uint64_t last = (end - c->base) >> c->shift;
    drop_begin(c);
    /* A block being mapped whole is there before its chunks are marked, and
       another thread may use them already: they count as mapped here. The
       block first: its map marks the chunks, then lets go of it. */
    const uint64_t held = __atomic_load_n(&c->block, __ATOMIC_SEQ_CST);
    const uint64_t in_block = held ? (held - c->base) >> c->shift : 0;
    const uint64_t behind = held ? in_block + (BLOCK_SIZE >> c->shift) : 0;
    for (uint64_t w = first / 64; w * 64 < last; w++) {
        uint64_t bits = __atomic_load_n(&c->bitmap[w], __ATOMIC_ACQUIRE);
        bits = (bits | word_part(w, in_block, behind)) & word_part(w, first, last);
        if (bits) {
            drop_word(c, w, bits, unmap, want, ctx, out);
        }
    }
    drop_end(c);
    __atomic_fetch_add(&c->dropped, out->dropped, __ATOMIC_RELAXED);
}

int32_t o2n_commit_zero_runs(const O2nCommit *c, uint64_t addr, uint32_t min_pages,
                             O2nAllZeroFn all_zero, O2nCommitRunFn cb, void *ctx)
{
    uint64_t chunk = 1ULL << c->shift;
    addr &= ~(chunk - 1);
    if (!o2n_commit_mapped(c, addr)) {
        return -1;
    }
    if (!min_pages) {
        min_pages = 1;
    }
    int32_t zero = 0;
    uint64_t run = 0, n = 0;
    for (uint64_t p = addr; p < addr + chunk; p += O2N_COMMIT_PAGE) {
        int z = all_zero((const void *)(uintptr_t)p, O2N_COMMIT_PAGE);
        if (z == 1) {
            if (!n) {
                run = p;
            }
            n++;
            zero++;
            continue;
        }
        if (n >= min_pages) {
            cb(ctx, run, n * O2N_COMMIT_PAGE);
        }
        n = 0;
    }
    if (n >= min_pages) {
        cb(ctx, run, n * O2N_COMMIT_PAGE);
    }
    return zero;
}

uint64_t o2n_commit_scan(const O2nCommit *c, uint64_t *cursor, O2nCommitChunkFn fn, void *ctx)
{
    uint64_t chunks = c->limit >> c->shift;
    if (!chunks) {
        return 0;
    }
    uint64_t start = *cursor < chunks ? *cursor : 0;
    uint64_t visited = 0;
    for (uint64_t k = 0; k < chunks; k++) {
        uint64_t idx = start + k < chunks ? start + k : start + k - chunks;
        uint64_t addr = c->base + (idx << c->shift);
        if (!o2n_commit_mapped(c, addr)) {
            continue;
        }
        visited++;
        *cursor = idx + 1 < chunks ? idx + 1 : 0;
        if (!fn(ctx, addr)) {
            break;
        }
    }
    return visited;
}

uint32_t o2n_commit_drop_pages(O2nCommit *c, uint64_t addr, uint64_t size, O2nCommitMapFn unmap)
{
    if (!c->holes || !size || size >= (1ULL << c->shift) ||
        ((addr | size) & (O2N_COMMIT_PAGE - 1)) || addr + size < addr ||
        !o2n_commit_mapped(c, addr) || !o2n_commit_inside(c, addr + size - 1)) {
        return 1;
    }
    uint64_t idx = (addr - c->base) >> c->shift;
    if (idx != ((addr + size - 1 - c->base) >> c->shift) || o2n_commit_zrec(c, idx)) {
        return 1;
    }
    /* Serialize cuts, not ordinary fills. The compressor checks this token
       after claiming zrec. Never roll back a real hole made by another owner. */
    drop_begin(c);
    uint64_t idle = 0;
    if (!__atomic_compare_exchange_n(&c->cutting, &idle, idx + 1, false,
                                     __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
        drop_end(c);
        return 1;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    uint32_t rc = 1;
    if (!o2n_commit_block_held(c, idx) && bit_set(c, idx) && !o2n_commit_zrec(c, idx) &&
        !__atomic_load_n(&c->filling, __ATOMIC_ACQUIRE)) {
        rc = unmap(addr, size);
        if (!rc) {
            mark_hole(c, idx);
        }
    }
    __atomic_store_n(&c->cutting, 0, __ATOMIC_RELEASE);
    drop_end(c);
    return rc;
}

static O2nReclaimResult reclaim(O2nCommit *c, uint64_t addr, uint64_t size,
                                const O2nReclaimOps *ops)
{
    uint64_t chunk = 1ULL << c->shift;
    if (!size || ((addr | size) & (O2N_COMMIT_PAGE - 1)) || addr + size < addr ||
        !o2n_commit_mapped(c, addr) || !o2n_commit_inside(c, addr + size - 1) ||
        ((addr - c->base) >> c->shift) != ((addr + size - 1 - c->base) >> c->shift)) {
        return O2N_RECLAIM_BUSY;
    }
    bool whole = size == chunk;
    if ((!whole && !c->holes) || o2n_commit_zrec(c, (addr - c->base) >> c->shift) ||
        o2n_commit_block_held(c, (addr - c->base) >> c->shift) || !ops->plain(addr, size)) {
        return O2N_RECLAIM_BUSY;
    }
    if (ops->protect(addr, size, false)) {
        return O2N_RECLAIM_BUSY;
    }
    if (ops->all_zero((const void *)(uintptr_t)addr, size) != 1) {
        return ops->protect(addr, size, true) ? O2N_RECLAIM_RESTORE_FAILED : O2N_RECLAIM_NOT_ZERO;
    }
    uint64_t idx = (addr - c->base) >> c->shift;
    if (whole) {
        uint64_t bit = 1ULL << (idx % 64);
        __atomic_fetch_and(&c->bitmap[idx / 64], ~bit, __ATOMIC_ACQ_REL);
        if (ops->unmap(addr, size)) {
            restore_mark(c, idx);
            return ops->protect(addr, size, true) ? O2N_RECLAIM_RESTORE_FAILED : O2N_RECLAIM_FAILED;
        }
        __atomic_fetch_sub(&c->chunks, 1, __ATOMIC_RELAXED);
        /* As in o2n_commit_drop: marked again meanwhile means mapped. */
        repair_remark(c, idx);
    } else {
        mark_hole(c, idx);
        if (ops->unmap(addr, size)) {
            return ops->protect(addr, size, true) ? O2N_RECLAIM_RESTORE_FAILED : O2N_RECLAIM_FAILED;
        }
        mark_hole(c, idx);
    }
    __atomic_fetch_add(&c->reclaimed, size / O2N_COMMIT_PAGE, __ATOMIC_RELAXED);
    return O2N_RECLAIM_DONE;
}

O2nReclaimResult o2n_commit_reclaim(O2nCommit *c, uint64_t addr, uint64_t size,
                                    const O2nReclaimOps *ops)
{
    drop_begin(c);
    O2nReclaimResult r = reclaim(c, addr, size, ops);
    drop_end(c);
    return r;
}

uint64_t o2n_commit_mapped_bytes(const O2nCommit *c, uint64_t addr, uint64_t size)
{
    uint64_t limit = __atomic_load_n(&c->limit, __ATOMIC_ACQUIRE);
    if (!size || !limit) {
        return 0;
    }
    uint64_t end = addr + size;
    if (end < addr) {
        end = UINT64_MAX;
    }
    uint64_t lo = addr > c->base ? addr : c->base;
    uint64_t hi = end < c->base + limit ? end : c->base + limit;
    if (lo >= hi) {
        return 0;
    }
    uint64_t first = (lo - c->base) >> c->shift;
    uint64_t last = (hi - 1 - c->base) >> c->shift;
    uint64_t n = 0;
    for (uint64_t k = first / 64; k <= last / 64; k++) {
        uint64_t w = __atomic_load_n(&c->bitmap[k], __ATOMIC_ACQUIRE);
        if (k == first / 64) {
            w &= ~0ull << (first % 64);
        }
        if (k == last / 64) {
            w &= ~0ull >> (63 - last % 64);
        }
        n += (uint64_t)__builtin_popcountll(w);
    }
    return n << c->shift;
}

int32_t o2n_commit_zero_pages(const O2nCommit *c, uint64_t addr, uint32_t page,
                              O2nAllZeroFn all_zero)
{
    uint64_t chunk = 1ULL << c->shift;
    addr &= ~(chunk - 1);
    if (!page || (page & (page - 1)) || page > chunk || page < 8 || !o2n_commit_mapped(c, addr)) {
        return -1;
    }
    int32_t zero = 0;
    for (uint64_t p = addr; p < addr + chunk; p += page) {
        int z = all_zero((const void *)(uintptr_t)p, page);
        if (z < 0) {
            return -1;
        }
        zero += z;
    }
    return zero;
}

uint64_t o2n_commit_zero_fill(const O2nCommit *c, uint64_t addr, uint64_t size,
                              O2nCommitFillFn fill, void *ctx)
{
    if (!size) {
        return 0;
    }
    uint64_t chunk = 1ULL << c->shift;
    uint64_t end = addr + size;
    uint64_t lo = (addr + chunk - 1) & ~(chunk - 1), hi = end & ~(chunk - 1);
    if (end < addr || lo < addr || hi <= lo || !o2n_commit_inside(c, lo) ||
        !o2n_commit_inside(c, hi - 1)) {
        fill(ctx, addr, size);
        return 0;
    }
    if (lo > addr) {
        fill(ctx, addr, lo - addr);
    }
    uint64_t run = 0, skipped = 0;
    bool in_run = false;
    for (uint64_t p = lo; p < hi; p += chunk) {
        const uint64_t idx = (p - c->base) >> c->shift;
        /* A block being mapped whole is there before its chunks are marked,
           and another thread may have written to them already. The block
           first: its map marks the chunks, then lets go of it. */
        if (o2n_commit_block_held(c, idx) || bit_set(c, idx)) {
            if (!in_run) {
                run = p;
                in_run = true;
            }
            continue;
        }
        if (in_run) {
            fill(ctx, run, p - run);
            in_run = false;
        }
        skipped++;
    }
    if (in_run) {
        fill(ctx, run, hi - run);
    }
    if (end > hi) {
        fill(ctx, hi, end - hi);
    }
    return skipped;
}

uint64_t o2n_commit_bytes(const O2nCommit *c)
{
    return __atomic_load_n(&c->chunks, __ATOMIC_RELAXED) << c->shift;
}

uint32_t o2n_commit_release(O2nCommit *c, O2nCommitMapFn unmap)
{
    uint32_t first_rc = 0;
    uint64_t chunks = c->cap >> c->shift;
    for (uint64_t idx = 0; idx < chunks; idx++) {
        if (!bit_set(c, idx)) {
            continue;
        }
        if (o2n_commit_zrec(c, idx)) {
            c->zdrop(idx);
        }
        uint32_t rc = unmap(c->base + (idx << c->shift), 1ULL << c->shift);
        if (rc && !first_rc) {
            first_rc = rc;
        }
    }
    size_t words = o2n_commit_bitmap_words(c->cap, c->shift);
    for (size_t k = 0; k < words; k++) {
        __atomic_store_n(&c->bitmap[k], 0, __ATOMIC_RELEASE);
        if (c->holes) {
            __atomic_store_n(&c->holes[k], 0, __ATOMIC_RELEASE);
        }
    }
    c->reclaimed = 0;
    c->chunks = c->faults = c->repeats = c->pre = 0;
    c->fail_rc = c->fail_count = 0;
    c->fail_addr = 0;
    c->pc_other = 0;
    c->repeat_far = 0;
    c->repeat_run = c->gave_up = c->restore_gave_up = 0;
    c->restore_fail_far = 0;
    clear_pcs(c);
    return first_rc;
}

/* Insertion into out (got of n used), kept sorted by count, largest first. */
static void top_insert(O2nCommitPc *out, uint32_t n, uint32_t *got, O2nCommitPc e)
{
    uint32_t pos = *got < n ? *got : n;
    while (pos > 0 && out[pos - 1].count < e.count) {
        if (pos < n) {
            out[pos] = out[pos - 1];
        }
        pos--;
    }
    if (pos < n) {
        out[pos] = e;
        if (*got < n) {
            (*got)++;
        }
    }
}

uint32_t o2n_commit_top_pcs(const O2nCommit *c, O2nCommitPc *out, uint32_t n, uint64_t *other)
{
    uint32_t got = 0;
    uint64_t rest = c->pc_other + c->retired_other;
    for (uint32_t k = 0; k < O2N_COMMIT_TOP_PCS; k++) {
        O2nCommitPc e = c->pcs[k];
        if (!e.count || !e.pc) {
            continue;
        }
        /* The same pair may also be retired (it came back after a quiet
           window): add its old count. */
        for (uint32_t r = 0; r < O2N_COMMIT_TOP_PCS; r++) {
            if (c->retired[r].count && c->retired[r].pc == e.pc && c->retired[r].lr == e.lr) {
                e.count += c->retired[r].count;
            }
        }
        top_insert(out, n, &got, e);
    }
    for (uint32_t r = 0; r < O2N_COMMIT_TOP_PCS; r++) {
        O2nCommitPc e = c->retired[r];
        if (!e.count) {
            continue;
        }
        bool live = false;
        for (uint32_t k = 0; k < O2N_COMMIT_TOP_PCS; k++) {
            live |= c->pcs[k].count && c->pcs[k].pc == e.pc && c->pcs[k].lr == e.lr;
        }
        if (!live) {
            top_insert(out, n, &got, e);
        }
    }
    if (other) {
        *other = rest;
    }
    return got;
}

/* Adds a pair's count to the retired list: to its entry, an empty one, or in
   place of the smallest if that is smaller (which then counts as other). */
static void retire(O2nCommit *c, O2nCommitPc e)
{
    uint32_t smallest = 0;
    for (uint32_t r = 0; r < O2N_COMMIT_TOP_PCS; r++) {
        O2nCommitPc *x = &c->retired[r];
        if (x->count && x->pc == e.pc && x->lr == e.lr) {
            x->count += e.count;
            return;
        }
        if (x->count < c->retired[smallest].count) {
            smallest = r;
        }
    }
    O2nCommitPc *x = &c->retired[smallest];
    if (x->count >= e.count) {
        c->retired_other += e.count;
        return;
    }
    c->retired_other += x->count;
    *x = (O2nCommitPc){e.pc, e.count, e.lr, 0};
}

uint32_t o2n_commit_window_pcs(O2nCommit *c, O2nCommitPc *out, uint32_t n, uint64_t *other)
{
    uint32_t got = 0;
    for (uint32_t k = 0; k < O2N_COMMIT_TOP_PCS; k++) {
        O2nCommitPc *p = &c->pcs[k];
        uint64_t pc = __atomic_load_n(&p->pc, __ATOMIC_RELAXED);
        uint64_t count = __atomic_load_n(&p->count, __ATOMIC_RELAXED);
        if (!count) {
            continue;
        }
        uint64_t delta = count > p->seen ? count - p->seen : 0;
        if (delta && pc) {
            top_insert(out, n, &got, (O2nCommitPc){pc, delta, p->lr, 0});
        }
        if (delta) {
            p->seen = count;
            continue;
        }
        /* Quiet in this window: retire it and free the slot. The pc goes
           first, so the exception entry sees an empty slot. */
        if (pc) {
            retire(c, (O2nCommitPc){pc, count, p->lr, 0});
        }
        __atomic_store_n(&p->pc, 0, __ATOMIC_RELAXED);
        p->lr = 0;
        p->seen = 0;
        __atomic_store_n(&p->count, 0, __ATOMIC_RELAXED);
    }
    uint64_t po = __atomic_load_n(&c->pc_other, __ATOMIC_RELAXED);
    if (other) {
        *other = po > c->other_seen ? po - c->other_seen : 0;
    }
    c->other_seen = po;
    return got;
}
