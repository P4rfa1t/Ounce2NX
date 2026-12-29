/* The lazy heap as code-memory aliases. See o2n/heapalias.h. Runs on game
   threads inside the exception entry: raw SVCs only, no locks, no libc. */

#ifdef __SWITCH__
#include <switch/types.h>
#include <switch/kernel/svc.h>
#endif

#include "o2n/commit.h"
#include "o2n/commit_boot.h"
#include "o2n/heapalias.h"
#include "o2n/lend.h"
#include "o2n/loader.h"
#include "o2n/log.h"

uint64_t g_o2n_heap_delta;
O2nHeapAliasStat g_o2n_heap_stat;

static uint64_t g_lo, g_hi; /* the G range */
static Handle g_self;

bool o2n_heap_alias_setup(uint64_t g, uint64_t b, uint64_t size)
{
    uint32_t rc = 0;
    Handle self = o2n_loader_self(&rc);
    if (!self) {
        O2N_ERR("lazy memory: no process handle (0x%x); the heap is not aliased", rc);
        return false;
    }
    g_self = self;
    g_lo = g;
    g_hi = g + size;
    __atomic_store_n(&g_o2n_heap_delta, b - g, __ATOMIC_RELEASE);
    return true;
}

void o2n_heap_alias_off(void)
{
    __atomic_store_n(&g_o2n_heap_delta, 0, __ATOMIC_RELEASE);
    g_lo = g_hi = 0;
}

bool o2n_heap_alias_on(void)
{
    return __atomic_load_n(&g_o2n_heap_delta, __ATOMIC_ACQUIRE) != 0;
}

bool o2n_heap_inside(uint64_t addr, uint64_t size)
{
    return g_o2n_heap_delta && addr >= g_lo && addr < g_hi && size <= g_hi - addr;
}

uint64_t o2n_heap_b(uint64_t g)
{
    return o2n_heap_inside(g, 1) ? g + g_o2n_heap_delta : g;
}

static void note_fail(uint32_t rc)
{
    if (!g_o2n_heap_stat.fail_rc) {
        g_o2n_heap_stat.fail_rc = rc;
    }
    __atomic_add_fetch(&g_o2n_heap_stat.fails, 1, __ATOMIC_RELAXED);
}

/* Whether every block of [g, g + size) is shown read-write. */
static bool shown_rw(uint64_t g, uint64_t size)
{
    for (uint64_t a = g; a < g + size;) {
        MemoryInfo mi;
        u32 pi;
        if (svcQueryMemory(&mi, &pi, a) || mi.type != MemType_ModuleCodeMutable ||
            mi.perm != Perm_Rw || mi.addr + mi.size <= a) {
            return false;
        }
        a = mi.addr + mi.size;
    }
    return true;
}

/* [g, g + size) not shown, B behind it plain: shows it read-write. pieces:
   the caller goes on with show_pieces if this fails. */
static uint32_t show(uint64_t g, uint64_t size, bool pieces)
{
    uint64_t b = g + g_o2n_heap_delta;
    uint32_t rc = svcMapProcessCodeMemory(g_self, g, b, size);
    if (rc) {
        return rc;
    }
    rc = svcSetProcessMemoryPermission(g_self, g, size, Perm_Rw);
    if (rc && shown_rw(g, size)) {
        return 0; /* another thread finished it (show_pieces) */
    }
    if (rc && !(pieces && rc == O2N_HEAP_RC_REFUSED)) {
        svcUnmapProcessCodeMemory(g_self, g, b, size);
    }
    /* Refused: another thread finished a part of the range, a chunk it needs
       itself. Taking the range back would take that chunk away from it;
       show_pieces finishes the rest. */
    return rc;
}

/* show_pieces waits up to SHOWING_WAITS * SHOWING_WAIT_NS (about 100 ms)
   for another thread's show to finish. */
#define SHOWING_WAITS 2000u
#define SHOWING_WAIT_NS 50000

static uint64_t min64(uint64_t a, uint64_t b)
{
    return a < b ? a : b;
}

/* Shows every part of [g, g + size) that is not shown and whose B is plain
   (Normal, no attribute): holes a reclaim left, or a chunk another thread
   showed meanwhile (nothing to do). B pages that are locked (a module's
   source) or not mapped are left alone. */
