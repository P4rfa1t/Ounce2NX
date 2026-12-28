#include "ledger_sources.h"
#include "o2n/cardq.h"
/* RomFS reads on game threads (GAME_THREAD_OBJS: -mgeneral-regs-only, no
   libnx or libc state). See o2n/romfs_io.h. */

#ifndef O2N_ROMFS_HOST_TEST
#include <switch/arm/counter.h>
#include <switch/arm/tls.h>
#include <switch/kernel/svc.h>
#include <switch/types.h>
#endif

#include "o2n/gate.h"
#include "o2n/ipc.h"
#include "o2n/log.h"
#include "o2n/romfs_io.h"
#include "o2n/spin.h"
#include "o2n/util.h"
#include "romfs_ahead.h"

#define MAGIC_SFCI 0x49434653u
#define IPC_BUFFER 0x100
_Static_assert(IPC_BUFFER == O2N_ROMFS_MSG_SIZE, "one message buffer size");
#define FS_PATH_BUF 0x301 /* FS_MAX_PATH: the path buffer IFileSystem takes */

/* Unusual reads logged, each kind up to this many times. */
#define ODD_LOGS 8

static const O2nRomfsHandle *g_packed;
static uint64_t g_packed_size;
static const O2nRomfsView *g_view;

/* Separate read-ahead keys for direct guest reads and private v2 scratch.
   Each layer has its own chunk numbering, starting at zero. */
#define DIRECT_BASE UINT32_MAX
#define DIRECT_DELTA (UINT32_MAX - 1u)
#define BLOCK_BASE (UINT32_MAX - 2u)
#define BLOCK_DELTA (UINT32_MAX - 3u)

typedef struct {
    O2nSpin busy;
    O2nRomfsReader reader;
    const O2nRomfsHandle *handle;
    O2nAheadPeak *request;
    uint64_t physical_size;
    uint32_t entry, error;
} BlockSlot;

static BlockSlot g_slots[2][2]; /* layer, then scratch owner */
static bool physical_read(void *ctx, uint64_t off, void *dst, size_t size);

/* A packed chunk can contain several interleaved streams. */
#define O2N_RA_STREAMS 4u
#define O2N_RA_WINDOW (256u << 10)
#define O2N_RA_GAP (16u << 10)

typedef struct {
    uint64_t key, next, start, stamp;
    uint32_t valid, forward, useful;
} O2nRomfsStream;

typedef struct {
    O2nRomfsStream stream[O2N_RA_STREAMS];
    uint64_t clock;
    uint64_t hits, partial_hits, prefetches, coalesced_bytes, lowmem_bypasses, evictions;
} O2nRomfsStreams;

typedef struct {
    uint32_t slot, skip, cached, fetch;
} O2nRomfsWindow;

static void o2n_romfs_forget(O2nRomfsStreams *a, uint32_t entry)
{
    for (unsigned i = 0; i < O2N_RA_STREAMS; i++) {
        O2nRomfsStream *s = &a->stream[i];
        if (entry == UINT32_MAX || s->key >> 32 == entry) {
            if (s->valid) {
                __atomic_fetch_add(&a->evictions, 1, __ATOMIC_RELAXED);
            }
            s->valid = 0;
            s->stamp = 0;
        }
    }
}

/* Under the reader try-lock. Consume any cached prefix before overwriting
   the same slot. Publish a refill only after a complete successful read. */
static O2nRomfsWindow o2n_romfs_window(O2nRomfsStreams *a, uint64_t key, uint64_t off,
                                       uint64_t left, uint64_t size, uint64_t asked)
{
    O2nRomfsWindow w = {0};
    if (!size || size > left || asked >= O2N_RA_WINDOW || size >= O2N_RA_WINDOW) {
        return w;
    }
    unsigned victim = 0, match = O2N_RA_STREAMS;
    uint64_t gap = 65537;
    for (unsigned i = 0; i < O2N_RA_STREAMS; i++) {
        O2nRomfsStream *s = &a->stream[i];
        if (s->stamp < a->stream[victim].stamp) {
            victim = i;
        }
        if (!s->stamp || s->key != key) {
            continue;
        }
        if (off >= s->start && off - s->start < s->valid) {
            /* Interleaved streams can overlap. Prefer a full hit over
               refilling the short tail of the first matching window. */
            uint32_t skip = (uint32_t)(off - s->start);
            uint32_t cached = s->valid - skip;
            if (cached > w.cached) {
                match = i;
                w.skip = skip;
                w.cached = cached;
                if (cached >= size) {
                    w.cached = (uint32_t)size;
                    break;
                }
            }
            continue;
        }
        /* Permit a wider stride only after a confirmed forward stream. */
        uint64_t limit = s->forward >= 2 ? 65536 : O2N_RA_GAP;
        if (!w.cached && off >= s->next && off - s->next <= limit && off - s->next < gap) {
            gap = off - s->next;
            match = i;
        }
    }
    w.slot = match == O2N_RA_STREAMS ? victim : match;
    O2nRomfsStream *s = &a->stream[w.slot];
    if (match == O2N_RA_STREAMS || off < s->next) {
        s->forward = 0;
        s->useful = 0;
    } else if (s->forward < 8) {
        s->forward++;
    }
    s->stamp = ++a->clock;
    s->next = off + size;
    if (match == O2N_RA_STREAMS) {
        if (s->valid) {
            __atomic_fetch_add(&a->evictions, 1, __ATOMIC_RELAXED);
        }
        s->key = key;
        s->valid = 0;
        return w;
    }
    if (w.cached) {
        if (s->useful < O2N_RA_WINDOW) {
            s->useful += w.cached;
        }
        __atomic_fetch_add(&a->coalesced_bytes, w.cached, __ATOMIC_RELAXED);
    }
    if (w.cached == size) {
        __atomic_fetch_add(&a->hits, 1, __ATOMIC_RELAXED);
    } else {
        if (w.cached) {
            __atomic_fetch_add(&a->partial_hits, 1, __ATOMIC_RELAXED);
        }
        if (left > size) {
            left -= w.cached;
            /* Avoid another full refill after consuming very little of
               the previous speculative window. Never truncate demand. */
            uint32_t window = O2N_RA_WINDOW;
            if (s->valid && s->useful < s->valid / 4 && !w.cached) {
                window = 65536;
                if (size - w.cached > window) {
                    window = (uint32_t)(size - w.cached);
                }
            }
            s->useful = 0;
            w.fetch = left < window ? (uint32_t)left : window;
            s->start = off + w.cached;
            s->valid = 0;
        }
    }
    return w;
}

/* Advisory cache. Contended reads use the ordinary IFile path without
   waiting for a speculative IPC on another game thread. */
static O2nSpin g_ahead_lock = O2N_SPIN_INIT;
static O2nRomfsStreams g_ahead;
static uint32_t g_forget_pending;
_Static_assert(O2N_RA_STREAMS * O2N_RA_WINDOW == O2N_ROMFS_AHEAD_CAP &&
               O2N_ROMFS_AHEAD_CAP <= (1u << 20), "RomFS read-ahead budget");
