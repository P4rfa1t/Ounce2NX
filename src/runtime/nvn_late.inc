/*
 * Included by nvn_dk.c after nvn_cold.inc. A late pool has its own sparse
 * address from the start. Create its deko3d blocks once, at first use or
 * during idle service. The original and any copied TICs stay valid without
 * mutating descriptors on a game thread or replacing a healed image.
 */
#define LATE_SPAN (16ull << 20)
#define LATE_Q 8192u
#define LATE_FREE O2N_SCHED_WATCH_BELOW

static struct {
    bool want;
    uint32_t head, tail;
    struct {
        uint32_t slot, gen;
    } q[LATE_Q];
    uint64_t idle_ns, idle_retry_at, made, bytes, used, idle;
    /* First rejection per texture. Cold and late share the admission path. */
    uint64_t cold_made, unsupported, policy, setup;
} g_late;

void o2n_nvn_set_late(bool on)
{
    g_late.want = on;
}

/* The same guarded allocation used by ordinary pool ranges. Fixed
   placement avoids patching an unknown number of copies of the TIC. */
static void *late_block(uint32_t slot, uint8_t *cpu, uint64_t size, uint64_t gpu, uint32_t *rc)
{
    if (!o2n_nvn_image_address(gpu, 0, size) || ((gpu | size) & (O2N_COLD_PAGE - 1))) {
        *rc = k_fail;
        return NULL;
    }
    DkMemBlockMaker mm;
    dkMemBlockMakerDefaults(&mm, g_nvn.dev, (uint32_t)size);
    mm.flags = DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached;
    mm.storage = cpu;
    armDCacheFlush(cpu, size);
    g_space_pool = slot;
    DkMemBlock mb = memblock_make(&mm, (uintptr_t)__builtin_return_address(0), false, true);
    *rc = mb ? o2n_nvn_late_map(mb, cpu, size, gpu) : k_fail;
    if (*rc && mb) {
        dkMemBlockDestroy(mb);
        return NULL;
    }
    return mb;
}

static bool late_warm(NvnCold *u, bool idle)
{
    if (!cold_warm(u, idle)) {
        return false;
    }
    __atomic_add_fetch(idle ? &g_late.idle : &g_late.used, 1, __ATOMIC_RELAXED);
    return true;
}

