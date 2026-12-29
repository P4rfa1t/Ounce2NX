#include "o2n/lend.h"

uint64_t g_o2n_lent;

/* What was mapped (absolute addresses): written before the game starts. */
static struct {
    uint64_t lo, hi;
} g_lent[O2N_LEND_MAX];
static uint32_t g_lent_n;

bool o2n_lend_has(uint64_t addr, uint64_t size)
{
    if (!size || size > UINT64_MAX - addr) {
        return false;
    }
    bool lent;
    return o2n_lend_span(addr, addr + size, &lent) == addr + size && lent;
}

uint64_t o2n_lend_span(uint64_t lo, uint64_t hi, bool *lent)
{
    if (lent) {
        *lent = false;
    }
    for (uint32_t i = 0; i < g_lent_n; i++) {
        if (g_lent[i].lo > lo && g_lent[i].lo < hi) {
            hi = g_lent[i].lo;
        }
        if (g_lent[i].lo <= lo && lo < g_lent[i].hi) {
            if (lent) {
                *lent = true;
            }
            return g_lent[i].hi < hi ? g_lent[i].hi : hi;
        }
    }
    return hi;
}

uint64_t o2n_lend_edge(uint64_t lo, uint64_t hi)
{
    uint64_t end = o2n_lend_span(lo, hi, 0);
    return end < hi ? end : 0;
}

/* Even a single transfer page pins the entire 64 KiB commit chunk. */
bool o2n_lend_pinned(uint64_t addr, uint64_t size)
{
    if (!g_lent_n || !size) {
        return false;
    }
    uint64_t last = size - 1 > UINT64_MAX - addr ? UINT64_MAX : addr + size - 1;
    for (uint32_t i = 0; i < g_lent_n; i++) {
        if ((addr >> 16) <= ((g_lent[i].hi - 1) >> 16) && (last >> 16) >= (g_lent[i].lo >> 16)) {
            return true;
        }
    }
    return false;
}

/* The helper heap is rounded up to 2 MiB. Budget its code and stack
   separately, and preserve the Applet reserve even for a partial loan. */
#define LEND_LEAVE (128ull << 20)
static inline uint64_t lend_budget(uint64_t total, uint64_t used)
{
    const uint64_t reserve = LEND_LEAVE + (1ull << 20);
    if (used > total || total - used < reserve) {
        return 0;
    }
    return (total - used - reserve) & ~0x1FFFFFull;
}

static inline bool transfer_fits(uint64_t addr, uint64_t size, uint64_t lo, uint64_t span)
{
    return addr && size && !((addr | size) & 0xFFF) && addr >= lo &&
           size <= UINT64_MAX - addr && size <= span && addr - lo <= span - size;
}

#ifdef __SWITCH__
/* Boot-time helper and transfer setup. */
#include <string.h>
#include <switch.h>

#include "o2n/commit.h"
#include "o2n/heapalias.h"
#include "o2n/log.h"
#include "o2n/zerofill.h"

#define LEND_WAIT_NS 2000000000ull
#define LEND_POOL 1u /* the menus' */
#define LEND_CODE 0x8000000ull
#define LEND_STUB_PAGE 0x1000u
#define LEND_NAME "o2nlend"

extern const uint8_t o2n_lend_stub[], o2n_lend_params[], o2n_lend_stub_end[];

typedef struct {
    char name[12];
    u32 version;
    u64 program_id;
    u64 code_address;
    s32 code_pages;
    u32 flags;
    Handle reslimit;
    s32 system_resource_pages;
} LendProcess;

typedef struct {
    uint64_t heap;
    uint64_t n;
    uint64_t size[O2N_LEND_MAX];
} LendParams;

_Static_assert(sizeof(LendParams) == 80, "o2n_lend_params in commit_asm.s");

/* One syscall mask word: the SVCs of ids that lie in group (24 each). */
static u32 cap_svcs(const uint8_t *ids, uint32_t n, uint32_t group)
{
    u32 mask = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (ids[i] / 24 == group) {
            mask |= 1u << (ids[i] % 24);
        }
    }
    return (group << 29) | (mask << 5) | 0xF;
}

/* The helper's own limits: the system's, which a process without any gets,
   have no room for its heap. */