static _Alignas(4096) uint8_t g_ahead_bytes[O2N_ROMFS_AHEAD_CAP];
/* The game's own RomFS (image 0), and every image served by number, for
   the recent-read log. */
static O2nRomfsServe g_base;
static O2nRomfsServe *g_serves[O2N_ROMFS_IMAGES] = {&g_base};
/* The base game's per-entry state of files opened when first read
   (o2n_romfs_io_set_lazy), for o2n_romfs_io_lazy_close. */
static O2nRomfsLazy *g_base_lazy;
static uint32_t g_short_logged, g_pad_logged, g_end_logged, g_touched;
static uint64_t g_reads, g_bytes;
static uint64_t g_read_ticks, g_read_max; /* time in reads; the longest since asked */
/* The overlay pack (o2n/romfs.h), base game only: its ranges, its file
   object, which ranges were read already (each one's first read is
   logged), bytes served. */
static const O2nRovl *g_ovl;
static uint32_t g_novl;
static O2nRomfsHandle g_ovl_pack;
static uint8_t g_ovl_seen[O2N_ROVL_MAX];
static uint64_t g_ovl_bytes;
/* Files opened when first read, of every image: under g_lazy_lock, which
   file each open slot holds (z NULL: free) and the image it belongs to,
   where the sweep for one to close goes on, and the opens and closes so
   far. */
typedef struct {
    const O2nRomfsServe *s;
    O2nRomfsLazy *z;
} Slot;
static O2nSpin g_lazy_lock = O2N_SPIN_INIT;
static Slot g_slot[O2N_ROMFS_LAZY_OPEN];
static uint32_t g_hand, g_lazy_opens, g_lazy_closes, g_open_failed;

/* Recent reads, a ring indexed by a running count; seq is the count + 1 of
   the read an entry holds, written last, so a reader can skip an entry
   that is being rewritten. off holds the image number in its top byte. */
typedef struct {
    uint64_t addr, off;
    uint32_t size, seq;
} Recent;
#define RECENT_IMAGE_SHIFT 56
static Recent g_recent[O2N_ROMFS_RECENT];
static const char *name_of(const O2nRomfsServe *s, uint32_t entry);
static uint32_t g_recent_next;

static void note_recent(uint32_t image, uint64_t off, uint64_t addr, uint64_t size)
{
    uint32_t n = __atomic_fetch_add(&g_recent_next, 1, __ATOMIC_RELAXED);
    Recent *r = &g_recent[n % O2N_ROMFS_RECENT];
    __atomic_store_n(&r->seq, 0, __ATOMIC_RELAXED);
    r->addr = addr;
    r->off = off | ((uint64_t)image << RECENT_IMAGE_SHIFT);
    r->size = size > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)size;
    __atomic_store_n(&r->seq, n + 1, __ATOMIC_RELEASE);
}

static void log_one_recent(const char *why, uint32_t ago, const Recent *r)
{
    uint32_t image = (uint32_t)(r->off >> RECENT_IMAGE_SHIFT);
    uint64_t off = r->off & ((1ull << RECENT_IMAGE_SHIFT) - 1);
    const O2nRomfsServe *s =
        image < O2N_ROMFS_IMAGES ? __atomic_load_n(&g_serves[image], __ATOMIC_ACQUIRE) : NULL;
    const O2nRomfsImage *img = s ? __atomic_load_n(&s->img, __ATOMIC_ACQUIRE) : NULL;
    char which[32] = "";
    if (image) {
        o2n_snprintf(which, sizeof(which), " of DLC image %u", image);
    }
    O2nRomfsSpan sp;
    if (img && o2n_romfs_span(img, off, r->size ? r->size : 1, &sp) &&
        sp.kind == O2N_ROMFS_SPAN_FILE) {
        O2N_INFO("romfs: %s read %u reads ago: 0x%x bytes of %s%s at +0x%lx into 0x%lx..0x%lx",
                 why, ago, r->size, name_of(s, img->files[sp.file].entry), which,
                 (unsigned long)sp.file_off, (unsigned long)r->addr,
                 (unsigned long)(r->addr + r->size));
    } else {
        O2N_INFO("romfs: %s read %u reads ago: 0x%x bytes at image 0x%lx%s (not file data) into "
                 "0x%lx..0x%lx",
                 why, ago, r->size, (unsigned long)off, which, (unsigned long)r->addr,
                 (unsigned long)(r->addr + r->size));
    }
}

void o2n_romfs_io_log_recent(uint64_t lo, uint64_t hi, uint32_t max, uint32_t latest)
{
    if (!__atomic_load_n(&g_base.img, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&g_recent_next, __ATOMIC_ACQUIRE)) {
        return;
    }
    uint32_t next = __atomic_load_n(&g_recent_next, __ATOMIC_ACQUIRE);
    uint32_t have = next < O2N_ROMFS_RECENT ? next : O2N_ROMFS_RECENT;
    uint32_t shown = 0;
    for (uint32_t ago = 1; ago <= have && shown < max; ago++) {
        uint32_t n = next - ago;
        Recent r = g_recent[n % O2N_ROMFS_RECENT];
        if (__atomic_load_n(&g_recent[n % O2N_ROMFS_RECENT].seq, __ATOMIC_ACQUIRE) != n + 1 ||
            r.seq != n + 1) {
            continue;
        }
        if (r.addr < hi && r.addr + r.size > lo) {
            log_one_recent("nearby", ago, &r);
            shown++;
        }
    }
    O2N_INFO("romfs: %u of the last %u reads wrote into 0x%lx..0x%lx", shown, have,
             (unsigned long)lo, (unsigned long)hi);
    for (uint32_t ago = 1; ago <= have && ago <= latest; ago++) {
        uint32_t n = next - ago;
        Recent r = g_recent[n % O2N_ROMFS_RECENT];
        if (r.seq == n + 1) {
            log_one_recent("latest", ago, &r);
        }
    }
}

void o2n_romfs_io_stats(uint64_t *reads, uint64_t *bytes)
{
    *reads = __atomic_load_n(&g_reads, __ATOMIC_RELAXED);
    *bytes = __atomic_load_n(&g_bytes, __ATOMIC_RELAXED);
}

uint64_t o2n_romfs_io_ticks(void)
{
    return __atomic_load_n(&g_read_ticks, __ATOMIC_RELAXED);
}

uint64_t o2n_romfs_io_take_max(void)
{
    return __atomic_exchange_n(&g_read_max, 0, __ATOMIC_RELAXED);
}

void o2n_romfs_io_files(uint32_t *read, uint32_t *total)
{
    const O2nRomfsImage *img = __atomic_load_n(&g_base.img, __ATOMIC_ACQUIRE);
    *read = __atomic_load_n(&g_touched, __ATOMIC_RELAXED);
    *total = img ? img->file_count : 0;
}

O2nRomfsServe *o2n_romfs_io_base(void)
{
    return &g_base;
}

