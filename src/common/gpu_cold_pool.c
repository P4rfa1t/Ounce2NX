#include "o2n/gpu_cold_pool.h"

#include <lz4.h>
#include <string.h>

#define CHUNK O2N_GPU_COLD_CHUNK

const char *o2n_gpu_cold_blocker(const O2nGpuColdGate *g)
{
    if (g->flags != 0x21 || g->bytes < O2N_GPU_COLD_MIN || g->bytes > SIZE_MAX ||
        g->bytes % CHUNK || !g->resident) {
        return "backing";
    }
    if (g->live) {
        return g->live < 0 ? "unknown_descriptors" : "opaque_bindless";
    }
    if (g->writable) {
        return "writable";
    }
    if (!g->exclusive || !g->intercepted) {
        return "guest_alias_or_untracked_address";
    }
    if (!g->fenced || g->idle_frames < 180) {
        return "busy";
    }
    return NULL;
}

static int encode(const O2nGpuColdOps *ops, size_t offset, O2nGpuColdScratch *s)
{
    if (!ops->read(ops->ctx, offset, s->raw)) {
        return 0;
    }
    return LZ4_compress_default((const char *)s->raw, (char *)s->encoded,
                                CHUNK, sizeof(s->encoded));
}

bool o2n_gpu_cold_probe(const O2nGpuColdOps *ops, size_t bytes, O2nGpuColdScratch *s)
{
    if (bytes < 8 * CHUNK || bytes % CHUNK) {
        return false;
    }
    unsigned total = 0;
    for (unsigned i = 0; i < 8; i++) {
        int n = encode(ops, ((bytes / CHUNK - 1) * i / 7) * CHUNK, s);
        if (!n) {
            return false;
        }
        total += (unsigned)n;
    }
    return total * 100 <= 55 * 8 * CHUNK;
}

bool o2n_gpu_cold_save(O2nGpuColdStore *store, const O2nGpuColdGate *gate,
                       const O2nGpuColdOps *ops, O2nGpuColdScratch *s)
{
    if (store->used || !store->data || o2n_gpu_cold_blocker(gate)) {
        return false;
    }
    if (!o2n_gpu_cold_probe(ops, gate->bytes, s)) {
        if (store->stats) {
            __atomic_add_fetch(&store->stats->probe_skips, 1, __ATOMIC_RELAXED);
        }
        return false;
    }
    size_t used = 0;
    for (size_t off = 0; off < gate->bytes; off += CHUNK) {
        uint32_t n = encode(ops, off, s);
        if (!n || sizeof(n) + n > store->capacity - used) {
            return false;
        }
        memcpy(store->data + used, &n, sizeof(n));
        memcpy(store->data + used + sizeof(n), s->encoded, n);
        used += sizeof(n) + n;
    }
    if (used > gate->bytes / 100 * 55 || !ops->release(ops->ctx)) {
        return false;
    }
    store->original = gate->bytes;
    store->used = used;
    O2nGpuColdStats *stats = store->stats;
    if (stats) {
        __atomic_add_fetch(&stats->compressed, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&stats->original_bytes, gate->bytes, __ATOMIC_RELAXED);
        __atomic_add_fetch(&stats->compressed_bytes, used, __ATOMIC_RELAXED);
        __atomic_add_fetch(&stats->saved_bytes, gate->bytes - used, __ATOMIC_RELAXED);
    }
    return true;
}

bool o2n_gpu_cold_restore(O2nGpuColdStore *store, const O2nGpuColdOps *ops,
                          O2nGpuColdScratch *s)
{
    if (!store->used) {
        return true;
    }
    uint64_t start = ops->milliseconds ? ops->milliseconds(ops->ctx) : 0;
    if (store->used > store->capacity || !store->original || store->original % CHUNK ||
        !ops->allocate(ops->ctx, store->original)) {
        return false;
    }
    size_t pos = 0;
    for (size_t off = 0; off < store->original; off += CHUNK) {
        uint32_t n;
        if (store->used - pos < sizeof(n)) {
            goto fail;
        }
        memcpy(&n, store->data + pos, sizeof(n));
        pos += sizeof(n);
        if (!n || n > sizeof(s->encoded) || n > store->used - pos ||
            LZ4_decompress_safe((const char *)store->data + pos, (char *)s->raw,
                                n, CHUNK) != CHUNK ||
            !ops->write(ops->ctx, off, s->raw)) {
            goto fail;
        }
        pos += n;
    }
    if (pos != store->used || !ops->publish(ops->ctx)) {
        goto fail;
    }
    O2nGpuColdStats *stats = store->stats;
    if (stats) {
        __atomic_add_fetch(&stats->restored, 1, __ATOMIC_RELAXED);
        __atomic_sub_fetch(&stats->saved_bytes, store->original - store->used, __ATOMIC_RELAXED);
        uint64_t ms = ops->milliseconds ? ops->milliseconds(ops->ctx) - start : 0;
        if (ms > __atomic_load_n(&stats->restore_ms_max, __ATOMIC_RELAXED)) {
            __atomic_store_n(&stats->restore_ms_max, ms, __ATOMIC_RELAXED);
        }
    }
    store->used = store->original = 0;
    return true;
fail:
    ops->abort(ops->ctx);
    return false;
}
