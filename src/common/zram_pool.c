/* One bit per 1 KiB payload slot. A block never crosses a slab boundary.
   Compression runs on the supervisor only. Restore also runs from the
   user exception entry, with no allocator, libc or thread-local state. */
#include "o2n/zram.h"
#include "o2n/codec.h"
#include "o2n/util.h"
#include <lz4.h>

#define OWN 1
#define PIN 2
#define COOL 4
#define TIER 24
#define REJECT 32
#define NEW_PAGE 64
#define FAST_REFAULT 128
#define CHUNK O2N_GB_CHUNK
#define SLABS O2N_ZRAM_SLABS

O2nZram g_o2n_zram;
static uint8_t scratch[O2N_ZRAM_LIMIT], check[CHUNK];
static LZ4_stream_t stream;

static O2nZramPage *page(O2nZram *z, uint64_t a)
{
    uint64_t i = (a - z->base) >> O2N_GB_SHIFT;
    return i < z->count ? z->pages + i : NULL;
}

static void unlink_page(O2nZramCard *c, uint32_t id);

static void mark(O2nZram *z, uint64_t a, uint64_t n, unsigned flag)
{
    if (!n || n > UINT64_MAX - a) {
        return;
    }
    uint16_t now = flag == OWN && z->seconds ? z->seconds() : 0;
    uint64_t end = a + n;
    a = a < z->base ? z->base : a;
    if (flag == OWN) {
        end &= ~(CHUNK - 1);
        if (a >= end) {
            return;
        }
        a += CHUNK - 1;
    }
    for (a &= ~(CHUNK - 1); a < end; a += CHUNK) {
        O2nZramPage *p = page(z, a);
        if (!p) {
            break;
        }
        if (flag == OWN && !(p->flags & OWN)) {
            p->flags &= ~(TIER | REJECT | COOL | FAST_REFAULT);
            if (!p->bytes && z->seconds) {
                p->flags |= NEW_PAGE;
                p->tag = now;
            }
        }
        /* A pending pin must not block the cold queue or be spilled
           while waiting for the memory needed to materialize it. */
        if (flag == PIN && !(p->flags & PIN) && z->card && p->bytes && p->slab < SLABS) {
            unlink_page(z->card, (uint32_t)(p - z->pages) + 1);
        }
        p->flags |= flag;
    }
}

/* The prescan runs concurrently. Invalidate only affected regions,
   including a same-address unmap/map between two samples. */
static void mapping_changed(O2nZram *z, uint64_t a, uint64_t n)
{
    if (!n || n > UINT64_MAX - a) {
        return;
    }
    uint64_t first = a >> O2N_ZERO_REGION_SHIFT;
    uint64_t last = (a + n - 1) >> O2N_ZERO_REGION_SHIFT;
    for (uint64_t i = first; i <= last && i - first < O2N_ZERO_REGIONS; i++) {
        __atomic_add_fetch(&z->generation[i % O2N_ZERO_REGIONS], 1, __ATOMIC_RELAXED);
    }
}

void o2n_zram_track(O2nZram *z, uint64_t a, uint64_t n)
{
    mark(z, a, n, OWN);
    mapping_changed(z, a, n);
}

void o2n_zram_pin(O2nZram *z, uint64_t a, uint64_t n)
{
    mark(z, a, n, PIN);
}

bool o2n_zram_pinned(O2nZram *z, uint64_t a)
{
    O2nZramPage *p = page(z, a);
    return p && (p->flags & PIN);
}

bool o2n_zram_out(O2nZram *z, uint64_t a)
{
    O2nZramPage *p = page(z, a);
    return p && p->bytes;
}

/* Applied by the background sampler before hashing. The boot probe and
   explicit save operation bypass age, never the restore cooldown. */
bool o2n_zram_mature(O2nZram *z, uint64_t a, uint16_t now, bool urgent)
{
    O2nZramPage *p = page(z, a);
    if (!p || p->bytes) {
        return false;
    }
    /* After the mandatory cooldown, give fast refaults an extra quiet
       interval in background scans only. Urgent reclaim can still use them. */
    if (p->flags & FAST_REFAULT) {
        int16_t elapsed = (int16_t)(uint16_t)(now - p->tag);
        unsigned density = o2n_heat_density(&z->heat_stats, (uint32_t)(p - z->pages), now);
        if (elapsed < (density >= 6 ? 120 : p->heat > 1 ? 90 : 60)) {
            z->age_skips += !urgent;
            return urgent;
        }
        p->flags &= ~FAST_REFAULT;
    }
    if (p->flags & NEW_PAGE) {
        if ((uint16_t)(now - p->tag) < 15) {
            z->age_skips += !urgent;
            return urgent;
        }
        p->flags &= ~NEW_PAGE;
    }
    return true;
}

static O2nRecordWatch *watch_bucket(const O2nZram *z, uint64_t a);

bool o2n_zram_eligible(O2nZram *z, uint64_t a, uint16_t now)
{
    O2nZramPage *p = page(z, a);
    if (z->disabled || !p || p->bytes || (p->flags & (OWN | PIN)) != OWN) {
        return false;
    }
    if (z->audit && z->audit->hold) {
        const O2nRecordWatch *bucket = watch_bucket(z, a);
        for (unsigned i = 0; i < O2N_WATCH_WAYS; i++) {
            if (bucket[i].addr && bucket[i].addr - a < CHUNK) {
                z->audit->held++;
                return false;
            }
        }
    }
    if ((p->flags & COOL) && (int16_t)(now - p->tag) < 0) {
        z->cooldown_hits += !!(p->flags & REJECT);
        return false;
    }
    p->flags &= ~(COOL | REJECT);
    return true;
}

static void cool(O2nZramPage *p, uint16_t now)
{
    p->flags |= COOL;
    p->tag = now + (30u << p->heat);
    if (p->heat < 4) {
        p->heat++;
    }
}

#define UNITS O2N_ZRAM_UNITS
_Static_assert(SLABS <= 1024 && UNITS == 256 && O2N_ZRAM_LIMIT < 64 * O2N_ZRAM_UNIT,
               "zram page and bitmap bounds");