void o2n_romfs_io_set(const O2nRomfsImage *img, const O2nRomfsHandle *handles,
                      const char *const *names, O2nRomfsFileStat *stats)
{
    o2n_memset(&g_ahead, 0, sizeof(g_ahead));
    g_base.handles = handles;
    g_base.names = names;
    g_base.stats = stats;
    __atomic_store_n(&g_base.img, img, __ATOMIC_RELEASE);
}

static uint64_t g_scratch_bytes;

uint64_t o2n_ledger_romfs(void)
{
    return __atomic_load_n(&g_scratch_bytes, __ATOMIC_ACQUIRE);
}

void o2n_romfs_io_init_image(const O2nRomfsHandle *image, uint64_t total_size)
{
    g_view = NULL;
    g_packed_size = total_size;
    __atomic_store_n(&g_scratch_bytes, 0, __ATOMIC_RELEASE);
    o2n_memset(&g_ahead, 0, sizeof(g_ahead));
    __atomic_store_n(&g_packed, image, __ATOMIC_RELEASE);
}

void o2n_romfs_io_init_view(const O2nRomfsView *view, const O2nRomfsHandle *base,
                            const O2nRomfsHandle *delta, uint8_t *base_extra, uint8_t *delta_extra)
{
    uint8_t *seen[4];
    unsigned count = 0;
    uint64_t scratch = 0;
    for (unsigned layer = 0; layer < (view->delta ? 2u : 1u); ++layer) {
        const O2nRomfsReader *src = layer ? view->delta : view->base;
        const O2nRomfsImgManifest *m = &src->manifest;
        for (unsigned i = 0; i < 2; ++i) {
            BlockSlot *slot = &g_slots[layer][i];
            slot->handle = layer ? delta : base;
            slot->entry = m->block_size ? (layer ? BLOCK_DELTA : BLOCK_BASE)
                                        : (layer ? DIRECT_DELTA : DIRECT_BASE);
            o2n_memcpy(&slot->reader, src, sizeof(*src));
            slot->reader.ctx = slot;
            slot->reader.physical = physical_read;
            slot->reader.scratch = i ? (layer ? delta_extra : base_extra) : src->scratch;
            if (m->block_size && slot->reader.scratch) {
                unsigned j = 0;
                while (j < count && seen[j] != slot->reader.scratch) {
                    j++;
                }
                if (j == count) {
                    seen[count++] = slot->reader.scratch;
                    scratch += O2N_ROMFS_SCRATCH(m->block_size);
                }
            }
            /* Boot may still use its reader to validate movie patches. */
            slot->reader.page = slot->reader.cached = UINT64_MAX;
            if (m->block_size) {
                slot->physical_size = m->table_offset +
                                      16 * (1 + (m->total_size - 1) / m->block_size);
            }
        }
    }
    __atomic_store_n(&g_scratch_bytes, scratch, __ATOMIC_RELEASE);
    g_view = view;
    g_packed_size = view->size;
    o2n_memset(&g_ahead, 0, sizeof(g_ahead));
    __atomic_store_n(&g_packed, base, __ATOMIC_RELEASE);
}

void o2n_romfs_io_set_holes(const O2nRomfsHole *holes, uint32_t n)
{
    g_base.holes = holes;
    g_base.nholes = holes ? n : 0;
}

void o2n_romfs_io_add(O2nRomfsServe *s)
{
    if (s->image > 0 && s->image < O2N_ROMFS_IMAGES) {
        __atomic_store_n(&g_serves[s->image], s, __ATOMIC_RELEASE);
    }
}

static const char *name_of(const O2nRomfsServe *s, uint32_t entry)
{
    return s && s->names && s->names[entry] ? s->names[entry] : "?";
}

/* A domain Close of object on session (the domain header only, as libnx's
   cmifMakeCloseRequest); its reply is not read. */
static void raw_close(uint32_t session, uint32_t object)
{
    uint8_t *m = (uint8_t *)armGetTls();
    o2n_memset(m, 0, IPC_BUFFER);
    o2n_wr32(m, 4u);    /* Request */
    o2n_wr32(m + 4, 8); /* 16 bytes of alignment slack and the domain header */
    uint8_t *p = m + 16;
    p[0] = 2; /* Close */
    o2n_wr32(p + 4, object);
    svcSendSyncRequest(session);
}

void o2n_romfs_io_drop(const O2nRomfsServe *s)
{
    o2n_spin_lock(&g_lazy_lock);
    for (uint32_t k = 0; k < O2N_ROMFS_LAZY_OPEN; k++) {
        if (!g_slot[k].z || g_slot[k].s != s) {
            continue;
        }
        uint32_t obj = __atomic_exchange_n(&g_slot[k].z->object, 0, __ATOMIC_SEQ_CST);
        if (obj) {
            raw_close(s->fs_session, obj);
            g_lazy_closes++;
        }
        g_slot[k].z = NULL;
        g_slot[k].s = NULL;
    }
    o2n_spin_unlock(&g_lazy_lock);
}

void o2n_romfs_io_set_lazy(O2nRomfsLazy *lazy, uint32_t session, uint32_t fs_object,
                           const char *root)
{
    if (!lazy) {
        o2n_romfs_io_drop(&g_base);
    }
    g_base.fs_session = session;
    g_base.fs_object = fs_object;
    g_base.root = root;
    g_base_lazy = lazy;
}

void o2n_romfs_io_set_overlay(const O2nRovl *ov, uint32_t n, const O2nRomfsHandle *pack)
{
    g_ovl_pack = *pack;
    g_novl = n < O2N_ROVL_MAX ? n : O2N_ROVL_MAX;
    __atomic_store_n(&g_ovl, ov, __ATOMIC_RELEASE);
}

/* The file whose data ends at or before off, nearest to it (for a padding
   read: the file the padding follows), or -1. files[] is sorted by offset. */
static int64_t file_before(const O2nRomfsImage *img, uint64_t off)
{
    uint32_t lo = 0, hi = img->file_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (img->files[mid].offset < off) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo ? (int64_t)img->files[lo - 1].entry : -1;
}

/* Counts one read of a file's data, and logs the file's first read (images
   with per-file counters: the base game's). */
static void count_file(const O2nRomfsServe *s, const O2nRomfsImage *img, const O2nRomfsSpan *sp,
                       bool new_read)
{
    if (!s->stats) {
        return;
    }
    uint32_t e = img->files[sp->file].entry;
    O2nRomfsFileStat *st = &s->stats[e];
    if (new_read) {
        __atomic_add_fetch(&st->reads, 1, __ATOMIC_RELAXED);
    }
    __atomic_add_fetch(&st->bytes, sp->len, __ATOMIC_RELAXED);
    if (__atomic_exchange_n(&st->seen, 1, __ATOMIC_RELAXED) == 0) {
        uint32_t n = __atomic_add_fetch(&g_touched, 1, __ATOMIC_RELAXED);
        O2N_INFO("romfs: first read of %s: 0x%lx bytes at +0x%lx of 0x%lx (file %u of %u "
                 "read)",
                 name_of(s, e), (unsigned long)sp->len, (unsigned long)sp->file_off,
                 (unsigned long)img->files[sp->file].size, n, img->file_count);
    }
}

