#pragma once

#include "o2n/nvn_abi.h"
#include "o2n/rt_heal.h"

/* Service thread owns allocation and list links. Game threads can only
   revoke a claim before overwriting the slot or releasing its storage. */
typedef struct O2nNvnPending {
    struct O2nNvnPending *next;
    O2nRtDescriptor key;
    NvnView view;
    uint32_t id;
    uint64_t claim, owner_claim;
    bool image;
} O2nNvnPending;

static inline uint64_t o2n_nvn_claim_next(uint64_t *claim)
{
    if (!++*claim) {
        ++*claim;
    }
    return *claim;
}

static inline bool o2n_nvn_claim_matches(uint64_t claim, uint64_t current)
{
    return claim && claim == current;
}

/* Take a matching descriptor or recycle one invalidated by an overwrite.
   With no texture, only collect revoked entries. Caller holds the lock. */
static inline O2nNvnPending *o2n_nvn_pending_pop(O2nNvnPending **link, const O2nRtHeal *h)
{
    while (*link && (*link)->key.address && (!h || !o2n_rt_owns(&(*link)->key, h))) {
        link = &(*link)->next;
    }
    O2nNvnPending *d = *link;
    if (d) {
        __atomic_store_n(link, d->next, __ATOMIC_RELEASE);
    }
    return d;
}

void o2n_nvn_degraded(uint32_t slot, uint32_t pool, bool active);
void o2n_nvn_pending_add(O2nNvnPending *d);
O2nNvnPending *o2n_nvn_pending_take(const O2nRtHeal *h, bool refresh, unsigned *count,
                                     bool *deferred);
bool o2n_nvn_render_format(uint32_t format);