static unsigned units(unsigned bytes)
{
    return (bytes + O2N_ZRAM_UNIT - 1) / O2N_ZRAM_UNIT;
}

/* At most 48 bits, possibly crossing a word boundary. */
static void mark_run(uint64_t *bits, unsigned off, unsigned n, bool take)
{
    while (n) {
        unsigned shift = off % 64;
        unsigned len = n < 64 - shift ? n : 64 - shift;
        uint64_t mask = ((1ull << len) - 1) << shift;
        if (take) {
            bits[off / 64] |= mask;
        } else {
            bits[off / 64] &= ~mask;
        }
        off += len;
        n -= len;
    }
}

static void update(O2nZram *z, unsigned i, unsigned off, unsigned n, bool take)
{
    mark_run(z->bitmap[i], off, n, take);
    z->used[i] = take ? z->used[i] + n : z->used[i] - n;
    if (z->scanning && z->source == i) {
        z->scanning = false;
    }
}

/* Skip occupied runs and short gaps, including gaps spanning two words. */
static unsigned find_run(const uint64_t *bits, unsigned need)
{
    unsigned start = 0;
    while (start + need <= UNITS) {
        unsigned shift = start % 64;
        uint64_t word = bits[start / 64] >> shift;
        if (shift + need > 64) {
            word |= bits[start / 64 + 1] << (64 - shift);
        }
        uint64_t overlap = word & ((1ull << need) - 1);
        if (!overlap) {
            return start;
        }
        start += 64 - __builtin_clzll(overlap);
    }
    return UNITS;
}

/* Prefer the fullest partial slab that can accept the entire run. */
static unsigned placement(O2nZram *z, unsigned n, unsigned exclude, unsigned *off,
                          O2nZramExpired expired, uint64_t deadline)
{
    unsigned best = SLABS, most = 0;
    for (unsigned i = 0; i < SLABS; i++) {
        if (expired && !(i % 64) && expired(deadline)) {
            return SLABS;
        }
        unsigned used = z->used[i];
        if (i == exclude || used <= most || used + n > UNITS || !z->mapped[i]) {
            continue;
        }
        unsigned pos = find_run(z->bitmap[i], n);
        if (pos < UNITS) {
            best = i;
            *off = pos;
            most = used;
            if (used + n == UNITS) {
                break;
            }
        }
    }
    return best;
}

static uint8_t *data(O2nZram *z, O2nZramPage *p)
{
    return (uint8_t *)(uintptr_t)(z->arena + p->slab * O2N_ZRAM_SLAB + p->offset * O2N_ZRAM_UNIT);
}

O2nZramStats o2n_zram_stats(const O2nZram *z)
{
    O2nZramStats s = {0};
    for (unsigned i = 0; i < SLABS; i++) {
        if (z->mapped[i]) {
            unsigned slots = z->used[i];
            s.used_slots += slots;
            s.sparse25 += slots && slots < UNITS / 4;
            s.sparse50 += slots && slots < UNITS / 2;
        }
    }
    s.allocated = s.used_slots * O2N_ZRAM_UNIT;
    s.align_waste = s.allocated - z->payload;
    s.holes = z->slabs - s.allocated;
    return s;
}

static void index_add(O2nZram *z, unsigned slab, uint32_t index)
{
    unsigned group = index / O2N_ZRAM_GROUP;
    z->groups[slab][group / 64] |= 1ull << (group % 64);
    if (index < z->first[slab]) {
        z->first[slab] = index;
    }
    if (index > z->last[slab]) {
        z->last[slab] = index;
    }
}

/* Partial releases may leave false positives, never missing owners. */
static void index_clear(O2nZram *z, unsigned slab)
{
    z->first[slab] = O2N_ZRAM_MAX;
    z->last[slab] = 0;
    for (unsigned i = 0; i < O2N_ZRAM_MAX / O2N_ZRAM_GROUP / 64; i++) {
        z->groups[slab][i] = 0;
    }
}

/* Reserve only mapped holes. The physical owner excludes every store, restore
   and removal. No page points at the new copies until the unmap succeeds. */
static bool evacuate(O2nZram *z, O2nZramExpired expired, uint64_t deadline)
{
    uint32_t dest[UNITS];
    unsigned count = 0, src = z->source;
    uint64_t coverage[UNITS / 64] = {0};
    if (!z->found || z->covered != z->used[src] || z->covered >= UNITS) {
        return false;
    }
    for (; count < z->found; count++) {
        O2nZramPage *p = z->pages + z->owners[count];
        unsigned n = units(p->bytes), off = 0;
        if (!n || p->bytes > O2N_ZRAM_LIMIT || p->slab != src || p->offset + n > UNITS) {
            goto rollback;
        }
        mark_run(coverage, p->offset, n, true);
        unsigned i = placement(z, n, src, &off, expired, deadline);
        if (i == SLABS) {
            goto rollback;
        }
        update(z, i, off, n, true);
        dest[count] = i * UNITS + off;
    }
    if (o2n_memcmp(coverage, z->bitmap[src], sizeof(coverage))) {
        goto rollback;
    }
    for (unsigned i = 0; i < count; i++) {
        O2nZramPage *p = z->pages + z->owners[i];
        uint8_t *dst = (uint8_t *)(uintptr_t)(z->arena + dest[i] * O2N_ZRAM_UNIT);
        for (unsigned off = 0; off < p->bytes; off += 4096) {
            if (expired(deadline)) {
                goto rollback;
            }
            unsigned n = p->bytes - off;
            n = n > 4096 ? 4096 : n;
            o2n_memcpy(dst + off, data(z, p) + off, n);
            if (o2n_memcmp(dst + off, data(z, p) + off, n)) {
                z->failures++;
                goto rollback;
            }
        }
    }
    if (expired(deadline)) {
        goto rollback;
    }
    bool keep = z->spares < O2N_ZRAM_SPARES;
    if (!keep && z->unmap(z->arena + src * O2N_ZRAM_SLAB, O2N_ZRAM_SLAB)) {
        z->slab_errors++;
        z->failures++;
        goto rollback;
    }
    for (unsigned i = 0; i < count; i++) {
        O2nZramPage *p = z->pages + z->owners[i];
        p->slab = dest[i] / UNITS;
        p->offset = dest[i] % UNITS;
        index_add(z, p->slab, z->owners[i]);
    }
    for (unsigned i = 0; i < UNITS / 64; i++) {
        z->bitmap[src][i] = 0;
    }
    index_clear(z, src);
    z->used[src] = 0;
    z->moved_chunks += count;
    if (keep) {
        z->spares++;
        return true;
    }
    z->mapped[src] = 0;
    z->slabs -= O2N_ZRAM_SLAB;
    z->compacted_slabs++;
    z->compacted_bytes += O2N_ZRAM_SLAB;
    return true;

rollback:
    while (count) {
        count--;
        unsigned slot = dest[count];
        update(z, slot / UNITS, slot % UNITS, units(z->pages[z->owners[count]].bytes), false);
    }
    return false;
}

