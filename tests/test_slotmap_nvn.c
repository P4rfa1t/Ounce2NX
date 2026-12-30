/* Compile with -Iinclude. Exercise the runtime functions with a mock GPU. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/gfx.h"
#include "o2n/slotmap.h"
#include "o2n/nvn_pack.h"

#define O2N_NVN_HOST_TEST
#include "../src/runtime/nvn_priv.h"
#include "../src/runtime/nvn_gpu_blocks.h"

typedef struct {
    uint32_t used, gen, raw_i, raw_seen;
    uint32_t pool, pool_serial;
    uint64_t gpu, image, ibytes;
    int64_t poff;
    bool ok, buffer, native_mb;
    uint8_t raw;
} NvnTexHost;
static NvnTexHost *tex_slabs[NVN_TEX_BLOCKS];

static NvnTexHost *nvn_tex_host(uint32_t slot)
{
    if (!slot || slot > NVN_TEX_CAPACITY) {
        return NULL;
    }
    NvnTexHost *slab = tex_slabs[(slot - 1) / NVN_TEX_BLOCK];
    return slab ? &slab[(slot - 1) % NVN_TEX_BLOCK] : NULL;
}

#if defined(__aarch64__)
#include <time.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
static uint64_t g_raw_swap_ticks;
#define armGetSystemTick() ((uint64_t)clock())
#endif
#define o2n_memcpy memcpy
#include "../src/runtime/nvn.c"
#undef o2n_memcpy

#define NVN_MAX_QUEUES 4
#define NVN_DIRTY_COMPUTE 2u
#define C0_RING_SIZE (2u << 20)
#define C0_CS_SIZE 0x500u
#define C2_SIZE 0xa00u
#define PUSH_SIZE 0x400u

typedef struct {
    unsigned rasterizerEnable, depthClampEnable, fillRectangleEnable, polygonSmoothEnableMask;
    unsigned provokingVertex, cullMode, polygonModeFront;
} DkRasterizerState;
typedef DkRasterizerState *DkCmdBuf;
enum { DkProvokingVertex_First, DkProvokingVertex_Last };
typedef struct {
    DkRasterizerState rast;
    unsigned dirty, provoking, raw_compute_seen;
    bool rast_discard, depth_clamp;
    uint64_t ubo[NVN_STAGES][16][2], ssbo[NVN_STAGES][16][2];
    uint64_t tex[NVN_STAGES][32], img[NVN_STAGES][8];
    uint64_t tex_pool[2], samp_pool[2];
    uint32_t descriptor_pool_slot[2];
    O2nNvnInvalid invalid;
} NvnReplayState;

static void dkCmdBufBindRasterizerState(DkCmdBuf cb, const DkRasterizerState *s)
{
    *cb = *s;
}

typedef unsigned *DkQueue;
typedef struct {
    DkQueue q;
    DkCmdBuf cb;
    NvnReplayState rs;
} NvnQueueHost;
typedef struct { bool vp; uint64_t mapped; } NvnPoolHost;
static struct {
    NvnQueueHost queues[NVN_MAX_QUEUES];
    NvnTexHost *tex[NVN_TEX_BLOCKS];
    NvnPoolHost pools[1];
} g_nvn;
static struct {
    DkQueue q;
} g_big[2];

typedef struct {
    bool pending;
} DkFence;
typedef enum { DkResult_Success, DkResult_Fail, DkResult_Timeout } DkResult;
enum { O2N_STOP_NONE };
static struct { unsigned reason; } g_o2n_stop;
static DkResult observe_fence(DkResult r, unsigned kind)
{
    assert(kind == 3);
    return r;
}
static unsigned submits, signals, waits;
static bool stalled;
static void *g_c0_ring;
static uint32_t g_c0_ring_off;
static uint64_t g_c0_cs_slot, g_c2_cs_slot, g_push_cs_slot;

static void ring_submit(NvnQueueHost *q)
{
    assert(q->q);
    submits++;
}

static void ring_begin(NvnQueueHost *q)
{
    assert(q->q);
}

static NvnQueueHost *prefix_queue;
static void list_split(NvnQueueHost *q)
{
    ring_submit(q);
    ring_begin(q);
    prefix_queue = q;
}

static bool dkQueueIsInErrorState(DkQueue q)
{
    return *q != 0;
}

static void dkQueueSignalFence(DkQueue q, DkFence *f, bool flush)
{
    assert(q && flush && !f->pending);
    f->pending = true;
    signals++;
}

static void dkQueueFlush(DkQueue q)
{
    assert(q);
}

static int dkFenceWait(DkFence *f, int64_t timeout)
{
    assert(timeout == 100000000);
    if (stalled) {
        return DkResult_Fail;
    }
    f->pending = false;
    waits++;
    return DkResult_Success;
}

#include "../src/runtime/nvn_wait_storage.h"
static bool raw_rebind(uint32_t seen, uint32_t qi)
{
    assert(qi < NVN_MAX_QUEUES);
    return seen != 2;
}

/* The dispatch guard itself is shared with the runtime. Mock the GPU
   extent and descriptor access only, including stale table entries. */
typedef struct { uint32_t slot; } NvnBind;
typedef struct { uint32_t tex; } NvnC2Tex;
typedef struct {
    uint32_t ubo_slots, nsbuf, nimg, ntex, nc2tex;
    bool cs_bindless_stores, opaque_texture;
    NvnBind sbuf[16], img[8], tex[32];
    NvnC2Tex c2tex[1];
} NvnShader;

#define ZERO_UBO_SIZE 0x10000u
#define ONCE(...) do { if (0) printf(__VA_ARGS__); } while (0)
#define O2N_ERR(...) ONCE(__VA_ARGS__)
static bool g_nvn_dummy_ok = true;
static bool g_nvn_opaque_address_failed;
static uint64_t g_dummy_address = 0x300000, g_nvn_failed_size = 0x10000;
static uint32_t dispatch_tics[568][8], dispatch_lookups[568];
static unsigned dispatch_skips;
static bool dispatch_mapped(uint64_t addr, uint64_t size);

