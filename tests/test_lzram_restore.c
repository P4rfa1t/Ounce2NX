#include "o2n/commit.h"
#include "o2n/zram.h"
#include "lzram_review.h"
#include <assert.h>
#include <stdio.h>

#ifdef O2N_TEST_THREADS
#include <pthread.h>

static void *observe(void *arg)
{
    O2nCommit *c = arg;
    for (unsigned i = 0; i < 3000; i++) {
        while (o2n_commit_zrec(c, 1)) {
        }
        /* Seeing a resident record must also expose the reset retry run. */
        assert(c->repeat_run == 0);
        __atomic_store_n(&c->zrec[1], O2N_ZREC_BUSY, __ATOMIC_RELEASE);
    }
    return NULL;
}
#endif

static uint32_t unmap_rc, calls;

uint32_t o2n_commit_svc_unmap(uint64_t addr, uint64_t bytes)
{
    assert(addr == 0x100000 + 63 * 4096 && bytes == 3 * 4096);
    calls++;
    return unmap_rc;
}

static void release_runs(void)
{
    /* Cross a bitmap word and leave both neighbours alone. */
    uint64_t bits[] = {3ull << 62, 7, 3}, charged = 5, lost = 0;
    unmap_rc = 1;
    o2n_store_release(bits, &charged, &lost, 0x100000, 128, 63, 3);
    assert(calls == 1 && charged == 5 && lost == 3);
    assert(bits[0] == 3ull << 62 && bits[1] == 7);
    o2n_store_release(bits, &charged, &lost, 0x100000, 128, 128, 2);
    assert(calls == 1 && charged == 3 && lost == 3 && !bits[2]);
    /* A separate successful release with the same geometry. */
    unmap_rc = 0;
    lost = 0;
    o2n_store_release(bits, &charged, &lost, 0x100000, 128, 63, 3);
    assert(calls == 2 && !charged && !lost && bits[0] == 1ull << 62 && bits[1] == 4);
}

int main(void)
{
    release_runs();
    assert(!o2n_restore_refill(0, (32ull << 20) - 1, false));
    assert(!o2n_restore_refill(0, 64ull << 20, true));
    assert(o2n_restore_refill(3, 32ull << 20, false));
    assert(!o2n_restore_refill(4, 32ull << 20, false));
    assert(!o2n_restore_take(0, O2N_COMMIT_RC_LIMIT));
    assert(!o2n_restore_take(1, 0));
    assert(!o2n_restore_take(1, UINT32_MAX));
    assert(o2n_restore_take(1, O2N_COMMIT_RC_LIMIT));
    assert(o2n_restore_take(4, O2N_COMMIT_RC_NOMEM));
    O2nReview q = {0};
    uint64_t idx;
    for (unsigned i = 0; i <= O2N_REVIEW_CAP; i++) {
        o2n_review_add(&q, i, UINT32_MAX - 100);
    }
    assert(!o2n_review_due(&q, 148, &idx));
    for (unsigned i = 0; i < O2N_REVIEW_CAP; i++) {
        assert(o2n_review_due(&q, 149, &idx) && idx == i);
    }
    assert(!o2n_review_due(&q, 149, &idx));
    assert(!o2n_lzram_heap_ready(0));
    assert(!o2n_lzram_heap_ready(6ull << 20));
    assert(!o2n_lzram_heap_ready((64ull << 20) - 1));
    assert(o2n_lzram_heap_ready(64ull << 20));
    uint64_t mapped = 3;
    uint32_t records[2] = {0};
    O2nCommit c = {.base = 0x100000, .shift = 16, .bitmap = &mapped, .zrec = records};
    c.repeat_far = c.base + 65536 + 56;
    /* Interleave first faults and waiting peers at one FAR across many
       more evictions than the assembly's bounded retry allowance. */
    for (unsigned i = 0; i < 3000; i++) {
        records[1] = O2N_ZREC_BUSY;
        c.repeat_run += 2;
        assert(c.repeat_run == 2);
        o2n_commit_restored(&c, 1);
        assert(!o2n_commit_zrec(&c, 1));
        assert(!c.repeat_run && mapped == 3);
    }
#ifdef O2N_TEST_THREADS
    pthread_t peer;
    records[1] = O2N_ZREC_BUSY;
    assert(!pthread_create(&peer, NULL, observe, &c));
    for (unsigned i = 0; i < 3000; i++) {
        while (!o2n_commit_zrec(&c, 1)) {
        }
        c.repeat_run = O2N_COMMIT_RESTORE_MAX - 1;
        o2n_commit_restored(&c, 1);
    }
    assert(!pthread_join(peer, NULL));
#endif
    c.repeat_run = O2N_COMMIT_RESTORE_MAX;
    records[0] = O2N_ZREC_BUSY;
    o2n_commit_restored(&c, 0);
    assert(c.repeat_run == O2N_COMMIT_RESTORE_MAX);
    puts("lazy restore tests passed");
}