uint64_t o2n_zram_compact(O2nZram *z, unsigned limit, O2nZramExpired expired, uint64_t deadline)
{
    uint64_t before = z->slabs;
    if (!expired || !z->unmap || z->disabled || before < 2 * O2N_ZRAM_SLAB) {
        return 0;
    }
    uint16_t tried[O2N_ZRAM_ATTEMPTS];
    bool urgent = limit >= O2N_ZRAM_ATTEMPTS;
    if (urgent && z->scanning && z->used[z->source] >= UNITS / 2) {
        z->scanning = false;
    }
    for (unsigned attempt = 0; attempt < limit && attempt < O2N_ZRAM_ATTEMPTS &&
         !expired(deadline); attempt++) {
        if (!z->scanning) {
            unsigned best = UNITS;
            for (unsigned j = 0; j < SLABS; j++) {
                unsigned i = (z->next_source + j) % SLABS;
                unsigned n = z->used[i];
                if (n && n < best && z->mapped[i]) {
                    unsigned k = 0;
                    while (k < attempt && tried[k] != i) {
                        k++;
                    }
                    if (k < attempt) {
                        continue;
                    }
                    best = n;
                    z->source = i;
                    if (n == 1 || (!urgent && n < UNITS / 4)) {
                        break;
                    }
                }
            }
            if (best == UNITS) {
                break;
            }
            z->next_source = (z->source + 1) % SLABS;
            z->cursor = z->first[z->source];
            z->found = 0;
            z->covered = 0;
            z->scanning = true;
        }
        /* The alias can span a million pages. Resume only the search, never
           a reservation. Rebuild coverage from current metadata on commit. */
        tried[attempt] = z->source;
        while (z->cursor <= z->last[z->source] && z->cursor < z->count &&
               z->covered < z->used[z->source]) {
            if (!(z->cursor % 128) && expired(deadline)) {
                return before - z->slabs;
            }
            unsigned group = z->cursor / O2N_ZRAM_GROUP;
            uint64_t mask = z->groups[z->source][group / 64] >> (group % 64);
            if (!(mask & 1)) {
                unsigned skip = mask ? (unsigned)__builtin_ctzll(mask) : 64 - group % 64;
                z->cursor = (group + skip) * O2N_ZRAM_GROUP;
                continue;
            }
            uint32_t end = (z->cursor | 127u) + 1;
            if (end > z->last[z->source] + 1) {
                end = z->last[z->source] + 1;
            }
            if (end > z->count) {
                end = z->count;
            }
            while (z->cursor < end && z->covered < z->used[z->source]) {
                O2nZramPage *p = z->pages + z->cursor++;
                if (p->bytes && p->slab == z->source) {
                    if (p->bytes > O2N_ZRAM_LIMIT || z->found == UNITS) {
                        z->scanning = false;
                        return before - z->slabs;
                    }
                    z->owners[z->found++] = z->cursor - 1;
                    z->covered += units(p->bytes);
                }
            }
        }
        if (expired(deadline)) {
            break;
        }
        z->scanning = false;
        if (z->mapped[z->source]) {
            evacuate(z, expired, deadline);
        }
    }
    return before - z->slabs;
}

static bool grow(O2nZram *z, unsigned i)
{
    if (i == SLABS || z->map(z->arena + i * O2N_ZRAM_SLAB, O2N_ZRAM_SLAB)) {
        return false;
    }
    index_clear(z, i);
    z->mapped[i] = 1;
    z->slabs += O2N_ZRAM_SLAB;
    z->spares++;
    z->freed_chunks = 0;
    return true;
}

/* Ordinary spill keeps up to two existing spares for the next store.
   Faults can still release them immediately. */
static unsigned card_spare_floor(const O2nZram *z)
{
    return z->card && !z->card->disabled ? O2N_ZRAM_SPARES : 0;
}

/* Replenishment can build a larger 2 MiB buffer during bursts. */
static unsigned spare_target(const O2nZram *z)
{
    return card_spare_floor(z) ? 8u : O2N_ZRAM_SPARES;
}

static void replenish(O2nZram *z)
{
    if (!z->chunks || z->spares >= spare_target(z) || z->slabs == O2N_ZRAM_CAP) {
        return;
    }
    /* Five 64 KiB returns cover one slab with a chunk left over. Never
       charge a speculative mapping to a failed or rolled-back publish. */
    if (++z->freed_chunks > O2N_ZRAM_SLAB / CHUNK) {
        unsigned i = 0;
        while (i < SLABS && z->mapped[i]) {
            i++;
        }
        /* A denied refill spent nothing. Preserve the published returns
           for the next demand allocation, even if no more chunks fit. */
        if (!grow(z, i)) {
            z->freed_chunks = O2N_ZRAM_SLAB / CHUNK + 1;
        }
    }
}

_Static_assert(SLABS + (O2N_CARD_SLOTS + 255) / 256 <= 1024, "card slot encoding");