static const uint32_t *replay_tic(const NvnReplayState *rs, uint32_t id)
{
    if (id >= rs->tex_pool[1] || id >= 568) {
        return NULL;
    }
    dispatch_lookups[id]++;
    return dispatch_tics[id];
}

static bool compute_buffer_mapped(uint64_t gpu, uint64_t bytes)
{
    return dispatch_mapped(gpu, bytes);
}

typedef struct { uint32_t slot, generation; NvnView view; } NvnRegEntry;
static const NvnRegEntry registered = {1, 2, {0}};
static const NvnRegEntry *nvn_reg_find(bool image, uint32_t id)
{
    (void)image;
    return id == 7 ? &registered : NULL;
}
static const NvnRegEntry *nvn_reg_find_image(uint32_t id) { return nvn_reg_find(true, id); }
static uint64_t tex_img_gpu(const NvnTexHost *t) { return t->image; }
static bool descriptor_pool_live(uint32_t slot, uint32_t serial) { return slot == 1 && serial == 3; }
static bool o2n_nvn_descriptor_matches(uint32_t slot, const NvnView *v, bool image, const uint32_t *tic)
{
    (void)image;
    return slot == 1 && tic[0] == (v ? (uint32_t)v->format : 0);
}
static bool o2n_nvn_vimage_mapped(const NvnPoolHost *p, const NvnTexHost *t, uint64_t image)
{
    return image == t->image && t->ibytes <= p->mapped;
}

static bool o2n_nvn_gpu_given(uint64_t addr)
{
    return (g_nvn_dummy_ok && addr == g_dummy_address) || dispatch_mapped(addr, 1);
}

enum { O2N_BAD_DISPATCH, O2N_BAD_UNIFORM, O2N_BAD_STORAGE, O2N_BAD_DRAW };
static void o2n_nvn_bad_note(unsigned kind, uint64_t offset)
{
    (void)offset;
    dispatch_skips += kind == O2N_BAD_DISPATCH;
}

static uint32_t c2_texture_handle(const NvnReplayState *rs, uint32_t ns, const NvnC2Tex *t)
{
    return (uint32_t)rs->tex[ns][(t->tex - O2N_PACK_C2_TEX) / 8];
}

#include "../src/runtime/nvn_dk.c"
#undef ONCE
#undef O2N_ERR

#ifdef O2N_TEST_THREADS
#include <pthread.h>

enum { SLOT_COUNT = 65536 };
static uint64_t concurrent_map[SLOT_COUNT / 64];
static uint32_t first_word;

static void *release_slots(void *arg)
{
    for (uint32_t i = *(uint32_t *)arg; i < SLOT_COUNT; i += 2) {
        o2n_slotmap_free(concurrent_map, i);
        o2n_slotmap_note(&first_word, i);
    }
    return NULL;
}

static void concurrent_slots(void)
{
    pthread_t threads[2];
    uint32_t starts[] = {0, 1};
    static bool taken[SLOT_COUNT];
    memset(concurrent_map, 0xff, sizeof(concurrent_map));
    first_word = SLOT_COUNT / 64;
    for (unsigned i = 0; i < 2; i++) {
        assert(!pthread_create(&threads[i], NULL, release_slots, &starts[i]));
    }
    /* Refill while both producers clear adjacent bits in the same words.
       Join on a full scan, then require every remaining hole to be found. */
    uint32_t count = 0;
    for (unsigned pass = 0; pass < 2; pass++) {
        uint32_t slot;
        while ((slot = o2n_slotmap_next(concurrent_map, SLOT_COUNT, &first_word)) < SLOT_COUNT) {
            assert(!taken[slot]);
            taken[slot] = true;
            o2n_slotmap_take(concurrent_map, slot);
            count++;
        }
        if (!pass) {
            assert(!pthread_join(threads[0], NULL));
            assert(!pthread_join(threads[1], NULL));
        }
    }
    assert(count == SLOT_COUNT);
}
#endif

static void slots(void)
{
    enum { N = 65536 };
    uint64_t map[N / 64] = {0};
    uint32_t word = 0;
    assert(sizeof(map) == 8192 && o2n_slotmap_first(map, 0) == 0);
    for (uint32_t pass = 0; pass < 2; pass++) {
        for (uint32_t i = 0; i < N; i++) {
            assert(o2n_slotmap_next(map, N, &word) == i);
            o2n_slotmap_take(map, i);
            o2n_slotmap_take(map, i);
        }
        assert(o2n_slotmap_next(map, N, &word) == N);
        const uint32_t holes[] = {0, 63, 64, 1023, 1024, N - 1};
        for (unsigned i = 0; i < sizeof(holes) / sizeof(*holes); i++) {
            o2n_slotmap_free(map, holes[i]);
            o2n_slotmap_note(&word, holes[i]);
            o2n_slotmap_free(map, holes[i]);
            o2n_slotmap_note(&word, holes[i]);
        }
        for (unsigned i = 0; i < sizeof(holes) / sizeof(*holes); i++) {
            assert(o2n_slotmap_next(map, N, &word) == holes[i]);
            /* Allocation failed before take. The slot stays available. */
            assert(o2n_slotmap_next(map, N, &word) == holes[i]);
            o2n_slotmap_take(map, holes[i]);
        }
        assert(o2n_slotmap_next(map, N, &word) == N);
        for (uint32_t i = N; i-- > 0;) {
            o2n_slotmap_free(map, i);
            o2n_slotmap_note(&word, i);
        }
    }
    /* Simulate a release between the allocator's exchange and its
       publication of a later candidate. The earlier hole wins. */
    word = N / 64;
    o2n_slotmap_note(&word, 63);
    o2n_slotmap_note(&word, N - 1);
    assert(word == 0);
    map[0] = UINT64_MAX;
    map[1] = 3;
    assert(o2n_slotmap_first(map, 65) == 65);
}

