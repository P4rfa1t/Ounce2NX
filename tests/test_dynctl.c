#include "o2n/dynctl.h"

#include <assert.h>
#include <stdio.h>

int main(void)
{
    O2nDynCtl c = {0};
    /* Repeated queries before the first submit have no timing samples. */
    for (unsigned i = 0; i < 16; i++) {
        assert(o2n_dynctl_step(&c, 20) == 34);
        assert(!c.n && !c.frames);
    }
    for (unsigned i = 0; i < 12; i++) {
        float ms = i == 7 ? 120.0f : 31.0f;
        o2n_dynctl_gpu(&c, ms);
        o2n_dynctl_frame(&c, ms, ms);
        assert(o2n_dynctl_step(&c, 20) == 34);
    }
    for (unsigned i = 0; i < 64; i++) {
        o2n_dynctl_gpu(&c, 55.0f);
        o2n_dynctl_frame(&c, 55.0f, 55.0f);
        assert(o2n_dynctl_step(&c, 26) >= 26);
    }
    assert(c.k == 26);
    for (unsigned i = 0; i < 360; i++) {
        o2n_dynctl_gpu(&c, 12.0f);
        o2n_dynctl_frame(&c, 15.0f, 12.0f);
        assert(o2n_dynctl_step(&c, 26) <= O2N_DYNCTL_TOP);
    }
    assert(c.k == O2N_DYNCTL_TOP);
    puts("dyn_ctl passed");
    return 0;
}
