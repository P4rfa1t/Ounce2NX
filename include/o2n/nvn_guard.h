#pragma once

#include <stdbool.h>
#include <stdint.h>

/* OP_COUNTER uses slot 1 for ResetCounter, which has no destination.
   OP_REPORT_VALUE stores the literal value in slot, including 1. */
static inline bool o2n_nvn_report_writes(bool counter, uint32_t slot)
{
    return !counter || slot != 1;
}

/* An offset is ambiguous. A live GPU mapping always wins, including
   partial blocks. Call after translating CPU and shader pool aliases. */
static inline bool o2n_nvn_bad_offset(uint64_t addr, uint64_t limit, bool (*mapped)(uint64_t))
{
    return addr < limit && !mapped(addr);
}

/* A cached binding can predate publication of the failed pool size.
   A null, empty binding is an unbind and retains stand-in semantics. */
static inline bool o2n_nvn_bad_compute_buffer(const uint64_t extent[2], uint64_t failed,
                                              bool (*mapped)(uint64_t))
{
    return extent[0] ? o2n_nvn_bad_offset(extent[0], failed, mapped) : extent[1] != 0;
}

/* Maxwell TIC address, including texel buffers and layered images. */
static inline uint64_t o2n_nvn_tic_address(const uint32_t *words)
{
    return words ? (uint64_t)words[1] | (uint64_t)(words[2] & 0xffffu) << 32 : 0;
}

/* Only replace a fully cleared slot. A partially written TIC or a live
   registration with a zero low address word must never be overwritten. */
static inline bool o2n_nvn_tic_empty(const uint32_t *w)
{
    return w && !(w[0] | w[1] | w[2] | w[3] | w[4] | w[5] | w[6] | w[7]);
}

/* A layer or texel offset can turn a missing base into a nonzero TIC
   even before GetBufferAddress reports a failure. Probe the first 64 KiB
   and extend the probe through the largest failed allocation. */
static inline bool o2n_nvn_tic_valid(uint64_t addr, uint64_t failed, bool (*mapped)(uint64_t))
{
    uint64_t limit = failed < 0x10000u ? 0x10000u : failed;
    return addr && addr != 0xffffffffffffull && !o2n_nvn_bad_offset(addr, limit, mapped);
}

/* BindImage may precede SetTexturePool. Resolve each consumed slot at
   draw/dispatch so a pool switch or repair can fix an unchanged handle. */
static inline bool o2n_nvn_bad_binding(uint64_t handle, bool image, uint64_t dummy,
                                      const uint32_t *tic, uint64_t failed, bool (*mapped)(uint64_t))
{
    uint64_t addr = o2n_nvn_tic_address(tic);
    uint32_t id = (uint32_t)handle & 0xfffffu;
    /* Reserved null samples may read white. Never allow stores to it. */
    return !o2n_nvn_tic_valid(addr, failed, mapped) || (dummy && addr == dummy && (image || id));
}

typedef struct {
    uint32_t buffers[6]; /* low 16 uniform slots, high 16 storage slots */
    uint16_t vertex;
    uint8_t stages;
} O2nNvnInvalid;

static inline void o2n_nvn_invalid_buffer(O2nNvnInvalid *s, unsigned stage, unsigned slot,
                                          bool storage, bool invalid)
{
    if (stage >= 6 || slot >= 16) {
        return;
    }
    uint32_t bit = 1u << (slot + (storage ? 16 : 0));
    s->buffers[stage] = (s->buffers[stage] & ~bit) | (invalid ? bit : 0);
    if (s->buffers[stage]) {
        s->stages |= 1u << stage;
    } else {
        s->stages &= ~(1u << stage);
    }
}

static inline void o2n_nvn_invalid_vertex(O2nNvnInvalid *s, unsigned slot, bool invalid)
{
    if (slot < 16) {
        uint32_t bit = 1u << slot;
        s->vertex = (s->vertex & ~bit) | (invalid ? bit : 0);
    }
}

static inline bool o2n_nvn_invalid_used(const O2nNvnInvalid *s, unsigned stage, uint32_t used)
{
    return stage < 6 && (s->buffers[stage] & used) != 0;
}

static inline bool o2n_nvn_skip_work(const O2nNvnInvalid *s, bool compute, bool bad_arguments)
{
    return bad_arguments || (compute ? (s->stages & 32u) : (s->stages & 31u) || s->vertex);
}