static void constants(void)
{
    unsigned channels[4] = {0};
    DkRasterizerState cmd = {0};
    NvnQueueHost *q = g_nvn.queues;
    q[0].q = &channels[0];
    q[1].q = &channels[1];
    g_big[0].q = &channels[2];
    q[2].q = &channels[3]; /* no dispatches, no fence */
    assert(!cs_ring_reserve(NULL) && !cs_ring_reserve(q));
    q[0].cb = &cmd;
    assert(!cs_ring_reserve(q));
    g_c0_ring = &cmd;
    g_cs_readers[0] = g_cs_readers[1] = g_cs_readers[NVN_MAX_QUEUES] = true;
    uint64_t *ages[] = {&g_c0_cs_at, &g_c2_cs_at, &g_push_cs_at};
    uint32_t sizes[] = {C0_CS_SIZE, C2_SIZE, PUSH_SIZE};
    for (unsigned i = 0; i < 3; i++) {
        uint32_t off = cs_ring_take(sizes[i], ages[i]);
        assert(*ages[i] == g_c0_ring_total && !cs_slot_old(*ages[i]));
        g_cs_bound_at[0] = g_c0_ring_total;
        uint64_t other;
        cs_ring_take((128u << 10) - 256, &other);
        assert(!cs_slot_old(*ages[i]) && !cs_binds_due(q));
        q->rs.raw_compute_seen = 1;
        assert(cs_binds_due(q));
        q->rs.raw_compute_seen = 2;
        assert(!cs_binds_due(q));
        q->rs.raw_compute_seen = 0;
        cs_ring_take(256, &other);
        g_cs_bound_at[1] = g_c0_ring_total;
        assert(cs_slot_old(*ages[i]) && cs_binds_due(q) && !cs_binds_due(q + 1));
        assert(cs_ring_take(sizes[i], ages[i]) != off);
        assert(!cs_slot_old(*ages[i]));
    }
    uint64_t at;
    uint32_t worst = C0_CS_SIZE + C2_SIZE + PUSH_SIZE;
    cs_ring_take(C0_RING_HALF - g_c0_ring_off - worst, &at);
    assert(cs_ring_reserve(q) && !submits);
    cs_ring_take(worst, &at);
    assert(cs_ring_reserve(q) && g_c0_ring_off == C0_RING_HALF);
    assert(signals == 3 && !waits && submits == 1);
    g_cs_readers[1] = true;
    cs_ring_take(C0_RING_HALF - 256, &at);
    g_c0_cs_slot = g_c2_cs_slot = g_push_cs_slot = 1;
    q[0].rs.dirty = q[1].rs.dirty = 0;
    g_cs_bound_at[0] = g_cs_bound_at[1] = at;
    stalled = true;
    assert(!cs_ring_reserve(q));
    assert(g_c0_ring_off == C0_RING_SIZE - 256 && g_push_cs_slot && signals == 3);
    stalled = false;
    assert(cs_ring_reserve(q) && g_c0_ring_off == 0 && g_c0_ring_total == C0_RING_SIZE);
    assert(waits == 3 && signals == 4);
    assert(!g_c0_cs_slot && !g_c2_cs_slot && !g_push_cs_slot);
    assert(cs_binds_due(q) && cs_binds_due(q + 1));
    assert(cs_ring_take(PUSH_SIZE, &at) == 0 && at == C0_RING_SIZE + PUSH_SIZE);
}

static void rasterizer(void)
{
    NvnReplayState rs = {.rast = {.fillRectangleEnable = 1, .polygonSmoothEnableMask = 7,
                                  .polygonModeFront = 2, .cullMode = 3, .provokingVertex = 1},
                         .depth_clamp = true, .rast_discard = true};
    DkRasterizerState out;
    for (unsigned i = 0; i < 3; i++) {
        rs.provoking = i;
        rast_bind(&out, &rs);
        assert(!out.fillRectangleEnable && !out.polygonSmoothEnableMask);
        assert(out.depthClampEnable && !out.rasterizerEnable);
        assert(out.polygonModeFront == 2 && out.cullMode == 3);
        assert(out.provokingVertex == (i == 1 ? DkProvokingVertex_First : DkProvokingVertex_Last));
        assert(rs.rast.fillRectangleEnable && rs.rast.polygonSmoothEnableMask == 7);
    }
}

static _Alignas(16) uint8_t data[65536], expected[65536];

static void check_swap(size_t size)
{
    memcpy(expected, data, sizeof(data));
    bool diff = false;
    for (size_t i = 0; i + 128 <= size; i += 128) {
        for (size_t j = i + 32; j < i + 64; j++) {
            uint8_t tmp = expected[j];
            diff |= tmp != expected[j + 32];
            expected[j] = expected[j + 32];
            expected[j + 32] = tmp;
        }
    }
    assert(raw_swap(data, size) == diff);
    assert(!memcmp(expected, data, sizeof(data)));
}

static void swaps(void)
{
    memset(data, 0x55, sizeof(data));
    check_swap(sizeof(data));
    for (unsigned i = 32; i < 96; i++) {
        for (unsigned bit = 0; bit < 8; bit++) {
            data[i] ^= (uint8_t)(1u << bit);
            check_swap(128);
            data[i ^ 96u] = 0x55;
        }
    }
    for (unsigned i = 0; i < sizeof(data); i++) {
        data[i] = (uint8_t)(i * 37 + i / 128);
    }
    check_swap(0);
    check_swap(127);
    check_swap(128);
    check_swap(255);
    check_swap(256);
    check_swap(513);
    check_swap(sizeof(data) - 1);
    check_swap(sizeof(data));
}