static bool deferred_tex(uint32_t slot, NvnTexHost *h, NvnPoolHost *p, const NvnTex *t,
                         const DkImageLayout *il, uint64_t off, uint64_t size)
{
    bool cold = cold_enabled();
    if ((!cold && !g_late.want) || !size || off >= p->size || size > p->size - off) {
        return false;
    }
    bool a1 = o2n_cold_pool_flags(p->flags) && (p->flags & NVN_POOL_COMPRESSIBLE);
    if (!cold_supported()) {
        __atomic_add_fetch(&g_late.unsupported, 1, __ATOMIC_RELAXED);
        COLD_ADD(a1_unsupported, a1);
        return false;
    }
    if (!o2n_cold_pool_flags(p->flags)) {
        COLD_ADD(rej_flags, 1);
        return false;
    }
    O2nColdBacking backing = O2N_COLD_UNUSED;
    uint64_t lo = off & ~(O2N_COLD_PAGE - 1);
    uint64_t hi = (off + size + O2N_COLD_PAGE - 1) & ~(O2N_COLD_PAGE - 1);
    if (hi > p->size) {
        hi = p->size;
    }
    if (!cold_fits(p, lo, hi) || !p->phys_epoch) {
        COLD_ADD(rej_gb, 1);
        COLD_ADD(a1_gb, a1);
        return false;
    }
    if (!p->cold || a1) {
        if (p->mb && !cold_fits(p, 0, p->size)) {
            COLD_ADD(rej_gb, 1);
            COLD_ADD(a1_gb, a1);
            return false;
        }
        O2nColdPoolUse use = {
            .state = p->state,
            .block = p->mb != NULL,
            .plain = p->noimage && p->gpu && p->gpu != DK_GPU_ADDR_INVALID && !p->ximg,
            .retry = p->retry_block_at && !p->gpu,
            .mixed = __atomic_load_n(&p->mixed, __ATOMIC_ACQUIRE),
            .busy = cold_busy(p),
        };
        backing = o2n_cold_backing(p->flags, p->size, use);
        bool borrow = backing == O2N_COLD_BORROW;
        if (backing == O2N_COLD_USED || (p->cold && p->cold->borrowed != borrow) ||
            (backing == O2N_COLD_RETRY && p->cold && !p->cold->late) ||
            (borrow && !o2n_nvn_late_can_borrow(p->mb, p->cpu, p->size))) {
            COLD_ADD(rej_used, 1);
            if (a1 && COLD_ADD(a1_used, 1) <= 16) {
                O2N_INFO("NVN: deferred 0xa1 pool %u serial %u texture %u format 0x%x flags 0x%x "
                         "used: state=%u block=%u plain=%u mixed=%u busy=%u ranges=%u",
                         h->pool, p->serial, slot, t->format, t->flags, use.state, use.block,
                         use.plain, use.mixed, use.busy, p->ranges != NULL);
            }
            return false;
        }
    }
    uint32_t bw, bh;
    o2n_nvn_block_size(t->format, &bw, &bh);
    bool compressed = bw > 1 || bh > 1;
    bool sparse = o2n_cold_sparse(cold, p->size, backing, compressed, t->levels);
    if (!cold_layout(t, il, off, p, backing, sparse)) {
        COLD_ADD(rej_layout, 1);
        if (a1 && COLD_ADD(a1_layout, 1) <= 16) {
            O2N_INFO("NVN: deferred 0xa1 pool %u serial %u texture %u format 0x%x flags 0x%x "
                     "layout: generic=%u levels=%u samples=%u offset=0x%lx pool_size=0x%lx",
                     h->pool, p->serial, slot, t->format, t->flags, o2n_nvn_cold_layout(il),
                     t->levels, t->samples, (unsigned long)off, (unsigned long)p->size);
        }
        return false;
    }
    bool late = p->cold ? p->cold->late : !sparse;
    uint64_t span = backing == O2N_COLD_BORROW ? p->size : size;
    if (late && (!g_late.want || span > LATE_SPAN)) {
        __atomic_add_fetch(&g_late.policy, 1, __ATOMIC_RELAXED);
        COLD_ADD(a1_policy, a1);
        return false;
    }
    /* A pre-existing device mapping spanning part of a sparse page
       cannot be rebound with a different cache attribute. Choose the
       normal image path before publishing a stable sparse address. */
    uint64_t whole = p->size & ~(O2N_COLD_PAGE - 1);
    if (backing != O2N_COLD_BORROW && !(p->cold && p->cold->borrowed) &&
        (o2n_nvn_pinned(&g_nvn_pins, (uintptr_t)p->cpu + lo, hi - lo) ||
         o2n_nvn_kept_overlap((uintptr_t)p->cpu + lo, hi - lo) ||
         !cold_uniform_pages(p, lo, hi < whole ? hi : whole))) {
        __atomic_add_fetch(&g_late.setup, 1, __ATOMIC_RELAXED);
        COLD_ADD(a1_setup, a1);
        return false;
    }
    if (!cold_tex(h, p, il, off, size, late)) {
        __atomic_add_fetch(&g_late.setup, 1, __ATOMIC_RELAXED);
        COLD_ADD(a1_setup, a1);
        return false;
    }
    if (late) {
        COLD_ADD(a1_late, a1);
        COLD_ADD(a1_borrow, backing == O2N_COLD_BORROW);
        COLD_ADD(a1_retry, backing == O2N_COLD_RETRY);
        __atomic_add_fetch(&g_late.made, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_late.bytes, size, __ATOMIC_RELAXED);
        if (g_late.head - g_late.tail < LATE_Q) {
            uint32_t i = g_late.head++ % LATE_Q;
            g_late.q[i].slot = slot;
            g_late.q[i].gen = h->gen;
        }
    } else {
        COLD_ADD(a1_cold, a1);
        __atomic_add_fetch(&g_late.cold_made, 1, __ATOMIC_RELAXED);
    }
    /* The TIC uses the generic image VA. Keep the published pitch VA
       for TextureGetTextureAddress and raw buffer users. */
    h->gpu = o2n_nvn_image_address(p->cold->borrowed ? p->gpu : p->cold_gpu, off, size);
    h->ibytes = size;
    /* cold_tex checked both bases before installing the run. */
    if (!h->gpu) {
        return false;
    }
    return true;
}

