/*
 * Texture descriptors that outlive their texture's memory.
 *
 * A game may give a memory pool back while a descriptor it registered for a
 * texture in that pool is still in its texture pool, and draw with it later.
 * On the Switch 2 such a draw reads whatever the memory holds by then; here
 * the pool's GPU mapping goes with the pool, and the draw faults the GPU.
 *
 * This notes the memory pool of the texture last registered at each entry of
 * the registration table (nvn_priv.h NvnRegEntry). When a pool goes, the
 * runtime puts a placeholder over the descriptors of its textures. A
 * descriptor is only written over while the game's memory still holds the
 * one that was registered: a game may use a texture pool's memory for
 * something else without finalizing the texture pool.
 *
 * One lock of the caller's around every call but o2n_sd_next. Portable:
 * tested on the host.
 */
#ifndef O2N_STALEDESC_H
#define O2N_STALEDESC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define O2N_SD_ENTRIES 163840u /* textures, then images (NVN_REG_*_PAGES pages each) */
#define O2N_SD_TEXPOOLS 4u     /* texture pools followed at once (a game has one or two) */
#define O2N_SD_MEMPOOLS 8192u  /* memory pool slots, from 1 (O2N_NVN_MAX_POOLS) */

#define O2N_SD_SLOT 0x3FFFu /* of O2nStaleDesc.at: the memory pool */
#define O2N_SD_TP_SHIFT 14u /* and above it the texture pool's place in tp */

typedef struct {
    struct {
        uint8_t *mem;  /* its descriptors; NULL: free */
        uint32_t slot; /* the memory pool it lies in */
    } tp[O2N_SD_TEXPOOLS];
    uint32_t turn; /* the place the next new texture pool gets when none is free */
    uint32_t has[(O2N_SD_MEMPOOLS + 32u) / 32u]; /* memory pools with a texture noted */
    _Alignas(8) uint16_t at[O2N_SD_ENTRIES]; /* where the texture lies, 0: nowhere followed */
    uint16_t tag[O2N_SD_ENTRIES];            /* of its descriptor (o2n_sd_tag) */
} O2nStaleDesc;

/* What tells a descriptor from other data: its image's address, which stays
   when the runtime writes it again for a later level (nvn.c tex_skip). */
static inline uint16_t o2n_sd_tag(const void *desc)
{
    uint32_t w[2];
    __builtin_memcpy(w, (const uint8_t *)desc + 4, sizeof(w));
    const uint32_t h = (w[0] ^ (w[1] & 0xFFFFu) * 0x9E3779B1u) * 0x85EBCA6Bu;
    return (uint16_t)(h >> 16);
}

/* A descriptor was written for entry k into the texture pool at mem in memory
   pool tp_slot; its texture lies in memory pool slot (0: nothing to follow). */
static inline void o2n_sd_note(O2nStaleDesc *s, uint32_t k, uint32_t slot, uint32_t tp_slot,
                               uint8_t *mem, const void *desc)
{
    uint32_t i = 0;
    if (k >= O2N_SD_ENTRIES) {
        return;
    }
    if (!slot || slot > O2N_SD_MEMPOOLS) {
        __atomic_store_n(&s->at[k], 0, __ATOMIC_RELAXED);
        return;
    }
    while (i < O2N_SD_TEXPOOLS && (s->tp[i].mem != mem || s->tp[i].slot != tp_slot)) {
        i++;
    }
    if (i == O2N_SD_TEXPOOLS) {
        for (i = 0; i < O2N_SD_TEXPOOLS && s->tp[i].mem; i++) {
        }
        if (i == O2N_SD_TEXPOOLS) {
            i = s->turn++ % O2N_SD_TEXPOOLS;
        }
        s->tp[i].mem = mem;
        s->tp[i].slot = tp_slot;
    }
    s->has[slot / 32u] |= 1u << (slot % 32u);
    s->tag[k] = o2n_sd_tag(desc);
    __atomic_store_n(&s->at[k], (uint16_t)(slot | i << O2N_SD_TP_SHIFT), __ATOMIC_RELAXED);
}

/* The texture pool at mem in memory pool tp_slot was finalized. */
static inline void o2n_sd_texpool_gone(O2nStaleDesc *s, uint32_t tp_slot, const uint8_t *mem)
{
    for (uint32_t i = 0; i < O2N_SD_TEXPOOLS; i++) {
        if (s->tp[i].mem == mem && s->tp[i].slot == tp_slot) {
            s->tp[i].mem = NULL;
        }
    }
}

/* Memory pool slot goes: the texture pools in it are forgotten, their memory
   is the game's again. False when no texture in it was noted, else the
   caller looks for the entries (o2n_sd_next, o2n_sd_take). */
static inline bool o2n_sd_gone(O2nStaleDesc *s, uint32_t slot)
{
    if (!slot || slot > O2N_SD_MEMPOOLS) {
        return false;
    }
    for (uint32_t i = 0; i < O2N_SD_TEXPOOLS; i++) {
        if (s->tp[i].slot == slot) {
            s->tp[i].mem = NULL;
        }
    }
    const uint32_t bit = 1u << (slot % 32u), had = s->has[slot / 32u];
    s->has[slot / 32u] = had & ~bit;
    return (had & bit) != 0;
}

/* The first entry from k below end whose texture lies in memory pool slot;
   end when there is none. Four at a time; without the lock, so ask
   o2n_sd_take. end is a multiple of 4. */
static inline uint32_t o2n_sd_next(const O2nStaleDesc *s, uint32_t slot, uint32_t k, uint32_t end)
{
    typedef uint64_t __attribute__((may_alias)) Four;
    const uint64_t ones = 0x0001000100010001ull;
    while (k < end) {
        if (!(k & 3u)) {
            const uint64_t x = (__atomic_load_n((const Four *)(const void *)&s->at[k],
                                                __ATOMIC_RELAXED) &
                                ones * O2N_SD_SLOT) ^
                               ones * slot;
            if (!((x - ones) & ~x & ones << 15)) {
                k += 4u;
                continue;
            }
        }
        if ((__atomic_load_n(&s->at[k], __ATOMIC_RELAXED) & O2N_SD_SLOT) == slot) {
            return k;
        }
        k++;
    }
    return end;
}

/* Entry k, the descriptor id of its texture pool, if its texture lies in
   memory pool slot and the descriptor is still there: where it is, and in
   *tp_slot the memory pool that is in. Else NULL. The entry is free after. */
static inline uint8_t *o2n_sd_take(O2nStaleDesc *s, uint32_t slot, uint32_t k, uint32_t id,
                                   uint32_t *tp_slot)
{
    const uint32_t at = s->at[k];
    if ((at & O2N_SD_SLOT) != slot) {
        return NULL;
    }
    __atomic_store_n(&s->at[k], 0, __ATOMIC_RELAXED);
    uint8_t *mem = s->tp[at >> O2N_SD_TP_SHIFT].mem;
    if (!mem || o2n_sd_tag(mem + (uint64_t)id * 32u) != s->tag[k]) {
        return NULL;
    }
    *tp_slot = s->tp[at >> O2N_SD_TP_SHIFT].slot;
    return mem + (uint64_t)id * 32u;
}

#endif
