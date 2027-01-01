/* Memory given back from the game's GPU-only pools. See o2n/giveback.h.
   Portable; no libc. */

#include "o2n/giveback.h"

/* Single-word publication, including in the exception path. Switch addresses
   fit in 39 bits. Keep the start chunk, run length, kind and sequence stamp. */
#define EVENTS 512
static uint64_t history[EVENTS];
static uint32_t sequence;

uint32_t o2n_gb_event(uint64_t addr, uint64_t size, unsigned kind)
{
    uint32_t seq = __atomic_add_fetch(&sequence, 1, __ATOMIC_RELAXED);
    uint64_t word = ((addr >> 16) & 0xffffff) | (((size >> 16) & 0xffffff) << 24) |
                    ((uint64_t)kind << 48) | ((uint64_t)(seq / EVENTS) << 56);
    __atomic_store_n(&history[seq % EVENTS], word, __ATOMIC_RELEASE);
    return seq;
}

unsigned o2n_gb_history(uint64_t addr, uint8_t *events, unsigned cap)
{
    uint32_t seq = __atomic_load_n(&sequence, __ATOMIC_ACQUIRE);
    unsigned count = 0;
    for (unsigned i = 0; i < EVENTS && count < cap; i++, seq--) {
        uint64_t w = __atomic_load_n(&history[seq % EVENTS], __ATOMIC_ACQUIRE);
        if ((uint8_t)(seq / EVENTS) == (w >> 56) &&
            ((addr >> 16) & 0xffffff) - (w & 0xffffff) < ((w >> 24) & 0xffffff)) {
            events[count++] = (uint8_t)(w >> 48);
        }
    }
    return count;
}

/* The interval index is sparse. Move only the suffix affected by a map
   or unmap, without allocating memory or calling libc on a game thread. */
static bool page_bounds(uint64_t addr, uint64_t size, uint32_t *lo, uint32_t *hi)
{
    if (!size || size > UINT64_MAX - addr || ((addr | size) & (O2N_COMMIT_PAGE - 1)) ||
        (addr + size) / O2N_COMMIT_PAGE > UINT32_MAX) {
        return false;
    }
    *lo = addr / O2N_COMMIT_PAGE;
    *hi = (addr + size) / O2N_COMMIT_PAGE;
    return true;
}

