/* gcc -std=c11 -Wall -Wextra -Werror -Iinclude -pthread tests/test_wave3a_lock.c */
#include "o2n/gate.h"
#include <pthread.h>
#include <stdio.h>

static uint32_t word;
static const uint32_t owner = 0x123456;
static unsigned ready, done, installed;

static void *waiter(void *unused)
{
    (void)unused;
    for (unsigned i = 1; i <= 10000; i++) {
        while (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) != i) {
        }
        uint32_t expect = owner;
        installed = __atomic_compare_exchange_n(&word, &expect, owner | O2N_LOCK_WAIT_BIT,
                                                false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        __atomic_store_n(&done, i, __ATOMIC_RELEASE);
    }
    return NULL;
}

int main(void)
{
    uint32_t *bad = (uint32_t *)((uintptr_t)&word + 1);
    assert(!o2n_gate_unlock_fast(NULL, owner));
    assert(!o2n_gate_unlock_fast(bad, owner));
    assert(!o2n_gate_lock_changed(bad, owner));
    assert(!o2n_gate_address_mismatch(bad, false, 2, 1));
    assert(!o2n_gate_unlock_fast(&word, 0));
    assert(o2n_gate_lock_changed(&word, owner) && !word);
    word = owner | O2N_LOCK_WAIT_BIT;
    assert(!o2n_gate_lock_changed(&word, owner));
    assert(o2n_gate_lock_changed(&word, owner + 1));
    assert(!o2n_gate_unlock_fast(&word, owner));
    assert(!o2n_gate_unlock_fast(&word, word));
    assert(word == (owner | O2N_LOCK_WAIT_BIT));
    word = owner;
    assert(!o2n_gate_unlock_fast(&word, owner + 1) && word == owner);
    assert(o2n_gate_unlock_fast(&word, owner) && !word);
    word = UINT32_MAX;
    assert(!o2n_gate_address_mismatch(&word, false, 0, 0));
    assert(o2n_gate_address_mismatch(&word, false, 0, UINT32_MAX));
    assert(!o2n_gate_address_mismatch(&word, false, 1, 1));
    assert(o2n_gate_address_mismatch(&word, false, 2, 1));
    assert(!o2n_gate_address_mismatch(&word, false, 3, 1));
    assert(!o2n_gate_address_mismatch(&word, true, 0, 1));
    for (unsigned t = 1; t <= 2; t++) {
        assert(o2n_gate_address_mismatch(&word, true, t, 1));
        assert(!o2n_gate_address_mismatch(&word, true, t, word));
    }
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, waiter, NULL));
    for (unsigned i = 1; i <= 10000; i++) {
        word = owner;
        __atomic_store_n(&ready, i, __ATOMIC_RELEASE);
        bool freed = o2n_gate_unlock_fast(&word, owner);
        while (__atomic_load_n(&done, __ATOMIC_ACQUIRE) != i) {
        }
        assert(freed != installed);
        assert(word == (freed ? 0 : (owner | O2N_LOCK_WAIT_BIT)));
    }
    assert(!pthread_join(thread, NULL));
    puts("Wave 3A lock tests passed");
}