static Handle make_limit(uint64_t heap)
{
    const struct {
        LimitableResource what;
        u64 most;
    } v[] = {
        {LimitableResource_Memory, heap + (1ull << 20)}, /* its code and stack */
        {LimitableResource_Threads, 2},
        {LimitableResource_Events, 1},
        {LimitableResource_TransferMemories, O2N_LEND_MAX + 1},
        {LimitableResource_Sessions, 2},
    };
    Handle h = INVALID_HANDLE;
    Result rc = svcCreateResourceLimit(&h);
    for (uint32_t i = 0; R_SUCCEEDED(rc) && i < sizeof(v) / sizeof(v[0]); i++) {
        rc = svcSetResourceLimitLimitValue(h, v[i].what, v[i].most);
    }
    if (R_FAILED(rc)) {
        O2N_ERR("menu memory: the helper's limits: 0x%x", rc);
        if (h != INVALID_HANDLE) {
            svcCloseHandle(h);
        }
        return INVALID_HANDLE;
    }
    return h;
}

static Handle make_process(const LendParams *p)
{
    static const uint8_t ids[] = {0x01, 0x07, 0x15, 0x16, 0x1F, 0x21};
    const u32 caps[] = {
        /* priorities 28..63, cores 0..3 */
        (3u << 24) | (0u << 16) | (28u << 10) | (63u << 4) | 0x7,
        cap_svcs(ids, sizeof(ids), 0),
        cap_svcs(ids, sizeof(ids), 1),
        (0x30u << 15) | 0x3FFF, /* kernel version 3.0 at least */
        (32u << 16) | 0x7FFF,   /* handles */
    };
    LendProcess lp = {LEND_NAME, 1, 0x42000000006F324EULL, LEND_CODE, 1,
                      /* 64-bit, 39-bit addresses, the menus' pool */
                      1u | (3u << 1) | (LEND_POOL << 7), make_limit(p->heap), 0};
    Handle proc = INVALID_HANDLE;
    if (lp.reslimit == INVALID_HANDLE) {
        return INVALID_HANDLE;
    }
    Result rc = svcCreateProcess(&proc, &lp, caps, sizeof(caps) / sizeof(caps[0]));
    svcCloseHandle(lp.reslimit); /* the process holds it */
    if (R_FAILED(rc)) {
        O2N_ERR("menu memory: CreateProcess: 0x%x", rc);
        return INVALID_HANDLE;
    }
    const char *step = "svcMapProcessMemory";
    virtmemLock();
    void *w = virtmemFindCodeMemory(LEND_STUB_PAGE, LEND_STUB_PAGE);
    rc = w ? svcMapProcessMemory(w, proc, LEND_CODE, LEND_STUB_PAGE)
           : MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    virtmemUnlock();
    if (R_SUCCEEDED(rc)) {
        const size_t len = (size_t)(o2n_lend_stub_end - o2n_lend_stub);
        memset(w, 0, LEND_STUB_PAGE);
        memcpy(w, o2n_lend_stub, len);
        memcpy((uint8_t *)w + (o2n_lend_params - o2n_lend_stub), p, sizeof(*p));
        armDCacheFlush(w, LEND_STUB_PAGE);
        step = "svcUnmapProcessMemory";
        rc = svcUnmapProcessMemory(w, proc, LEND_CODE, LEND_STUB_PAGE);
    }
    if (R_SUCCEEDED(rc)) {
        step = "svcSetProcessMemoryPermission";
        rc = svcSetProcessMemoryPermission(proc, LEND_CODE, LEND_STUB_PAGE, Perm_Rx);
    }
    if (R_SUCCEEDED(rc)) {
        step = "svcStartProcess";
        rc = svcStartProcess(proc, 44, 3, 0x4000);
    }
    if (R_FAILED(rc)) {
        O2N_ERR("menu memory: helper %s failed 0x%x, local %p code 0x%lx size 0x%x",
                step, rc, w, (unsigned long)LEND_CODE, LEND_STUB_PAGE);
        svcCloseHandle(proc);
        return INVALID_HANDLE;
    }
    return proc;
}

/* The next message of the helper: its piece, result and handle. */
static Result next_piece(Handle session, bool answer, uint32_t *idx, uint32_t *rc, Handle *h)
{
    uint32_t *m = armGetTls();
    memset(m, 0, 0x100);
    s32 at = -1;
    Result r = svcReplyAndReceive(&at, &session, 1, answer ? session : INVALID_HANDLE,
                                  LEND_WAIT_NS);
    if (R_FAILED(r)) {
        return r;
    }
    *h = m[3];
    *idx = m[4];
    *rc = m[5];
    return 0;
}

/* Transfer memory belongs in the code mapping region, outside the physical
   alias and heap regions. Hold the libnx lock through the map itself. */