static void tiled_candidates(void)
{
    /* Grow one slab at a time, keeping all candidates in the same pool. */
    for (uint32_t i = 0; i < NVN_TEX_CAPACITY; i++) {
        if (i % NVN_TEX_BLOCK == 0) {
            uint32_t j = i / NVN_TEX_BLOCK;
            tex_slabs[j] = calloc(1, NVN_TEX_BLOCK * sizeof(*tex_slabs[j]) +
                                      o2n_nvn_raw_slab_bytes());
            assert(tex_slabs[j]);
        }
        NvnTexHost *h = nvn_tex_host(i + 1);
        h->used = 1;
        h->gen = i + 1;
        o2n_nvn_raw_texture_open(i + 1);
        assert(raw_slot_claim(i + 1));
        raw_append(&(RawTex){.slot = i + 1, .generation = h->gen, .pool_slot = 1,
                            .off = i * 128u, .end = (i + 1) * 128u, .gob = -1}, h,
                   raw_count_locked());
    }
    assert(raw_count_locked() == NVN_TEX_CAPACITY && g_raw_in_pool[1] == NVN_TEX_CAPACITY);
    assert(raw_at(0)->slot == 1 && raw_at(4096)->slot == 4097 && raw_at(8577)->slot == 8578);
    assert(raw_at(NVN_TEX_CAPACITY - 1)->slot == NVN_TEX_CAPACITY);
    /* A producer can retain its snapshot while release compacts the table.
       Another pool should still be able to convert independently. */
    assert(raw_try_claim(1));
    assert(!raw_try_claim(1));
    assert(raw_try_claim(2));
    raw_finish(2);
    RawTex removed = *raw_at(4096), moving = *raw_at(NVN_TEX_CAPACITY - 1);
    g_raw_work[1].scanning = true;
    g_raw_work[1].cursor = 5000;
    assert(raw_unlink(raw_at(4096), 4096) == NVN_TEX_CAPACITY - 1);
    assert(g_raw_work[1].cursor == 4096);
    g_raw_work[1].scanning = false;
    assert(!raw_current(&removed));
    assert(raw_current(&moving) == raw_at(4096));
    moving.pool_serial++;
    assert(!raw_current(&moving));
    raw_finish(1);
    assert(raw_try_claim(1));
    raw_finish(1);
    assert(nvn_tex_host(4097)->raw == NVN_RAW_NO && nvn_tex_host(4097)->raw_i == 0);
    assert(nvn_tex_host(NVN_TEX_CAPACITY)->raw_i == 4096);
    assert(raw_at(4096)->slot == NVN_TEX_CAPACITY);

    /* Retiring a stale entry leaves the new owner untouched. */
    RawTex stale = *raw_at(0);
    NvnTexHost *reused = nvn_tex_host(1);
    reused->gen = NVN_TEX_CAPACITY + 1;
    reused->raw = NVN_RAW_ALIAS;
    reused->raw_i = 999;
    assert(!raw_owner(raw_at(0)));
    assert(!raw_current(&stale));
    assert(!raw_owns_slot(raw_at(0), 1, reused));
    assert(raw_unlink(raw_at(0), 0) == NVN_TEX_CAPACITY - 2);
    assert(reused->raw == NVN_RAW_ALIAS && reused->raw_i == 999);
    assert(raw_at(0)->slot == NVN_TEX_CAPACITY - 1);
    assert(nvn_tex_host(NVN_TEX_CAPACITY - 1)->raw_i == 0);
    raw_append(&(RawTex){.slot = 1, .generation = reused->gen, .pool_slot = 2,
                         .pool_serial = 7, .off = 128, .end = 256, .gob = -1},
               reused, raw_count_locked());
    assert(raw_owner(raw_at(reused->raw_i)) == reused && g_raw_in_pool[2] == 1);
    assert(raw_unlink(raw_at(0), 0) == NVN_TEX_CAPACITY - 2);
    assert(reused->raw_i == 0 && raw_at(0)->pool_serial == 7 && g_raw_in_pool[2] == 1);
    while (raw_count_locked()) {
        raw_unlink(raw_at(0), 0);
    }
    assert(!g_raw_in_pool[1] && !g_raw_in_pool[2] && reused->raw == NVN_RAW_NO);
    for (uint32_t j = 0; j < NVN_TEX_BLOCKS; j++) {
        free(tex_slabs[j]);
        tex_slabs[j] = NULL;
    }
}

#ifdef O2N_TEST_THREADS
enum { RAW_RELEASE_ROUNDS = 2048 };

typedef struct {
    atomic_uint start, done;
    NvnTexHost *host;
} RawReleaseRace;

static void *raw_release_producer(void *arg)
{
    RawReleaseRace *race = arg;
    for (unsigned i = 1; i <= RAW_RELEASE_ROUNDS; i++) {
        while (atomic_load_explicit(&race->start, memory_order_acquire) != i) {
        }
        o2n_spin_lock(&g_raw_lock);
        if (raw_slot_claim(1)) {
            /* Release cannot recycle a slot once registration claims it. */
            assert(race->host->used && race->host->gen == i);
            o2n_nvn_raw_texture_open(1);
        }
        o2n_spin_unlock(&g_raw_lock);
        atomic_store_explicit(&race->done, i, memory_order_release);
    }
    return NULL;
}

