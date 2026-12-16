#include <assert.h>
#include <string.h>

#include "o2n/config.h"
#include "o2n/ipc.h"
#include "o2n/s2only.h"
#include "o2n/util.h"

static uint8_t msg[256];
static uint32_t next = 100;

static uint32_t idle(uint32_t *out)
{
    *out = ++next;
    return 0;
}

static O2nIpcMsg exchange(uint32_t handle, int mode)
{
    O2nIpcCall c;
    O2nIpcMsg reply;
    uint32_t closes[O2N_IPC_MAX_HANDLES], count;
    o2n_ipc_begin(&c, handle, msg, sizeof(msg));
    c.make_idle_handle = idle;
    o2n_ipc_translate(&c, msg, sizeof(msg));
    assert(o2n_ipc_local(&c, msg, sizeof(msg), closes, &count));
    assert(c.local && !c.local_kernel_rc && !count);
    assert(!o2n_ipc_parse(msg, sizeof(msg), mode, &reply));
    o2n_ipc_end(&c, 0, msg, sizeof(msg), O2N_TRACE_OFF);
    return reply;
}

static void request(uint32_t type, uint32_t obj, uint32_t cmd, unsigned bytes)
{
    memset(msg, 0, sizeof(msg));
    o2n_wr32(msg, type);
    o2n_wr32(msg + 4, (obj ? 12 : 8) + bytes / 4);
    if (obj) {
        o2n_wr32(msg + 16, 1 | ((16 + bytes) << 16));
        o2n_wr32(msg + 20, obj);
    }
    uint8_t *cmif = msg + (obj ? 32 : 16);
    o2n_wr32(cmif, 0x49434653);
    o2n_wr32(cmif + 8, cmd);
}

static uint32_t object(uint32_t h, uint32_t root, uint32_t cmd)
{
    if (cmd == 3) {
        /* The send-PID descriptor shifts the aligned domain header to 32. */
        memset(msg, 0, sizeof(msg));
        o2n_wr32(msg, 6);
        o2n_wr32(msg + 4, 0x8000000e);
        o2n_wr32(msg + 8, 1);
        o2n_wr32(msg + 32, 1 | (24u << 16));
        o2n_wr32(msg + 36, root);
        o2n_wr32(msg + 48, 0x49434653);
        o2n_wr32(msg + 52, 1);
        o2n_wr32(msg + 56, cmd);
        o2n_wr64(msg + 64, 42);
    } else {
        request(6, root, cmd, 0);
    }
    O2nIpcMsg r = exchange(h, O2N_IPC_RESPONSE_CMIF);
    assert(!r.result && r.domain && r.num_out_objects == 1 && r.payload == msg + 48);
    assert(!r.num_move && !r.num_copy);
    return o2n_rd32(r.payload);
}

static void offline_displays(void)
{
    /* Both SDKs do this immediately after attaching the event. There is
       no graphics supervisor session to lock, even on repeated startup. */
    const char *names[] = {"chat2", "chat7", "chat8", "chat9", "chat10"};
    uint8_t displays[5][0x200];
    memset(displays, 0xa5, sizeof(displays));
    o2n_s2_chat_gsv_initialize();
    for (unsigned i = 0; i < 5; i++) {
        assert(o2n_s2_chat_display_open(displays[i], names[i]) == 0);
        for (unsigned j = 0; j < sizeof(displays[i]); j++) {
            assert(displays[i][j] == (j < 0x20 ? 0 : 0xa5));
        }
    }
    for (unsigned i = 0; i < 5; i++) {
        assert(o2n_s2_chat_display_close(displays[i]) == 0);
    }
}

int main(void)
{
    char names[9 * 256];
    memset(names, 'x', sizeof(names));
    o2n_s2_audio_default_device(names);
    assert(!names[0] && names[1] == 'x');
    assert(!o2n_s2_audio_list_devices(names, 9));
    assert(!names[7 * 256] && names[8 * 256] == 'x');
    assert(o2n_s2_audio_open_stream() == 0xa99);

    o2n_ipc_reset();
    o2n_ipc_name_handle(1, "sm:");
    o2n_wr32(msg, 17);
    o2n_wr32(msg + 4, 2);
    memcpy(msg + 8, "chat:u", 6);
    O2nIpcMsg r = exchange(1, O2N_IPC_RESPONSE_TIPC);
    assert(!r.result && r.num_move == 1 && !r.num_copy);
    uint32_t h = r.handles[0];
    request(5, 0, 0, 0);
    r = exchange(h, O2N_IPC_RESPONSE_CMIF);
    assert(r.cmif && !r.result);
    uint32_t root = o2n_rd32(r.payload);
    uint32_t shim = object(h, root, 0);
    request(6, shim, 1, 0);
    r = exchange(h, O2N_IPC_RESPONSE_CMIF);
    assert(r.domain && !r.result && r.num_copy == 1 && !r.num_move);
    assert(r.handles[0] == next && next != h);
    assert(o2n_rd32(msg + 12) == next && o2n_rd32(msg + 32) == 0x4f434653);
    offline_displays();
    offline_displays();
    request(6, root, 3, 8);
    assert(exchange(h, O2N_IPC_RESPONSE_CMIF).result == O2N_IPC_RC_UNKNOWN_COMMAND);
    uint32_t camera = object(h, root, 3);
    assert(camera && camera != shim && camera != root);
    request(6, root, 23, 4);
    assert(!exchange(h, O2N_IPC_RESPONSE_CMIF).result);
    request(6, root, 23, 0);
    assert(exchange(h, O2N_IPC_RESPONSE_CMIF).result == O2N_IPC_RC_UNKNOWN_COMMAND);
    request(6, camera, 99, 0);
    assert(exchange(h, O2N_IPC_RESPONSE_CMIF).result == O2N_IPC_RC_UNKNOWN_COMMAND);
    request(5, 0, 2, 0);
    r = exchange(h, O2N_IPC_RESPONSE_CMIF);
    assert(r.num_move == 1 && object(r.handles[0], root, 0) == shim);
    request(4, 0, 1, 8);
    memcpy(msg + 32, "chat:u", 6);
    assert(exchange(1, O2N_IPC_RESPONSE_CMIF).num_move == 1);
    request(4, 0, 1, 8);
    memcpy(msg + 32, "chat:u2", 7);
    O2nIpcCall c;
    uint32_t closes[O2N_IPC_MAX_HANDLES], count;
    o2n_ipc_begin(&c, 1, msg, sizeof(msg));
    assert(!o2n_ipc_local(&c, msg, sizeof(msg), closes, &count));
    return 0;
}
