#include <assert.h>
#include <stdio.h>

#include "o2n/nvn_heal.h"
#include "o2n/reclaim_burst.h"

#define MIB (1ull << 20)

static void priority(uint64_t need)
{
    O2nReclaimBurst burst = {0};
    uint64_t free_bytes = O2N_GB_FAULT_RESERVE + MIB / 2;
    assert(!o2n_gb_phys_fits(free_bytes, need));
    uint64_t deficit = need + O2N_GB_FAULT_RESERVE - free_bytes;
    assert(o2n_reclaim_burst_goal(&burst, deficit, need, 1, 10, free_bytes, false));
    o2n_reclaim_burst_finish(&burst, 0, 11, free_bytes);
    O2nReclaimBurst ordinary = burst; /* non-urgent probes also update demand history */
    assert(!o2n_reclaim_burst_goal(&ordinary, deficit, need, 1, 12, free_bytes,
                                    o2n_rt_priority(false, 0, 1, 10)));
    uint64_t got = o2n_reclaim_burst_goal(&burst, deficit, need, 1, 13, free_bytes,
                                           o2n_rt_priority(true, 0, 1, 10));
    assert(got == need + 4 * MIB);
    free_bytes += got;
    o2n_reclaim_burst_finish(&burst, got, 14, free_bytes);
    assert(o2n_gb_phys_fits(free_bytes, need));
    assert(free_bytes - need >= O2N_GB_FAULT_RESERVE);
}

static void descriptors(void)
{
    uint64_t claim = 0;
    uint64_t old = o2n_nvn_claim_next(&claim);
    assert(o2n_nvn_claim_matches(old, claim));
    uint64_t replacement = o2n_nvn_claim_next(&claim);
    assert(!o2n_nvn_claim_matches(old, claim));
    assert(o2n_nvn_claim_matches(replacement, claim));
    claim = UINT64_MAX;
    assert(o2n_nvn_claim_next(&claim) == 1);
    assert(!o2n_nvn_claim_matches(0, 0));
    O2nRtHeal h = {.slot = 7, .gen = 11, .pool = 3, .serial = 18};
    O2nRtBudget budget = {0};
    O2nNvnPending slots[8] = {0}, *head = NULL;
    unsigned char storage[8][32] = {0};
    for (unsigned i = 0; i < 8; i++) {
        slots[i].key = (O2nRtDescriptor){1 + i / 3, (uintptr_t)storage[i], 7, 11, 5, 42};
        slots[i].image = i & 1;
        slots[i].view.base_level = i;
        slots[i].next = head;
        head = &slots[i];
    }
    /* Same physical address, another registration (even another dummy). */
    assert(o2n_rt_forget(&slots[2].key, 0, (uintptr_t)storage[2], 0, 0));
    storage[2][0] = 99;
    slots[3].key.gen++;
    slots[4].key.slot++;
    slots[5].key.serial++;
    assert(o2n_rt_forget(&slots[6].key, 3, 0, 0, 0));
    assert(!o2n_rt_forget(&slots[7].key, 0, 0, 5, 41));
    assert(o2n_rt_forget(&slots[7].key, 0, 0, 5, 42));
    assert(!o2n_rt_matches(&h, 7, 12, 3, 18));
    assert(!o2n_rt_matches(&h, 7, 11, 3, 19));
    assert(o2n_rt_matches(&h, 7, 11, 3, 18));
    assert(!o2n_rt_storage(&slots[0].key, 42, (uintptr_t)storage, 31));
    assert(!o2n_rt_storage(&slots[0].key, 42, (uintptr_t)storage + 1, sizeof(storage)));

    uint64_t need = 2 * MIB, limit = need + O2N_GB_FAULT_RESERVE;
    assert(!o2n_rt_attempt(&h, &budget, 4, false, true, limit, need));
    assert(!budget.attempts);
    assert(o2n_rt_attempt(&h, &budget, 8, false, true, limit + 1, need));
    bool restored = o2n_gb_phys_fits(limit + 1, need);
    unsigned refreshed = 0, images = 0;
    O2nNvnPending *d;
    while ((d = o2n_nvn_pending_pop(&head, &h))) {
        if (restored && o2n_rt_storage(&d->key, 42, (uintptr_t)storage, sizeof(storage))) {
            *(unsigned char *)d->key.address = (unsigned char)(1 + d->view.base_level);
            refreshed++;
            images += d->image;
        }
    }
    assert(refreshed == 2 && images == 1);
    assert(storage[0][0] == 1 && storage[1][0] == 2 && storage[2][0] == 99);
    for (unsigned i = 3; i < 8; i++) {
        assert(!storage[i][0]);
    }
    /* Finalize the two remaining owners without writing descriptors. */
    h.gen++;
    assert(o2n_nvn_pending_pop(&head, &h) == &slots[3]);
    h.slot++;
    h.gen--;
    assert(o2n_nvn_pending_pop(&head, &h) == &slots[4]);
    assert(!head);
}

static void lifecycle(void)
{
    uint32_t bits[2] = {0}, counts[2] = {0};
    o2n_rt_publish(bits, counts, 32, 1, true);
    o2n_rt_publish(bits, counts, 33, 1, true);
    o2n_rt_publish(bits, counts, 64, 2, true);
    assert(counts[0] == 2 && counts[1] == 1);
    assert(o2n_rt_degraded(bits, 32) && o2n_rt_degraded(bits, 33));
    o2n_rt_publish(bits, counts, 32, 1, false); /* texture finalize */
    assert(!o2n_rt_degraded(bits, 32) && counts[0] == 1);
    o2n_rt_publish(bits, counts, 33, 1, false); /* pool teardown */
    assert(!o2n_rt_degraded(bits, 33) && !counts[0]);
    assert(o2n_rt_degraded(bits, 64));
    o2n_rt_publish(bits, counts, 64, 2, false); /* healed */
    assert(!counts[1] && !bits[0] && !bits[1]);
}