static uint32_t first_overlap(const O2nPhysLife *life, uint32_t page)
{
    uint32_t lo = 0, hi = life->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (life->ranges[mid].end <= page) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

uint32_t o2n_phys_serial(const O2nPhysLife *life, uint64_t addr, uint64_t size)
{
    uint32_t lo, hi;
    if (!life || !page_bounds(addr, size, &lo, &hi)) {
        return 0;
    }
    uint32_t i = first_overlap(life, lo);
    if (i == life->count) {
        return 0;
    }
    const O2nPhysRange *r = &life->ranges[i];
    return r->first <= lo && hi <= r->end ? r->serial : 0;
}

uint32_t o2n_phys_latest(const O2nPhysLife *life, uint64_t addr, uint64_t size)
{
    uint32_t at, hi, latest = 0;
    if (!life || !page_bounds(addr, size, &at, &hi)) {
        return 0;
    }
    for (uint32_t i = first_overlap(life, at); i < life->count; i++) {
        const O2nPhysRange *r = &life->ranges[i];
        if (r->first > at) {
            return 0;
        }
        if (latest < r->serial) {
            latest = r->serial;
        }
        if (r->end >= hi) {
            return latest;
        }
        at = r->end;
    }
    return 0;
}

bool o2n_phys_covers(const O2nPhysLife *life, uint32_t epoch, uint64_t addr, uint64_t size)
{
    uint32_t latest = o2n_phys_latest(life, addr, size);
    return latest && latest <= epoch;
}

/* Keep a newer neighbour from raising a live pool's serial. Mark the
   first and last intersecting intervals before moving any entries. */
typedef struct {
    const O2nPhysLife *life;
    uint64_t split[O2N_PHYS_RANGES / 64];
} PhysCuts;

static void pool_cuts(void *ctx, uint64_t addr, uint64_t size)
{
    PhysCuts *cuts = ctx;
    uint32_t lo, hi;
    if (!page_bounds(addr, size, &lo, &hi)) {
        return;
    }
    uint32_t first = first_overlap(cuts->life, lo);
    uint32_t end = first_overlap(cuts->life, hi - 1);
    if (end < cuts->life->count && cuts->life->ranges[end].first < hi) {
        end++;
    }
    if (first < end) {
        cuts->split[first / 64] |= UINT64_C(1) << (first % 64);
        if (end < cuts->life->count) {
            cuts->split[end / 64] |= UINT64_C(1) << (end % 64);
        }
    }
}

static void open_ranges(O2nPhysLife *life, uint32_t at, uint32_t n)
{
    for (uint32_t i = life->count; i > at; i--) {
        life->ranges[i - 1 + n] = life->ranges[i - 1];
    }
    life->count += n;
    if (life->count > life->peak) {
        life->peak = life->count;
    }
}

void o2n_phys_mapped(O2nPhysLife *life, uint64_t addr, uint64_t size, uint64_t added)
{
    if (!life || !added) {
        return;
    }
    uint32_t lo, hi;
    if (!page_bounds(addr, size, &lo, &hi) || life->serial == UINT32_MAX) {
        life->missed++;
        return;
    }
    uint32_t first = first_overlap(life, lo), end = first, at = lo, gaps = 0, pages = 0;
    O2nPhysRange *r = life->ranges;
    while (end < life->count && r[end].first < hi) {
        if (at < r[end].first) {
            pages += r[end].first - at;
            gaps++;
        }
        at = r[end++].end;
    }
    if (at < hi) {
        pages += hi - at;
        gaps++;
    }
    if ((uint64_t)pages * O2N_COMMIT_PAGE != added) {
        life->missed++;
        return;
    }
    uint32_t serial = life->serial + 1;
    /* Tens of thousands of small adjacent maps are common. At saturation
       coarsen contiguous intervals within 4 MiB, never across holes. Give
       every merged span the newest serial of its constituents. Stamping
       it with the incoming map's epoch would invalidate unrelated live
       GPU pools. A replacement page still advances the span's maximum.
       Partial unmaps still split at the exact requested page boundaries. */
    if (gaps > O2N_PHYS_RANGES - life->count) {
        PhysCuts cuts = {.life = life};
        if (life->pools) {
            life->pools(pool_cuts, &cuts);
        }
        uint32_t out = 0;
        for (uint32_t i = 0; i < life->count; i++) {
            O2nPhysRange cur = r[i];
            if (out && !(cuts.split[i / 64] & (UINT64_C(1) << (i % 64))) &&
                r[out - 1].end == cur.first && cur.end - r[out - 1].first <= 1024) {
                O2nPhysRange *prev = &r[out - 1];
                prev->end = cur.end;
                prev->root = 0;
                if (prev->serial < cur.serial) {
                    prev->serial = cur.serial;
                }
                life->grouped++;
            } else {
                r[out++] = cur;
            }
        }
        if (out != life->count) {
            life->count = out;
        }
        if (gaps > O2N_PHYS_RANGES - out) {
            life->missed++;
            return;
        }
        first = first_overlap(life, lo);
        end = first;
        while (end < out && r[end].first < hi) {
            end++;
        }
    }
    life->pages += pages;
    open_ranges(life, end, gaps);
    uint32_t dst = end + gaps;
    at = hi;
    while (end > first) {
        O2nPhysRange old = r[--end];
        if (old.end < at) {
            r[--dst] = (O2nPhysRange){old.end, at, lo, serial};
        }
        r[--dst] = old;
        at = old.first;
    }
    if (lo < at) {
        r[--dst] = (O2nPhysRange){lo, at, lo, serial};
    }
    __atomic_store_n(&life->serial, serial, __ATOMIC_RELEASE);
}

void o2n_phys_unmapped(O2nPhysLife *life, uint64_t addr, uint64_t size)
{
    uint32_t lo, hi;
    if (!life || !page_bounds(addr, size, &lo, &hi)) {
        return;
    }
    uint32_t i = first_overlap(life, lo), dst = i;
    O2nPhysRange *r = life->ranges;
    while (i < life->count && r[i].first < hi) {
        O2nPhysRange old = r[i++];
        life->pages -= old.end - old.first;
        if (old.first < lo) {
            r[dst++] = (O2nPhysRange){old.first, lo, old.root, old.serial};
            life->pages += lo - old.first;
        }
        if (old.end > hi) {
            if (dst == i) {
                /* A middle cut needs a spare entry. Never leave the hole
                   covered, even when the right survivor cannot be indexed. */
                if (life->count == O2N_PHYS_RANGES) {
                    life->missed++;
                    return;
                }
                open_ranges(life, i, 1);
                i++;
            }
            r[dst++] = (O2nPhysRange){hi, old.end, old.root, old.serial};
            life->pages += old.end - hi;
            break;
        }
    }
    if (dst < i) {
        while (i < life->count) {
            r[dst++] = r[i++];
        }
        life->count = dst;
    }
}

size_t o2n_gb_words(uint64_t size)
{
    return (size_t)(((size >> O2N_GB_SHIFT) + 63) / 64);
}

bool o2n_gb_init(O2nGiveback *g, uint64_t base, uint64_t size, uint64_t *bits)
{
    if (!g || !bits || !size || ((base | size) & (O2N_GB_CHUNK - 1)) || base + size < base) {
        return false;
    }
    g->base = base;
    g->size = size;
    g->out = g->peak = g->given = g->taken = g->faults = g->reclaimed = 0;
    g->dropped = NULL;
    g->removed = NULL;
    g->life = NULL;
    g->materialize = NULL;
    g->drop_bytes = g->deferred = 0;
    g->fail_addr = 0;
    g->fail_rc = 0;
    g->fragments = 0;
    for (unsigned i = 0; i < O2N_GB_FRAGMENTS; i++) {
        __atomic_store_n(&g->fragment[i], 0, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&g->bits, bits, __ATOMIC_RELEASE);
    return true;
}

static bool bit(const O2nGiveback *g, uint64_t idx)
{
    return (__atomic_load_n(&g->bits[idx / 64], __ATOMIC_ACQUIRE) >> (idx % 64)) & 1;
}

static void add_out(O2nGiveback *g, uint64_t bytes)
{
    uint64_t now = __atomic_add_fetch(&g->out, bytes, __ATOMIC_RELAXED);
    uint64_t peak = __atomic_load_n(&g->peak, __ATOMIC_RELAXED);
    while (now > peak && !__atomic_compare_exchange_n(&g->peak, &peak, now, true,
                                                      __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
}

static void set_bits(O2nGiveback *g, uint64_t first, uint64_t n)
{
    uint64_t bytes = n << O2N_GB_SHIFT;
    add_out(g, bytes);
    __atomic_add_fetch(&g->given, bytes, __ATOMIC_RELAXED);
    for (uint64_t i = first; i < first + n; i++) {
        __atomic_fetch_or(&g->bits[i / 64], 1ull << (i % 64), __ATOMIC_ACQ_REL);
    }
}

static uint64_t subtract_out(O2nGiveback *g, uint64_t bytes)
{
    uint64_t cur = __atomic_load_n(&g->out, __ATOMIC_RELAXED);
    while (!__atomic_compare_exchange_n(&g->out, &cur, cur > bytes ? cur - bytes : 0, true,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
    return bytes;
}

/* Clears the set bits of [first, first + n); returns the bytes they cover. */
static uint64_t clear_bits(O2nGiveback *g, uint64_t first, uint64_t n)
{
    uint64_t was = 0;
    for (uint64_t i = first; i < first + n; i++) {
        uint64_t m = 1ull << (i % 64);
        was += (__atomic_fetch_and(&g->bits[i / 64], ~m, __ATOMIC_ACQ_REL) & m) != 0;
    }
    uint64_t bytes = was << O2N_GB_SHIFT;
    return subtract_out(g, bytes);
}

/* Sets or clears the dropped notes of [first, first + n). */
static void note_drops(O2nGiveback *g, uint64_t first, uint64_t n, bool on)
{
    if (!g->dropped) {
        return;
    }
    for (uint64_t i = first; i < first + n; i++) {
        uint64_t m = 1ull << (i % 64);
        if (on) {
            __atomic_fetch_or(&g->dropped[i / 64], m, __ATOMIC_ACQ_REL);
        } else {
            __atomic_fetch_and(&g->dropped[i / 64], ~m, __ATOMIC_ACQ_REL);
        }
    }
}

/* Chunk indexes [*first, *end) of the whole chunks inside [addr, addr + size)
   (inner) or of every chunk it touches (outer), within the covered range.
   False if none. */
static bool span(const O2nGiveback *g, uint64_t addr, uint64_t size, bool outer, uint64_t *first,
                 uint64_t *end)
{
    if (!g || !__atomic_load_n(&g->bits, __ATOMIC_ACQUIRE) || !size) {
        return false;
    }
    uint64_t hi = addr + size < addr ? UINT64_MAX : addr + size;
    uint64_t gend = g->base + g->size;
    uint64_t lo = addr > g->base ? addr : g->base;
    hi = hi < gend ? hi : gend;
    if (lo >= hi) {
        return false;
    }
    uint64_t a, b;
    if (outer) {
        a = (lo - g->base) >> O2N_GB_SHIFT;
        b = (hi - g->base + O2N_GB_CHUNK - 1) >> O2N_GB_SHIFT;
    } else {
        a = (lo - g->base + O2N_GB_CHUNK - 1) >> O2N_GB_SHIFT;
        b = (hi - g->base) >> O2N_GB_SHIFT;
    }
    if (a >= b) {
        return false;
    }
    *first = a;
    *end = b;
    return true;
}

#define CHUNK_MASK (O2N_GB_CHUNK - 1)

static unsigned fragment_slot(uint64_t addr)
{
    return (addr >> O2N_GB_SHIFT) % O2N_GB_FRAGMENTS;
}

static uint32_t page_mask(const O2nGiveback *g, uint64_t addr)
{
    if (!__atomic_load_n(&g->fragments, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    uint64_t w = __atomic_load_n(&g->fragment[fragment_slot(addr)], __ATOMIC_ACQUIRE);
    return ((w ^ addr) & ~CHUNK_MASK) ? 0 : (uint16_t)w;
}

static bool occupied(const O2nGiveback *g, uint64_t i)
{
    return bit(g, i) || page_mask(g, g->base + (i << O2N_GB_SHIFT));
}

/* Count only the intersection, including non-page-aligned queries. */
static uint64_t fragment_bytes(const O2nGiveback *g, uint64_t addr, uint64_t end)
{
    if (!__atomic_load_n(&g->fragments, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    uint64_t bytes = 0;
    for (unsigned i = 0; i < O2N_GB_FRAGMENTS; i++) {
        uint64_t w = __atomic_load_n(&g->fragment[i], __ATOMIC_ACQUIRE);
        uint64_t base = w & ~CHUNK_MASK;
        if (!w || base >= end || base + O2N_GB_CHUNK <= addr) {
            continue;
        }
        for (uint32_t m = (uint16_t)w; m; m &= m - 1) {
            uint64_t a = base + (uint64_t)__builtin_ctz(m) * O2N_COMMIT_PAGE;
            uint64_t b = a + O2N_COMMIT_PAGE;
            if (a < end && b > addr) {
                bytes += (b < end ? b : end) - (a > addr ? a : addr);
            }
        }
    }
    return bytes;
}

bool o2n_gb_is_out(const O2nGiveback *g, uint64_t addr)
{
    return o2n_gb_full_out(g, addr) ||
           (g && (page_mask(g, addr) & (1u << ((addr & CHUNK_MASK) / O2N_COMMIT_PAGE))));
}

bool o2n_gb_full_out(const O2nGiveback *g, uint64_t addr)
{
    uint64_t a, b;
    return span(g, addr, 1, true, &a, &b) && bit(g, a);
}

uint64_t o2n_gb_out(const O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b, n = 0;
    if (!span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        n += bit(g, i);
    }
    return (n << O2N_GB_SHIFT) + fragment_bytes(g, g->base + (a << O2N_GB_SHIFT),
                                                g->base + (b << O2N_GB_SHIFT));
}

uint64_t o2n_gb_coverage(const O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b, bytes = 0;
    if (!span(g, addr, size, true, &a, &b) || addr + size < addr) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        if (bit(g, i)) {
            uint64_t lo = g->base + (i << O2N_GB_SHIFT), hi = lo + O2N_GB_CHUNK;
            bytes += (hi < addr + size ? hi : addr + size) - (lo > addr ? lo : addr);
        }
    }
    return bytes + fragment_bytes(g, addr, addr + size);
}

bool o2n_gb_resident_pages(uint64_t addr, uint64_t size, O2nGbQueryFn query, uint64_t *pages)
{
    uint64_t count = 0, limit = addr + size;
    if (!size || limit < addr || ((addr | size) & 4095)) {
        return false;
    }
    while (addr < limit) {
        uint64_t end;
        bool resident;
        if (query(addr, &end, &resident) || end <= addr || (end & 4095)) {
            return false;
        }
        if (end > limit) {
            end = limit;
        }
        if (resident) {
            count += (end - addr) >> 12;
        }
        addr = end;
    }
    *pages = count;
    return true;
}

bool o2n_gb_query(const O2nGiveback *g, uint64_t addr, uint64_t *lo, uint64_t *hi)
{
    uint64_t a, b;
    if (!span(g, *lo, *hi - *lo, true, &a, &b)) {
        return false;
    }
    bool out = o2n_gb_full_out(g, addr);
    uint64_t idx = addr < g->base ? a : (addr - g->base) >> O2N_GB_SHIFT;
    uint64_t left = idx < b ? idx : b, right = idx < b ? idx + 1 : b;
    if (addr < g->base) {
        right = a;
    }
    /* Skip whole words of identical bits when finding the next transition. */
    uint64_t invert = out ? UINT64_MAX : 0;
    while (left > a) {
        uint64_t prev = left - 1;
        uint64_t diff = (__atomic_load_n(&g->bits[prev / 64], __ATOMIC_ACQUIRE) ^ invert) &
                        (UINT64_MAX >> (63 - prev % 64));
        if (diff) {
            left = (prev / 64) * 64 + 64 - (uint64_t)__builtin_clzll(diff);
            break;
        }
        left = prev & ~63ull;
    }
    while (right < b) {
        uint64_t diff = (__atomic_load_n(&g->bits[right / 64], __ATOMIC_ACQUIRE) ^ invert) &
                        (UINT64_MAX << (right % 64));
        if (diff) {
            right = (right / 64) * 64 + (uint64_t)__builtin_ctzll(diff);
            break;
        }
        right = (right | 63ull) + 1;
    }
    if (out || left > a) {
        uint64_t start = g->base + (left << O2N_GB_SHIFT);
        *lo = start > *lo ? start : *lo;
    }
    if (out || right < b) {
        uint64_t end = g->base + ((right < b ? right : b) << O2N_GB_SHIFT);
        *hi = end < *hi ? end : *hi;
    }
    /* The full-bit scan sees sparse chunks as free. Split that free
       block at page transitions without ever reporting a hole as heap. */
    if (!out && __atomic_load_n(&g->fragments, __ATOMIC_ACQUIRE)) {
        for (unsigned i = 0; i < O2N_GB_FRAGMENTS; i++) {
            uint64_t w = __atomic_load_n(&g->fragment[i], __ATOMIC_ACQUIRE);
            uint64_t base = w & ~CHUNK_MASK;
            if (!w || base >= *hi || base + O2N_GB_CHUNK <= *lo) {
                continue;
            }
            for (uint32_t m = (uint16_t)w; m;) {
                uint64_t start = base + (uint64_t)__builtin_ctz(m) * O2N_COMMIT_PAGE;
                uint64_t stop = start;
                do {
                    m &= m - 1;
                    stop += O2N_COMMIT_PAGE;
                } while (stop < base + O2N_GB_CHUNK &&
                         (m & (1u << ((stop - base) / O2N_COMMIT_PAGE))));
                if (addr >= start && addr < stop) {
                    *lo = start > *lo ? start : *lo;
                    *hi = stop < *hi ? stop : *hi;
                    return true;
                }
                if (stop <= addr && stop > *lo) {
                    *lo = stop;
                }
                if (start > addr && start < *hi) {
                    *hi = start;
                }
            }
        }
    }
    return out;
}

bool o2n_gb_lazy_plan(const O2nGiveback *g, uint64_t addr, uint64_t size, uint64_t free,
                       O2nGbLazyMap *plan)
{
    const uint64_t mask = O2N_GB_CHUNK - 1;
    if (!__atomic_load_n(&g->own, __ATOMIC_ACQUIRE) || !g->bits ||
        size < O2N_GB_CHUNK || addr < g->base || addr - g->base >= g->size ||
        size > g->size - (addr - g->base) || ((addr | size) & (O2N_COMMIT_PAGE - 1))) {
        return false;
    }
    uint64_t end = addr + size;
    uint64_t lo = addr + ((0 - addr) & mask), hi = end & ~mask;
    if (lo >= hi || fragment_bytes(g, addr, end) ||
        (size < O2N_GB_LAZY_MIN && o2n_gb_phys_fits(free, size))) {
        return false;
    }
    uint64_t head = lo == addr || o2n_gb_is_out(g, addr) ? 0 : lo - addr;
    uint64_t tail = hi == end || o2n_gb_is_out(g, hi) ? 0 : end - hi;
    if (!o2n_gb_phys_fits(free, head + tail)) {
        return false;
    }
    *plan = (O2nGbLazyMap){lo, hi, head, tail};
    return true;
}

uint64_t o2n_gb_defer(O2nGiveback *g, const O2nGbLazyMap *plan)
{
    uint64_t a = (plan->lo - g->base) >> O2N_GB_SHIFT;
    uint64_t b = (plan->hi - g->base) >> O2N_GB_SHIFT;
    uint64_t size = plan->hi - plan->lo;
    uint64_t bytes = size - o2n_gb_out(g, plan->lo, size);
    add_out(g, bytes);
    o2n_gb_event(plan->lo, size, O2N_GB_DEFER);
    while (a < b) {
        uint64_t next = (a | 63ull) + 1;
        uint64_t mask = (UINT64_MAX << (a % 64)) &
                        (next > b ? UINT64_MAX >> (next - b) : UINT64_MAX);
        __atomic_fetch_or(&g->bits[a / 64], mask, __ATOMIC_ACQ_REL);
        a = next;
    }
    __atomic_add_fetch(&g->deferred, bytes, __ATOMIC_RELAXED);
    return bytes;
}

/* Fresh maps only. Preflight both edge slots before publishing either
   mask. The aligned interior still uses the ordinary fault bitmap. */
bool o2n_gb_defer_fresh(O2nGiveback *g, uint64_t addr, uint64_t size, uint64_t free)
{
    if (!g || !g->bits || !__atomic_load_n(&g->own, __ATOMIC_ACQUIRE) ||
        !size || ((addr | size) & (O2N_COMMIT_PAGE - 1)) || addr < g->base ||
        addr - g->base >= g->size || size > g->size - (addr - g->base)) {
        return false;
    }
    uint64_t end = addr + size, lo = (addr + CHUNK_MASK) & ~CHUNK_MASK;
    uint64_t hi = end & ~CHUNK_MASK;
    uint64_t edges = size - (hi > lo ? hi - lo : 0);
    if (o2n_gb_phys_fits(free, edges) || o2n_gb_coverage(g, addr, size)) {
        return false;
    }
    uint64_t start[2] = {addr, hi}, stop[2] = {lo < end ? lo : end, end};
    if (hi < lo) {
        stop[1] = hi; /* contained in the first fragment */
    }
    if (start[0] < stop[0] && start[1] < stop[1] &&
        fragment_slot(addr) == fragment_slot(hi)) {
        return false;
    }
    for (unsigned i = 0; i < 2; i++) {
        if (start[i] < stop[i]) {
            uint64_t w = __atomic_load_n(&g->fragment[fragment_slot(start[i])], __ATOMIC_ACQUIRE);
            if (w && ((w ^ start[i]) & ~CHUNK_MASK)) {
                return false;
            }
        }
    }
    for (unsigned i = 0; i < 2; i++) {
        if (start[i] >= stop[i]) {
            continue;
        }
        uint64_t base = start[i] & ~CHUNK_MASK;
        uint32_t mask = (1u << ((stop[i] - base) / O2N_COMMIT_PAGE)) -
                        (1u << ((start[i] - base) / O2N_COMMIT_PAGE));
        uint64_t bytes = stop[i] - start[i];
        add_out(g, bytes);
        __atomic_add_fetch(&g->deferred, bytes, __ATOMIC_RELAXED);
        if (!__atomic_fetch_or(&g->fragment[fragment_slot(base)], base | mask, __ATOMIC_RELEASE)) {
            __atomic_add_fetch(&g->fragments, 1, __ATOMIC_RELEASE);
        }
    }
    if (lo < hi) {
        o2n_gb_defer(g, &(O2nGbLazyMap){lo, hi, 0, 0});
    }
    return true;
}

uint32_t o2n_gb_apply_lazy(O2nGiveback *g, const O2nGbLazyMap *plan, const O2nGbOps *ops,
                           uint64_t *deferred, uint32_t *undo_rc)
{
    uint64_t head = plan->lo - plan->head;
    uint32_t rc = plan->head ? ops->map(head, plan->head) : 0;
    if (rc) {
        return rc;
    }
    if (plan->tail && (rc = ops->map(plan->hi, plan->tail))) {
        if (plan->head) {
            *undo_rc = ops->unmap(head, plan->head);
        }
        return rc;
    }
    *deferred = o2n_gb_defer(g, plan);
    return 0;
}

uint64_t o2n_gb_give(O2nGiveback *g, uint64_t addr, uint64_t size, const O2nGbOps *ops)
{
    uint64_t a, b, given = 0;
    if (!ops || !span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    uint64_t run = 0, n = 0;
    for (uint64_t i = a; i <= b; i++) {
        bool take = false;
        if (i < b && !occupied(g, i)) {
            const void *p = (const void *)(uintptr_t)(g->base + (i << O2N_GB_SHIFT));
            take = ops->all_zero(p, (size_t)O2N_GB_CHUNK) == 1;
        }
        if (take) {
            if (!n) {
                run = i;
            }
            n++;
            continue;
        }
        if (n) {
            uint64_t at = g->base + (run << O2N_GB_SHIFT);
            if (ops->unmap(at, n << O2N_GB_SHIFT) == 0) {
                set_bits(g, run, n);
                note_drops(g, run, n, false);
                o2n_gb_event(at, n << O2N_GB_SHIFT, O2N_GB_GIVE);
                given += n << O2N_GB_SHIFT;
            }
            n = 0;
        }
    }
    return given;
}

uint64_t o2n_gb_drop(O2nGiveback *g, uint64_t addr, uint64_t size, const O2nGbOps *ops)
{
    uint64_t a, b, dropped = 0;
    if (!ops || !span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    uint64_t run = 0, n = 0;
    for (uint64_t i = a; i <= b; i++) {
        if (i < b && !occupied(g, i)) {
            if (!n) {
                run = i;
            }
            n++;
            continue;
        }
        if (n) {
            uint64_t bytes = n << O2N_GB_SHIFT;
            set_bits(g, run, n);
            if (ops->unmap(g->base + (run << O2N_GB_SHIFT), bytes) == 0) {
                note_drops(g, run, n, true);
                o2n_gb_event(g->base + (run << O2N_GB_SHIFT), bytes, O2N_GB_DROP);
                dropped += bytes;
            } else {
                clear_bits(g, run, n);
                __atomic_sub_fetch(&g->given, bytes, __ATOMIC_RELAXED);
            }
            n = 0;
        }
    }
    __atomic_add_fetch(&g->drop_bytes, dropped, __ATOMIC_RELAXED);
    return dropped;
}

uint64_t o2n_gb_drop_check(const O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b, n = 0;
    if (!g || !g->dropped || !span(g, addr, size, true, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        n += bit(g, i) && ((__atomic_load_n(&g->dropped[i / 64], __ATOMIC_ACQUIRE) >> (i % 64)) & 1);
    }
    return n << O2N_GB_SHIFT;
}

/* Physical owner held. Never expand a sparse edge into its neighbors.
   A failed map leaves that page and all remaining pages deferred. */
static uint32_t fragments_apply(O2nGiveback *g, uint64_t addr, uint64_t end,
                                const O2nGbOps *ops, uint64_t *removed)
{
    if (!__atomic_load_n(&g->fragments, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    for (unsigned i = 0; i < O2N_GB_FRAGMENTS; i++) {
        uint64_t w = __atomic_load_n(&g->fragment[i], __ATOMIC_ACQUIRE);
        uint64_t base = w & ~CHUNK_MASK;
        if (!w || base >= end || base + O2N_GB_CHUNK <= addr) {
            continue;
        }
        for (uint32_t m = (uint16_t)w; m; m &= m - 1) {
            unsigned page = __builtin_ctz(m);
            uint64_t a = base + page * O2N_COMMIT_PAGE;
            if (a < addr || a + O2N_COMMIT_PAGE > end) {
                continue;
            }
            if (ops) {
                uint32_t rc = ops->map(a, O2N_COMMIT_PAGE);
                if (rc) {
                    return rc;
                }
                __atomic_add_fetch(&g->taken, O2N_COMMIT_PAGE, __ATOMIC_RELAXED);
            } else {
                *removed += O2N_COMMIT_PAGE;
            }
            w &= ~(1ull << page);
            __atomic_store_n(&g->fragment[i], (uint16_t)w ? w : 0, __ATOMIC_RELEASE);
            if (!(uint16_t)w) {
                __atomic_sub_fetch(&g->fragments, 1, __ATOMIC_RELEASE);
            }
            subtract_out(g, O2N_COMMIT_PAGE);
        }
    }
    return 0;
}

uint32_t o2n_gb_fragment_fault(O2nGiveback *g, uint64_t far, const O2nGbOps *ops)
{
    uint64_t a = far & ~(O2N_COMMIT_PAGE - 1ull);
    if (!ops || !(page_mask(g, a) & (1u << ((a & CHUNK_MASK) / O2N_COMMIT_PAGE)))) {
        return UINT32_MAX;
    }
    uint32_t rc = fragments_apply(g, a, a + O2N_COMMIT_PAGE, ops, NULL);
    if (!rc) {
        __atomic_add_fetch(&g->faults, 1, __ATOMIC_RELAXED);
    }
    return rc;
}

uint32_t o2n_gb_back(O2nGiveback *g, uint64_t addr, uint64_t size, const O2nGbOps *ops)
{
    uint64_t a, b;
    if (!ops || !span(g, addr, size, true, &a, &b)) {
        return 0;
    }
    /* Includes the two surviving edges of a partial physical unmap.
       Never issue a zero-fill map over a compressed payload. */
    if (g->materialize) {
        uint32_t rc = g->materialize(addr, size);
        /* Preserve the restore's retry reason all the way to the gate. */
        if (rc) {
            return rc;
        }
    }
    uint64_t run = 0, n = 0;
    for (uint64_t i = a; i <= b; i++) {
        if (i < b && bit(g, i)) {
            if (!n) {
                run = i;
            }
            n++;
            continue;
        }
        if (n) {
            uint32_t rc = ops->map(g->base + (run << O2N_GB_SHIFT), n << O2N_GB_SHIFT);
            if (rc) {
                return rc;
            }
            o2n_gb_event(g->base + (run << O2N_GB_SHIFT), n << O2N_GB_SHIFT, O2N_GB_REMAP);
            __atomic_add_fetch(&g->taken, clear_bits(g, run, n), __ATOMIC_RELAXED);
            n = 0;
        }
    }
    return fragments_apply(g, g->base + (a << O2N_GB_SHIFT),
                           g->base + (b << O2N_GB_SHIFT), ops, NULL);
}

O2nReclaimResult o2n_gb_reclaim(O2nGiveback *g, uint64_t addr, uint64_t size,
                                const O2nReclaimOps *ops)
{
    uint64_t a, b;
    if (!ops || !size || ((addr | size) & (O2N_GB_CHUNK - 1)) || addr + size < addr ||
        !span(g, addr, size, false, &a, &b) || ((b - a) << O2N_GB_SHIFT) != size) {
        return O2N_RECLAIM_BUSY;
    }
    for (uint64_t i = a; i < b; i++) {
        if (occupied(g, i)) {
            return O2N_RECLAIM_BUSY;
        }
    }
    if (!ops->plain(addr, size) || ops->protect(addr, size, false)) {
        return O2N_RECLAIM_BUSY;
    }
    if (ops->all_zero((const void *)(uintptr_t)addr, (size_t)size) != 1) {
        return ops->protect(addr, size, true) ? O2N_RECLAIM_RESTORE_FAILED : O2N_RECLAIM_NOT_ZERO;
    }
    O2nReclaimResult result = o2n_gb_publish(g, addr, size, ops);
    if (result == O2N_RECLAIM_DONE) {
        o2n_gb_event(addr, size, O2N_GB_ZERO);
    }
    return result;
}

/* Caller owns the paused, read-only span and has secured its contents. */
O2nReclaimResult o2n_gb_publish(O2nGiveback *g, uint64_t addr, uint64_t size,
                                const O2nReclaimOps *ops)
{
    uint64_t a = (addr - g->base) >> O2N_GB_SHIFT;
    uint64_t b = a + (size >> O2N_GB_SHIFT);
    set_bits(g, a, b - a);
    if (ops->unmap(addr, size)) {
        clear_bits(g, a, b - a);
        __atomic_sub_fetch(&g->given, size, __ATOMIC_RELAXED);
        return ops->protect(addr, size, true) ? O2N_RECLAIM_RESTORE_FAILED : O2N_RECLAIM_FAILED;
    }
    note_drops(g, a, b - a, false);
    __atomic_add_fetch(&g->reclaimed, size, __ATOMIC_RELAXED);
    return O2N_RECLAIM_DONE;
}

uint64_t o2n_gb_forget(O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b, removed = 0;
    if (g && size && addr + size > addr) {
        fragments_apply(g, addr, addr + size, NULL, &removed);
    }
    if (!span(g, addr, size, false, &a, &b)) {
        return removed;
    }
    note_drops(g, a, b - a, false);
    return removed + clear_bits(g, a, b - a);
}

/* The physical owner serializes the bitmap-to-mask handoff. Restore any
   compressed payload first. A remaining full bit represents zero pages.
   Preserve the byte counter until fragments_apply retires the requested pages. */
static uint32_t split_zero_edge(O2nGiveback *g, uint64_t addr, const O2nGbOps *ops)
{
    if (!g || page_mask(g, addr)) {
        return 0;
    }
    if (!o2n_gb_full_out(g, addr) || !__atomic_load_n(&g->own, __ATOMIC_ACQUIRE)) {
        return o2n_gb_back(g, addr, 1, ops);
    }
    uint64_t base = addr & ~CHUNK_MASK;
    unsigned slot = fragment_slot(base);
    if (__atomic_load_n(&g->fragment[slot], __ATOMIC_ACQUIRE)) {
        return o2n_gb_back(g, addr, 1, ops);
    }
    if (g->materialize) {
        uint32_t rc = g->materialize(addr, 1);
        if (rc || !o2n_gb_full_out(g, addr)) {
            return rc;
        }
    }
    uint64_t i = (base - g->base) >> O2N_GB_SHIFT;
    __atomic_store_n(&g->fragment[slot], base | UINT16_MAX, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g->fragments, 1, __ATOMIC_RELEASE);
    __atomic_fetch_and(&g->bits[i / 64], ~(1ull << (i % 64)), __ATOMIC_ACQ_REL);
    note_drops(g, i, 1, false);
    return 0;
}

O2nGbUnmapResult o2n_gb_phys_unmap(O2nGiveback *g, O2nGbKeep *keep, uint64_t addr, uint64_t size,
                                  const O2nGbOps *ops, O2nGbQueryFn query)
{
    const uint64_t end = addr + size, mask = O2N_GB_CHUNK - 1;
    O2nGbUnmapResult result = {0};
    /* Validate the entire range before releasing its aligned interior. Doing
       this first can provide room for compressed boundary restoration. */
    uint64_t inner_lo = (addr + mask) & ~mask, inner_hi = end & ~mask;
    if (size && end > addr && inner_lo >= addr && inner_lo < inner_hi &&
        ((addr | end) & mask)) {
        bool has_resident = false;
        for (uint64_t at = addr; at < end;) {
            uint64_t next;
            bool resident;
            result.rc = query(at, &next, &resident);
            if (result.rc) {
                return result;
            }
            if (next <= at || (next & (O2N_COMMIT_PAGE - 1))) {
                result.rc = UINT32_MAX;
                return result;
            }
            if (resident && at < inner_hi && next > inner_lo) {
                has_resident = true;
            }
            at = next < end ? next : end;
        }
        if (has_resident) {
            result = o2n_gb_phys_unmap(g, keep, inner_lo, inner_hi - inner_lo, ops, query);
            if (result.rc) {
                return result;
            }
        }
    }
    if ((addr & mask) && (!g || !page_mask(g, addr))) {
        result.rc = split_zero_edge(g, addr, ops);
    }
    if (!result.rc && (end & mask) && (!g || !page_mask(g, end - 1)) &&
        (!(addr & mask) || ((addr ^ end) & ~mask))) {
        result.rc = split_zero_edge(g, end - 1, ops);
    }
    if (result.rc) {
        return result;
    }

    uint64_t pos = addr, block_end;
    bool resident;
    result.rc = query(pos, &block_end, &resident);
    while (!result.rc) {
        uint64_t hi = block_end < end ? block_end : end;
        bool next_resident = false;
        /* Adjacent kernel blocks can differ in permissions or attributes
           while still forming one resident run. */
        while (hi < end) {
            result.rc = query(hi, &block_end, &next_resident);
            if (result.rc || next_resident != resident) {
                break;
            }
            hi = block_end < end ? block_end : end;
        }
        if (resident) {
            uint32_t rc = ops->unmap(pos, hi - pos);
            if (rc) {
                result.rc = rc;
                return result;
            }
            result.removed += hi - pos;
        }
        /* Include the already processed prefix of this chunk. A whole
           chunk can now be retired even if a hole split its backing. */
        uint64_t lo = pos & ~mask;
        lo = lo < addr ? addr : lo;
        result.removed += o2n_gb_forget(g, lo, hi - lo);
        o2n_gb_keep_forget(keep, g, lo, hi - lo);
        if (g) {
            /* Retire only the completed span. An interior can have already
               succeeded even when a later boundary restore fails. */
            o2n_phys_unmapped(g->life, pos, hi - pos);
        }
        if (g && g->removed) {
            g->removed(lo, hi - lo);
        }
        if (hi == end) {
            break;
        }
        pos = hi;
        resident = next_resident;
    }
    return result;
}

uint32_t o2n_gb_back_edges(O2nGiveback *g, uint64_t addr, uint64_t size, const O2nGbOps *ops)
{
    const uint64_t mask = O2N_GB_CHUNK - 1;
    uint64_t end = addr + size;
    if (!size || end < addr) {
        return 0;
    }
    uint32_t rc = (addr & mask) ? o2n_gb_back(g, addr, 1, ops) : 0;
    if (!rc && (end & mask)) {
        rc = o2n_gb_back(g, end - 1, 1, ops);
    }
    return rc;
}

/* One word into a lane: the rotate brings high bits down before the
   multiply spreads them up (a multiply alone never moves a difference
   down, so two flips of bit 63 would cancel). */
static inline uint64_t hash_round(uint64_t h, uint64_t w)
{
    h ^= w;
    return ((h << 29) | (h >> 35)) * 0x9E3779B97F4A7C15ull;
}

uint64_t o2n_gb_hash(const void *p, size_t n)
{
    const uint8_t *w = (const uint8_t *)p;
    const uint64_t k = 0x9E3779B97F4A7C15ull;
    uint64_t h0 = 0x243F6A8885A308D3ull, h1 = 0x13198A2E03707344ull, h2 = 0xA4093822299F31D0ull,
             h3 = 0x082EFA98EC4E6C89ull;
    size_t m = n / 8, i = 0;
    for (; i + 4 <= m; i += 4) {
        uint64_t words[4];
        __builtin_memcpy(words, w + i * 8, sizeof(words));
        h0 = hash_round(h0, words[0]);
        h1 = hash_round(h1, words[1]);
        h2 = hash_round(h2, words[2]);
        h3 = hash_round(h3, words[3]);
    }
    for (; i < m; i++) {
        uint64_t word;
        __builtin_memcpy(&word, w + i * 8, sizeof(word));
        h0 = hash_round(h0, word);
    }
    uint64_t h = h0 ^ ((h1 << 17) | (h1 >> 47)) ^ ((h2 << 31) | (h2 >> 33)) ^
                 ((h3 << 47) | (h3 >> 17)) ^ (uint64_t)n;
    return (h ^ (h >> 29)) * k;
}

/* Sets or clears the bits of map for the whole chunks of [addr, addr + size). */
static void map_bits(uint64_t *map, const O2nGiveback *g, uint64_t addr, uint64_t size, bool on)
{
    uint64_t a, b;
    if (!map || !span(g, addr, size, false, &a, &b)) {
        return;
    }
    for (uint64_t i = a; i < b; i++) {
        uint64_t m = 1ull << (i % 64);
        if (on) {
            __atomic_fetch_or(&map[i / 64], m, __ATOMIC_ACQ_REL);
        } else {
            __atomic_fetch_and(&map[i / 64], ~m, __ATOMIC_ACQ_REL);
        }
    }
}

static bool map_bit(const uint64_t *map, uint64_t i)
{
    return map && ((__atomic_load_n(&map[i / 64], __ATOMIC_ACQUIRE) >> (i % 64)) & 1);
}

static void keep_bits(O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size, bool on)
{
    map_bits(k->bits, g, addr, size, on);
}

uint64_t o2n_gb_keep_made_over(O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size,
                               uint64_t *lost)
{
    uint64_t a, b, kept = 0, gone = 0;
    if (lost) {
        *lost = 0;
    }
    if (!k || !span(g, addr, size, true, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        bool noted = map_bit(k->bits, i), was_lost = map_bit(k->lost, i);
        kept += noted;
        gone += was_lost && bit(g, i);
        if ((noted || was_lost) && k->reused && !map_bit(k->reused, i)) {
            __atomic_fetch_or(&k->reused[i / 64], 1ull << (i % 64), __ATOMIC_ACQ_REL);
        }
    }
    if (lost) {
        *lost = gone << O2N_GB_SHIFT;
    }
    return kept << O2N_GB_SHIFT;
}

bool o2n_gb_kept_reused(const O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b;
    if (!k || !k->reused || !span(g, addr, size, true, &a, &b)) {
        return false;
    }
    for (uint64_t i = a; i < b; i++) {
        if (map_bit(k->reused, i)) {
            return true;
        }
    }
    return false;
}

bool o2n_gb_is_lost(const O2nGbKeep *k, const O2nGiveback *g, uint64_t addr)
{
    uint64_t a, b;
    return k && k->lost && span(g, addr, 1, true, &a, &b) && map_bit(k->lost, a);
}

void o2n_gb_keep_forget(O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size)
{
    if (!k) {
        return;
    }
    uint64_t a, b;
    if (span(g, addr, size, true, &a, &b)) {
        map_bits(k->bits, g, g->base + (a << O2N_GB_SHIFT),
                 (b - a) << O2N_GB_SHIFT, false);
    }
    map_bits(k->reused, g, addr, size, false);
    map_bits(k->lost, g, addr, size, false);
}

bool o2n_gb_kept_valid(const O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size)
{
    return !k->bits || o2n_gb_kept_check(k, g, addr, size) == size;
}

uint64_t o2n_gb_kept_check(const O2nGbKeep *k, const O2nGiveback *g, uint64_t addr,
                           uint64_t size)
{
    uint64_t a, b, n = 0;
    if (!k || !k->bits || !span(g, addr, size, true, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        n += (__atomic_load_n(&k->bits[i / 64], __ATOMIC_ACQUIRE) >> (i % 64)) & 1;
    }
    return n << O2N_GB_SHIFT;
}

void o2n_gb_keep_remove(O2nGbKeep *k, const O2nGiveback *g, uint32_t i)
{
    if (!k || i >= k->n) {
        return;
    }
    keep_bits(k, g, k->e[i].addr, k->e[i].size, false);
    k->bytes -= k->e[i].size;
    for (uint32_t j = i + 1; j < k->n; j++) {
        k->e[j - 1] = k->e[j];
    }
    k->n--;
}

void o2n_gb_keep_consume(O2nGbKeep *k, const O2nGiveback *g, uint32_t i, uint64_t bytes)
{
    if (!k || i >= k->n || !bytes || (bytes & CHUNK_MASK) || bytes > k->e[i].size) {
        return;
    }
    O2nGbKept *e = &k->e[i];
    if (bytes == e->size) {
        o2n_gb_keep_remove(k, g, i);
        return;
    }
    keep_bits(k, g, e->addr, bytes, false);
    e->addr += bytes;
    e->size -= bytes;
    e->hash = 0; /* the original whole-run hash no longer applies */
    k->bytes -= bytes;
}

void o2n_gb_keep_retire(O2nGbKeep *k, const O2nGiveback *g, uint32_t i)
{
    map_bits(k->reused, g, k->e[i].addr, k->e[i].size, true);
    o2n_gb_keep_remove(k, g, i);
}

uint64_t o2n_gb_keep(O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size,
                     O2nGbHashFn hash)
{
    uint64_t a, b, kept = 0;
    if (!k || !g || (!hash && !g->life) || !span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    uint64_t lo = g->base + (a << O2N_GB_SHIFT), hi = g->base + (b << O2N_GB_SHIFT);
    for (uint32_t i = 0; i < k->n;) {
        const O2nGbKept *e = &k->e[i];
        if (e->addr < hi && lo < e->addr + e->size) {
            o2n_gb_keep_remove(k, g, i);
        } else {
            i++;
        }
    }
    const uint64_t most = O2N_GB_KEEP_RUN >> O2N_GB_SHIFT;
    for (uint64_t i = a; i < b;) {
        if (occupied(g, i) || map_bit(k->reused, i)) {
            i++;
            continue;
        }
        uint64_t at = g->base + (i << O2N_GB_SHIFT);
        uint32_t serial = o2n_phys_serial(g->life, at, O2N_GB_CHUNK);
        if (g->life && !serial) {
            i++;
            continue;
        }
        uint64_t j = i + 1;
        while (j < b && j - i < most && !occupied(g, j) && !map_bit(k->reused, j) &&
               (!g->life || serial == o2n_phys_serial(g->life, g->base + (j << O2N_GB_SHIFT),
                                                      O2N_GB_CHUNK))) {
            j++;
        }
        if (k->n == O2N_GB_KEEP_MAX) {
            k->pushed += k->e[0].size;
            o2n_gb_keep_remove(k, g, 0);
        }
        uint32_t bytes = (uint32_t)((j - i) << O2N_GB_SHIFT);
        k->e[k->n++] = (O2nGbKept){.addr = at, .size = bytes, .serial = serial,
                                  .hash = hash ? hash((const void *)(uintptr_t)at, bytes) : 0};
        keep_bits(k, g, at, bytes, true);
        k->bytes += bytes;
        kept += bytes;
        i = j;
    }
    return kept;
}

O2nGbKeptZero o2n_gb_reclaim_kept_zero(O2nGbKeep *k, O2nGiveback *g, const O2nGbKept *e,
                                       const O2nReclaimOps *ops)
{
    if (!k || !e || !e->size || e->size > O2N_GB_KEEP_RUN ||
        ((e->addr | e->size) & CHUNK_MASK) || e->size > UINT64_MAX - e->addr) {
        return (O2nGbKeptZero){0, O2N_RECLAIM_BUSY};
    }
    bool valid = o2n_gb_kept_current(g, e, e->addr, e->size) &&
                 o2n_gb_kept_valid(k, g, e->addr, e->size);
    O2nReclaimResult result = valid ? o2n_gb_reclaim(g, e->addr, e->size, ops)
                                    : O2N_RECLAIM_BUSY;
    if (result != O2N_RECLAIM_BUSY || e->size <= O2N_GB_CHUNK) {
        return (O2nGbKeptZero){result == O2N_RECLAIM_DONE ? e->size : 0, result};
    }

    uint64_t bytes = 0;
    for (uint64_t off = 0; off < e->size; off += O2N_GB_CHUNK) {
        uint64_t addr = e->addr + off;
        if (!o2n_gb_kept_current(g, e, addr, O2N_GB_CHUNK) ||
            !o2n_gb_kept_valid(k, g, addr, O2N_GB_CHUNK)) {
            continue;
        }
        O2nReclaimResult part = o2n_gb_reclaim(g, addr, O2N_GB_CHUNK, ops);
        if (part == O2N_RECLAIM_DONE) {
            bytes += O2N_GB_CHUNK;
            keep_bits(k, g, addr, O2N_GB_CHUNK, false);
        } else if (part == O2N_RECLAIM_RESTORE_FAILED) {
            return (O2nGbKeptZero){bytes, part};
        } else if (part == O2N_RECLAIM_FAILED ||
                   (part == O2N_RECLAIM_NOT_ZERO && result == O2N_RECLAIM_BUSY)) {
            result = part;
        }
    }
    return (O2nGbKeptZero){bytes, bytes == e->size ? O2N_RECLAIM_DONE : result};
}

O2nReclaimResult o2n_gb_reclaim_kept(O2nGbKeep *k, O2nGiveback *g, const O2nGbKept *e,
                                     const O2nReclaimOps *ops, O2nGbHashFn hash)
{
    uint64_t a, b;
    if (!ops || !hash || !e || !e->hash || !e->size || ((e->addr | e->size) & (O2N_GB_CHUNK - 1)) ||
        !o2n_gb_kept_current(g, e, e->addr, e->size) ||
        !span(g, e->addr, e->size, false, &a, &b) || ((b - a) << O2N_GB_SHIFT) != e->size) {
        return O2N_RECLAIM_BUSY;
    }
    for (uint64_t i = a; i < b; i++) {
        if (occupied(g, i)) {
            return O2N_RECLAIM_BUSY;
        }
    }
    if (!ops->plain(e->addr, e->size) || ops->protect(e->addr, e->size, false)) {
        return O2N_RECLAIM_BUSY;
    }
    if (hash((const void *)(uintptr_t)e->addr, (size_t)e->size) != e->hash) {
        return ops->protect(e->addr, e->size, true) ? O2N_RECLAIM_RESTORE_FAILED : O2N_RECLAIM_NOT_ZERO;
    }
    set_bits(g, a, b - a);
    if (ops->unmap(e->addr, e->size)) {
        clear_bits(g, a, b - a);
        __atomic_sub_fetch(&g->given, e->size, __ATOMIC_RELAXED);
        return ops->protect(e->addr, e->size, true) ? O2N_RECLAIM_RESTORE_FAILED : O2N_RECLAIM_FAILED;
    }
    if (k) {
        o2n_gb_event(e->addr, e->size, O2N_GB_GIVE);
        map_bits(k->lost, g, e->addr, e->size, true);
    }
    return O2N_RECLAIM_DONE;
}