static void raw_release_race(NvnTexHost *host)
{
    RawReleaseRace race = {.host = host};
    pthread_t producer;
    assert(!pthread_create(&producer, NULL, raw_release_producer, &race));
    for (unsigned i = 1; i <= RAW_RELEASE_ROUNDS; i++) {
        host->gen = i;
        host->used = 1;
        o2n_nvn_raw_texture_open(1);
        atomic_store_explicit(&race.start, i, memory_order_release);
        o2n_nvn_raw_texture_release(1, host);
        while (atomic_load_explicit(&race.done, memory_order_acquire) != i) {
        }
        assert(!host->used && !raw_slot_claim(1));
    }
    assert(!pthread_join(producer, NULL));
}
#endif

static void raw_release_slots(void)
{
    tex_slabs[0] = calloc(1, NVN_TEX_BLOCK * sizeof(*tex_slabs[0]) +
                            o2n_nvn_raw_slab_bytes());
    assert(tex_slabs[0]);
    for (uint32_t slot = 1; slot <= 4; slot++) {
        NvnTexHost *h = nvn_tex_host(slot);
        h->used = 1;
        h->gen = slot;
        o2n_nvn_raw_texture_open(slot);
    }

    NvnTexHost *a = nvn_tex_host(1), *b = nvn_tex_host(2);
    NvnTexHost *alias = nvn_tex_host(3), *pending = nvn_tex_host(4);
    assert(raw_slot_claim(2));
    raw_append(&(RawTex){.slot = 2, .generation = b->gen, .pool_slot = 1,
                         .off = 128, .end = 256, .gob = -1}, b, raw_count_locked());
    RawTex snapshot = *raw_at(0);

    /* An unrelated producer owns the lock. Releasing an idle slot must
       complete even if that producer cannot run. */
    o2n_spin_lock(&g_raw_lock);
    o2n_nvn_raw_texture_release(1, a);
    assert(!a->used && !raw_slot_claim(1));
    assert(raw_count_locked() == 1 && raw_current(&snapshot) == raw_at(0));
    o2n_spin_unlock(&g_raw_lock);

    /* A live candidate takes the backstop path and unlinks before reuse. */
    o2n_nvn_raw_texture_release(2, b);
    assert(!b->used && b->raw == NVN_RAW_NO && !raw_slot_claim(2));
    assert(!raw_count_locked() && !g_raw_in_pool[1] && !raw_current(&snapshot));

    /* On reuse, an unlocked producer's old snapshot cannot touch the
       new generation, including during a fresh registration. */
    b->gen++;
    b->used = 1;
    o2n_nvn_raw_texture_open(2);
    assert(raw_slot_claim(2));
    assert(!raw_current(&snapshot));
    raw_append(&(RawTex){.slot = 2, .generation = b->gen, .pool_slot = 1,
                         .off = 128, .end = 256, .gob = -1}, b, raw_count_locked());
    assert(!raw_current(&snapshot) && raw_count_locked() == 1);

    /* Finalizing an alias must leave the owner candidate alone. */
    assert(raw_slot_claim(3));
    alias->raw = NVN_RAW_ALIAS;
    o2n_nvn_raw_texture_release(3, alias);
    assert(!alias->used && alias->raw == NVN_RAW_NO && raw_count_locked() == 1);

    /* Registration claimed its slot but yielded before publishing raw.
       Release must close it, so the producer cannot register afterward. */
    assert(raw_slot_claim(4));
    assert(pending->raw == NVN_RAW_NO);
    o2n_nvn_raw_texture_release(4, pending);
    assert(!pending->used && !raw_slot_claim(4));

    /* The normal finalize path removes the candidate first. Its later
       service-side release bypasses the lock as well. */
    o2n_spin_lock(&g_raw_lock);
    raw_drop_locked(2, b, b->raw, false);
    assert(!raw_count_locked() && !g_raw_in_pool[1] && !raw_slot_busy(2));
    o2n_nvn_raw_texture_release(2, b);
    assert(!b->used && !raw_slot_claim(2));
    o2n_spin_unlock(&g_raw_lock);

    /* A GPU write through an alias still removes the shared candidate.
       Both owners must be idle before their slot storage can be recycled. */
    b->gen++;
    b->used = 1;
    alias->gen++;
    alias->used = 1;
    alias->pool = 1;
    alias->pool_serial = 7;
    alias->poff = 128;
    o2n_nvn_raw_texture_open(2);
    o2n_nvn_raw_texture_open(3);
    o2n_spin_lock(&g_raw_lock);
    assert(raw_slot_claim(2));
    raw_append(&(RawTex){.slot = 2, .generation = b->gen, .pool_slot = 1,
                         .pool_serial = 7, .base = 128, .off = 128, .end = 256,
                         .gob = -1}, b, raw_count_locked());
    assert(raw_slot_claim(3));
    alias->raw = NVN_RAW_ALIAS;
    raw_drop_locked(3, alias, alias->raw, true);
    assert(!raw_count_locked() && !g_raw_in_pool[1] && !raw_slot_busy(2));
    assert(alias->raw == NVN_RAW_NO && !raw_slot_busy(3));
    o2n_nvn_raw_texture_release(2, b);
    o2n_nvn_raw_texture_release(3, alias);
    assert(!b->used && !alias->used);
    o2n_spin_unlock(&g_raw_lock);
#ifdef O2N_TEST_THREADS
    raw_release_race(a);
#endif
    free(tex_slabs[0]);
    tex_slabs[0] = NULL;
}

static bool dispatch_mapped(uint64_t addr, uint64_t size)
{
    const uint64_t base = 0x200000, bytes = 0x10000;
    return gpu_replay_span_ok(addr, size) && size <= bytes &&
           addr - base <= bytes - size;
}