static void pressure(void)
{
    O2nRtHeal h = {0};
    O2nRtBudget b = {0};
    unsigned attempts = 0;
    for (unsigned frame = 0; frame < 128; frame++) {
        for (unsigned draw = 0; draw < 1000; draw++) {
            attempts += o2n_rt_attempt(&h, &b, frame, true, false, 0, MIB);
        }
    }
    assert(h.critical && attempts == 8);
    O2nRtHeal a = {0}, c = {0}, d = {0};
    assert(o2n_rt_attempt(&a, &b, 200, false, false, 0, MIB));
    assert(o2n_rt_attempt(&c, &b, 200, true, false, 0, MIB));
    assert(!o2n_rt_attempt(&d, &b, 200, true, false, 0, MIB));
    assert(o2n_rt_attempt(&d, &b, 201, true, false, 0, MIB));
    d.next = UINT32_MAX;
    assert(o2n_rt_attempt(&d, &b, UINT32_MAX, true, false, 0, MIB));
    assert(!o2n_rt_attempt(&d, &b, 0, true, false, 0, MIB));
    assert(o2n_rt_attempt(&d, &b, 3, true, false, 0, MIB));
}

static void whole_pool_retry(void)
{
    static O2nPhysLife life;
    const uint64_t addr = 4096 * MIB, size = 2 * MIB;
    uint64_t bits[8] = {0};
    O2nGiveback gb = {.life = &life, .bits = bits, .base = addr, .size = 32 * MIB};
    const uint64_t room = O2N_GB_FAULT_RESERVE + 4 * MIB;
    o2n_phys_mapped(&life, addr, size, size);
    assert(!o2n_rt_pool_retry(NULL, life.serial, addr, size, room, 0));
    gb.size = size - O2N_GB_CHUNK;
    assert(!o2n_rt_pool_retry(&gb, life.serial, addr, size, room, 0));
    gb.size = 32 * MIB;
    uint32_t epoch = life.serial;
    assert(!o2n_rt_pool_retry(&gb, epoch, addr, size, room + size - 1, size));
    assert(o2n_rt_pool_retry(&gb, epoch, addr, size, room + size, size));
    assert(o2n_rt_pool_retry(&gb, epoch, addr, size, room, 0));
    assert(!o2n_rt_pool_retry(&gb, epoch, addr, size, room - 1, 0));
    assert(!o2n_rt_pool_retry(&gb, epoch, addr, size, UINT64_MAX, UINT64_MAX));
    assert(!o2n_rt_pool_retry(&gb, epoch, addr, size - 4096, room, 0));
    assert(!o2n_rt_pool_retry(&gb, 0, addr, size, room, 0));
    o2n_phys_unmapped(&life, addr, 4096);
    assert(!o2n_rt_pool_retry(&gb, epoch, addr, size, room, 0));
    o2n_phys_mapped(&life, addr, 4096, 4096);
    assert(!o2n_rt_pool_retry(&gb, epoch, addr, size, room, 0));
    assert(o2n_rt_pool_retry(&gb, life.serial, addr, size, room, 0));
    o2n_phys_mapped(&life, addr + size, 16 * MIB, 16 * MIB);
    assert(!o2n_rt_pool_retry(&gb, life.serial, addr, size + 16 * MIB, room, 0));
}

static void backing_storm(void)
{
    O2nGbAttempt a = {.need = O2N_GB_CHUNK, .available = 9 * MIB};
    uint64_t stamp = o2n_rt_stall_stamp(41, UINT32_MAX - 99);
    assert(!o2n_rt_short_retry(0, 41, 0, a, true, false));
    assert(o2n_rt_short_retry(stamp, 41, 99, a, true, false));
    assert(!o2n_rt_short_retry(stamp, 41, 100, a, true, false));
    assert(!o2n_rt_short_retry(stamp, 42, 1, a, true, false));
    assert(!o2n_rt_short_retry(stamp, 41, 1, a, false, false));
    assert(!o2n_rt_short_retry(stamp, 41, 1, a, true, true));
    a.available = 12 * MIB + 92 * 1024;
    assert(o2n_rt_short_retry(stamp, 41, 1, a, true, false));
    a.available = 12 * MIB + 420 * 1024;
    assert(o2n_rt_short_retry(stamp, 41, 1, a, true, false));
    a.available = 16 * MIB - 1;
    assert(o2n_rt_short_retry(stamp, 41, 1, a, true, false));
    assert(!o2n_rt_short_retry(stamp, 41, 1, a, false, false));
    assert(!o2n_rt_short_retry(stamp, 41, 1, a, true, true));
    assert(!o2n_rt_short_retry(stamp, 42, 1, a, true, false));
    a.available++;
    assert(!o2n_rt_short_retry(stamp, 41, 1, a, true, false));
    a.available = a.need = 0;
    assert(!o2n_rt_short_retry(stamp, 41, 1, a, true, false));
}

int main(void)
{
    backing_storm();
    whole_pool_retry();
    priority(0x1f0000);
    priority(16 * MIB + 7 * MIB / 8);
    descriptors();
    lifecycle();
    pressure();
    assert(!o2n_rt_missing(0, 0, false, false));
    assert(!o2n_rt_missing(3, 2, true, true));
    assert(o2n_rt_missing(1, 0, false, false));
    assert(o2n_rt_missing(3, 1, false, false));
    assert(o2n_rt_missing(0, 0, true, false));
    puts("test_rt_heal passed");
    return 0;
}