void o2n_romfs_io_report(void)
{
    o2n_romfs_ahead_log();
    const O2nRomfsImage *img = __atomic_load_n(&g_base.img, __ATOMIC_ACQUIRE);
    bool base = img && g_base.stats, dlc = false;
    for (uint32_t i = 1; i < O2N_ROMFS_IMAGES; i++) {
        dlc |= __atomic_load_n(&g_serves[i], __ATOMIC_ACQUIRE) != NULL;
    }
    if (base) {
        O2N_INFO("romfs: %u of %u files read so far:",
                 __atomic_load_n(&g_touched, __ATOMIC_RELAXED), img->file_count);
    }
    if ((base && g_base_lazy) || dlc) {
        O2N_INFO("romfs: %u files opened at a read so far, %u closed for others, %u opens failed",
                 __atomic_load_n(&g_lazy_opens, __ATOMIC_RELAXED),
                 __atomic_load_n(&g_lazy_closes, __ATOMIC_RELAXED),
                 __atomic_load_n(&g_open_failed, __ATOMIC_RELAXED));
    }
    if (base && g_novl) {
        O2N_INFO("romfs: %lu KiB served from %s so far",
                 (unsigned long)(__atomic_load_n(&g_ovl_bytes, __ATOMIC_RELAXED) >> 10),
                 O2N_ROVL_NAME);
    }
    for (uint32_t i = 1; i < O2N_ROMFS_IMAGES; i++) {
        const O2nRomfsServe *s = __atomic_load_n(&g_serves[i], __ATOMIC_ACQUIRE);
        if (s) {
            O2N_INFO("romfs: DLC %016lx (image %u): %lu reads, %lu KiB so far",
                     (unsigned long)s->id, i,
                     (unsigned long)__atomic_load_n(&s->reads, __ATOMIC_RELAXED),
                     (unsigned long)(__atomic_load_n(&s->bytes, __ATOMIC_RELAXED) >> 10));
        }
    }
    for (uint32_t i = 0; base && i < img->file_count; i++) {
        uint32_t e = img->files[i].entry;
        uint64_t n = __atomic_load_n(&g_base.stats[e].reads, __ATOMIC_RELAXED);
        if (n) {
            O2N_INFO("romfs:   %s: %lu reads, %lu KiB of %lu KiB", name_of(&g_base, e),
                     (unsigned long)n,
                     (unsigned long)(__atomic_load_n(&g_base.stats[e].bytes, __ATOMIC_RELAXED) >>
                                     10),
                     (unsigned long)(img->files[i].size >> 10));
        }
    }
}

/* One IStorage::Read on a packed title's own RomFS (o2n_romfs_storage_read_msg,
   built in the thread's message buffer). */
static uint32_t storage_read(const O2nRomfsHandle *h, uint64_t off, uint64_t addr, uint64_t size)
{
    uint8_t *m = (uint8_t *)armGetTls();
    o2n_romfs_storage_read_msg(m, h->object, off, addr, size);
    o2n_cardq_sync_begin(&g_o2n_cardq);
    uint32_t rc = svcSendSyncRequest(h->session);
    o2n_cardq_sync_end(&g_o2n_cardq);
    if (rc) {
        return rc;
    }
    O2nIpcMsg r;
    if (o2n_ipc_parse(m, IPC_BUFFER, O2N_IPC_RESPONSE_CMIF, &r) != 0 || !r.cmif) {
        return O2N_FS_RC_OUT_OF_RANGE;
    }
    return r.result;
}

/* The request libnx's fsFileRead sends: IFile command 0 with (u32 option,
   u32 pad, s64 offset, s64 size) and one receive buffer (map alias,
   non-secure allowed), on the domain object if there is one. It is built in
   the thread's message buffer; the caller has read what it needs from it. */
uint32_t o2n_romfs_file_read(const O2nRomfsHandle *h, uint64_t off, uint64_t addr, uint64_t size,
                             uint64_t *got)
{
    if (h->storage) {
        uint32_t rc = storage_read(h, h->base + off, addr, size);
        *got = rc ? 0 : size;
        return rc;
    }
    uint8_t *m = (uint8_t *)armGetTls();
    bool domain = h->object != 0;
    o2n_memset(m, 0, IPC_BUFFER);
    o2n_wr32(m, 4u | (1u << 24)); /* Request, one receive buffer */
    /* Data words: 16 bytes of alignment slack, the domain header, the CMIF
       header and 24 bytes of arguments. */
    o2n_wr32(m + 4, domain ? 18 : 14);
    o2n_wr32(m + 8, (uint32_t)size);
    o2n_wr32(m + 12, (uint32_t)addr);
    o2n_wr32(m + 16, 1u | (uint32_t)(((addr >> 36) & 0x3FFFFF) << 2) |
                         (uint32_t)(((size >> 32) & 0xF) << 24) |
                         (uint32_t)(((addr >> 32) & 0xF) << 28));
    uint8_t *p = m + 32; /* the data words start at 20; 16-byte aligned */
    if (domain) {
        p[0] = 1;  /* SendMessage */
        p[2] = 40; /* CMIF header and arguments */
        o2n_wr32(p + 4, h->object);
        p += 16;
    }
    o2n_wr32(p, MAGIC_SFCI);
    o2n_wr32(p + 8, 0); /* Read */
    o2n_wr64(p + 24, off);
    o2n_wr64(p + 32, size);
    o2n_cardq_sync_begin(&g_o2n_cardq);
    uint32_t rc = svcSendSyncRequest(h->session);
    o2n_cardq_sync_end(&g_o2n_cardq);
    if (rc) {
        return rc;
    }
    O2nIpcMsg r;
    if (o2n_ipc_parse(m, IPC_BUFFER, O2N_IPC_RESPONSE_CMIF, &r) != 0 || !r.cmif) {
        return O2N_FS_RC_OUT_OF_RANGE;
    }
    if (r.result) {
        return r.result;
    }
    *got = r.payload && r.payload_size >= 8 ? o2n_rd64(r.payload) : 0;
    return 0;
}

static void forget_stream(uint32_t entry)
{
    /* A close never waits for another file's refill. If contended, flush
       before the next lookup, even when the domain reuses its object ID. */
    if (o2n_spin_trylock(&g_ahead_lock)) {
        o2n_romfs_forget(&g_ahead, entry);
        o2n_spin_unlock(&g_ahead_lock);
    } else {
        __atomic_store_n(&g_forget_pending, 1, __ATOMIC_RELEASE);
    }
}

static O2nSpin g_peak_lock = O2N_SPIN_INIT;
static O2nAheadPeak g_peak;

const char *o2n_romfs_ahead_reason(O2nAheadReason reason)
{
    static const char *const names[] = {
        "hit", "refill", ">=256KiB", "direct", "short/error", "buffer",
        "loose", "overlay"
    };
    return names[reason];
}

