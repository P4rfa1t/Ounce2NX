#include <assert.h>
#include <stdint.h>

#include "o2n/ipc.h"
#include "o2n/util.h"

static void command(O2nIface iface, uint32_t cmd, int arg, uint32_t result, int reply)
{
    uint8_t msg[0x100] = {0};
    uint32_t close_out[O2N_IPC_MAX_HANDLES], n_close;
    o2n_wr32(msg, 6);
    o2n_wr32(msg + 4, arg < 0 ? 12 : 13);
    o2n_wr32(msg + 16, 1 | ((arg < 0 ? 16u : 17u) << 16));
    o2n_wr32(msg + 20, O2N_IPC_LOCAL_ID_BASE + 1);
    o2n_wr32(msg + 32, 0x49434653);
    o2n_wr32(msg + 36, 1);
    o2n_wr32(msg + 40, cmd);
    msg[48] = (uint8_t)arg; /* poison padding when the argument is absent */

    O2nIpcCall call;
    o2n_ipc_begin(&call, 1, msg, sizeof(msg));
    call.iface = iface;
    assert(o2n_ipc_local(&call, msg, sizeof(msg), close_out, &n_close));
    assert(!n_close && !call.local_kernel_rc);
    assert(o2n_rd32(msg + 32) == 0x4f434653);
    assert(o2n_rd32(msg + 40) == result);
    assert(o2n_rd32(msg + 4) == (reply < 0 ? 12u : 13u));
    if (reply >= 0) {
        assert(o2n_rd32(msg + 48) == (uint32_t)reply);
    }
}

int main(void)
{
    O2nIface perf = O2N_IF_AM_PERFORMANCE;
    o2n_ipc_reset();
    assert(o2n_iface_child(O2N_IF_AM_PROXY, 40) == perf);
    command(perf, 0, -1, 0, 0);
    command(perf, 1, -1, O2N_IPC_RC_UNKNOWN_COMMAND, -1);
    command(perf, 0, -1, 0, 0);
    command(perf, 1, 1, 0, -1);
    command(O2N_IF_AM_GFX_SCALING, 1050, 0, 0, -1);
    command(perf, 0, -1, 0, 1);
    command(perf, 1, 0, 0, -1);
    command(perf, 0, -1, 0, 0);
    command(perf, 2, -1, O2N_IPC_RC_UNKNOWN_COMMAND, -1);
    command(perf, 1, 1, 0, -1);
    o2n_ipc_reset();
    command(perf, 0, -1, 0, 0);
    return 0;
}