void o2n_zram_card_init(O2nZram *z, O2nZramCard *c, O2nCardLink *links, uint32_t mib)
{
    if (!mib || mib > 1024 || !links || z->chunks) {
        return;
    }
    c->links = links;
    c->capacity = (mib << 20) / O2N_ZRAM_LIMIT;
    for (unsigned i = 0; i < c->capacity; i++) {
        c->crc_or_next[i] = i + 1;
    }
    z->card = c;
}

static void enqueue(O2nZramCard *c, uint32_t id)
{
    if (c->last) {
        c->links[c->last - 1].next = id;
    } else {
        c->first = id;
    }
    c->links[id - 1] = (O2nCardLink){c->last, 0};
    c->last = id;
}

static void unlink_page(O2nZramCard *c, uint32_t id)
{
    O2nCardLink link = c->links[id - 1];
    if (link.prev) {
        c->links[link.prev - 1].next = link.next;
    } else {
        c->first = link.next;
    }
    if (link.next) {
        c->links[link.next - 1].prev = link.prev;
    } else {
        c->last = link.prev;
    }
}

static unsigned card_slot(const O2nZramPage *p)
{
    return (p->slab - SLABS) * 256u + p->offset;
}

static uint8_t *staged(O2nZramCard *c, uint32_t id)
{
    for (unsigned i = 0; i < O2N_CARD_STAGES; i++) {
        if (c->staged[i] == id) {
            return c->cache[i];
        }
    }
    return NULL;
}

