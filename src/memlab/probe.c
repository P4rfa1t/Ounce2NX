/* Real giveback, compression, SD publication and demand restore on private pages. */
#include "lab.h"
#include "o2n/zram_pool.h"
#include <stdlib.h>
#ifdef __SWITCH__
#include <unistd.h>
#endif
#include <string.h>

#define PAGES (LAB_PROBE / O2N_GB_CHUNK)
static O2nZram pool;
static O2nZramPage pages[PAGES];
static O2nGiveback gb;
static uint64_t bits[(PAGES + 63) / 64];
static uint8_t reference[O2N_GB_CHUNK];

static bool plain(uint64_t a, uint64_t n)
{
    return n == O2N_GB_CHUNK && a - pool.base < LAB_PROBE && !o2n_gb_is_out(&gb, a);
}

/* There is only one writer and the private probe never hands its pointers out. */
static uint32_t protect(uint64_t a, uint64_t n, bool writable)
{
    (void)writable;
    return !plain(a, n);
}

static int zero(const void *p, size_t n)
{
    const uint8_t *data = p;
    for (size_t i = 0; i < n; i++) if (data[i]) return 0;
    return 1;
}

static void pattern(uint8_t *dst, unsigned i, uint32_t seed)
{
    uint32_t x = seed ^ (i * 2654435761u);
    memset(dst, i + 1, O2N_GB_CHUNK);
    /* Include incompressible pages and records on both sides of 32 KiB. */
    unsigned count = (i % 4 == 3) ? O2N_GB_CHUNK : (i % 3) * 19000;
    for (unsigned n = 0; n < count; n++) {
        x = x * 1664525u + 1013904223u;
        dst[n] = x >> 24;
    }
}

static bool spill(FILE *disk, const O2nLabOps *ops, unsigned *written)
{
    O2nZramCard *c = pool.card;
    if (!o2n_zram_card_begin_mode(&pool, 640, true, O2N_CARD_BATCH, true)) return true;
    bool ok = true;
    unsigned count = c->write_count;
    for (unsigned k = 0; k < count && ok; k++) {
        O2nCardWrite *w = &c->writes[k];
        uint8_t *src = c->buffer + k * c->slot_bytes;
        w->crc = o2n_zram_card_crc(src, w->bytes);
        ok = fseek(disk, w->slot * o2n_card_stride(c), SEEK_SET) == 0 &&
             fwrite(src, 1, w->bytes, disk) == w->bytes;
        ops->log("sd_write", w->id - 1, w->bytes, !ok);
    }
    ok = ok && !fflush(disk);
#ifdef __SWITCH__
    if (ok) ok = fsync(fileno(disk)) == 0;
#endif
    o2n_zram_card_finish(&pool, ok);
    ops->log("sd_publish", count, pool.card->card_bytes, !ok);
    if (ok) *written += count;
    return ok;
}

bool o2n_lab_probe(uint64_t base, FILE *disk, const O2nLabOps *ops, uint32_t seed)
{
    O2nZramCardStorage *storage = calloc(1, o2n_zram_card_storage_bytes(PAGES, O2N_CARD_LAYOUT_LOG));
    if (!storage) return false;
    memset(&pool, 0, sizeof(pool));
    memset(pages, 0, sizeof(pages));
    memset(bits, 0, sizeof(bits));
    memset(&gb, 0, sizeof(gb));
    pool.base = base;
    pool.arena = base + LAB_PROBE;
    pool.pages = pages;
    pool.count = PAGES;
    pool.map = ops->map;
    pool.unmap = ops->unmap;
    O2nReclaimOps reclaim = {plain, protect, ops->unmap, zero};
    o2n_zram_card_init(&pool, &storage->card, storage->links, 2);
    bool ok = pool.card && o2n_gb_init(&gb, base, LAB_PROBE, bits);
    unsigned written = 0, restored = 0;
    if (!ok || ops->map(base, LAB_PROBE)) {
        free(storage);
        return false;
    }
    o2n_zram_track(&pool, base, LAB_PROBE);
    for (unsigned i = 0; i < PAGES && ok; i++) {
        uint64_t a = base + i * O2N_GB_CHUNK;
        pattern((void *)(uintptr_t)a, i, seed);
        O2nReclaimResult result = o2n_zram_save(&pool, &gb, a, 600, &reclaim);
        ops->log("zram_save", i, pages[i].bytes, result);
        if (result != O2N_RECLAIM_DONE && result != O2N_RECLAIM_NOT_ZERO && result != O2N_RECLAIM_BUSY) ok = false;
        if (ok && i % 16 == 15) ok = spill(disk, ops, &written);
    }
    for (unsigned i = 0; i < PAGES && ok; i++) {
        uint64_t a = base + i * O2N_GB_CHUNK;
        if (o2n_gb_is_out(&gb, a)) {
            if (o2n_zram_card_request(&pool, a)) {
                O2nCardRead r;
                O2nZramCard *c = pool.card;
                if (!o2n_card_read_begin(&pool, &r, 0) || !r.demand) {
                    ok = false;
                    break;
                }
                bool read_ok = !fseek(disk, r.slot * o2n_card_stride(c), SEEK_SET) &&
                               fread(c->input, 1, r.bytes, disk) == r.bytes &&
                               o2n_zram_card_crc(c->input, r.bytes) == r.crc;
                ok = o2n_card_read_finish(&pool, &r, read_ok) && read_ok;
                ops->log("sd_read_crc", i, r.bytes, !ok);
                if (!ok) break;
            }
            uint32_t rc = o2n_zram_restore(&pool, a, 660, true);
            ops->log("restore", i, O2N_GB_CHUNK, rc);
            if (rc || o2n_gb_forget(&gb, a, O2N_GB_CHUNK) != O2N_GB_CHUNK) {
                ok = false;
                break;
            }
            restored++;
        }
        pattern(reference, i, seed);
        ok = !memcmp(reference, (void *)(uintptr_t)a, sizeof(reference));
        ops->log("verify", i, sizeof(reference), !ok);
    }
    ok = ok && written && restored && !gb.out && !pool.chunks && !pool.slabs &&
         !pool.card->log.taken && !o2n_card_pending(pool.card);
    /* On failure only touch mappings still owned by the probe. */
    for (unsigned i = 0; i < PAGES; i++) {
        uint64_t a = base + i * O2N_GB_CHUNK;
        if (!o2n_gb_is_out(&gb, a) && ops->unmap(a, O2N_GB_CHUNK)) ok = false;
    }
    for (unsigned i = 0; i < O2N_ZRAM_SLABS; i++) {
        if (pool.mapped[i] && ops->unmap(pool.arena + i * O2N_ZRAM_SLAB, O2N_ZRAM_SLAB)) ok = false;
    }
    ops->log("probe_end", written, restored * O2N_GB_CHUNK, !ok);
    free(storage);
    pool.card = NULL;
    return ok;
}