static void dispatch_addresses(void)
{
    const uint64_t base = 0x200000, end = base + 0x10000, dummy = 0x300000;
    uint64_t b[2] = {0, 0};
    assert(!replay_failed_extent(b, 0x10000, o2n_nvn_gpu_given));
    b[0] = 0x4000;
    b[1] = 32;
    assert(!replay_failed_extent(b, 0, o2n_nvn_gpu_given));
    assert(replay_failed_extent(b, 0x10000, o2n_nvn_gpu_given));
    b[0] = base;
    assert(!replay_failed_extent(b, 0x300000, o2n_nvn_gpu_given));
    uint64_t vertices[16] = {0};
    vertices[3] = 0x4000;
    assert(!replay_failed_vertex(3, 0, vertices, 0, o2n_nvn_gpu_given));
    assert(replay_failed_vertex(3, 0, vertices, 0x10000, o2n_nvn_gpu_given));
    assert(!replay_failed_vertex(3 | 0x40, 0, vertices, 0x10000, o2n_nvn_gpu_given));
    assert(!replay_failed_vertex(16, 0, vertices, 0x10000, o2n_nvn_gpu_given));
    vertices[3] = base;
    assert(!replay_failed_vertex(3, 0, vertices, 0x300000, o2n_nvn_gpu_given));
    assert(replay_failed_vertex(3, 1u << 3, vertices, 0x10000, o2n_nvn_gpu_given));
    /* A failed pool base plus a nonzero offset can look like a valid
       stream. Check a cached bind, rejection and recovery on rebind. */
    const uint64_t failed = 10u << 20;
    O2nNvnInvalid bad = {0};
    vertices[1] = 0x100500;
    assert(replay_failed_vertex(1, 0, vertices, failed, o2n_nvn_gpu_given));
    o2n_nvn_invalid_vertex(&bad, 1, o2n_nvn_bad_offset(vertices[1], failed, o2n_nvn_gpu_given));
    vertices[1] = base;
    assert(replay_failed_vertex(1, bad.vertex, vertices, failed, o2n_nvn_gpu_given));
    assert(!replay_failed_vertex(3, bad.vertex, vertices, failed, o2n_nvn_gpu_given));
    o2n_nvn_invalid_vertex(&bad, 1, o2n_nvn_bad_offset(base, failed, o2n_nvn_gpu_given));
    assert(!replay_failed_vertex(1, bad.vertex, vertices, failed, o2n_nvn_gpu_given));
    b[0] = b[1] = 0;
    assert(compute_buffer_ok(b, 0x10000, dispatch_mapped));
    b[1] = 32;
    assert(!compute_buffer_ok(b, 0x10000, dispatch_mapped));
    b[0] = 0x4000;
    assert(!compute_buffer_ok(b, 0x10000, dispatch_mapped));
    b[0] = 0x12345000;
    assert(!compute_buffer_ok(b, UINT32_MAX, dispatch_mapped));
    b[0] = end - 16;
    assert(!compute_buffer_ok(b, UINT32_MAX, dispatch_mapped));
    b[1] = 16;
    assert(compute_buffer_ok(b, UINT32_MAX, dispatch_mapped));
    b[1] = 0;
    assert(compute_buffer_ok(b, UINT32_MAX, dispatch_mapped));
    b[0] = base;
    b[1] = 0x20000;
    assert(compute_buffer_ok(b, 0x10000, dispatch_mapped));
    assert(!compute_buffer_ok(b, UINT32_MAX, dispatch_mapped));
    uint64_t pool[2] = {0, 0};
    assert(!compute_descriptor_set_ok(pool, dispatch_mapped));
    pool[0] = 0x4000;
    pool[1] = 2;
    assert(!compute_descriptor_set_ok(pool, dispatch_mapped));
    pool[0] = end - 32;
    assert(!compute_descriptor_set_ok(pool, dispatch_mapped));
    pool[1] = 1;
    assert(compute_descriptor_set_ok(pool, dispatch_mapped));
    pool[1] = NVN_REG_IDS + 1ull;
    assert(!compute_descriptor_set_ok(pool, dispatch_mapped));
    assert(!compute_indirect_ok(0, dispatch_mapped));
    assert(!compute_indirect_ok(0x4000, dispatch_mapped));
    assert(!compute_indirect_ok(end - 8, dispatch_mapped));
    assert(!compute_indirect_ok(base + 1, dispatch_mapped));
    assert(compute_indirect_ok(end - 12, dispatch_mapped));
    assert(!gpu_replay_span_ok((1ull << 40) - 4, 8));
    assert(!compute_tic_ok(7, true, dummy, 0, true));
    assert(!compute_tic_ok(7, true, dummy, 0x4000, false));
    assert(!compute_tic_ok(7, false, dummy, 0x12345000, false));
    assert(!compute_tic_ok(0, true, dummy, dummy, true));
    assert(!compute_tic_ok(7, true, dummy, dummy, false));
    assert(compute_tic_ok(7, false, dummy, dummy, true));
    assert(compute_tic_ok(7, false, dummy, dummy, false));
    assert(compute_tic_ok(1u << 20, false, dummy, dummy, false));
    assert(compute_tic_ok(7, true, dummy, base, true));

    static NvnTexHost slab[NVN_TEX_BLOCK];
    tex_slabs[0] = g_nvn.tex[0] = slab;
    slab[0] = (NvnTexHost){.used = 1, .ok = true, .gen = 2, .pool = 1, .pool_serial = 3,
                           .gpu = base + 0x80000, .image = base, .ibytes = 0x20000};
    g_nvn.pools[0] = (NvnPoolHost){.vp = true, .mapped = 0x20000};
    NvnReplayState rs = {.tex_pool = {base, 568}};
    NvnShader shader = {.cs_bindless_stores = true};
    NvnShader graphics = {.ubo_slots = 1, .nsbuf = 1};
    NvnShader opaque = {.opaque_texture = true};
    assert(!bad_shader_descriptors(&rs, 0, &opaque));
    g_nvn_opaque_address_failed = true;
    assert(bad_shader_descriptors(&rs, 0, &opaque));
    assert(bad_shader_descriptors(&rs, NVN_STAGE_COMPUTE, &opaque));
    g_nvn_opaque_address_failed = false;
    dispatch_skips = 0;
    rs.ubo[0][0][0] = 0x4000;
    rs.ubo[0][0][1] = 32;
    g_nvn_failed_size = 0;
    assert(!bad_shader_descriptors(&rs, 0, &graphics));
    g_nvn_failed_size = 0x10000;
    assert(bad_shader_descriptors(&rs, 0, &graphics));
    rs.ubo[0][0][0] = base;
    rs.ssbo[0][0][0] = 0x4000;
    rs.ssbo[0][0][1] = 32;
    assert(bad_shader_descriptors(&rs, 0, &graphics));
    rs.ssbo[0][0][0] = base;
    assert(!bad_shader_descriptors(&rs, 0, &graphics));
    unsigned st = NVN_STAGE_COMPUTE;
    dispatch_tics[0][1] = (uint32_t)dummy;
    dispatch_tics[8][1] = (uint32_t)dummy;
    NvnShader sample_placeholder = {.ntex = 1};
    NvnShader store_placeholder = {.nimg = 1};
    for (unsigned ns = 0; ns <= st; ns++) {
        rs.tex[ns][0] = 8;
        assert(!bad_shader_descriptors(&rs, ns, &sample_placeholder));
        rs.img[ns][0] = 8;
        assert(bad_shader_descriptors(&rs, ns, &store_placeholder));
    }
    assert(dispatch_skips == 1);
    dispatch_skips = 0;
    dispatch_tics[7][1] = (uint32_t)base;
    dispatch_tics[567][0] = 1;
    dispatch_tics[567][1] = 0x4000; /* stale TIC in a failed pool's offset range */
    assert(!bad_shader_descriptors(&rs, st, &shader));
    assert(!dispatch_lookups[567] && !dispatch_skips);
    shader.nimg = 1;
    rs.img[st][0] = 7;
    assert(!bad_shader_descriptors(&rs, st, &shader));
    assert(dispatch_lookups[7] == 1 && !dispatch_lookups[567]);
    rs.img[st][0] = 567;
    assert(bad_shader_descriptors(&rs, st, &shader));
    assert(dispatch_lookups[567] == 1 && dispatch_skips == 1);
    dispatch_tics[567][1] = (uint32_t)base;
    assert(!compute_image_mapped(dispatch_tics[567], 567, true)); /* wrong layout */
    dispatch_tics[567][0] = 0;
    g_nvn.pools[0].mapped = 0x10000;
    assert(!compute_image_mapped(dispatch_tics[567], 567, true)); /* copied, missing tail */
    assert(!compute_image_mapped(dispatch_tics[7], 7, true)); /* live registration too */
    g_nvn.pools[0].mapped = 0x20000;
    slab[0].pool_serial++;
    assert(!compute_image_mapped(dispatch_tics[567], 567, true));
    slab[0].pool_serial--;
    assert(!bad_shader_descriptors(&rs, st, &shader)); /* repair without rebind */
    dispatch_tics[567][1] = 0x4000;
    shader.nimg = 0;
    shader.ntex = 1;
    rs.tex[st][0] = 567;
    assert(bad_shader_descriptors(&rs, st, &shader));
    shader.ntex = 0;
    shader.nc2tex = 1;
    shader.c2tex[0].tex = O2N_PACK_C2_TEX;
    assert(bad_shader_descriptors(&rs, st, &shader));
    shader.nc2tex = 0;
    shader.ubo_slots = 1;
    rs.ubo[st][0][0] = 0x4000;
    rs.ubo[st][0][1] = 32;
    assert(bad_shader_descriptors(&rs, st, &shader));
    rs.ubo[st][0][0] = base;
    shader.nsbuf = 1;
    rs.ssbo[st][0][0] = 0x4000;
    rs.ssbo[st][0][1] = 32;
    assert(bad_shader_descriptors(&rs, st, &shader));
    rs.ssbo[st][0][0] = base;
    assert(!bad_shader_descriptors(&rs, st, &shader));
    assert(dispatch_skips == 5);
    assert(!storage_needs_zero(false, 0, 8u << 20)); /* stand-in failed */
    assert(!storage_needs_zero(false, base, 0));
    assert(storage_needs_zero(true, 0, 0));
    assert(!storage_needs_zero(true, base, 32));
    shader = (NvnShader){.ntex = 1};
    rs.tex[st][0] = 7 | (300u << 20);
    rs.samp_pool[0] = base;
    rs.samp_pool[1] = 301;
    assert(!bad_shader_descriptors(&rs, st, &shader));
    rs.samp_pool[1] = 256;
    assert(bad_shader_descriptors(&rs, st, &shader));
    shader.ntex = 0;
    shader.nc2tex = 1;
    shader.c2tex[0].tex = O2N_PACK_C2_TEX;
    assert(bad_shader_descriptors(&rs, st, &shader));
    rs.tex[st][0] = 7 | (255u << 20);
    assert(!bad_shader_descriptors(&rs, st, &shader));
    shader.nc2tex = 0;
    shader.ntex = 1;
    shader.tex[0].slot = O2N_PACK_TEX_FROM_IMAGE;
    rs.img[st][0] = 7 | (300u << 20);
    assert(!bad_shader_descriptors(&rs, st, &shader));
    rs.samp_pool[0] = 0;
    assert(compute_sampler_ok(7, false, rs.samp_pool));
    assert(!compute_sampler_ok(7 | (1u << 20), false, rs.samp_pool));
    tex_slabs[0] = g_nvn.tex[0] = NULL;

    uint8_t code[64] = {0};
    code[7] = 0xea;  /* scheduling control, not an instruction */
    code[15] = 0xeb; /* SULD */
    assert(!compute_bindless_stores(code, sizeof(code)));
    code[46] = 0x28;
    code[47] = 0xeb; /* immediate SUST */
    assert(!compute_bindless_stores(code, sizeof(code)));
    code[46] = 0x20; /* register SUST.B */
    assert(!compute_bindless_stores(code, 63));
    assert(compute_bindless_stores(code, sizeof(code)));
}

