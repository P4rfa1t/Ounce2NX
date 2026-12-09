#pragma once

#include <stdbool.h>
#include <stdint.h>

#define O2N_KICKOFF_CHUNK 256u
#define O2N_KICKOFF_RETRIES 16u
#define O2N_KICKOFF_FENCE_WAIT (1u << 0)
#define O2N_KICKOFF_FENCE_GET (1u << 1)
#define O2N_KICKOFF_FENCE_INCR_VALUE (1u << 8)
#define O2N_KICKOFF_TIMEOUT 0xd5cu

typedef uint32_t (*O2nKickoffSubmit)(void *ctx, uint32_t offset, uint32_t count,
                                     uint32_t flags, bool last);

/* The retry budget covers the entire kickoff. On error, submitted is the
   accepted prefix, which the caller can remove from its pending entries. */
static inline uint32_t o2n_kickoff_submit(uint32_t count, uint32_t flags,
                                          O2nKickoffSubmit submit, void (*wait)(void),
                                          void *ctx, uint32_t *submitted)
{
    uint32_t retries = O2N_KICKOFF_RETRIES;
    *submitted = 0;
    do {
        uint32_t left = count - *submitted;
        bool last = left <= O2N_KICKOFF_CHUNK;
        uint32_t chunk = last ? left : O2N_KICKOFF_CHUNK;
        uint32_t chunk_flags = flags;
        if (*submitted) {
            chunk_flags &= ~O2N_KICKOFF_FENCE_WAIT;
        }
        if (!last) {
            chunk_flags &= ~O2N_KICKOFF_FENCE_GET;
            /* Both operations use fence.value. Keep only the wait on the
               first chunk when the caller requests a wait and an increment. */
            if (chunk_flags & O2N_KICKOFF_FENCE_WAIT) {
                chunk_flags &= ~O2N_KICKOFF_FENCE_INCR_VALUE;
            }
        }
        for (;;) {
            uint32_t rc = submit(ctx, *submitted, chunk, chunk_flags, last);
            if (!rc) {
                break;
            }
            if (rc != O2N_KICKOFF_TIMEOUT || !retries) {
                return rc;
            }
            retries--;
            wait();
        }
        *submitted += chunk;
    } while (*submitted < count);
    return 0;
}