static uint32_t show_pieces(uint64_t g, uint64_t size)
{
    uint64_t end = g + size, d = g_o2n_heap_delta;
    uint32_t waits = 0;
    for (uint64_t a = g; a < end;) {
        MemoryInfo mi;
        u32 pi;
        uint32_t rc = svcQueryMemory(&mi, &pi, a);
        if (rc) {
            return rc;
        }
        if (mi.type == MemType_ModuleCodeStatic && waits < SHOWING_WAITS) {
            /* Another thread is between the two SVCs of its show (no access
               yet), perhaps preempted: finished here, so that this caller
               neither hands the range to the kernel before it is read-write
               nor waits for a thread of lower priority (show() then finds it
               done). If that fails, waited for. */
            uint64_t lo = mi.addr > a ? mi.addr : a, hi = min64(mi.addr + mi.size, end);
            if (svcSetProcessMemoryPermission(g_self, lo, hi - lo, Perm_Rw)) {
                waits++;
                svcSleepThread(SHOWING_WAIT_NS);
            }
            continue;
        }
        uint64_t next = min64(mi.addr + mi.size, end);
        bool again = false;
        if (mi.type == MemType_ThreadLocal) {
            uint64_t zero = 0;
            __atomic_compare_exchange_n(&g_o2n_heap_stat.tls_first, &zero, mi.addr, false,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_o2n_heap_stat.tls_pages, 1, __ATOMIC_RELAXED);
        }
        if (mi.type == MemType_Unmapped) {
            for (uint64_t x = a; x < next;) {
                MemoryInfo bi;
                if ((rc = svcQueryMemory(&bi, &pi, x + d))) {
                    return rc;
                }
                uint64_t xn = min64(bi.addr + bi.size - d, next);
                const bool plain = bi.type == MemType_Heap && bi.attr == 0;
                if (!plain || (rc = show(x, xn - x, true))) {
                    /* Another thread showed it, or a part of it, after the
                       look above (two threads on one lock word in a hole, or
                       a block and a chunk of it): B is locked then, or the
                       kernel refuses with 0xd401. Looked at again from here;
                       a part that is still a hole is left alone if its B is
                       not plain. */
                    MemoryInfo gi;
                    if (!svcQueryMemory(&gi, &pi, x) && waits < SHOWING_WAITS &&
                        (gi.type != MemType_Unmapped || gi.addr + gi.size < xn)) {
                        waits++;
                        a = x;
                        again = true;
                        break;
                    }
                    if (plain) {
                        return rc;
                    }
                }
                x = xn;
            }
        }
        if (again) {
            continue;
        }
        a = next;
    }
    return 0;
}

static uint32_t map_piece(uint64_t g, uint64_t size)
{
    if (!o2n_heap_inside(g, size)) {
        return o2n_commit_svc_map(g, size);
    }
    uint32_t rc = o2n_commit_svc_map(g + g_o2n_heap_delta, size);
    if (rc) {
        return rc; /* out of memory: the caller waits and tries again */
    }
    if (!show(g, size, true)) {
        __atomic_add_fetch(&g_o2n_heap_stat.shown, 1, __ATOMIC_RELAXED);
        return 0;
    }
    rc = show_pieces(g, size);
    if (rc) {
        note_fail(rc);
    } else {
        __atomic_add_fetch(&g_o2n_heap_stat.pieced, 1, __ATOMIC_RELAXED);
    }
    return rc;
}

/* A transfer may start or end partway through a chunk. Fill only
   the ordinary pages on either side, without allocating backing twice. */
uint32_t o2n_heap_map(uint64_t g, uint64_t size)
{
    if (!g_o2n_lent) {
        return map_piece(g, size);
    }
    const uint64_t end = g + size;
    while (g < end) {
        bool lent;
        uint64_t next = o2n_lend_span(g, end, &lent);
        if (!lent) {
            uint32_t rc = map_piece(g, next - g);
            if (rc) {
                return rc;
            }
        }
        g = next;
    }
    return 0;
}

/* A fault can have waited behind a GPU map since the entry checked
   zrec. Never show fresh pages over a new compressed copy. A busy record
   goes through the existing unpinned retry, which rechecks zrec. */
uint32_t o2n_heap_map_owned(uint64_t g, uint64_t size)
{
    O2nCommit *c = &g_o2n_commit;
    uint32_t *records = __atomic_load_n(&c->zrec, __ATOMIC_ACQUIRE);
    if (!records || !o2n_heap_inside(g, size)) {
        return o2n_heap_map(g, size);
    }
    for (uint64_t a = g; a < g + size;) {
        uint64_t idx = (a - c->base) >> c->shift;
        uint64_t next = min64(c->base + ((idx + 1) << c->shift), g + size);
        uint32_t zero = 0;
        if (!__atomic_compare_exchange_n(&records[idx], &zero, O2N_ZREC_BUSY, false,
                                         __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE)) {
            return O2N_COMMIT_RC_LIMIT;
        }
        uint32_t rc = o2n_heap_map(a, next - a);
        __atomic_store_n(&records[idx], 0, __ATOMIC_RELEASE);
        if (rc) {
            return rc;
        }
        a = next;
    }
    return 0;
}

