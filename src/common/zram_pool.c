/* One bit per 1 KiB payload slot. A block never crosses a slab boundary.
   Compression runs on the supervisor only. Restore also runs from the
   user exception entry, with no allocator, libc or thread-local state. */
#include "o2n/zram_pool.h"
#include "o2n/reclaim_sched.h"
#include "o2n/codec.h"
#include "o2n/util.h"
#include <limits.h>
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
#define RAW_PENDING 1023u /* offset indexes the private card staging batch */
_Static_assert(CHUNK == O2N_CARDLOG_SLOT && O2N_ZRAM_LIMIT < UINT16_MAX, "raw card encoding");
_Static_assert(O2N_CARD_BATCH + O2N_CARD_RAW_EXTRA <= 256, "raw slot offset encoding");

static unsigned payload_bytes(const O2nZramPage *p)
{
    return p->bytes == UINT16_MAX ? CHUNK : p->bytes;
}

static uint32_t *raw_id(O2nZramCard *c, unsigned slot)
{
    return slot < O2N_CARD_BATCH ? &c->raw_id[slot] :
           &((O2nZramCardStorage *)c)->raw_id[slot - O2N_CARD_BATCH];
}

static uint8_t *raw_data(O2nZramCard *c, unsigned slot)
{
    return slot < O2N_CARD_BATCH ? c->raw[slot] :
           ((O2nZramCardStorage *)c)->raw[slot - O2N_CARD_BATCH];
}

#ifdef __SWITCH__
#include <switch/arm/counter.h>
#endif

static uint64_t raw_stage_tick(const O2nZramCard *c)
{
#ifdef __SWITCH__
    (void)c;
    return armGetSystemTick();
#else
    return c->read_clock ? c->read_clock() : 0;
#endif
}

static unsigned raw_slot(O2nZramCard *c, bool fallback, unsigned bytes, unsigned pending_limit)
{
    if (c && !c->disabled && c->slot_bytes == CHUNK && c->log.taken < c->log.nslots) {
        /* Keep part of the staging pool for denied slab stores.
           Incompressible pages can stay mapped until the writer drains it. */
        unsigned slots = o2n_zram_raw_slots(c);
        unsigned limit = fallback ? slots : o2n_card_cold_slots(c);
        if (!fallback && pending_limit < limit) {
            limit = pending_limit;
        }
        /* Existing staged records may need pairs. A compressed fallback
           can still use the final isolated half-page. */
        unsigned need = 1u + (bytes > o2n_card_stride(c));
        unsigned reserved = c->raw_pending * (c->packed_log ? 2u : 1u);
        if (c->raw_pending < limit && reserved + need <= c->log.nslots - c->log.taken &&
            (need == 1 || c->log.free_pairs > c->raw_pending)) {
            for (unsigned i = 0; i < slots; i++) {
                if (!*raw_id(c, i)) {
                    return i;
                }
            }
        }
    }
    return UINT_MAX;
}

O2nZram g_o2n_zram;
static uint8_t scratch[O2N_ZRAM_LIMIT], check[CHUNK];
static LZ4_stream_t stream;

static O2nZramPage *page(O2nZram *z, uint64_t a)
{
    if (!z || !z->pages || z->count > O2N_ZRAM_MAX || a < z->base) {
        return NULL;
    }
    uint64_t i = (a - z->base) >> O2N_GB_SHIFT;
    return i < z->count ? z->pages + i : NULL;
}

static void unlink_page(O2nZramCard *c, uint32_t id);

static void mark(O2nZram *z, uint64_t a, uint64_t n, unsigned flag, bool pool)
{
    if (!z || !z->pages || !n || n > UINT64_MAX - a) {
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
            p->fast_streak = 0;
            if (!p->bytes && z->seconds) {
                p->flags |= NEW_PAGE;
                p->tag = now;
            }
        }
        /* A pending pin must not block the cold queue or be spilled
           while waiting for the memory needed to materialize it. */
        if (flag == PIN && !(p->flags & PIN) && z->card && z->card->links && p->bytes &&
            p->slab < SLABS) {
            unlink_page(z->card, (uint32_t)(p - z->pages) + 1);
        }
        /* Pool registration never downgrades a prior stack, IPC or DMA pin. */
        if (flag == PIN && (!pool || !(p->flags & PIN))) {
            p->pool_only = pool;
        }
        p->flags |= flag;
    }
}

/* The prescan runs concurrently. Invalidate only affected regions,
   including a same-address unmap/map between two samples. */
static void mapping_changed(O2nZram *z, uint64_t a, uint64_t n)
{
    if (!z || !n || n > UINT64_MAX - a) {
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
    mark(z, a, n, OWN, false);
    mapping_changed(z, a, n);
}

void o2n_zram_pin(O2nZram *z, uint64_t a, uint64_t n)
{
    mark(z, a, n, PIN, false);
}

void o2n_zram_pin_pool(O2nZram *z, uint64_t a, uint64_t n)
{
    mark(z, a, n, PIN, true);
}

bool o2n_zram_device_pinned(O2nZram *z, uint64_t a, uint64_t n)
{
    if (!n || !z || !z->pages) {
        return false;
    }
    if (n > UINT64_MAX - a) {
        return true;
    }
    uint64_t end = a + n;
    a = a < z->base ? z->base : a;
    for (a &= ~(CHUNK - 1); a < end; a += CHUNK) {
        O2nZramPage *p = page(z, a);
        if (!p) {
            break;
        }
        if ((p->flags & PIN) && !p->pool_only) {
            return true;
        }
    }
    return false;
}

/* Only under the physical owner, after a paused snapshot excludes every
   live overlap. A pool between prepare and publication is not in it yet. */
bool o2n_zram_retire_pool_pin(O2nZram *z, uint64_t a)
{
    O2nZramPage *p = page(z, a);
    if (!p || __atomic_load_n(&z->publishing_pools, __ATOMIC_ACQUIRE)) {
        return false;
    }
    if (p->flags & PIN) {
        if (!p->pool_only || p->bytes) {
            return false;
        }
        p->pool_only = 0;
        p->flags &= ~PIN;
    }
    return true;
}

void o2n_zram_unpin(O2nZram *z, uint64_t a, uint64_t n)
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
        p->flags &= ~PIN;
        p->pool_only = 0;
    }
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