static uint64_t map_applet(Handle h, uint64_t size)
{
    virtmemLock();
    void *dst = virtmemFindCodeMemory(size, 0x10000);
    uint64_t addr = (uintptr_t)dst;
    MemoryInfo mi = {0};
    u32 page;
    const char *step = "virtmemFindCodeMemory";
    Result rc = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    if (dst) {
        step = "svcQueryMemory";
        rc = svcQueryMemory(&mi, &page, addr);
        if (!rc && (mi.type != MemType_Unmapped || !transfer_fits(addr, size, mi.addr, mi.size))) {
            step = "free range check";
            rc = KERNELRESULT(InvalidMemoryState);
        }
        if (!rc) {
            step = "svcMapTransferMemory";
            rc = svcMapTransferMemory(h, dst, size, Perm_None);
        }
    }
    virtmemUnlock();
    if (rc) {
        O2N_ERR("memory zram: %s failed 0x%x at 0x%lx size 0x%lx, block 0x%lx+0x%lx type 0x%x",
                step, rc, (unsigned long)addr, (unsigned long)size, (unsigned long)mi.addr,
                (unsigned long)mi.size, mi.type);
        return 0;
    }
    O2N_INFO("memory zram: svcMapTransferMemory rc=0 at 0x%lx size 0x%lx",
             (unsigned long)addr, (unsigned long)size);
    return addr;
}

static uint64_t take_pieces(Handle session, const O2nLendPlace *pl, uint32_t n,
                            const LendParams *p, uint64_t *applet_base, uint64_t *applet_bytes)
{
    const O2nCommit *c = &g_o2n_commit;
    uint64_t got = 0;
    for (uint32_t k = 0; k <= p->n; k++) {
        uint32_t idx = 0, rc = 0;
        Handle h = INVALID_HANDLE;
        Result r = next_piece(session, k != 0, &idx, &rc, &h);
        if (R_FAILED(r) || rc || idx != k) {
            /* The stub reports a single result for heap setup and creation.
               Only the first piece can carry a SetHeapSize failure. */
            const char *step = "svcSetHeapSize/svcCreateTransferMemory";
            if (r) {
                step = "svcReplyAndReceive";
            } else if (!rc) {
                step = "unexpected piece";
            } else if (idx) {
                step = "svcCreateTransferMemory";
            }
            O2N_ERR("menu memory: %s failed 0x%x, piece %u of %u (received %u), heap 0x%lx size 0x%lx",
                    step, r ? r : rc, k, (unsigned)p->n, idx, (unsigned long)p->heap,
                    (unsigned long)(k < p->n ? p->size[k] : 0));
            if (!r && h != INVALID_HANDLE) {
                svcCloseHandle(h);
            }
            return got;
        }
        if (k == p->n) {
            break; /* its last request stays unanswered */
        }
        if (k == n) {
            *applet_base = map_applet(h, p->size[k]);
            svcCloseHandle(h);
            if (*applet_base) {
                *applet_bytes = p->size[k];
            }
            continue;
        }
        const uint64_t g = c->base + pl[k].at;
        r = svcMapTransferMemory(h, (void *)(uintptr_t)g, pl[k].size, Perm_None);
        svcCloseHandle(h);
        if (R_FAILED(r)) {
            O2N_ERR("menu memory: svcMapTransferMemory at 0x%lx size 0x%lx failed 0x%x",
                    (unsigned long)g, (unsigned long)pl[k].size, r);
            continue;
        }
        g_lent[g_lent_n].lo = g;
        g_lent[g_lent_n++].hi = g + pl[k].size;
        got += pl[k].size;
        O2N_INFO("menu memory: [0x%lx, +%lu MiB) of the lazy heap lies in the menus' memory",
                 (unsigned long)pl[k].at, (unsigned long)(pl[k].size >> 20));
    }
    return got;
}

/* Complete partial chunks after every transfer is known. Otherwise
   zero-fill could skip an already writable transfer page. At most two
   chunks per range need ordinary pages. */
static void mark_pieces(void)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t ch = 1ull << c->shift;
    for (uint32_t i = 0; i < g_lent_n; i++) {
        for (uint64_t g = g_lent[i].lo & ~(ch - 1); g < g_lent[i].hi; g += ch) {
            if ((g < g_lent[i].lo || g + ch > g_lent[i].hi) && o2n_heap_map(g, ch)) {
                /* Leave this bit clear for the normal fault retry. */
                __atomic_store_n(&g_o2n_zero_fill.on, 0, __ATOMIC_RELEASE);
                O2N_ERR("menu memory: edge mapping deferred, zero-fill shortcut off");
                continue;
            }
            o2n_commit_mark(c, (g - c->base) >> c->shift);
        }
    }
}

