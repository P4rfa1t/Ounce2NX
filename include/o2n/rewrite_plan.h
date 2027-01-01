#pragma once

#include "o2n/rewrite_cache.h"
#include "o2n/hook.h"
#include "o2n/patch.h"

/* Stub sizing and emission are part of the rewriter key, independent of the file format. */
#define O2N_PLAN_STUB_ABI "stubs-6"

/* Boot-only envelope around the verified, address-free module records. */
typedef struct {
    uint8_t rewriter[32], nso[32], layout[32], patch[32];
} O2nPlanKey;

typedef enum {
    O2N_PLAN_HIT, O2N_PLAN_MISSING, O2N_PLAN_IO, O2N_PLAN_MAGIC, O2N_PLAN_VERSION,
    O2N_PLAN_REWRITER, O2N_PLAN_NSO, O2N_PLAN_LAYOUT, O2N_PLAN_PATCH, O2N_PLAN_SIZE,
    O2N_PLAN_INTEGRITY, O2N_PLAN_UNVERIFIED, O2N_PLAN_MEMORY
} O2nPlanResult;

bool o2n_plan_mask_patches(const O2nArenaLayout *layout, uint8_t *arena,
                           const O2nRewriteOptions *opt, const O2nPatch *patches,
                           uint32_t count, bool restore, char *err, size_t errsz);
void o2n_plan_key_init(O2nPlanKey *key, const O2nArenaLayout *layout,
                       const O2nRewriteOptions *opt, O2nSha256 *patch);
void o2n_plan_key_hooks(O2nSha256 *sha, const O2nHookDef *hooks, uint32_t count);
void o2n_plan_key_words(O2nSha256 *sha, const O2nPatch *words, uint32_t count);
const char *o2n_plan_reason(O2nPlanResult result);
O2nPlanResult o2n_plan_load(const char *path, const O2nPlanKey *key, O2nRewriteCache *cache,
                            const O2nArenaLayout *layout, const uint8_t *arena,
                            const O2nRewriteOptions *opt);
O2nPlanResult o2n_plan_save(const char *path, const O2nPlanKey *key, const O2nRewriteCache *cache,
                            const O2nArenaLayout *layout, const uint8_t *arena,
                            const O2nRewriteOptions *opt);