bool o2n_zram_card_request(O2nZram *z, uint64_t addr)
{
    O2nZramCard *c = z->card;
    O2nZramPage *p = c ? page(z, addr) : NULL;
    if (!p || !p->bytes || p->slab < SLABS || card_slot(p) >= c->capacity) {
        return false;
    }
    uint32_t id = (uint32_t)(p - z->pages) + 1;
    if (staged(c, id)) {
        if (id == c->speculative) {
            c->hits++;
            c->speculative = 0;
        }
        return false;
    }
    /* Do not overwrite a different waiter's request. It retries in 5 ms. */
    uint32_t empty = 0;
    if (__atomic_compare_exchange_n(&c->request, &empty, id, false,
                                    __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
        /* The consumer also takes the physical owner before reading this stamp. */
        c->queued_at = c->read_clock ? c->read_clock() : 0;
    } else if (empty == id) {
        c->merged++;
    }
    return true;
}

static bool store(O2nZram *z, O2nZramPage *p, unsigned bytes)
{
    unsigned n = units(bytes), off = 0;
    unsigned i = placement(z, n, SLABS, &off, NULL, 0);
    if (i == SLABS) {
        for (i = 0; i < SLABS; i++) {
            if (!z->used[i] && (z->mapped[i] || !z->spares)) {
                break;
            }
        }
        if (i == SLABS || (!z->mapped[i] && !grow(z, i))) {
            return false;
        }
        z->spares--;
    }
    update(z, i, off, n, true);
    p->slab = i;
    p->offset = off;
    o2n_memcpy(data(z, p), scratch, bytes);
    p->bytes = bytes;
    index_add(z, i, (uint32_t)(p - z->pages));
    if (z->card) {
        enqueue(z->card, (uint32_t)(p - z->pages) + 1);
    }
    z->chunks++;
    z->payload += bytes;
    return true;
}

static void drop_empty(O2nZram *z, unsigned i)
{
    if (z->unmap(z->arena + i * O2N_ZRAM_SLAB, O2N_ZRAM_SLAB)) {
        z->slab_errors++;
        z->failures++; /* still mapped, reusable */
        return;
    }
    z->mapped[i] = 0;
    z->spares--;
    z->slabs -= O2N_ZRAM_SLAB;
}

static void trim_to(O2nZram *z, unsigned keep)
{
    for (unsigned i = 0; z->spares > keep && i < SLABS; i++) {
        if (z->mapped[i] && !z->used[i]) {
            drop_empty(z, i);
        }
    }
}

bool o2n_zram_trim_normal(O2nZram *z, uint64_t left)
{
    unsigned before = z->spares;
    if (!o2n_zram_can_trim(left, before)) {
        return false;
    }
    trim_to(z, before - 1);
    return z->spares < before;
}

void o2n_zram_trim(O2nZram *z)
{
    z->freed_chunks = 0;
    trim_to(z, z->payload && z->spares ? z->spares - 1 : 0);
}

static void release(O2nZram *z, O2nZramPage *p)
{
    O2nZramCard *c = z->card;
    if (c) {
        uint32_t id = (uint32_t)(p - z->pages) + 1;
        if (c->speculative == id) {
            c->speculative = 0;
        }
        if (c->read_id == id) {
            c->read_id = 0; /* Cancel even if a new mapping reuses the same id and slot. */
        }
        if (c->active == id) {
            c->active = 0;
        }
        if (p->slab >= SLABS) {
            unsigned slot = card_slot(p);
            if (slot < c->capacity) {
                c->crc_or_next[slot] = c->free_slot;
                c->free_slot = slot;
            }
            for (unsigned j = 0; j < O2N_CARD_STAGES; j++) {
                if (c->staged[j] == id) {
                    c->staged[j] = 0;
                }
            }
            __atomic_compare_exchange_n(&c->request, &id, 0, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
            __atomic_sub_fetch(&c->card_bytes, p->bytes, __ATOMIC_RELAXED);
            if (!--z->chunks) {
                o2n_zram_trim(z);
            }
            p->bytes = 0;
            return;
        }
        if (!(p->flags & PIN)) {
            unlink_page(c, id);
        }
    }
    unsigned i = p->slab;
    update(z, i, p->offset, units(p->bytes), false);
    z->payload -= p->bytes;
    z->chunks--;
    if (!z->chunks) {
        z->scanning = false;
    }
    p->bytes = 0;
    if (!z->used[i]) {
        index_clear(z, i);
        z->spares++;
        if (!z->chunks) {
            o2n_zram_trim(z);
        } else if (z->spares > spare_target(z)) {
            drop_empty(z, i);
        }
    }
}

/* CRC-32/ISO-HDLC, computed outside the physical owner. */
uint32_t o2n_zram_card_crc(const uint8_t *data, uint32_t bytes)
{
    static const uint32_t table[16] = {
        0, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
        0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c
    };
    uint32_t crc = UINT32_MAX;
    while (bytes--) {
        crc ^= *data++;
        crc = (crc >> 4) ^ table[crc & 15];
        crc = (crc >> 4) ^ table[crc & 15];
    }
    return ~crc;
}

/* A hot head should not strand cold pages behind it. Promote just the
   selected page, leaving the skipped pages in their original order. */
bool o2n_zram_spill_ready(O2nZram *z, uint16_t now, bool urgent)
{
    O2nZramCard *c = z->card;
    if (!z->hot_backoff || !c || !c->first || urgent) {
        return true;
    }
    if (c->disabled || z->disabled || c->free_slot >= c->capacity) {
        return false;
    }
    O2nHeat *h = &z->heat_stats;
    uint32_t id = c->first;
    for (unsigned n = 0; id && n < 8; n++) {
        uint32_t idx = id - 1;
        if (idx >= z->count || (z->pages[idx].flags & PIN)) {
            return false;
        }
        unsigned slot = idx % O2N_ZRAM_RECENT;
        uint16_t age = z->recent[slot].index == id ?
                       (uint16_t)(now - z->recent[slot].stamp) : 15;
        unsigned density = o2n_heat_density(h, idx, now);
        O2nHeatClass state = o2n_heat_class(false, false, true, density, age, false);
        h->samples[state]++;
        if (state == O2N_HEAT_FROZEN) {
            if (id != c->first) {
                unlink_page(c, id);
                c->links[idx] = (O2nCardLink){0, c->first};
                c->links[c->first - 1].prev = id;
                c->first = id;
            }
            return true;
        }
        id = c->links[idx].next;
    }
    h->card_deferred++;
    return false;
}

bool o2n_card_read_begin(O2nZram *z, O2nCardRead *r, uint32_t ahead)
{
    O2nZramCard *c = z->card;
    uint32_t id = __atomic_load_n(&c->request, __ATOMIC_ACQUIRE);
    if (!id) {
        /* Leave room for two demand results, never chain speculation. */
        unsigned used = 0;
        for (unsigned i = 0; i < O2N_CARD_STAGES; i++) {
            used += !!c->staged[i];
        }
        if (used >= O2N_CARD_STAGES - 2 || c->disabled || c->speculative) {
            return false;
        }
        id = ahead;
    }
    if (!id || id > z->count || c->read_id || staged(c, id)) {
        return false;
    }
    O2nZramPage *p = &z->pages[id - 1];
    if (!p->bytes || p->bytes > O2N_ZRAM_LIMIT || p->slab < SLABS || card_slot(p) >= c->capacity) {
        return false;
    }
    c->read_id = id;
    uint32_t slot = card_slot(p);
    *r = (O2nCardRead){id, slot, p->bytes, c->crc_or_next[slot]};
    return true;
}

void o2n_card_read_finish(O2nZram *z, const O2nCardRead *r, bool ok)
{
    O2nZramCard *c = z->card;
    if (c->read_id != r->id) {
        return;
    }
    c->read_id = 0;
    uint32_t id = r->id;
    uint32_t demand = __atomic_load_n(&c->request, __ATOMIC_ACQUIRE);
    if (id != demand) {
        if (!ok || demand) {
            c->rejected++;
            return;
        }
        c->speculative = id;
        c->prefetched++;
    }
    if (ok) {
        unsigned i = 0;
        while (i < O2N_CARD_STAGES && c->staged[i]) {
            i++;
        }
        if (i == O2N_CARD_STAGES) {
            i = c->victim++ % O2N_CARD_STAGES;
            if (c->speculative) {
                for (unsigned j = 0; j < O2N_CARD_STAGES; j++) {
                    if (c->staged[j] == c->speculative) {
                        i = j;
                    }
                }
                c->speculative = 0;
            }
        }
        o2n_memcpy(c->cache[i], c->input, r->bytes);
        c->staged[i] = id;
        __atomic_add_fetch(&c->staged_back, 1, __ATOMIC_RELAXED);
    } else {
        c->disabled = true;
        __atomic_add_fetch(&c->card_io_errors, 1, __ATOMIC_RELAXED);
    }
    __atomic_compare_exchange_n(&c->request, &id, 0, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

bool o2n_zram_card_begin(O2nZram *z, bool spill)
{
    O2nZramCard *c = z->card;
    uint32_t id = __atomic_load_n(&c->request, __ATOMIC_ACQUIRE);
    c->reading = id != 0;
    if (!id) {
        if (!spill || z->disabled || c->disabled || !c->first || c->free_slot >= c->capacity) {
            return false;
        }
        id = c->first;
    }
    O2nZramPage *p = z->pages + (id - 1);
    if (!p->bytes || p->bytes > O2N_ZRAM_LIMIT) {
        return false;
    }
    if (c->reading) {
        c->slot = card_slot(p);
        if (c->slot >= c->capacity) {
            return false;
        }
        c->crc = c->crc_or_next[c->slot];
    } else {
        if (p->slab >= SLABS || !z->mapped[p->slab] ||
            p->offset * O2N_ZRAM_UNIT + p->bytes > O2N_ZRAM_SLAB) {
            return false;
        }
        c->slot = c->free_slot;
        c->free_slot = c->crc_or_next[c->slot];
        o2n_memcpy(c->buffer, data(z, p), p->bytes);
    }
    c->bytes = p->bytes;
    c->active = id;
    return true;
}

void o2n_zram_card_finish(O2nZram *z, bool ok, uint32_t crc)
{
    O2nZramCard *c = z->card;
    uint32_t id = c->active;
    c->active = 0;
    if (!ok || (c->reading && crc != c->crc)) {
        c->disabled = true;
        __atomic_add_fetch(&c->card_io_errors, 1, __ATOMIC_RELAXED);
        ok = false;
    }
    if (c->reading) {
        if (id) {
            if (ok) {
                /* Keep the slot until successful restore or full removal.
                   A displaced or abandoned request can always be reread. */
                unsigned i = 0;
                while (i < O2N_CARD_STAGES && c->staged[i]) {
                    i++;
                }
                if (i == O2N_CARD_STAGES) {
                    i = c->victim++ % O2N_CARD_STAGES;
                }
                o2n_memcpy(c->cache[i], c->buffer, c->bytes);
                c->staged[i] = id;
                __atomic_add_fetch(&c->staged_back, 1, __ATOMIC_RELAXED);
            }
            __atomic_store_n(&c->request, 0, __ATOMIC_RELEASE);
        }
        return;
    }
    O2nZramPage *p = id ? z->pages + (id - 1) : NULL;
    if (!ok || !p || c->disabled || z->disabled || (p->flags & PIN)) {
        c->crc_or_next[c->slot] = c->free_slot;
        c->free_slot = c->slot;
        return;
    }
    /* Compaction can move the original while writing. Release its current
       location, preserving the giveback bit, checksum and logical count. */
    z->chunks++; /* Count the card copy before release tests for an empty pool. */
    release(z, p);
    p->bytes = c->bytes;
    p->slab = SLABS + c->slot / 256;
    p->offset = c->slot % 256;
    c->crc_or_next[c->slot] = crc;
    __atomic_add_fetch(&c->spilled_chunks, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&c->card_bytes, c->bytes, __ATOMIC_RELAXED);
    /* Spill spends no published returns. Keep working space for the next store. */
    trim_to(z, card_spare_floor(z));
}

static O2nRecordWatch *watch_bucket(const O2nZram *z, uint64_t a)
{
    return z->audit->watch[(a >> O2N_GB_SHIFT) % O2N_WATCH_BUCKETS];
}

bool o2n_zram_watch(O2nZram *z, uint64_t addr, uint64_t source, const uint64_t pair[2])
{
    if (!z->audit || !addr || (addr & 7) || !page(z, addr) || o2n_zram_out(z, addr) ||
        (addr & (CHUNK - 1)) > CHUNK - 16) {
        return false;
    }
    O2nRecordWatch *bucket = watch_bucket(z, addr), *slot = bucket;
    for (unsigned i = 0; i < O2N_WATCH_WAYS; ++i) {
        if (bucket[i].addr == addr) {
            slot = &bucket[i];
            break;
        }
        if (bucket[i].serial < slot->serial) {
            slot = &bucket[i];
        }
    }
    o2n_memset(slot, 0, sizeof(*slot));
    slot->addr = addr;
    slot->source = source;
    slot->serial = ++z->audit->serial;
    slot->pair[O2N_WATCH_PUT][0] = pair[0];
    slot->pair[O2N_WATCH_PUT][1] = pair[1];
    slot->valid = 1;
    return true;
}

bool o2n_zram_watch_get(const O2nZram *z, uint64_t addr, O2nRecordWatch *out)
{
    if (z->audit && addr) {
        const O2nRecordWatch *bucket = watch_bucket(z, addr);
        for (unsigned i = 0; i < O2N_WATCH_WAYS; ++i) {
            if (bucket[i].addr == addr) {
                *out = bucket[i];
                return true;
            }
        }
    }
    return false;
}

/* Only inspect the already resident source, private decoded buffer or just
   mapped destination. Never dereference a saved guest pointer. */
static void watch_sample(O2nZram *z, uint64_t a, const void *chunk, O2nWatchStage stage,
                         uint32_t event)
{
    O2nRecordWatch *bucket = watch_bucket(z, a);
    for (unsigned i = 0; i < O2N_WATCH_WAYS; ++i) {
        O2nRecordWatch *w = bucket + i;
        uint64_t off = w->addr - a;
        if (!w->addr || off > CHUNK - 16) {
            continue;
        }
        if (stage == O2N_WATCH_SAVE) {
            w->valid = 1;
            w->save_id = w->restore_id = 0;
        } else if (stage == O2N_WATCH_RESUME) {
            w->restore_id = event;
        }
        o2n_memcpy(w->pair[stage], (const uint8_t *)chunk + off, 16);
        w->valid |= 1u << stage;
    }
}

void o2n_zram_remove(O2nZram *z, uint64_t a, uint64_t n)
{
    mapping_changed(z, a, n);
    uint64_t end = a + n;
    if (!n || end <= a) {
        return;
    }
    for (uint64_t c = a & ~(CHUNK - 1); c < end; c += CHUNK) {
        O2nZramPage *p = page(z, c);
        if (!p) {
            break;
        }
        if (z->audit) {
            O2nRecordWatch *bucket = watch_bucket(z, c);
            for (unsigned i = 0; i < O2N_WATCH_WAYS; ++i) {
                if (bucket[i].addr && bucket[i].addr < end && bucket[i].addr + 16 > a) {
                    o2n_memset(&bucket[i], 0, sizeof(bucket[i]));
                }
            }
        }
        if (a <= c && end - c >= CHUNK) {
            if (p->bytes) {
                release(z, p);
            }
            *p = (O2nZramPage){0};
        } else {
            p->flags &= ~OWN;
        }
    }
}

const char *o2n_zram_stage(O2nCheckStage stage)
{
    switch (stage) {
    case O2N_CHECK_OK: return "ok";
    case O2N_CHECK_SOURCE: return "source";
    case O2N_CHECK_DECODE: return "decode";
    case O2N_CHECK_TAG: return "decoded-hash";
    case O2N_CHECK_COPY: return "copy";
    case O2N_CHECK_RESUME: return "before-resume";
    case O2N_CHECK_MAP: return "map";
    default: return "unknown";
    }
}

/* A bounded cache of full hashes. The tag in page metadata remains mandatory
   on a miss. Never compare chunks that collide or outlive their allocation. */
static O2nSavedHash *saved_hash(O2nZramAudit *audit, uint32_t index)
{
    return &audit->saved[index % O2N_ZRAM_SAVED];
}

static void finish_check(O2nZramAudit *audit, O2nZramCheck *c)
{
    audit->recent[audit->count++ % O2N_ZRAM_CHECKS] = *c;
    if (!c->full) {
        audit->incomplete++;
    }
    if (c->stage == O2N_CHECK_MAP) {
        audit->maps_failed++;
    } else if (c->stage != O2N_CHECK_OK) {
        if (!audit->mismatches) {
            audit->first_bad = *c;
        }
        audit->mismatches++;
    }
}

bool o2n_zram_last_check(const O2nZram *z, uint64_t addr, O2nZramCheck *out)
{
    const O2nZramAudit *audit = z->audit;
    if (!audit) {
        return false;
    }
    addr &= ~(CHUNK - 1);
    for (uint64_t i = 0; i < O2N_ZRAM_CHECKS && i < audit->count; i++) {
        const O2nZramCheck *c = &audit->recent[(audit->count - 1 - i) % O2N_ZRAM_CHECKS];
        if (c->addr == addr) {
            *out = *c;
            return true;
        }
    }
    return false;
}

void o2n_zram_before_resume(O2nZram *z, uint64_t a)
{
    if (!z->audit) {
        return;
    }
    O2nZramCheck *c = &z->audit->pending;
    if (!c->restore_id || c->addr != a) {
        return;
    }
    /* This is the just-mapped destination, under the same owner and pause.
       Diagnostic mismatches must never turn a successful map into a retry. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    c->resume = o2n_gb_hash((const void *)(uintptr_t)a, CHUNK);
    watch_sample(z, a, (const void *)(uintptr_t)a, O2N_WATCH_RESUME, c->restore_id);
    if (c->stage == O2N_CHECK_OK && c->resume != c->copied) {
        c->stage = O2N_CHECK_RESUME;
    }
    finish_check(z->audit, c);
    c->restore_id = 0;
}

uint32_t o2n_zram_restore(O2nZram *z, uint64_t a, uint16_t now, bool fault)
{
    O2nZramPage *p = page(z, a);
    if (!p || !p->bytes || (a & (CHUNK - 1))) {
        return UINT32_MAX;
    }
    /* Decode privately first. The runtime's bounded raw LZ4 decoder uses
       only general registers, unlike the portlib's memmove fast path. */
    static uint8_t decoded[CHUNK];
    const uint8_t *src;
    if (p->slab >= SLABS) {
        if (!z->card || card_slot(p) >= z->card->capacity) {
            return UINT32_MAX;
        }
        if (o2n_zram_card_request(z, a)) {
            return O2N_COMMIT_RC_LIMIT;
        }
        src = staged(z->card, (uint32_t)(p - z->pages) + 1);
    } else {
        src = z->mapped[p->slab] && p->offset * O2N_ZRAM_UNIT + p->bytes <= O2N_ZRAM_SLAB
                  ? data(z, p) : NULL;
    }
    uint32_t index = (uint32_t)(p - z->pages);
    O2nZramCheck *audit = NULL;
    if (z->audit) {
        O2nSavedHash *saved = saved_hash(z->audit, index);
        audit = &z->audit->pending;
        o2n_memset(audit, 0, sizeof(*audit));
        audit->addr = a;
        audit->fault = fault;
        audit->card = p->slab >= SLABS;
        audit->full = saved->page_id == index + 1;
        audit->before = audit->full ? saved->hash : p->tag;
        audit->save_id = audit->full ? saved->event : 0;
    }
    bool valid = src && p->bytes <= O2N_ZRAM_LIMIT &&
                 o2n_lz4_decompress(src, p->bytes, decoded, CHUNK) == (long)CHUNK;
    uint64_t hash = valid ? o2n_gb_hash(decoded, CHUNK) : 0;
    if (audit) {
        audit->decoded = hash;
        if (valid) {
            watch_sample(z, a, decoded, O2N_WATCH_DECODE, 0);
        }
        if (!valid || (uint16_t)hash != p->tag || (audit->full && hash != audit->before)) {
            audit->stage = valid ? O2N_CHECK_TAG : O2N_CHECK_DECODE;
        }
    }
    if (!valid || (uint16_t)hash != p->tag) {
        if (audit) {
            audit->rc = UINT32_MAX;
            finish_check(z->audit, audit);
        }
        z->failures++;
        return UINT32_MAX;
    }
    uint32_t rc = z->map(a, CHUNK);
    if (fault && o2n_commit_rc_waits(rc) && z->spares) {
        o2n_zram_trim(z);
        rc = z->map(a, CHUNK);
    }
    if (rc) {
        if (audit) {
            if (audit->stage == O2N_CHECK_OK) {
                audit->stage = O2N_CHECK_MAP;
            }
            audit->rc = rc;
            finish_check(z->audit, audit);
        }
        return rc;
    }
    o2n_memcpy((void *)(uintptr_t)a, decoded, CHUNK);
    if (audit) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        audit->copied = o2n_gb_hash((const void *)(uintptr_t)a, CHUNK);
        watch_sample(z, a, (const void *)(uintptr_t)a, O2N_WATCH_COPY, 0);
        if (audit->copied != hash && audit->stage == O2N_CHECK_OK) {
            audit->stage = O2N_CHECK_COPY;
        }
    }
    if (z->freed_chunks) {
        z->freed_chunks--;
    }
    unsigned slot = index % O2N_ZRAM_RECENT;
    bool from_card = p->slab >= SLABS;
    if (z->hot_backoff && (fault || from_card)) {
        o2n_heat_touch(&z->heat_stats, index, now, from_card ? 4 : 2);
        if (from_card) {
            z->heat_stats.card_back++;
            p->flags |= FAST_REFAULT;
            if (p->heat < 1) {
                p->heat = 1;
            }
        }
    }
    if (fault && z->recent[slot].index == index + 1) {
        uint16_t age = now - z->recent[slot].stamp;
        if (z->hot_backoff) {
            o2n_heat_feedback(&z->heat_stats, age <= 5);
        }
        o2n_pack_feedback(&z->pack_feedback, now, age);
        if (age <= 30) {
            p->flags |= FAST_REFAULT;
        }
        if (age <= 30 && z->hot_backoff) {
            o2n_heat_touch(&z->heat_stats, index, now, age > 5 ? 2 : p->heat >= 2 ? 6 : 4);
        }
        z->fast_refaults_5s += age <= 5;
        z->fast_refaults_30s += age <= 30;
    }
    release(z, p);
    p->flags &= ~TIER;
    cool(p, now);
    uint32_t event = o2n_gb_event(a, CHUNK, O2N_GB_RESTORE);
    if (audit) {
        audit->restore_id = event;
    }
    z->faults += fault;
    return 0;
}

O2nReclaimResult o2n_zram_save(O2nZram *z, O2nGiveback *g, uint64_t a,
                               uint16_t now, const O2nReclaimOps *ops)
{
    if ((a & (CHUNK - 1)) || !g->bits || a - g->base >= g->size ||
        !o2n_zram_eligible(z, a, now) || o2n_gb_is_out(g, a) || !ops->plain(a, CHUNK)) {
        return O2N_RECLAIM_BUSY;
    }
    O2nZramPage *p = page(z, a);
    p->flags &= ~(NEW_PAGE | FAST_REFAULT);
    const uint8_t *src = (const uint8_t *)(uintptr_t)a;
    uint64_t before = o2n_gb_hash(src, CHUNK);
    if (ops->protect(a, CHUNK, false)) {
        cool(p, now);
        return O2N_RECLAIM_BUSY;
    }
    if (z->audit) {
        watch_sample(z, a, src, O2N_WATCH_SAVE, 0);
    }
    int zero = ops->all_zero(src, CHUNK);
    O2nCheckStage stage = O2N_CHECK_SOURCE;
    uint64_t verified = zero < 0 ? 0 : o2n_gb_hash(src, CHUNK);
    if (zero < 0 || before != verified) {
        goto race;
    }
    if (!zero) {
        int bytes = LZ4_compress_fast_extState(&stream, (const char *)src, (char *)scratch,
                                               CHUNK, sizeof(scratch), 2);
        if (bytes <= 0) {
            unsigned tier = (p->flags & TIER) >> 3;
            z->skips++;
            z->repeats += tier != 0;
            p->tag = (uint16_t)(now + (tier == 0 ? 60 : tier == 1 ? 300 : 1800));
            p->flags = (p->flags & ~TIER) | COOL | REJECT | ((tier < 2 ? tier + 1 : 2) << 3);
            return ops->protect(a, CHUNK, true) ? O2N_RECLAIM_RESTORE_FAILED : O2N_RECLAIM_NOT_ZERO;
        }
        bool valid = LZ4_decompress_safe((const char *)scratch, (char *)check, bytes, CHUNK) == CHUNK;
        verified = valid ? o2n_gb_hash(check, CHUNK) : 0;
        if (!valid || verified != before) {
            stage = O2N_CHECK_DECODE;
            goto race;
        }
        p->tag = (uint16_t)before;
        if (!store(z, p, bytes)) {
            z->store_failures++;
            /* Slab pressure says nothing about this chunk's temperature.
               Keep it eligible for the next pass after memory recovers. */
            z->failures++;
            return ops->protect(a, CHUNK, true) ? O2N_RECLAIM_RESTORE_FAILED : O2N_RECLAIM_NOT_ZERO;
        }
    }
    /* Check after slab growth as well. A change here violates the RO
       contract, so keep the source and discard the private copy. */
    verified = o2n_gb_hash(src, CHUNK);
    if (verified != before) {
        if (p->bytes) {
            release(z, p);
        }
        goto race;
    }
    O2nReclaimResult result = o2n_gb_publish(g, a, CHUNK, ops);
    if (result == O2N_RECLAIM_DONE) {
        if (!zero) {
            uint32_t index = (uint32_t)(p - z->pages);
            z->heat_stats.cold_saves++;
            z->heat_stats.cold_bytes += p->bytes;
            z->recent[index % O2N_ZRAM_RECENT].index = index + 1;
            z->recent[index % O2N_ZRAM_RECENT].stamp = now;
        }
        replenish(z);
        uint32_t event = o2n_gb_event(a, CHUNK, zero ? O2N_GB_ZERO : O2N_GB_COMPRESS);
        if (z->audit) {
            O2nRecordWatch *bucket = watch_bucket(z, a);
            for (unsigned i = 0; i < O2N_WATCH_WAYS; ++i) {
                if (bucket[i].addr && bucket[i].addr - a < CHUNK) {
                    bucket[i].save_id = event;
                }
            }
        }
        if (!zero && z->audit) {
            uint32_t index = (uint32_t)(p - z->pages);
            *saved_hash(z->audit, index) = (O2nSavedHash){before, index + 1, event};
        }
        p->flags &= ~TIER;
    } else {
        if (p->bytes) {
            release(z, p);
        }
        cool(p, now);
    }
    return result;

race:
    if (z->audit) {
        O2nZramCheck failed;
        o2n_memset(&failed, 0, sizeof(failed));
        failed.addr = a;
        failed.full = true;
        failed.stage = stage;
        failed.before = before;
        failed.decoded = verified;
        finish_check(z->audit, &failed);
    }
    z->races++;
    cool(p, now);
    return ops->protect(a, CHUNK, true) ? O2N_RECLAIM_RESTORE_FAILED : O2N_RECLAIM_NOT_ZERO;
}

uint32_t o2n_zram_back(O2nZram *z, O2nGiveback *g, uint64_t addr, uint64_t size,
                       uint32_t (*back)(uint64_t, bool))
{
    if (!z->chunks || !size || size > UINT64_MAX - addr) {
        return 0;
    }
    uint64_t lo = addr < z->base ? z->base : addr;
    uint64_t hi = z->base + (uint64_t)z->count * O2N_GB_CHUNK;
    if (hi > addr + size) {
        hi = addr + size;
    }
    for (uint64_t a = lo & ~(O2N_GB_CHUNK - 1); a < hi; a += O2N_GB_CHUNK) {
        if (o2n_zram_out(z, a)) {
            uint32_t rc = back(a, false);
            if (rc) {
                return rc;
            }
            uint64_t bytes = o2n_gb_forget(g, a, O2N_GB_CHUNK);
            __atomic_add_fetch(&g->taken, bytes, __ATOMIC_RELAXED);
        }
    }
    return 0;
}