void o2n_romfs_ahead_log(void)
{
    uint64_t hits = __atomic_load_n(&g_ahead.hits, __ATOMIC_RELAXED);
    uint64_t partial = __atomic_load_n(&g_ahead.partial_hits, __ATOMIC_RELAXED);
    uint64_t fills = __atomic_load_n(&g_ahead.prefetches, __ATOMIC_RELAXED);
    uint64_t bytes = __atomic_load_n(&g_ahead.coalesced_bytes, __ATOMIC_RELAXED);
    uint64_t low = __atomic_load_n(&g_ahead.lowmem_bypasses, __ATOMIC_RELAXED);
    uint64_t evicted = __atomic_load_n(&g_ahead.evictions, __ATOMIC_RELAXED);
    O2N_INFO_LONG("romfs: ra_hits=%lu, ra_partial_hits=%lu, ra_prefetches=%lu, "
                  "ra_coalesced_bytes=%lu, ra_lowmem_bypasses=%lu, ra_evictions=%lu",
                  (unsigned long)hits, (unsigned long)partial, (unsigned long)fills,
                  (unsigned long)bytes, (unsigned long)low, (unsigned long)evicted);
}

/* Independent of the launcher's interval maximum. Never wait on a reader. */
void o2n_romfs_ahead_take(O2nAheadPeak *peak)
{
    peak->ticks = 0;
    if (o2n_spin_trylock(&g_peak_lock)) {
        *peak = g_peak;
        g_peak.ticks = 0;
        o2n_spin_unlock(&g_peak_lock);
    }
}

/* One physical part, one synchronous IPC at most on the normal path.
   The SD domain is distinct from the game's forwarded fsp-srv session.
   Horizon queues simultaneous demand sends on the same session (ipc.c).
   No worker, extra session or outstanding speculative request. */
static uint32_t file_read(const O2nRomfsHandle *h, uint32_t entry, uint32_t chunk, uint64_t off,
                          uint64_t addr, uint64_t size, uint64_t left, uint64_t *got,
                          O2nAheadPeak *request)
{
    if (!h->storage) {
        off += h->base;
    }
    uint64_t in = off;
    if (h->nparts) {
        uint64_t part_left;
        if (!o2n_romfs_part_at(h->part_sizes, h->nparts, off, &chunk, &in, &part_left)) {
            *got = 0;
            return 0;
        }
        h = &h->parts[chunk];
        if (part_left < left) {
            left = part_left;
        }
    }
    if (size > left) {
        size = left;
    }
    if (!request || !size) {
        return o2n_romfs_file_read(h, in, addr, size, got);
    }
    bool packed = entry >= BLOCK_DELTA;
    bool internal = entry == BLOCK_BASE || entry == BLOCK_DELTA;
    O2nAheadReason reason = O2N_RA_BUSY;
    uint64_t copied = 0;
    if (o2n_spin_trylock(&g_ahead_lock)) {
        if (__atomic_exchange_n(&g_forget_pending, 0, __ATOMIC_ACQUIRE)) {
            o2n_romfs_forget(&g_ahead, UINT32_MAX);
        }
        /* The ring is static. Memory pressure cannot reclaim it. Only
           copy from it after validating the entire guest destination. */
        if (request->size >= O2N_RA_WINDOW) {
            reason = O2N_RA_LARGE;
        } else if (internal || o2n_gate_writable(addr, size)) {
            uint64_t key = ((uint64_t)entry << 32) | chunk;
            O2nRomfsWindow w = o2n_romfs_window(&g_ahead, key, in, left, size, request->size);
            uint8_t *page = g_ahead_bytes + w.slot * O2N_RA_WINDOW;
            if (w.cached) {
                o2n_memcpy((void *)(uintptr_t)addr, page + w.skip, w.cached);
                copied = w.cached;
                reason = O2N_RA_HIT;
            }
            if (w.fetch) {
                uint64_t buffered = 0;
                if (!o2n_romfs_file_read(h, in + copied, (uintptr_t)page, w.fetch, &buffered) &&
                    buffered == w.fetch) {
                    g_ahead.stream[w.slot].valid = w.fetch;
                    __atomic_fetch_add(&g_ahead.prefetches, 1, __ATOMIC_RELAXED);
                    /* Recheck after the blocking SD read, before writing
                       through a guest pointer instead of an IPC alias. */
                    if (internal || o2n_gate_writable(addr + copied, size - copied)) {
                        o2n_memcpy((void *)(uintptr_t)(addr + copied), page, size - copied);
                        copied = size;
                        reason = O2N_RA_REFILL;
                    } else {
                        reason = O2N_RA_BUFFER;
                    }
                } else {
                    reason = O2N_RA_SHORT;
                }
            }
        } else {
            reason = O2N_RA_BUFFER;
        }
        o2n_spin_unlock(&g_ahead_lock);
    }
    if (packed && off == request->offset) {
        request->chunk = chunk;
        request->reason = reason;
    }
    *got = copied;
    if (copied == size) {
        return 0;
    }
    /* Retry just the demanded suffix after a short or failed refill. */
    uint64_t direct = 0;
    uint32_t rc = o2n_romfs_file_read(h, in + copied, addr + copied, size - copied, &direct);
    *got += direct;
    return rc;
}

/* The request libnx's fsFsOpenFile sends: IFileSystem command 8 with (u32
   mode) and the path in one pointer (X) buffer of FS_MAX_PATH bytes, on the
   SD card's domain object. The new file object's ID into *obj. Built in the
   thread's message buffer, like o2n_romfs_file_read. */
static uint32_t raw_open(const O2nRomfsServe *s, const char *path, uint32_t *obj)
{
    uint8_t *m = (uint8_t *)armGetTls();
    uint64_t a = (uint64_t)(uintptr_t)path;
    o2n_memset(m, 0, IPC_BUFFER);
    o2n_wr32(m, 4u | (1u << 16)); /* Request, one pointer (X) buffer */
    /* Data words: 16 bytes of alignment slack, the domain header, the CMIF
       header and 4 bytes of arguments. */
    o2n_wr32(m + 4, 13);
    /* The X descriptor: index 0, address bits 36..41 and 32..35, size. */
    o2n_wr32(m + 8, (uint32_t)(((a >> 36) & 0x3F) << 6) | (uint32_t)(((a >> 32) & 0xF) << 12) |
                        ((uint32_t)FS_PATH_BUF << 16));
    o2n_wr32(m + 12, (uint32_t)a);
    uint8_t *p = m + 16; /* the data words start at 16: aligned */
    p[0] = 1;            /* SendMessage */
    p[2] = 20;           /* CMIF header and arguments */
    o2n_wr32(p + 4, s->fs_object);
    p += 16;
    o2n_wr32(p, MAGIC_SFCI);
    o2n_wr32(p + 8, 8);  /* OpenFile */
    o2n_wr32(p + 16, 1); /* FsOpenMode_Read */
    uint32_t rc = svcSendSyncRequest(s->fs_session);
    if (rc) {
        return rc;
    }
    O2nIpcMsg r;
    if (o2n_ipc_parse(m, IPC_BUFFER, O2N_IPC_RESPONSE_CMIF, &r) != 0 || !r.cmif) {
        return O2N_FS_RC_OUT_OF_RANGE;
    }
    if (r.result) {
        return r.result;
    }
    /* The object's ID follows the (empty) reply data. */
    *obj = r.domain && r.num_out_objects >= 1 && r.payload && r.payload_size >= 4
               ? o2n_rd32(r.payload)
               : 0;
    return *obj ? 0 : O2N_FS_RC_OUT_OF_RANGE;
}