/* Keep the absolute deadline for ordinary sampling. Reconstruct the restore
   time for emergency reuse even if the sampled refault table lost this page. */
static bool refault_recent(const O2nZramPage *p, uint16_t now)
{
    uint16_t restored = p->tag - (30u << (p->heat - 1));
    unsigned fraction = 0;
#ifdef __SWITCH__
    uint64_t ms = armGetSystemTick() / 19200;
    now = (uint16_t)(ms / 1000);
    fraction = ms % 1000;
#endif
    return (uint16_t)(now - restored) * 1000u + fraction < O2N_HOT_EMERGENCY_MS + p->slab;
}

/* Applied by the background sampler before hashing. */
bool o2n_zram_mature_mode(O2nZram *z, uint64_t a, uint16_t now, bool urgent, bool pressure)
{
    O2nZramPage *p = page(z, a);
    if (!p || p->bytes) {
        return false;
    }
    if (p->flags & FAST_REFAULT) {
        if (urgent && p->fast_streak) {
            return !refault_recent(p, now);
        }
        int16_t elapsed = (int16_t)(uint16_t)(now - p->tag);
        unsigned density = z->hot_backoff ? o2n_heat_density(&z->heat_stats, (uint32_t)(p - z->pages), now) : 0;
        unsigned hold = o2n_pack_refault_hold(p->fast_streak, p->refault_seconds, p->heat, density);
        if (elapsed < (int)hold) {
            if (!urgent) {
                z->age_skips++;
                if (p->fast_streak) {
                    z->hot_rejects_5s += p->refault_seconds <= 5;
                    z->hot_rejects_30s += p->refault_seconds > 5;
                }
            }
            return urgent;
        }
        p->flags &= ~FAST_REFAULT;
    }
    if (p->flags & NEW_PAGE) {
        /* A pressure scan need not actually save the page. Keep its birth
           stamp until normal scans would also consider it mature. */
        uint16_t age = (uint16_t)(now - p->tag);
        if (age < 15) {
            bool ready = urgent || (pressure && age >= 4);
            z->age_skips += !ready;
            return ready;
        }
        p->flags &= ~NEW_PAGE;
    }
    return true;
}

static O2nRecordWatch *watch_bucket(const O2nZram *z, uint64_t a);

bool o2n_zram_sample_eligible(O2nZram *z, uint64_t a, uint16_t now, bool retry_reject)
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
    if ((p->flags & COOL) && (int16_t)(now - p->tag) < 0 &&
        (!(p->flags & REJECT) || !retry_reject)) {
        z->cooldown_hits += !!(p->flags & REJECT);
        return false;
    }
    return true;
}

bool o2n_zram_eligible(O2nZram *z, uint64_t a, uint16_t now)
{
    if (!o2n_zram_sample_eligible(z, a, now, false)) {
        return false;
    }
    page(z, a)->flags &= ~(COOL | REJECT);
    return true;
}

bool o2n_zram_hot_ready(O2nZram *z, uint64_t a, uint16_t now, bool emergency)
{
    O2nZramPage *p = page(z, a);
    if (!p || p->bytes || !(p->flags & FAST_REFAULT) || !p->fast_streak) {
        return true;
    }
    /* Count ordinary holds before the generic cooldown and sampled guard.
       Only consume a restore deadline, never a failed compression retry. */
    if (!o2n_zram_mature(z, a, now, emergency)) {
        return false;
    }
    return !emergency || (p->flags & (COOL | REJECT)) != COOL || o2n_zram_eligible(z, a, p->tag);
}

bool o2n_zram_rejected(O2nZram *z, uint64_t a, uint16_t now)
{
    O2nZramPage *p = page(z, a);
    return p && (p->flags & REJECT) && (int16_t)(now - p->tag) < 0;
}

static void cool(O2nZramPage *p, uint16_t now)
{
    p->flags |= COOL;
    if (p->heat < 5) {
        p->heat++;
    }
    p->tag = now + (30u << (p->heat - 1));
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
    if (!z) {
        return s;
    }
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
    if (!z || !z->pages || z->count > O2N_ZRAM_MAX || (z->scanning && z->source >= SLABS)) {
        return 0;
    }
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

bool o2n_zram_prime_mode(O2nZram *z, uint64_t available, bool predictive)
{
    /* Never use the card bootstrap exception or refill credit here.
       Reserve a full slab above the ordinary priming floor. */
    if (!z || z->disabled || !z->map || !z->unmap || (z->chunks && !predictive) ||
        z->spares >= O2N_ZRAM_PRIME_SLABS ||
        z->slabs >= O2N_ZRAM_CAP || available < (64ull << 20) + O2N_ZRAM_SLAB ||
        !o2n_gb_phys_fits(available, O2N_ZRAM_SLAB)) {
        return false;
    }
    unsigned i = 0;
    while (i < SLABS && z->mapped[i]) {
        i++;
    }
    if (i == SLABS) {
        return false;
    }
    z->priming = true;
    bool mapped = grow(z, i);
    z->priming = false;
    return mapped;
}

bool o2n_zram_prime(O2nZram *z, uint64_t available)
{
    return o2n_zram_prime_mode(z, available, false);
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
    return card_spare_floor(z) ? O2N_ZRAM_PRIME_SLABS : O2N_ZRAM_SPARES;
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
        if (i == SLABS) {
            return;
        }
        /* A denied refill spent nothing. Preserve the published returns
           for the next demand allocation, even if no more chunks fit. */
        if (!grow(z, i)) {
            z->freed_chunks = O2N_ZRAM_SLAB / CHUNK + 1;
        }
    }
}

_Static_assert(SLABS + (O2N_CARD_SLOTS + 255) / 256 <= RAW_PENDING, "card slot encoding");
_Static_assert(O2N_ZRAM_MAX < (1u << 21) && sizeof(O2nCardLink) == 12, "card link encoding");

void o2n_zram_card_init(O2nZram *z, O2nZramCard *c, O2nCardLink *links, uint32_t mib)
{
    o2n_zram_card_init_layout(z, c, links, mib, O2N_CARD_LAYOUT_LOG);
}