static void copy_blit_batches(void)
{
    CopyBlitBatch batch = {0}, other = {0};
    CopyAccess first = {{100, 200}, {400, 500}};
    CopyAccess second = {{100, 200}, {500, 600}};
    CopyAccess third = {{200, 300}, {600, 700}};
    assert(!copy_blit_can_append(NULL, first));
    assert(!copy_blit_can_append(&batch, (CopyAccess){{200, 100}, {400, 500}}));
    assert(!copy_blit_can_append(&batch, (CopyAccess){{100, 200}, {150, 250}}));
    assert(copy_blit_can_append(&batch, first));
    batch.access[batch.count++] = first;
    /* Adjacent allocations and a shared read-only source are independent. */
    assert(copy_blit_can_append(&batch, second));
    batch.access[batch.count++] = second;
    assert(copy_blit_can_append(&batch, third));
    batch.access[batch.count++] = third;
    /* Check dependencies against the entire batch, including its first copy. */
    assert(!copy_blit_can_append(&batch, (CopyAccess){{450, 451}, {800, 900}}));
    assert(!copy_blit_can_append(&batch, (CopyAccess){{800, 900}, {199, 201}}));
    assert(!copy_blit_can_append(&batch, (CopyAccess){{800, 900}, {499, 501}}));
    assert(copy_blit_can_append(&other, (CopyAccess){{450, 451}, {800, 900}}));
    for (uint32_t i = batch.count; i < COPY_BLIT_BATCH; i++) {
        CopyAccess next = {{100, 200}, {1000 + 100 * i, 1100 + 100 * i}};
        assert(copy_blit_can_append(&batch, next));
        batch.access[batch.count++] = next;
    }
    assert(!copy_blit_can_append(&batch, (CopyAccess){{100, 200}, {3000, 3100}}));
    batch.count = 0; /* after a dependency, list split or consumer */
    assert(copy_blit_can_append(&batch, (CopyAccess){{450, 451}, {800, 900}}));
    CopyAccess fill = {{0, 0}, {400, 500}};
    assert(copy_blit_can_append(&batch, fill));
    batch.access[batch.count++] = fill;
    assert(copy_blit_can_append(&batch, second));
    assert(copy_blit_can_append(&batch, (CopyAccess){{0, 0}, {500, 501}}));
    assert(!copy_blit_can_append(&batch, (CopyAccess){{499, 501}, {800, 900}}));
    assert(!copy_blit_can_append(&batch, (CopyAccess){{0, 0}, {399, 401}}));
    assert(!copy_blit_can_append(&batch, (CopyAccess){{0, 0}, {700, 700}}));
    batch.access[batch.count++] = second;
    assert(!copy_blit_can_append(&batch, (CopyAccess){{0, 0}, {199, 201}}));
    /* Only a pure CE run with a completed return acquire can use a
       cache-only exit barrier. A graphics write or failed acquire cannot. */
    for (unsigned i = 0; i < 8; i++) {
        assert(copy_exit_full(i & 1, i & 2, i & 4) == (i != 3));
    }
    for (uint32_t op = 0; op < NVN_OP_COUNT; op++) {
        bool indirect = op == OP_DRAW_INDIRECT || op == OP_DRAW_IDX_INDIRECT ||
                        op == OP_DISPATCH_INDIRECT || op == OP_MULTI_DRAW_COUNT;
        assert(copy_indirect_consumer(op) == indirect);
    }
    assert(!copy_indirect_consumer(UINT32_MAX));
}