/* Takes back every shown part of [g, g + size). */
static uint32_t unshow(uint64_t g, uint64_t size)
{
    uint64_t d = g_o2n_heap_delta;
    if (!svcUnmapProcessCodeMemory(g_self, g, g + d, size)) {
        __atomic_add_fetch(&g_o2n_heap_stat.taken, 1, __ATOMIC_RELAXED);
        return 0;
    }
    /* In pieces (holes, a module's source): all or nothing. First every
       shown part is checked to be one the kernel takes back (aliased, no
       attribute), so that a refused part does not leave the parts before it
       taken back while the chunk counts as mapped. */
    uint64_t end = g + size;
    for (int pass = 0; pass < 2; pass++) {
        for (uint64_t a = g; a < end;) {
            MemoryInfo mi;
            u32 pi;
            uint32_t rc = svcQueryMemory(&mi, &pi, a);
            if (rc) {
                return rc;
            }
            uint64_t next = min64(mi.addr + mi.size, end);
            if (mi.type != MemType_Unmapped) {
                if (!pass && ((mi.type != MemType_ModuleCodeStatic &&
                               mi.type != MemType_ModuleCodeMutable) ||
                              mi.attr)) {
                    return O2N_HEAP_RC_REFUSED;
                }
                if (pass && (rc = svcUnmapProcessCodeMemory(g_self, a, a + d, next - a))) {
                    return rc;
                }
            }
            a = next;
        }
    }
    __atomic_add_fetch(&g_o2n_heap_stat.taken_pieced, 1, __ATOMIC_RELAXED);
    return 0;
}

uint32_t o2n_heap_unmap(uint64_t g, uint64_t size)
{
    if (o2n_lend_pinned(g, size)) {
        return O2N_HEAP_RC_REFUSED;
    }
    if (!o2n_heap_inside(g, size)) {
        return o2n_commit_svc_unmap(g, size);
    }
    uint32_t rc = unshow(g, size);
    if (rc) {
        return rc;
    }
    rc = o2n_commit_svc_unmap(g + g_o2n_heap_delta, size);
    if (rc) {
        /* B is held (a module's source): shown again, so that the range is
           as it was (the caller keeps it marked mapped) */
        note_fail(rc);
        show_pieces(g, size);
    }
    return rc;
}

uint32_t o2n_heap_show(uint64_t g, uint64_t size)
{
    if (o2n_lend_pinned(g, size)) {
        return O2N_HEAP_RC_REFUSED;
    }
    if (!o2n_heap_inside(g, size)) {
        return 0;
    }
    uint32_t rc = show(g, size, false);
    if (rc) {
        note_fail(rc);
    } else {
        __atomic_add_fetch(&g_o2n_heap_stat.shown, 1, __ATOMIC_RELAXED);
    }
    return rc;
}

uint64_t o2n_heap_lend(uint64_t g, uint64_t size, uint32_t *rc)
{
    if (o2n_lend_pinned(g, size)) {
        *rc = O2N_HEAP_RC_REFUSED;
        return 0;
    }
    if (!o2n_heap_inside(g, size)) {
        *rc = 0;
        return g;
    }
    *rc = unshow(g, size);
    return *rc ? 0 : g + g_o2n_heap_delta;
}

uint64_t o2n_heap_take(uint64_t g, uint64_t size, uint32_t *rc)
{
    if (o2n_lend_pinned(g, size)) {
        *rc = O2N_HEAP_RC_REFUSED;
        return 0;
    }
    if (!o2n_heap_inside(g, size)) {
        *rc = O2N_HEAP_RC_REFUSED;
        return 0;
    }
    if ((*rc = unshow(g, size))) {
        return 0;
    }
    uint64_t b = g + g_o2n_heap_delta;
    for (uint64_t a = b; a < b + size;) {
        MemoryInfo mi;
        u32 pi;
        uint32_t qrc = svcQueryMemory(&mi, &pi, a);
        if (qrc || mi.type != MemType_Heap || mi.attr ||
            (mi.perm & Perm_Rw) != Perm_Rw) {
            show_pieces(g, size);
            *rc = qrc ? qrc : O2N_HEAP_RC_REFUSED;
            return 0;
        }
        a = mi.addr + mi.size;
    }
    return b;
}

uint32_t o2n_heap_reshow(uint64_t g, uint64_t size)
{
    if (o2n_lend_pinned(g, size)) {
        return O2N_HEAP_RC_REFUSED;
    }
    if (!o2n_heap_inside(g, size)) {
        return 0;
    }
    if (!show(g, size, true)) {
        /* All of it at once (a chunk back from probation): two SVCs */
        __atomic_add_fetch(&g_o2n_heap_stat.shown, 1, __ATOMIC_RELAXED);
        return 0;
    }
    uint32_t rc = show_pieces(g, size);
    if (rc) {
        note_fail(rc);
    }
    return rc;
}
