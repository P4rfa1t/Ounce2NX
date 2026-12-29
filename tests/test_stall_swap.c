/* Link with src/runtime/rewrite.c and src/common/util.c. */
#include <assert.h>
#include <stdint.h>
#include "o2n/rewrite.h"
#include "stall_swap.h"

static void check_stub(uint32_t insn, int base, unsigned value, unsigned stub_words)
{
    uint32_t words[44] = {0};
    uint32_t *stub = words + 6;
    O2nRewriteTarget t = {&insn, 1, 0x10000, stub, 32, 0, 0x20000, NULL, 0};
    O2nRewriteStats st;
    char err[128];
    assert(!o2n_rewrite_apply(&t, NULL, &st, err, sizeof(err)));
    assert(st.sites[O2N_SITE_LSE] == 1);
    unsigned src = 0;
    for (unsigned i = 0; i < stub_words; i++) {
        int rn = o2n_stall_swap(stub + i, &src);
        if (base >= 0 && i >= 1 && i <= 3) {
            assert(rn == base && src == value);
        } else {
            assert(rn < 0);
        }
    }
    for (unsigned i = 0; base >= 0 && i < stub_words; i++) {
        uint32_t save = stub[i];
        stub[i] = 0;
        assert(o2n_stall_swap(stub + 2, &src) < 0);
        stub[i] = save;
    }
}

static void exchange(unsigned base, unsigned value, unsigned result)
{
    uint32_t insn = 0xb8e08000u | (value << 16) | (base << 5) | result;
    unsigned stub_words = base == result || value == result ? 7 : 6;
    check_stub(insn, value == 31 ? -1 : (int)base, value, stub_words);
}

int main(void)
{
    assert(!o2n_stall_busy_ns(100, 90, 100));
    assert(o2n_stall_busy_ns(100, 91, 100) == 200);
    assert(!o2n_stall_static_busy(10000000000ull, 11000000000ull));
    assert(!o2n_stall_static_busy(11000000000ull, 0));
    assert(o2n_stall_static_busy(11000000000ull, 11000000000ull));
    exchange(26, 25, 9);
    exchange(8, 25, 8);
    exchange(8, 31, 8);
    exchange(10, 11, 12);
    exchange(10, 11, 11);
    exchange(10, 10, 12);
    check_stub(0x88e0fc00u | (11u << 16) | (10u << 5) | 12u, -1, 0, 11); /* CASAL */
    assert(!o2n_stall_shared_swap(0, 0, 0));
    assert(!o2n_stall_shared_swap(16, 16, 0));
    assert(!o2n_stall_shared_swap(16, 32, 16));
    assert(!o2n_stall_shared_swap(16, 16, 32));
    assert(o2n_stall_shared_swap(16, 16, 16));
    return 0;
}