void o2n_zram_card_init_layout(O2nZram *z, O2nZramCard *c, O2nCardLink *links,
                               uint32_t mib, O2nCardLayout layout)
{
    if (!z || !c || !z->pages || !z->count || z->count > O2N_ZRAM_MAX ||
        !mib || mib > 1024 || !links || z->chunks ||
        (layout != O2N_CARD_LAYOUT_LOG && layout != O2N_CARD_LAYOUT_SCATTER)) {
        return;
    }
    c->links = links;
    o2n_memset(links, 0, z->count * sizeof(*links));
    c->slot_bytes = layout == O2N_CARD_LAYOUT_LOG ? O2N_CARDLOG_SLOT : O2N_ZRAM_LIMIT;
    c->capacity = (mib << 20) / c->slot_bytes;
    if (layout == O2N_CARD_LAYOUT_LOG) {
        /* Use half pages when the file fits the existing slot index.
           Small standalone cards without extended staging keep legacy runs. */
        c->packed_log = c->capacity <= O2N_CARD_LOG_SLOTS / 2 &&
                        (c->capacity == O2N_CARD_LOG_SLOTS / 2 ||
                         o2n_zram_raw_slots(c) > O2N_CARD_BATCH);
        if (c->packed_log) {
            c->capacity *= 2;
        }
        o2n_cardlog_init(&c->log, c->capacity, c->log_bits, c->log_used);
    } else {
        for (unsigned i = 0; i < c->capacity; i++) {
            c->crc_or_next[i] = i + 1;
        }
    }
    z->card = c;
}

static uint32_t monotonic_seconds(const O2nZram *z, uint16_t now)
{
    return z->seconds ? z->seconds() : now;
}

static uint16_t recent_age(uint32_t now, uint32_t stamp)
{
    uint32_t age = now - stamp;
    return age < UINT16_MAX ? age : UINT16_MAX;
}

/* Unlike the hashed feedback sample, the card link survives collisions
   and a compression rejection that replaces the page cooldown tag. */
bool o2n_zram_recent_restore(const O2nZram *z, uint32_t index, uint16_t now, uint64_t left)
{
    if (!z->card || !z->card->links || index >= z->count) {
        return false;
    }
    const O2nCardLink *link = &z->card->links[index];
    return left > (192ull << 20) && link->restored &&
           recent_age(monotonic_seconds(z, now), link->stamp) < 12;
}

bool o2n_zram_raw_cold(O2nZram *z, uint64_t a, uint16_t now)
{
    O2nZramCard *c = z->card;
    O2nZramPage *p = page(z, a);
    if (!p || !c || !c->links ||
        (p->flags & (NEW_PAGE | FAST_REFAULT)) ||
        ((p->flags & (COOL | REJECT)) == COOL && (int16_t)(now - p->tag) < 0)) {
        return false;
    }
    uint32_t index = (uint32_t)(p - z->pages);
    const O2nCardLink *link = &c->links[index];
    /* A failed urgent compression attempt can replace the page's cooldown
       tag. Use the restore timestamp, the preceding cooldown tier, and the
       longest fast-refault extension when admitting a raw write. */
    unsigned tier = p->heat >= 4 ? 4 : p->heat ? p->heat - 1 : 0;
    unsigned quiet_seconds = (30u << tier) + O2N_PACK_REFAULT_MAX_S;
    return !o2n_heat_density(&z->heat_stats, index, now) &&
           (!link->restored || monotonic_seconds(z, now) - link->stamp >= quiet_seconds);
}

static void enqueue(O2nZramCard *c, uint32_t id, uint32_t now)
{
    O2nCardLink *link = &c->links[id - 1];
    /* A refault within 30 s can still be warm after the mandatory restore
       cooldown. Match the upstream two-minute window for the next save. */
    uint32_t age = now - link->stamp;
    link->warm = !c->warm_off && link->restored && (age <= 30 || (link->refault && age < 120));
    O2nCardQueue *q = &c->spill[link->warm];
    if (q->last) {
        c->links[q->last - 1].next = id;
    } else {
        q->first = id;
    }
    link->prev = q->last;
    link->next = 0;
    q->last = id;
}

static void unlink_page(O2nZramCard *c, uint32_t id)
{
    O2nCardLink *link = &c->links[id - 1];
    O2nCardQueue *q = &c->spill[link->warm];
    if (link->prev) {
        c->links[link->prev - 1].next = link->next;
    } else {
        q->first = link->next;
    }
    if (link->next) {
        c->links[link->next - 1].prev = link->prev;
    } else {
        q->last = link->prev;
    }
    link->prev = link->next = 0;
}

static void free_card_slot(O2nZramCard *c, uint32_t slot, unsigned bytes)
{
    if (slot >= c->capacity) {
        return;
    }
    if (c->log.nslots) {
        o2n_card_free_record(c, slot, bytes);
    } else {
        c->crc_or_next[slot] = c->free_slot;
        c->free_slot = slot;
    }
}

static unsigned card_slot(const O2nZramPage *p)
{
    return (p->slab - SLABS) * 256u + p->offset;
}