static bool path_add(char *buf, size_t *n, const char *s)
{
    for (; *s; s++) {
        if (*n + 1 >= FS_PATH_BUF) {
            return false;
        }
        buf[(*n)++] = *s;
    }
    return true;
}

/* The card path of the file z stands for into buf (FS_PATH_BUF bytes,
   zero-filled after the path): root/name, root/name.o2n-parts/part, or
   root/part for a packed RomFS's data part. False without a root or when it
   is too long. */
static bool lazy_path(const O2nRomfsServe *s, const O2nRomfsLazy *z, char *buf)
{
    o2n_memset(buf, 0, FS_PATH_BUF);
    size_t n = 0;
    if (!s->root || !path_add(buf, &n, s->root) || !path_add(buf, &n, "/")) {
        return false;
    }
    if (z->name && !path_add(buf, &n, z->name)) {
        return false;
    }
    if (z->part < 0) {
        return z->name != NULL;
    }
    char num[16];
    o2n_snprintf(num, sizeof(num), "%s%d", z->name ? O2N_ROMFS_PARTS_SUFFIX "/" : "",
                 (int)z->part);
    return path_add(buf, &n, num);
}

/* A free slot for one more file opened when first read; when all are
   taken, closes the least recently read one no read uses now (a clock
   sweep: a file read since the hand last passed it gets another round).
   -1 if each is in use. Under g_lazy_lock. */
static int lazy_slot(void)
{
    for (uint32_t k = 0; k < O2N_ROMFS_LAZY_OPEN; k++) {
        if (!g_slot[k].z) {
            return (int)k;
        }
    }
    for (uint32_t n = 0; n < 3 * O2N_ROMFS_LAZY_OPEN; n++) {
        uint32_t k = g_hand;
        g_hand = (g_hand + 1) % O2N_ROMFS_LAZY_OPEN;
        O2nRomfsLazy *z = g_slot[k].z;
        if (__atomic_exchange_n(&z->used, 0, __ATOMIC_RELAXED) ||
            __atomic_load_n(&z->refs, __ATOMIC_SEQ_CST)) {
            continue;
        }
        /* Taken away first, then checked again: a read takes its reference
           before it loads the object, so one that got the object before it
           went still holds a reference here, and gets it back. */
        uint32_t obj = __atomic_exchange_n(&z->object, 0, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&z->refs, __ATOMIC_SEQ_CST)) {
            __atomic_store_n(&z->object, obj, __ATOMIC_SEQ_CST);
            continue;
        }
        forget_stream(UINT32_MAX);
        raw_close(g_slot[k].s->fs_session, obj);
        g_lazy_closes++;
        g_slot[k].z = NULL;
        g_slot[k].s = NULL;
        return (int)k;
    }
    return -1;
}

/* Opens the file z stands for unless another read did meanwhile; its
   object into *obj. */
static uint32_t lazy_open(const O2nRomfsServe *s, O2nRomfsLazy *z, uint32_t *obj)
{
    char path[FS_PATH_BUF];
    bool named = lazy_path(s, z, path);
    uint32_t rc = named ? 0 : O2N_FS_RC_OUT_OF_RANGE;
    if (rc == 0) {
        o2n_spin_lock(&g_lazy_lock);
        *obj = __atomic_load_n(&z->object, __ATOMIC_SEQ_CST);
        if (!*obj) {
            int k = lazy_slot();
            rc = k < 0 ? O2N_FS_RC_OUT_OF_RANGE : raw_open(s, path, obj);
            if (rc == 0) {
                __atomic_store_n(&z->object, *obj, __ATOMIC_SEQ_CST);
                g_slot[k].s = s;
                g_slot[k].z = z;
                g_lazy_opens++;
            }
        }
        o2n_spin_unlock(&g_lazy_lock);
    }
    if (rc && __atomic_fetch_add(&g_open_failed, 1, __ATOMIC_RELAXED) < ODD_LOGS) {
        O2N_ERR("romfs: opening %s at its read: 0x%x (%u files opened so, %u closed for others)",
                z->part < 0 && z->name ? z->name : named ? path : "a data part",
                rc, __atomic_load_n(&g_lazy_opens, __ATOMIC_RELAXED),
                __atomic_load_n(&g_lazy_closes, __ATOMIC_RELAXED));
    }
    return rc;
}

void o2n_romfs_io_lazy_close(uint32_t entry)
{
    if (!g_base_lazy || !g_base_lazy[entry].lazy) {
        return;
    }
    O2nRomfsLazy *z = &g_base_lazy[entry];
    o2n_spin_lock(&g_lazy_lock);
    uint32_t obj = __atomic_exchange_n(&z->object, 0, __ATOMIC_SEQ_CST);
    if (obj && __atomic_load_n(&z->refs, __ATOMIC_SEQ_CST)) {
        __atomic_store_n(&z->object, obj, __ATOMIC_SEQ_CST);
    } else if (obj) {
        forget_stream(entry);
        raw_close(g_base.fs_session, obj);
        g_lazy_closes++;
        for (uint32_t k = 0; k < O2N_ROMFS_LAZY_OPEN; k++) {
            if (g_slot[k].z == z) {
                g_slot[k].z = NULL;
                g_slot[k].s = NULL;
            }
        }
    }
    o2n_spin_unlock(&g_lazy_lock);
}

void o2n_romfs_io_lazy_counts(uint32_t *opens, uint32_t *closes)
{
    *opens = __atomic_load_n(&g_lazy_opens, __ATOMIC_RELAXED);
    *closes = __atomic_load_n(&g_lazy_closes, __ATOMIC_RELAXED);
}

/* A handle on the object of the file z stands for, which stays open until
   the reference taken here is given back (lazy_give). */
static uint32_t lazy_take(const O2nRomfsServe *s, O2nRomfsLazy *z, O2nRomfsHandle *h)
{
    __atomic_add_fetch(&z->refs, 1, __ATOMIC_SEQ_CST);
    uint32_t obj = __atomic_load_n(&z->object, __ATOMIC_SEQ_CST);
    uint32_t rc = obj ? 0 : lazy_open(s, z, &obj);
    if (rc) {
        __atomic_sub_fetch(&z->refs, 1, __ATOMIC_SEQ_CST);
        return rc;
    }
    __atomic_store_n(&z->used, 1, __ATOMIC_RELAXED);
    o2n_memset(h, 0, sizeof(*h));
    h->session = s->fs_session;
    h->object = obj;
    return 0;
}

static void lazy_give(O2nRomfsLazy *z)
{
    __atomic_sub_fetch(&z->refs, 1, __ATOMIC_SEQ_CST);
}

/* One read of a file's data, within one part for a file in parts (the
   caller reads on from where it ends). A file or part opened when first
   read is opened here if it is not open. */