/* No graphics call outstanding. Try just one pool before checking the
   mailbox again. Entries may outlive both the image and the pool. */
bool o2n_nvn_late_idle(void)
{
    uint32_t waiting = g_late.head - g_late.tail;
    if (!waiting || g_late.idle_ns >= (waiting > 128 ? 12000000 : 6000000)) {
        return false;
    }
    /* Unlike the per-present budget this survives presents and submits.
       Demand is independent of the service's idle headroom probe. */
    u64 now = armGetSystemTick();
    if (now < g_late.idle_retry_at) {
        return false;
    }
    u64 used, total;
    if (svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0) ||
        svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0) ||
        used >= total || total - used < LATE_FREE || !o2n_reclaim_texture_idle(total - used)) {
        g_late.idle_retry_at = now + armNsToTicks(O2N_COLD_RETRY_NS);
        return false;
    }
    while (g_late.head != g_late.tail) {
        uint32_t i = g_late.tail++ % LATE_Q;
        NvnTexHost *h = nvn_tex_host(g_late.q[i].slot);
        if (!h || !h->used || !h->ok || h->fini || h->gen != g_late.q[i].gen || !h->late) {
            continue;
        }
        NvnPoolHost *p = &g_nvn.pools[h->pool - 1];
        NvnCold *u = p->cold;
        if (!p->used || p->serial != h->pool_serial || !u ||
            !o2n_cold_retry_due(&u->retry, now, true) ||
            (u->hot && !u->missing)) {
            continue;
        }
        NvnGuard guard;
        u64 start = armGetSystemTick();
        if (GUARD_TRY(&guard)) {
            g_late.idle_ns = UINT64_MAX;
            return false;
        }
        (void)late_warm(u, true);
        GUARD_END(&guard);
        g_late.idle_ns += armTicksToNs(armGetSystemTick() - start);
        return true;
    }
    return false;
}

void o2n_nvn_late_log_status(void)
{
#define LATE_READ(f) ((unsigned long)__atomic_load_n(&g_late.f, __ATOMIC_RELAXED))
#define REJ_READ(f) ((unsigned long)__atomic_load_n(&g_cold.rej_##f, __ATOMIC_RELAXED))
    if (g_cold.want || g_late.want) {
        O2N_INFO("NVN: deferred textures: cold=%lu late=%lu skipped: unsupported=%lu flags=%lu "
                 "pool=%lu layout=%lu policy=%lu setup=%lu",
                 LATE_READ(cold_made), LATE_READ(made), LATE_READ(unsupported), REJ_READ(flags),
                 REJ_READ(gb) + REJ_READ(used), REJ_READ(layout), LATE_READ(policy), LATE_READ(setup));
    }
    if (g_late.want) {
        O2N_INFO("NVN: late textures: textures=%lu deferred_mib=%lu demand=%lu idle=%lu failures=%lu",
                 LATE_READ(made), LATE_READ(bytes) >> 20, LATE_READ(used), LATE_READ(idle),
                 (unsigned long)__atomic_load_n(&g_cold.late_failed, __ATOMIC_RELAXED));
    }
#undef REJ_READ
#undef LATE_READ
}