static void fence_prefixes(void)
{
    unsigned channels[2] = {0};
    DkRasterizerState cmds[2] = {0};
    NvnQueueHost producers[] = {{.q = &channels[0], .cb = &cmds[0]},
                                {.q = &channels[1], .cb = &cmds[1]}};
    NvnQueueHost missing = {0};
    unsigned before = submits;
    assert(!replay_fence_prefix(NULL, 1));
    assert(!replay_fence_prefix(&missing, 1));
    missing.q = &channels[0];
    assert(!replay_fence_prefix(&missing, 1));
    assert(!replay_fence_prefix(&producers[0], 0));
    assert(submits == before);
    /* A later record on queue 2 sends its own pending signal before replay
       continues. Queue 1 is untouched. A cleared bitmap means no extra cut. */
    assert(replay_fence_prefix(&producers[1], UINT64_C(1) << 63));
    assert(prefix_queue == &producers[1] && submits == before + 1);
    assert(!replay_fence_prefix(&producers[1], 0));
    assert(submits == before + 1);
    prefix_queue = NULL;
}

int main(void)
{
    slots();
#ifdef O2N_TEST_THREADS
    concurrent_slots();
#endif
    constants();
    rasterizer();
    swaps();
    tiled_candidates();
    raw_release_slots();
    dispatch_addresses();
    assert(o2n_nvn_cold_observe(0x21, O2N_GPU_COLD_MIN));
    assert(o2n_nvn_cold_observe(0xe2, O2N_GPU_COLD_MIN));
    assert(!o2n_nvn_cold_observe(0xe2, O2N_GPU_COLD_MIN - 1));
    assert(!o2n_nvn_cold_observe(0x64, O2N_GPU_COLD_MIN));
    copy_blit_batches();
    fence_prefixes();
    puts("NVN slotmap, compute ring, rasterizer, tiled candidates, raw slot release, dispatch addresses, copy batches and fence prefixes passed");
    return 0;
}