static uint32_t loose_file_read(const O2nRomfsServe *s, const O2nRomfsHandle *h, uint64_t off,
                          uint64_t addr, uint64_t size, uint64_t *got, bool *open_failed,
                          uint32_t entry, uint64_t limit, O2nAheadPeak *request)
{
    *open_failed = false;
    const O2nRomfsHandle *leaf = h;
    uint32_t k = 0;
    if (h->nparts) {
        /* The base of a handle in parts is its start in the run of parts;
           an IStorage handle's own base is added by o2n_romfs_file_read. */
        off += h->base;
        if (s->nholes) {
            uint64_t stored, room;
            bool hole = o2n_romfs_hole_at(s->holes, s->nholes, off, &stored, &room);
            size = size < room ? size : room;
            if (hole) {
                o2n_memset((void *)(uintptr_t)addr, 0, size);
                *got = size;
                return 0;
            }
            off = stored;
        }
        uint64_t in, left;
        if (!o2n_romfs_part_at(h->part_sizes, h->nparts, off, &k, &in, &left)) {
            *got = 0;
            return 0;
        }
        leaf = &h->parts[k];
        off = in;
        /* Bound both the requested read and its read-ahead to this part. */
        limit = limit < left ? limit : left;
    }
    if (!leaf->lazy) {
        return file_read(leaf, entry, k, off, addr, size, limit, got, request);
    }
    O2nRomfsHandle t;
    uint32_t rc = lazy_take(s, leaf->lazy, &t);
    if (rc) {
        *open_failed = true; /* lazy_open logged it, a few times at most */
        return rc;
    }
    rc = file_read(&t, entry, k, off, addr, size, limit, got, request);
    lazy_give(leaf->lazy);
    return rc;
}

/* [off, off + size) of file entry's own data into addr (no overlay). */
static uint32_t own_read(const O2nRomfsServe *s, uint32_t entry, uint64_t off, uint64_t addr,
                         uint64_t size, uint64_t limit, O2nAheadPeak *request)
{
    if (!s->handles) {
        return O2N_FS_RC_OUT_OF_RANGE;
    }
    const O2nRomfsHandle *h = &s->handles[entry];
    uint64_t done = 0;
    while (done < size) {
        uint64_t got = 0;
        bool open_failed;
        uint32_t rc = loose_file_read(s, h, off + done, addr + done, size - done, &got, &open_failed,
                                      entry, limit - off - done, s == &g_base ? request : NULL);
        if (rc && open_failed) {
            return rc;
        }
        if (rc) {
            O2N_ERR("romfs: IFile Read of file %u%s at 0x%lx (0x%lx bytes): 0x%x", entry,
                    s->image ? " of a DLC" : "", (unsigned long)(off + done),
                    (unsigned long)(size - done), rc);
            return rc;
        }
        if (got == 0) {
            if (!__atomic_exchange_n(&g_short_logged, 1, __ATOMIC_RELAXED)) {
                O2N_ERR("romfs: file %u%s ended at 0x%lx, before its size at boot", entry,
                        s->image ? " of a DLC" : "", (unsigned long)(off + done));
            }
            return O2N_FS_RC_OUT_OF_RANGE;
        }
        done += got;
    }
    return 0;
}

/* size bytes of the overlay pack at pack into addr: range k of file entry,
   file offset off. */
static uint32_t pack_read(uint32_t entry, uint32_t k, uint64_t off, uint64_t pack, uint64_t addr,
                          uint64_t size)
{
    if (k < O2N_ROVL_MAX && !__atomic_exchange_n(&g_ovl_seen[k], 1, __ATOMIC_RELAXED)) {
        if (__atomic_load_n(&g_packed, __ATOMIC_RELAXED)) {
            O2N_INFO("romfs: first read of overlay range %u at image offset 0x%lx, served from %s",
                     k, (unsigned long)off, O2N_ROVL_NAME);
        } else {
            O2N_INFO("romfs: %s: first read of overlay range %u (at +0x%lx), served from %s",
                     name_of(&g_base, entry), k, (unsigned long)off, O2N_ROVL_NAME);
        }
    }
    uint64_t done = 0;
    while (done < size) {
        uint64_t got = 0;
        uint32_t rc = o2n_romfs_file_read(&g_ovl_pack, pack + done, addr + done, size - done, &got);
        if (rc || got == 0) {
            O2N_ERR("romfs: %s read at 0x%lx (0x%lx bytes, for %s): 0x%x, %lu bytes",
                    O2N_ROVL_NAME, (unsigned long)(pack + done), (unsigned long)(size - done),
                    name_of(&g_base, entry), rc, (unsigned long)got);
            return rc ? rc : O2N_FS_RC_OUT_OF_RANGE;
        }
        done += got;
    }
    __atomic_add_fetch(&g_ovl_bytes, size, __ATOMIC_RELAXED);
    return 0;
}

uint32_t o2n_romfs_io_read_file(uint32_t entry, uint64_t off, uint64_t addr, uint64_t size)
{
    return own_read(&g_base, entry, off, addr, size, UINT64_MAX, NULL);
}

uint32_t o2n_romfs_io_read_entry(const O2nRomfsServe *s, uint32_t entry, uint64_t off,
                                 uint64_t addr, uint64_t size)
{
    return own_read(s, entry, off, addr, size, UINT64_MAX, NULL);
}

static uint32_t read_with(const O2nRomfsHandle *h, uint32_t entry, uint64_t off, uint64_t addr,
                          uint64_t size, uint64_t limit, O2nAheadPeak *request)
{
    uint64_t done = 0;
    while (done < size) {
        uint64_t got = 0;
        uint32_t rc = file_read(h, entry, 0, off + done, addr + done, size - done,
                                limit - off - done, &got, request);
        if (rc || !got) {
            return rc ? rc : O2N_FS_RC_OUT_OF_RANGE;
        }
        done += got;
    }
    return 0;
}

static bool physical_read(void *ctx, uint64_t off, void *dst, size_t size)
{
    BlockSlot *slot = ctx;
    slot->error = read_with(slot->handle, slot->entry, off, (uintptr_t)dst, size,
                            slot->physical_size, slot->request);
    return !slot->error;
}

/* Lease only one block at a time. No nested leases or read-ahead lock
   while waiting. Yield to lower priority owners on a saturated pool. */
static BlockSlot *take_slot(BlockSlot *slots)
{
    for (;;) {
        for (unsigned i = 0; i < 2; ++i) {
            if (slots[i].reader.scratch && o2n_spin_trylock(&slots[i].busy)) {
                return &slots[i];
            }
        }
        o2n_spin_yield();
    }
}