static bool card_page(const O2nZramPage *p, const O2nZramCard *c)
{
    return c && c->capacity <= O2N_CARD_SLOTS && p && p->bytes &&
           o2n_card_payload_valid(payload_bytes(p), c->slot_bytes) &&
           p->slab >= SLABS &&
           card_slot(p) < c->capacity;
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

static unsigned find_demand(const O2nZramCard *c, uint32_t id, unsigned count)
{
    unsigned i = 0;
    while (i < count && c->demands[i].id != id) {
        i++;
    }
    return i;
}

static void remove_demand(O2nZramCard *c, unsigned index, unsigned count)
{
    for (unsigned i = index + 1; i < count; i++) {
        o2n_memcpy(&c->demands[i - 1], &c->demands[i], sizeof(c->demands[i]));
    }
    __atomic_store_n(&c->demand_count, count - 1, __ATOMIC_RELEASE);
}

bool o2n_zram_card_request(O2nZram *z, uint64_t addr)
{
    O2nZramCard *c = z ? z->card : NULL;
    O2nZramPage *p = c && z->pages ? page(z, addr) : NULL;
    if (!card_page(p, c)) {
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
    unsigned count = __atomic_load_n(&c->demand_count, __ATOMIC_RELAXED);
    if (count > O2N_CARD_DEMANDS) {
        return false;
    }
    if (find_demand(c, id, count) < count) {
        c->merged++;
    } else if (count == O2N_CARD_DEMANDS) {
        c->full++; /* Completion wakes the caller to retry admission. */
    } else {
        c->demands[count].id = id;
        c->demands[count].queued_at = c->read_clock ? c->read_clock() : 0;
        __atomic_store_n(&c->demand_count, count + 1, __ATOMIC_RELEASE);
        o2n_card_signal(c, &c->work_seq);
    }
    return true;
}

static bool store(O2nZram *z, O2nZramPage *p, unsigned bytes, uint32_t now)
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
        enqueue(z->card, (uint32_t)(p - z->pages) + 1, now);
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
    if (!z->unmap) {
        return;
    }
    for (unsigned i = 0; z->spares > keep && i < SLABS; i++) {
        if (z->mapped[i] && !z->used[i]) {
            drop_empty(z, i);
        }
    }
}

bool o2n_zram_trim_normal(O2nZram *z, uint64_t left)
{
    if (!z) {
        return false;
    }
    unsigned before = z->spares;
    if (!o2n_zram_can_trim(left, before)) {
        return false;
    }
    trim_to(z, before - 1);
    return z->spares < before;
}

/* The caller holds the physical owner. Return only genuinely empty
   slabs and count an unmap only after it succeeds. */
static uint64_t trim_shortfall(O2nZram *z, uint64_t available, uint64_t need, unsigned keep)
{
    if (!z || z->spares <= keep || o2n_gb_phys_fits(available, need)) {
        return 0;
    }
    unsigned before = z->spares;
    uint64_t free = available;
    if (need > UINT64_MAX - O2N_GB_FAULT_RESERVE) {
        return 0;
    }
    uint64_t shortfall = need + O2N_GB_FAULT_RESERVE - free;
    uint64_t slabs = 1 + (shortfall - 1) / O2N_ZRAM_SLAB;
    trim_to(z, slabs < before - keep ? before - (unsigned)slabs : keep);
    return (uint64_t)(before - z->spares) * O2N_ZRAM_SLAB;
}

uint64_t o2n_zram_trim_for_map(O2nZram *z, uint64_t available, uint64_t need)
{
    return trim_shortfall(z, available, need, 0);
}

uint64_t o2n_zram_trim_pool(O2nZram *z, uint64_t available, uint64_t need)
{
    return trim_shortfall(z, available, need, O2N_ZRAM_SPARES);
}

void o2n_zram_trim(O2nZram *z)
{
    if (!z) {
        return;
    }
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
        for (unsigned j = 0; j < c->write_count && j < O2N_CARD_BATCH; j++) {
            if (c->writes[j].id == id) {
                c->writes[j].id = 0;
                break;
            }
        }
        if (p->slab == RAW_PENDING) {
            *raw_id(c, p->offset) = 0;
            /* The adaptive sampler uses nonzero timestamps to find live slots. */
            c->raw_stamp[p->offset] = 0;
            if (!__atomic_sub_fetch(&c->raw_pending, 1, __ATOMIC_RELAXED)) {
                __atomic_store_n(&c->raw_flush_at, 0, __ATOMIC_RELAXED);
            }
            p->bytes = 0;
            if (!--z->chunks) {
                o2n_zram_trim(z);
            }
            return;
        }
        if (p->slab >= SLABS) {
            free_card_slot(c, card_slot(p), payload_bytes(p));
            for (unsigned j = 0; j < O2N_CARD_STAGES; j++) {
                if (c->staged[j] == id) {
                    c->staged[j] = 0;
                    o2n_card_signal(c, &c->work_seq);
                }
            }
            unsigned count = __atomic_load_n(&c->demand_count, __ATOMIC_RELAXED);
            if (count > O2N_CARD_DEMANDS) {
                count = O2N_CARD_DEMANDS;
            }
            unsigned i = find_demand(c, id, count);
            if (i < count) {
                remove_demand(c, i, count);
                o2n_card_result(c);
            }
            __atomic_sub_fetch(&c->card_bytes, payload_bytes(p), __ATOMIC_RELAXED);
            if (!--z->chunks) {
                o2n_zram_trim(z);
            }
            p->bytes = 0;
            return;
        }
        if (c->links && !(p->flags & PIN)) {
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
    if (!data) {
        return 0;
    }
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

bool o2n_card_read_begin(O2nZram *z, O2nCardRead *r, uint32_t ahead)
{
    O2nZramCard *c = z ? z->card : NULL;
    if (!c || !r || !z->pages || z->count > O2N_ZRAM_MAX || c->read_id) {
        return false;
    }
    O2nCardDemand next = {0};
    unsigned count = __atomic_load_n(&c->demand_count, __ATOMIC_RELAXED);
    if (count > O2N_CARD_DEMANDS) {
        return false;
    }
    while (count) {
        next = c->demands[0];
        if (next.id && next.id <= z->count && !staged(c, next.id) &&
            card_page(&z->pages[next.id - 1], c)) {
            break;
        }
        remove_demand(c, 0, count--);
        o2n_card_result(c);
    }
    if (count) {
        bool space = c->speculative != 0;
        for (unsigned i = 0; i < O2N_CARD_STAGES; i++) {
            space |= c->staged[i] == 0;
        }
        if (!space) {
            return false;
        }
    }
    if (!count) {
        /* Leave room for two demand results, never chain speculation. */
        unsigned used = 0;
        for (unsigned i = 0; i < O2N_CARD_STAGES; i++) {
            used += !!c->staged[i];
        }
        if (used >= O2N_CARD_STAGES - 2 || c->disabled || c->speculative || o2n_heap_card_pending(c)) {
            return false;
        }
        next = (O2nCardDemand){.id = ahead};
    }
    uint32_t id = next.id;
    if (!id || id > z->count || staged(c, id)) {
        return false;
    }
    O2nZramPage *p = &z->pages[id - 1];
    if (!card_page(p, c)) {
        return false;
    }
    c->read_id = id;
    uint32_t slot = card_slot(p);
    *r = (O2nCardRead){id, slot, payload_bytes(p), c->crc_or_next[slot], next.queued_at, count != 0};
    return true;
}

bool o2n_card_read_finish(O2nZram *z, const O2nCardRead *r, bool ok)
{
    O2nZramCard *c = z ? z->card : NULL;
    if (!c || !r || !r->id || c->read_id != r->id) {
        return false;
    }
    c->read_id = 0;
    uint32_t id = r->id;
    unsigned count = __atomic_load_n(&c->demand_count, __ATOMIC_RELAXED);
    if (count > O2N_CARD_DEMANDS) {
        return false;
    }
    unsigned demand = find_demand(c, id, count);
    ok = ok && r->bytes && r->bytes <= sizeof(c->input);
    if (demand == count) {
        if (!ok || count) {
            c->rejected++;
            return false;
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
    if (demand < count) {
        remove_demand(c, demand, count);
        return true;
    }
    return false;
}

static bool spill_candidate(O2nZram *z, uint32_t idx, uint32_t now, bool urgent)
{
    if (!z->hot_backoff || urgent) {
        return true;
    }
    O2nHeat *h = &z->heat_stats;
    unsigned slot = idx % O2N_ZRAM_RECENT;
    uint16_t age = z->recent[slot].index == idx + 1 ?
                   recent_age(now, z->recent[slot].stamp) : 15;
    unsigned density = o2n_heat_density(h, idx, now);
    O2nHeatClass state = o2n_heat_class(false, false, true, density, age, false);
    h->samples[state]++;
    return state == O2N_HEAT_FROZEN;
}

/* A FIFO batch can make holes in many slabs and return no physical pages.
   Under pressure, prefer a complete slab within a bounded queue prefix.
   Only queued, unpinned data contributes to proof of complete coverage. */
static unsigned spill_slab(O2nZram *z, unsigned limit)
{
    enum { LOOKAHEAD = 64 };
    O2nZramCard *c = z->card;
    uint32_t ids[LOOKAHEAD];
    unsigned n = 0;
    for (unsigned q = 0; q < 2; q++) {
        for (uint32_t id = c->spill[q].first; id && id <= z->count && n < LOOKAHEAD;
             id = c->links[id - 1].next) {
            const O2nZramPage *p = &z->pages[id - 1];
            if (p->bytes && p->bytes <= c->slot_bytes && p->bytes <= O2N_ZRAM_LIMIT &&
                !(p->flags & PIN) && p->slab < SLABS && z->mapped[p->slab] &&
                p->offset + units(p->bytes) <= UNITS) {
                ids[n++] = id;
            }
        }
    }
    for (unsigned i = 0; i < n; i++) {
        unsigned slab = z->pages[ids[i] - 1].slab, count = 0, covered = 0;
        for (unsigned j = i; j < n && count < limit; j++) {
            const O2nZramPage *p = &z->pages[ids[j] - 1];
            if (p->slab == slab) {
                c->writes[count++].id = ids[j];
                covered += units(p->bytes);
            }
        }
        if (covered == z->used[slab]) {
            return count;
        }
    }
    return 0;
}

bool o2n_zram_card_begin_mode(O2nZram *z, uint16_t now, bool urgent, unsigned limit, bool reclaim)
{
    O2nZramCard *c = z ? z->card : NULL;
    if (!limit || !c || !c->links || !z->pages || z->count > O2N_ZRAM_MAX || !z->arena ||
        !c->slot_bytes || c->slot_bytes > sizeof(c->buffer) / O2N_CARD_BATCH ||
        c->capacity > O2N_CARD_SLOTS || z->disabled || c->disabled ||
        c->write_count || o2n_card_pending(c)) {
        return false;
    }
    bool log = c->log.nslots != 0;
    if (log ? c->log.taken >= c->capacity : c->free_slot >= c->capacity) {
        return false;
    }
    if (!log) {
        limit = 1;
    } else if (limit > O2N_CARD_BATCH) {
        limit = O2N_CARD_BATCH;
    }
    /* Keep the existing bounded heat scan. Exhaust the cold queue before
       looking at warm pages, including during urgent reclaim. */
    uint32_t id = c->spill[0].first ? c->spill[0].first : c->spill[1].first;
    bool queued = id != 0;
    unsigned count = 0;
    bool singles = c->packed_log && !c->log.free_pairs;
    for (unsigned i = 0; log && i < o2n_zram_raw_slots(c) && count < limit; i++) {
        uint32_t raw = *raw_id(c, i);
        if (raw && raw <= z->count && !(z->pages[raw - 1].flags & PIN) &&
            (!singles || payload_bytes(&z->pages[raw - 1]) <= o2n_card_stride(c))) {
            c->writes[count++].id = raw;
        }
    }
    if (!count && reclaim && !singles) {
        count = spill_slab(z, limit);
    }
    uint32_t stamp = monotonic_seconds(z, now);
    if (!count) {
        /* Fall back to FIFO when the lookahead cannot empty a slab. */
        uint32_t last = c->spill[!c->spill[0].first].last;
        for (unsigned scan = 0; id && count < limit && scan < O2N_CARD_BATCH; scan++) {
            if (id > z->count) {
                return false;
            }
            O2nZramPage *p = &z->pages[id - 1];
            if (!p->bytes || p->bytes > O2N_ZRAM_LIMIT || p->bytes > c->slot_bytes ||
                p->slab >= SLABS || (p->flags & PIN) || !z->mapped[p->slab] ||
                p->offset * O2N_ZRAM_UNIT + p->bytes > O2N_ZRAM_SLAB) {
                return false;
            }
            O2nCardLink *link = &c->links[id - 1];
            uint32_t next = id == last ? 0 : link->next;
            if (singles && p->bytes > o2n_card_stride(c)) {
                /* Rotate blocked entries within their heat class. Stop at
                   the original tail so a short queue is never scanned twice. */
                O2nCardQueue *q = &c->spill[link->warm];
                if (id != q->last) {
                    unlink_page(c, id);
                    link->prev = q->last;
                    c->links[q->last - 1].next = id;
                    q->last = id;
                }
            } else if (spill_candidate(z, id - 1, stamp, urgent)) {
                c->writes[count++].id = id;
            }
            id = next;
        }
    }
    if (!count) {
        z->heat_stats.card_deferred += queued;
        return false;
    }
    uint32_t first = c->free_slot;
    if (log && c->packed_log) {
        unsigned n = 0;
        for (unsigned i = 0; i < count; i++) {
            uint32_t id = c->writes[i].id, slot;
            if (o2n_card_take_record(c, payload_bytes(&z->pages[id - 1]), &slot)) {
                c->writes[n++] = (O2nCardWrite){.id = id, .slot = slot};
            }
        }
        count = n;
    } else if (log) {
        count = o2n_cardlog_take(&c->log, count, &first);
    } else {
        c->free_slot = c->crc_or_next[first];
    }
    for (unsigned i = 0; i < count; i++) {
        O2nCardWrite *w = &c->writes[i];
        O2nZramPage *p = &z->pages[w->id - 1];
        if (!c->packed_log) {
            w->slot = first + i;
        }
        w->bytes = payload_bytes(p);
        uint8_t *dst = c->buffer + i * c->slot_bytes;
        o2n_memcpy(dst, p->slab == RAW_PENDING ? raw_data(c, p->offset) : data(z, p), w->bytes);
        if (i + 1 < count) {
            o2n_memset(dst + w->bytes, 0, c->slot_bytes - w->bytes);
        }
    }
    c->write_count = count;
    c->write_reclaim = reclaim;
    return count != 0;
}

uint64_t o2n_zram_card_finish(O2nZram *z, bool durable)
{
    O2nZramCard *c = z ? z->card : NULL;
    if (!c || !c->write_count) {
        return 0;
    }
    uint64_t before = z->slabs;
    if (!durable) {
        c->disabled = true;
        __atomic_add_fetch(&c->card_io_errors, 1, __ATOMIC_RELAXED);
    }
    bool published = false;
    for (unsigned i = 0; i < c->write_count && i < O2N_CARD_BATCH; i++) {
        O2nCardWrite *w = &c->writes[i];
        uint32_t id = w->id;
        w->id = 0;
        O2nZramPage *p = id && id <= z->count && z->pages ? &z->pages[id - 1] : NULL;
        if (c->disabled || z->disabled || !p || (p->flags & PIN) ||
            !p->bytes || payload_bytes(p) != w->bytes ||
            (p->slab >= SLABS && p->slab != RAW_PENDING) ||
            w->slot >= c->capacity) {
            free_card_slot(c, w->slot, w->bytes);
            continue;
        }
        if (p->slab == RAW_PENDING) {
            uint64_t staged = c->raw_stamp[p->offset];
            uint64_t end = raw_stage_tick(c);
            if (staged && end >= staged) {
                o2n_card_measure(&c->residence, end - staged);
            }
        }
        /* Compaction can move the original while I/O runs. Release its
           current location, preserving the giveback bit and checksum. */
        z->chunks++;
        release(z, p);
        p->bytes = w->bytes == CHUNK ? UINT16_MAX : w->bytes;
        p->slab = SLABS + w->slot / 256;
        p->offset = w->slot % 256;
        c->crc_or_next[w->slot] = w->crc;
        if (w->bytes == CHUNK) {
            __atomic_add_fetch(&c->raw_spilled, 1, __ATOMIC_RELAXED);
        }
        __atomic_add_fetch(&c->spilled_chunks, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&c->card_bytes, w->bytes, __ATOMIC_RELAXED);
        published = true;
    }
    c->write_count = 0;
    if (published) {
        trim_to(z, c->write_reclaim ? 0 : card_spare_floor(z));
    }
    return before - z->slabs;
}

static O2nRecordWatch *watch_bucket(const O2nZram *z, uint64_t a)
{
    return z->audit->watch[(a >> O2N_GB_SHIFT) % O2N_WATCH_BUCKETS];
}

bool o2n_zram_watch(O2nZram *z, uint64_t addr, uint64_t source, const uint64_t pair[2])
{
    if (!z || !z->audit || !pair || !addr || (addr & 7) || !page(z, addr) || o2n_zram_out(z, addr) ||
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
    if (z && z->audit && addr && out) {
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
            if (z->card && z->card->links) {
                z->card->links[p - z->pages] = (O2nCardLink){0};
            }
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
    const O2nZramAudit *audit = z ? z->audit : NULL;
    if (!audit || !out) {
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
    if (!z || !z->audit || !a) {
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
    if (!p || !p->bytes || !z->map || !a || (a & (CHUNK - 1))) {
        return UINT32_MAX;
    }
    /* Decode privately first. The runtime's bounded raw LZ4 decoder uses
       only general registers, unlike the portlib's memmove fast path. */
    static uint8_t unpacked[CHUNK];
    const uint8_t *src;
    if (p->slab == RAW_PENDING) {
        if (!z->card || p->offset >= o2n_zram_raw_slots(z->card) ||
            *raw_id(z->card, p->offset) != (uint32_t)(p - z->pages) + 1) {
            return UINT32_MAX;
        }
        src = raw_data(z->card, p->offset);
    } else if (p->slab >= SLABS) {
        if (!card_page(p, z->card)) {
            return UINT32_MAX;
        }
        if (o2n_zram_card_request(z, a)) {
            return O2N_COMMIT_RC_CARD;
        }
        src = staged(z->card, (uint32_t)(p - z->pages) + 1);
    } else {
        src = z->arena && z->mapped[p->slab] && p->offset * O2N_ZRAM_UNIT + p->bytes <= O2N_ZRAM_SLAB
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
        audit->card = p->slab >= SLABS && p->slab != RAW_PENDING;
        audit->full = saved->page_id == index + 1;
        audit->before = audit->full ? saved->hash : p->tag;
        audit->save_id = audit->full ? saved->event : 0;
    }
    bool raw = p->bytes == UINT16_MAX && p->slab >= SLABS;
    const uint8_t *decoded = raw ? src : unpacked;
    bool valid = src && (raw || (p->bytes <= O2N_ZRAM_LIMIT &&
                 o2n_lz4_decompress(src, p->bytes, unpacked, CHUNK) == (long)CHUNK));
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
    uint32_t stamp = monotonic_seconds(z, now);
    bool from_card = p->slab >= SLABS && p->slab != RAW_PENDING;
    if ((z->hot_backoff || z->card) && (fault || from_card)) {
        o2n_heat_touch(&z->heat_stats, index, now, from_card ? 4 : 2);
    }
    if (z->hot_backoff && (fault || from_card)) {
        if (from_card) {
            z->heat_stats.card_back++;
            p->flags |= FAST_REFAULT;
            if (p->heat < 1) {
                p->heat = 1;
            }
        }
    }
    /* The per-page card link also tracks saves still in RAM. Its timestamp
       survives collisions in the direct-mapped RAM-only sample table. */
    O2nCardLink *link = z->card && z->card->links ? &z->card->links[index] : NULL;
    uint16_t age = UINT16_MAX;
    if (fault && (link || z->recent[slot].index == index + 1)) {
        age = recent_age(stamp, link ? link->stamp : z->recent[slot].stamp);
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
    if (link) {
        link->restored = true;
        link->refault = stamp - link->stamp <= 30;
        link->stamp = stamp;
    }
    release(z, p);
    /* The slot offset is free only after release. Unknown ages, slow
       faults and explicit restores break the consecutive fault streak. */
    if (age <= O2N_PACK_YOUNG_S) {
        if (p->fast_streak < 3) {
            p->fast_streak++;
        }
        p->refault_seconds = (uint8_t)age;
#ifdef __SWITCH__
        uint64_t ms = armGetSystemTick() / 19200;
        now = (uint16_t)(ms / 1000);
        p->slab = ms % 1000;
#else
        p->slab = 0;
#endif
    } else {
        p->fast_streak = 0;
        p->refault_seconds = 0;
    }
    p->flags &= ~TIER;
    cool(p, now);
    uint32_t event = o2n_gb_event(a, CHUNK, O2N_GB_RESTORE);
    if (audit) {
        audit->restore_id = event;
    }
    z->faults += fault;
    return 0;
}

static O2nReclaimResult save_impl(O2nZram *z, O2nGiveback *g, uint64_t a,
                                  uint16_t now, const O2nReclaimOps *ops,
                                  bool hashed, uint64_t hash, O2nRawSpill *raw)
{
    bool cold = z && z->card && o2n_zram_raw_cold(z, a, now);
    unsigned pending_limit = raw ? o2n_raw_stage_limit(raw) : 0;
    bool candidate = raw && raw->pass_left && raw->window_left && cold;
    O2nRawReject reason = candidate ? o2n_card_raw_admission(z->card, raw) : O2N_RAW_QUOTA;
    bool raw_cold = reason == O2N_RAW_REJECTIONS;
    if (!z || !z->arena || !z->map || (z->card && !z->card->links) || !g || !g->bits ||
        !ops || !ops->plain || !ops->protect || !ops->all_zero || !ops->unmap ||
        !a || (a & (CHUNK - 1)) || a - g->base >= g->size ||
        !o2n_zram_sample_eligible(z, a, now, raw_cold) || o2n_gb_is_out(g, a) || !ops->plain(a, CHUNK)) {
        return O2N_RECLAIM_BUSY;
    }
    O2nZramPage *p = page(z, a);
    if (!p) {
        return O2N_RECLAIM_BUSY;
    }
    p->flags &= ~(COOL | REJECT | NEW_PAGE | FAST_REFAULT);
    const uint8_t *src = (const uint8_t *)(uintptr_t)a;
    uint64_t before = hashed ? hash : o2n_gb_hash(src, CHUNK);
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
    uint32_t stamp = monotonic_seconds(z, now);
    bool staged_cold_raw = false;
    if (!zero) {
        int bytes = LZ4_compress_fast_extState(&stream, (const char *)src, (char *)scratch,
                                               CHUNK, sizeof(scratch), 2);
        /* A retry of the same incompressible page is not new demand. */
        if (bytes <= 0 && !(p->flags & TIER)) {
            z->incomp_chunks++;
        }
        bool fallback = false, denied = false;
        if (bytes > 0) {
            bool valid = LZ4_decompress_safe((const char *)scratch, (char *)check, bytes, CHUNK) == CHUNK;
            verified = valid ? o2n_gb_hash(check, CHUNK) : 0;
            if (!valid || verified != before) {
                stage = O2N_CHECK_DECODE;
                goto race;
            }
            p->tag = (uint16_t)before;
            uint64_t before_denied = z->slab_denied;
            fallback = !store(z, p, bytes, stamp);
            denied = z->slab_denied != before_denied;
        }
        /* A full or guarded slab must not prevent a pressure spill. The
           preallocated raw batch keeps a complete copy even if SD fails. */
        unsigned slot = UINT_MAX;
        if (bytes <= 0 && raw_cold) {
            reason = o2n_card_raw_admission(z->card, raw);
            raw_cold = reason == O2N_RAW_REJECTIONS;
        }
        if ((bytes <= 0 && raw_cold) || fallback) {
            slot = raw_slot(z->card, fallback, fallback ? (unsigned)bytes : CHUNK, pending_limit);
        }
        bool emergency = false;
        if (fallback && slot != UINT_MAX) {
            O2nZramCard *c = z->card;
            uint32_t used = c->log.taken + c->raw_pending * (c->packed_log ? 2u : 1u);
            emergency = used >= c->capacity * 3 / 4;
            if (o2n_card_pending(c) || (emergency && (!cold || (!denied && !c->raw_emergency)))) {
                __atomic_add_fetch(&c->fallback_denied, 1, __ATOMIC_RELAXED);
                slot = UINT_MAX;
            }
        }
        if (slot != UINT_MAX) {
            O2nZramCard *c = z->card;
            uint8_t *staged = raw_data(c, slot);
            /* Preserve the verified LZ4 payload on packed logs. */
            bool packed = fallback && c->packed_log;
            if (packed) {
                o2n_memcpy(staged, scratch, bytes);
                verified = o2n_lz4_decompress(staged, bytes, check, CHUNK) == CHUNK
                               ? o2n_gb_hash(check, CHUNK) : 0;
            } else {
                o2n_memcpy(staged, src, CHUNK);
                verified = o2n_gb_hash(staged, CHUNK);
            }
            if (verified != before) {
                goto race;
            }
            c->raw_stamp[slot] = raw_stage_tick(c);
            if (!fallback) {
                __atomic_store_n(&c->raw_flush_at, pending_limit, __ATOMIC_RELAXED);
            }
            *raw_id(c, slot) = (uint32_t)(p - z->pages) + 1;
            unsigned depth = __atomic_add_fetch(&c->raw_pending, 1, __ATOMIC_RELAXED);
            if (depth > z->raw_peak) {
                z->raw_peak = depth;
            }
            p->slab = RAW_PENDING;
            p->offset = slot;
            p->bytes = packed ? bytes : UINT16_MAX;
            p->tag = (uint16_t)before;
            z->chunks++;
            staged_cold_raw = !fallback;
            if (fallback) {
                __atomic_add_fetch(&c->fallback_chunks, 1, __ATOMIC_RELAXED);
                if (emergency) {
                    __atomic_add_fetch(&c->emergency_chunks, 1, __ATOMIC_RELAXED);
                }
            }
        } else if (fallback) {
            z->store_failures++;
            z->failures++;
            return ops->protect(a, CHUNK, true) ? O2N_RECLAIM_RESTORE_FAILED : O2N_RECLAIM_NOT_ZERO;
        } else if (bytes <= 0) {
            if (candidate) {
                o2n_raw_reject(z->raw_rejected, raw_cold ? O2N_RAW_STAGE_FULL : reason);
            }
            unsigned tier = (p->flags & TIER) >> 3;
            z->skips++;
            z->repeats += tier != 0;
            p->tag = (uint16_t)(now + (tier == 0 ? 60 : tier == 1 ? 300 : 1800));
            p->flags = (p->flags & ~TIER) | COOL | REJECT | ((tier < 2 ? tier + 1 : 2) << 3);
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
        if (staged_cold_raw) {
            o2n_raw_spill_spend(raw);
        }
        if (!zero) {
            uint32_t index = (uint32_t)(p - z->pages);
            z->heat_stats.cold_saves++;
            z->heat_stats.cold_bytes += payload_bytes(p);
            z->recent[index % O2N_ZRAM_RECENT].index = index + 1;
            z->recent[index % O2N_ZRAM_RECENT].stamp = stamp;
        }
        if (z->card) {
            O2nCardLink *link = &z->card->links[p - z->pages];
            link->restored = false;
            link->stamp = stamp;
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
    if (raw) {
        z->raw_rejected[O2N_RAW_CHANGED]++;
    }
    z->races++;
    cool(p, now);
    return ops->protect(a, CHUNK, true) ? O2N_RECLAIM_RESTORE_FAILED : O2N_RECLAIM_NOT_ZERO;
}

O2nReclaimResult o2n_zram_save(O2nZram *z, O2nGiveback *g, uint64_t a,
                               uint16_t now, const O2nReclaimOps *ops)
{
    return save_impl(z, g, a, now, ops, false, 0, NULL);
}

O2nReclaimResult o2n_zram_save_kept(O2nZram *z, O2nGiveback *g, const O2nGbKeep *k,
                                    uint64_t a, uint16_t now, const O2nReclaimOps *ops)
{
    if (!k || !k->bits || !k->reused || !o2n_gb_kept_valid(k, g, a, CHUNK) ||
        o2n_gb_kept_reused(k, g, a, CHUNK) || !o2n_zram_retire_pool_pin(z, a) ||
        !o2n_zram_eligible(z, a, now) ||
        !o2n_zram_mature_mode(z, a, now, false, true)) {
        return O2N_RECLAIM_BUSY;
    }
    return o2n_zram_save(z, g, a, now, ops);
}

O2nReclaimResult o2n_zram_save_hashed(O2nZram *z, O2nGiveback *g, uint64_t a,
                                     uint16_t now, const O2nReclaimOps *ops, uint64_t hash,
                                     O2nRawSpill *raw)
{
    return save_impl(z, g, a, now, ops, true, hash, raw);
}

uint32_t o2n_zram_back(O2nZram *z, O2nGiveback *g, uint64_t addr, uint64_t size,
                       uint32_t (*back)(uint64_t, bool))
{
    return o2n_zram_back_ex(z, g, addr, size, back, false);
}

static uint32_t back_range(O2nZram *z, O2nGiveback *g, uint64_t addr, uint64_t size,
                           uint32_t (*back)(uint64_t, bool), bool ipc_small,
                           uint32_t (*pool_back)(uint64_t, O2nPoolStats *), O2nPoolStats *pool)
{
    if (pool) {
        pool->need_bytes = 0;
    }
    if (!z || !z->chunks || !size || size > UINT64_MAX - addr) {
        return 0;
    }
    if (!g || (pool ? !pool_back : !back)) {
        return UINT32_MAX;
    }
    uint64_t lo = addr < z->base ? z->base : addr;
    uint64_t hi = z->base + (uint64_t)z->count * O2N_GB_CHUNK;
    if (hi > addr + size) {
        hi = addr + size;
    }
    lo &= ~(CHUNK - 1);
    /* Count under the physical owner on every attempt. Deferred zero pages
       share the giveback bitmap but do not need restoring for a pool pin. */
    if (pool) {
        for (uint64_t a = lo; a < hi; a += CHUNK) {
            if (o2n_zram_out(z, a)) {
                pool->need_bytes += CHUNK;
            }
        }
    }
    for (uint64_t a = lo; a < hi; a += CHUNK) {
        if (o2n_zram_out(z, a)) {
            /* The gate authorizes larger spans only for bounded sync IPC.
               An incomplete giveback range cannot establish that bound. */
            bool allowed = size <= O2N_GB_IPC_SMALL_MAX ||
                           (addr >= g->base && size <= g->size && addr - g->base <= g->size - size &&
                            size <= O2N_GB_IPC_SYNC_MAX - (addr & (O2N_GB_CHUNK - 1)));
            uint32_t rc = pool ? pool_back(a, pool) : back(a, ipc_small && allowed);
            if (rc) {
                return rc;
            }
            if (pool) {
                pool->need_bytes -= CHUNK;
            }
            uint64_t bytes = o2n_gb_forget(g, a, O2N_GB_CHUNK);
            __atomic_add_fetch(&g->taken, bytes, __ATOMIC_RELAXED);
        }
    }
    return 0;
}

uint32_t o2n_zram_back_ex(O2nZram *z, O2nGiveback *g, uint64_t addr, uint64_t size,
                          uint32_t (*back)(uint64_t, bool), bool ipc_small)
{
    return back_range(z, g, addr, size, back, ipc_small, NULL, NULL);
}

uint32_t o2n_zram_back_pool(O2nZram *z, O2nGiveback *g, uint64_t addr, uint64_t size,
                            uint32_t (*back)(uint64_t, O2nPoolStats *), O2nPoolStats *pool)
{
    return back_range(z, g, addr, size, NULL, false, back, pool);
}
