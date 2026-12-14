/* One bit per 4 KiB payload slot. A block never crosses a slab boundary.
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
#define CHUNK O2N_GB_CHUNK
#define SLABS (O2N_ZRAM_CAP / O2N_ZRAM_SLAB)

O2nZram g_o2n_zram;
static uint8_t scratch[O2N_ZRAM_LIMIT], check[CHUNK];
static LZ4_stream_t stream;

static O2nZramPage *page(O2nZram *z, uint64_t a)
{
    uint64_t i = (a - z->base) >> O2N_GB_SHIFT;
    return i < z->count ? z->pages + i : NULL;
}

static void mark(O2nZram *z, uint64_t a, uint64_t n, unsigned flag)
{
    if (!n || n > UINT64_MAX - a) {
        return;
    }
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
            p->flags &= ~(TIER | REJECT | COOL);
        }
        p->flags |= flag;
    }
}

void o2n_zram_track(O2nZram *z, uint64_t a, uint64_t n)
{
    mark(z, a, n, OWN);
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

bool o2n_zram_eligible(O2nZram *z, uint64_t a, uint16_t now)
{
    O2nZramPage *p = page(z, a);
    if (z->disabled || !p || p->bytes || (p->flags & (OWN | PIN)) != OWN) {
        return false;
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

static uint64_t mask(unsigned bytes)
{
    return (1ull << ((bytes + 4095) >> 12)) - 1;
}

static uint8_t *data(O2nZram *z, O2nZramPage *p)
{
    return (uint8_t *)(uintptr_t)(z->arena + (p->slot << 12));
}

O2nZramStats o2n_zram_stats(const O2nZram *z)
{
    O2nZramStats s = {0};
    for (unsigned i = 0; i < SLABS; i++) {
        if (z->mapped[i]) {
            unsigned slots = __builtin_popcountll(z->used[i]);
            s.used_slots += slots;
            s.sparse25 += slots < 16;
            s.sparse50 += slots < 32;
        }
    }
    s.allocated = s.used_slots * 4096;
    s.align_waste = s.allocated - z->payload;
    s.holes = z->slabs - s.allocated;
    return s;
}

static bool store(O2nZram *z, O2nZramPage *p, unsigned bytes)
{
    unsigned i, empty = SLABS, bit = 0;
    for (i = 0; i < SLABS; i++) {
        if (!z->mapped[i]) {
            if (empty == SLABS) {
                empty = i;
            }
            continue;
        }
        uint64_t free = ~z->used[i], starts = free;
        for (unsigned k = 4096; k < bytes && starts; k += 4096) {
            starts &= free >> (k >> 12);
        }
        if (starts) {
            bit = __builtin_ctzll(starts);
            break;
        }
    }
    if (i == SLABS) {
        i = empty;
        if (i == SLABS || z->map(z->arena + i * O2N_ZRAM_SLAB, O2N_ZRAM_SLAB)) {
            return false;
        }
        z->mapped[i] = 1;
        z->slabs += O2N_ZRAM_SLAB;
    }
    z->used[i] |= mask(bytes) << bit;
    p->slot = i * 64 + bit;
    o2n_memcpy(data(z, p), scratch, bytes);
    p->bytes = bytes;
    z->chunks++;
    z->payload += bytes;
    return true;
}

static void release(O2nZram *z, O2nZramPage *p)
{
    unsigned i = p->slot / 64;
    z->used[i] &= ~(mask(p->bytes) << (p->slot % 64));
    z->payload -= p->bytes;
    z->chunks--;
    p->bytes = 0;
    if (!z->used[i]) {
        if (!z->unmap(z->arena + i * O2N_ZRAM_SLAB, O2N_ZRAM_SLAB)) {
            z->mapped[i] = 0;
            z->slabs -= O2N_ZRAM_SLAB;
        } else {
            z->failures++; /* still mapped, reusable */
        }
    }
}

void o2n_zram_remove(O2nZram *z, uint64_t a, uint64_t n)
{
    uint64_t end = a + n;
    if (!n || end <= a) {
        return;
    }
    for (uint64_t c = a & ~(CHUNK - 1); c < end; c += CHUNK) {
        O2nZramPage *p = page(z, c);
        if (!p) {
            break;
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

uint32_t o2n_zram_restore(O2nZram *z, uint64_t a, uint16_t now, bool fault)
{
    O2nZramPage *p = page(z, a);
    if (!p || !p->bytes || (a & (CHUNK - 1))) {
        return UINT32_MAX;
    }
    /* Decode privately first. The runtime's bounded raw LZ4 decoder uses
       only general registers, unlike the portlib's memmove fast path. */
    static uint8_t decoded[CHUNK];
    if (p->bytes > O2N_ZRAM_LIMIT || p->slot >= O2N_ZRAM_CAP / 4096 ||
        (p->slot % 64) * 4096u + p->bytes > O2N_ZRAM_SLAB ||
        !z->mapped[p->slot / 64] ||
        o2n_lz4_decompress(data(z, p), p->bytes, decoded, CHUNK) != (long)CHUNK ||
        (uint16_t)o2n_gb_hash(decoded, CHUNK) != p->tag) {
        z->failures++;
        return UINT32_MAX;
    }
    uint32_t rc = z->map(a, CHUNK);
    if (rc) {
        return rc;
    }
    o2n_memcpy((void *)(uintptr_t)a, decoded, CHUNK);
    release(z, p);
    p->flags &= ~TIER;
    cool(p, now);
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
    const uint8_t *src = (const uint8_t *)(uintptr_t)a;
    uint64_t before = o2n_gb_hash(src, CHUNK);
    if (ops->protect(a, CHUNK, false)) {
        cool(p, now);
        return O2N_RECLAIM_BUSY;
    }
    int zero = ops->all_zero(src, CHUNK);
    if (zero < 0 || before != o2n_gb_hash(src, CHUNK)) {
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
        if (LZ4_decompress_safe((const char *)scratch, (char *)check, bytes, CHUNK) != CHUNK ||
            o2n_gb_hash(check, CHUNK) != before) {
            goto race;
        }
        p->tag = (uint16_t)before;
        if (!store(z, p, bytes)) {
            z->failures++;
            goto abort;
        }
    }
    /* Check after slab growth as well. A change here violates the RO
       contract, so keep the source and discard the private copy. */
    if (o2n_gb_hash(src, CHUNK) != before) {
        if (p->bytes) {
            release(z, p);
        }
        goto race;
    }
    O2nReclaimResult result = o2n_gb_publish(g, a, CHUNK, ops);
    if (result == O2N_RECLAIM_DONE) {
        p->flags &= ~TIER;
    } else {
        if (p->bytes) {
            release(z, p);
        }
        cool(p, now);
    }
    return result;

race:
    z->races++;
abort:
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