static uint32_t view_read(uint64_t off, uint64_t addr, size_t size, O2nAheadPeak *request)
{
    while (size) {
        O2nRomfsReader *src;
        const uint8_t *mem;
        uint64_t pos;
        size_t n = o2n_romfs_view_span(g_view, off, size, &src, &pos, &mem);
        BlockSlot *slots = g_slots[src == g_view->delta];
        uint32_t rc = 0;
        if (src && !src->manifest.block_size) {
            rc = read_with(slots->handle, slots->entry, pos, addr, n,
                           src->manifest.total_size, request);
        } else {
            BlockSlot *slot = NULL;
            if (src) {
                slot = take_slot(slots);
                slot->request = request;
                slot->error = 0;
                mem = o2n_romfs_block_slice(&slot->reader, pos, &n);
                if (!mem) {
                    rc = slot->error ? slot->error : O2N_FS_RC_OUT_OF_RANGE;
                }
            }
            /* A guest mapping can change during the physical read. */
            if (!rc && !o2n_gate_writable(addr, n)) {
                rc = O2N_FS_RC_OUT_OF_RANGE;
            }
            if (!rc) {
                if (mem) {
                    o2n_memcpy((void *)(uintptr_t)addr, mem, n);
                } else {
                    o2n_memset((void *)(uintptr_t)addr, 0, n);
                }
            }
            if (slot) {
                o2n_spin_unlock(&slot->busy);
            }
        }
        if (rc) {
            return rc;
        }
        off += n;
        addr += n;
        size -= n;
    }
    return 0;
}

static uint32_t packed_read(const O2nRomfsHandle *image, uint64_t off, uint64_t addr, uint64_t size,
                            O2nAheadPeak *request)
{
    if (off > g_packed_size || size > g_packed_size - off) {
        return O2N_FS_RC_OUT_OF_RANGE;
    }
    const O2nRovl *ov = __atomic_load_n(&g_ovl, __ATOMIC_ACQUIRE);
    while (size) {
        uint64_t pack = UINT64_MAX;
        uint32_t k = UINT32_MAX;
        uint64_t n = ov ? o2n_rovl_piece(ov, g_novl, 0, off, size, &pack, &k) : size;
        uint32_t rc;
        if (pack != UINT64_MAX) {
            rc = pack_read(0, k, off, pack, addr, n);
        } else if (g_view) {
            rc = view_read(off, addr, n, request);
        } else {
            rc = read_with(image, DIRECT_BASE, off, addr, n, g_packed_size, request);
        }
        if (rc) {
            return rc;
        }
        off += n;
        addr += n;
        size -= n;
    }
    return 0;
}

static uint32_t loose_read(const O2nRomfsServe *s, const O2nRomfsImage *img, uint64_t off, uint64_t addr, uint64_t size,
                           O2nAheadPeak *request)
{
    const uint64_t asked = size, start = off;
    int64_t last_entry = -1;
    const O2nRovl *ov = s == &g_base ? __atomic_load_n(&g_ovl, __ATOMIC_ACQUIRE) : NULL;
    while (size) {
        O2nRomfsSpan sp;
        if (!o2n_romfs_span(img, off, size, &sp)) {
            if (__atomic_fetch_add(&g_end_logged, 1, __ATOMIC_RELAXED) < ODD_LOGS) {
                O2N_ERR("romfs: a read of [0x%lx, +0x%lx) runs past the image end (0x%lx)",
                        (unsigned long)start, (unsigned long)asked, (unsigned long)img->size);
            }
            return O2N_FS_RC_OUT_OF_RANGE;
        }
        if (sp.kind == O2N_ROMFS_SPAN_MEM) {
            o2n_memcpy((void *)(uintptr_t)addr, sp.mem, sp.len);
        } else if (sp.kind == O2N_ROMFS_SPAN_ZERO) {
            o2n_memset((void *)(uintptr_t)addr, 0, sp.len);
            /* The game's RomFS reader reads a file's exact range; padding
               in a read means an offset the image does not have. */
            if (off >= O2N_ROMFS_PARTITION &&
                __atomic_fetch_add(&g_pad_logged, 1, __ATOMIC_RELAXED) < ODD_LOGS) {
                int64_t e = file_before(img, off);
                O2N_INFO("romfs: a read of [0x%lx, +0x%lx) covers 0x%lx padding bytes at 0x%lx "
                         "(after %s)",
                         (unsigned long)start, (unsigned long)asked, (unsigned long)sp.len,
                         (unsigned long)off, e >= 0 ? name_of(s, (uint32_t)e) : "the header");
            }
        } else {
            uint32_t e = img->files[sp.file].entry;
            count_file(s, img, &sp, last_entry != (int64_t)e);
            last_entry = e;
            uint64_t done = 0;
            while (done < sp.len) {
                uint64_t pack = UINT64_MAX, n = sp.len - done;
                uint32_t k = UINT32_MAX;
                if (ov) {
                    n = o2n_rovl_piece(ov, g_novl, e, sp.file_off + done, n, &pack, &k);
                }
                uint32_t rc = pack == UINT64_MAX
                                  ? own_read(s, e, sp.file_off + done, addr + done, n,
                                             img->files[sp.file].size, request)
                                  : pack_read(e, k, sp.file_off + done, pack, addr + done, n);
                if (rc) {
                    return rc;
                }
                done += n;
            }
        }
        off += sp.len;
        addr += sp.len;
        size -= sp.len;
    }
    return 0;
}

uint32_t o2n_romfs_io_read(void *ctx, uint64_t off, uint64_t addr, uint64_t size)
{
    O2nRomfsServe *s = (O2nRomfsServe *)ctx;
    if (!s) return O2N_FS_RC_OUT_OF_RANGE;
    const O2nRomfsImage *img = __atomic_load_n(&s->img, __ATOMIC_ACQUIRE);
    const O2nRomfsHandle *packed = s == &g_base ? __atomic_load_n(&g_packed, __ATOMIC_ACQUIRE) : NULL;
    if (!img && !packed) {
        return O2N_FS_RC_OUT_OF_RANGE;
    }
    const uint64_t t0 = armGetSystemTick();
    uint32_t behind = o2n_cardq_begin(&g_o2n_cardq, t0);
    note_recent(s->image, off, addr, size);
    O2nAheadPeak request = {.size = size, .offset = off, .chunk = UINT32_MAX,
                            .reason = packed ? O2N_RA_OVERLAY : O2N_RA_LOOSE};
    uint32_t rc = packed ? packed_read(packed, off, addr, size, &request)
                         : loose_read(s, img, off, addr, size, &request);
    uint64_t dt = armGetSystemTick() - t0;
    o2n_cardq_end(&g_o2n_cardq, O2N_CARDQ_ROMFS, behind, dt);
    if (rc) {
        return rc;
    }
    if (o2n_spin_trylock(&g_peak_lock)) {
        if (dt > g_peak.ticks) {
            request.ticks = dt;
            g_peak = request;
        }
        o2n_spin_unlock(&g_peak_lock);
    }
    __atomic_add_fetch(&g_read_ticks, dt, __ATOMIC_RELAXED);
    uint64_t m = __atomic_load_n(&g_read_max, __ATOMIC_RELAXED);
    while (dt > m &&
           !__atomic_compare_exchange_n(&g_read_max, &m, dt, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
    __atomic_add_fetch(&g_reads, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_bytes, size, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s->reads, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s->bytes, size, __ATOMIC_RELAXED);
    return 0;
}