/* The kernel forgets a port's name only once its server side is closed, and
   keeps it after the process otherwise. */
static void drop_name(Handle port)
{
    if (port != INVALID_HANDLE) {
        svcCloseHandle(port);
    }
    Handle none = INVALID_HANDLE;
    svcManageNamedPort(&none, LEND_NAME, 0);
}

uint64_t o2n_lend_start(const O2nLendPlace *places, uint32_t n, uint32_t applet_mib,
                        uint64_t *applet_base, uint64_t *applet_bytes)
{
    const O2nCommit *c = &g_o2n_commit;
    u64 total = 0, used = 0;
    *applet_base = 0;
    *applet_bytes = 0;
    if (n && (!places || n > O2N_LEND_MAX || !c->enabled || !c->bitmap || c->limit ||
              c->shift != 16 || !o2n_heap_alias_on() || g_lent_n)) {
        O2N_INFO("menu memory: needs an unused 64 KiB lazy heap with a separate game view");
        n = 0;
    }
    if (R_FAILED(svcGetSystemInfo(&total, 0, INVALID_HANDLE, LEND_POOL)) ||
        R_FAILED(svcGetSystemInfo(&used, 1, INVALID_HANDLE, LEND_POOL))) {
        O2N_ERR("menu memory: the menus' pool cannot be read");
        return 0;
    }
    LendParams p = {0};
    uint64_t budget = lend_budget(total, used);
    uint64_t sum = 0;
    for (uint32_t i = 0; i < n; i++) {
        const O2nLendPlace *q = &places[i];
        if (!q->size || ((q->at | q->size) & 0xFFF) || q->at >= c->cap ||
            q->size > c->cap - q->at) {
            O2N_ERR("menu memory: place %u is not inside the lazy heap", i);
            return 0;
        }
        if (q->size > budget - sum) {
            O2N_INFO("menu memory: only %u of %u places: the menus use %lu of %lu MiB", i, n,
                     (unsigned long)(used >> 20), (unsigned long)(total >> 20));
            n = i;
            break;
        }
        sum += q->size;
        p.size[i] = q->size;
    }
    p.n = n;
    if (applet_mib && applet_mib <= O2N_LEND_ZRAM_MAX_MIB && n < O2N_LEND_MAX) {
        uint64_t bytes = (uint64_t)applet_mib << 20;
        if (bytes > budget - sum) {
            bytes = (budget - sum) & ~0xFFFFFull;
        }
        if (bytes) {
            p.size[p.n++] = bytes;
            sum += bytes;
        }
    }
    if (!p.n) {
        return 0;
    }
    p.heap = (sum + 0x1FFFFF) & ~0x1FFFFFull;

    Handle port = INVALID_HANDLE, session = INVALID_HANDLE;
    drop_name(INVALID_HANDLE); /* one a start that ended early left */
    Result rc = svcManageNamedPort(&port, LEND_NAME, 1);
    if (R_FAILED(rc)) {
        O2N_ERR("menu memory: port: 0x%x", rc);
        return 0;
    }
    Handle proc = make_process(&p);
    if (proc != INVALID_HANDLE) {
        s32 at = -1;
        rc = svcWaitSynchronization(&at, &port, 1, LEND_WAIT_NS);
        if (R_SUCCEEDED(rc)) {
            rc = svcAcceptSession(&session, port);
        }
        if (R_FAILED(rc)) {
            O2N_ERR("menu memory: the helper did not connect: 0x%x", rc);
            svcTerminateProcess(proc);
            session = INVALID_HANDLE;
        }
        if (session == INVALID_HANDLE) {
            svcCloseHandle(proc);
        }
    }
    drop_name(port);
    if (session == INVALID_HANDLE) {
        return 0;
    }
    /* Keep the session open until process exit, including abnormal exit. */
    g_o2n_lent = take_pieces(session, places, n, &p, applet_base, applet_bytes);
    if (!g_o2n_lent && !*applet_bytes) {
        svcCloseHandle(session);
        svcTerminateProcess(proc);
    } else if (g_o2n_lent) {
        mark_pieces();
    }
    svcCloseHandle(proc);
    u64 after = 0;
    svcGetSystemInfo(&after, 1, INVALID_HANDLE, LEND_POOL);
    O2N_INFO("menu memory: %lu KiB lent to the game; the menus' pool: %lu MiB used before, %lu "
             "now, of %lu",
             (unsigned long)(g_o2n_lent >> 10), (unsigned long)(used >> 20),
             (unsigned long)(after >> 20), (unsigned long)(total >> 20));
    return g_o2n_lent;
}
#endif
