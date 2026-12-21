/* Spin sleep (o2n/spinsleep.h): puts a game thread to sleep that only waits
   for a compare-and-swap to work. Runs on game threads, which have no libnx
   thread state. */

#include "o2n/gate.h"
#include "o2n/spinsleep.h"

O2nSpinStat g_o2n_spin_stat;

/* The stack at o2n_spin_wait, from spin_asm.s up to the stub's call of the
   counter. The first part is the SVC trampoline's frame, so that the stall
   report reads a thread that sleeps here as it reads one in an SVC of the
   game's: the SVC's registers in g.x, the game's x19..x28 in g.cs, and after
   it a frame record of the game's x29 and the place in the game's code. */
typedef struct {
    O2nGateFrame g; /* x[8..15], num: x16, x18, lr: in the stub, nzcv: x17, cs */
    uint64_t x29, back;
    uint64_t x4[4];
    O2nSpinState st;
    uint64_t x0[4];            /* the counter's frame */
    uint64_t x30, addr, value; /* the stub's call of it */
} O2nSpinFrame;

_Static_assert(offsetof(O2nSpinFrame, x29) == 0xF0 && offsetof(O2nSpinFrame, x4) == 0x100 &&
                   offsetof(O2nSpinFrame, x0) == 0x140,
               "the frame layout is shared with spin_asm.s");
_Static_assert(offsetof(O2nSpinFrame, st) + offsetof(O2nSpinState, nzcv) == 0x138 &&
                   offsetof(O2nSpinFrame, x0) - offsetof(O2nSpinFrame, st) == 32 &&
                   offsetof(O2nSpinFrame, x30) - offsetof(O2nSpinFrame, x0) == 32 &&
                   offsetof(O2nSpinFrame, addr) - offsetof(O2nSpinFrame, x0) == 40,
               "the frame layout is shared with rewrite.c");

void o2n_spin_wait(O2nSpinFrame *f);
void o2n_spin_wait(O2nSpinFrame *f)
{
    if (!f) {
        return;
    }
    /* The registers where the counter returns to in the stub. */
    O2nSpinRegs r;
    for (uint32_t i = 0; i < 4; i++) {
        r.x[i] = f->x0[i];
        r.x[4 + i] = f->x4[i];
    }
    for (uint32_t i = 8; i < 16; i++) {
        r.x[i] = f->g.x[i];
    }
    r.x[16] = f->g.num;
    r.x[17] = f->g.nzcv;
    r.x[18] = f->g.x18;
    for (uint32_t i = 0; i < 10; i++) {
        r.x[19 + i] = f->g.cs[i];
    }
    r.x[29] = f->x29;
    r.x[30] = f->g.lr;
    r.sp = (uint64_t)(uintptr_t)&f->x30;
    r.pc = f->g.lr;
    r.nzcv = f->st.nzcv; /* preserved by the flagless CAS and counter */

    uint64_t site;
    if (!o2n_spin_waits(&r, &site)) {
        f->st.tries = 0;
        __atomic_fetch_add(&g_o2n_spin_stat.other, 1, __ATOMIC_RELAXED);
        return;
    }
    if (!o2n_gate_may_svc()) {
        __atomic_fetch_add(&g_o2n_spin_stat.held, 1, __ATOMIC_RELAXED);
        return;
    }
    if (f->st.tries == O2N_SPIN_LONG) {
        __atomic_store_n(&g_o2n_spin_stat.site, site, __ATOMIC_RELAXED);
        __atomic_store_n(&g_o2n_spin_stat.addr, f->addr, __ATOMIC_RELAXED);
        __atomic_store_n(&g_o2n_spin_stat.value, f->value, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_o2n_spin_stat.lasted, 1, __ATOMIC_RELAXED);
    }
    const uint64_t ns = o2n_spin_ns(f->st.tries);
    __atomic_fetch_add(&g_o2n_spin_stat.sleeps, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_o2n_spin_stat.ns, ns, __ATOMIC_RELAXED);
    f->back = site + 4;
    /* svcSleepThread takes x0 only. The others tell a stall report what the
       thread waits for: the address, the value it keeps finding, the tries. */
    f->g.x[0] = ns;
    f->g.x[1] = f->addr;
    f->g.x[2] = f->value;
    f->g.x[3] = f->st.tries;
    for (uint32_t i = 4; i < 8; i++) {
        f->g.x[i] = 0;
    }
    o2n_svc_invoke(f->g.x, 0x0B);
}
