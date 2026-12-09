#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "o2n/config.h"
#include "o2n/ipc.h"
#include "o2n/util.h"

enum {
    SM = 1,
    AUD = 2,
    MANAGER = 3,
    DEVICE = 4,
    OTHER_DEVICE = 5,
    CLONE = 6,
    CLONE_EX = 7,
    UNRELATED = 8,
    EVENT = 9,
    SFCI = 0x49434653,
    SFCO = 0x4f434653,
    REv_AT = 0x40764552,
    REV_AT = 0x40564552,
    CONTEXT = 0x12345678,
};

typedef uint8_t Message[0x100];

static const uint8_t cookie[8] = {0xc0, 0x12, 0x34, 0xab, 0xcd, 0, 0, 0};

static void request(Message msg, uint32_t type, uint32_t cmd, uint32_t arg_size)
{
    memset(msg, 0, sizeof(Message));
    o2n_wr32(msg, type);
    o2n_wr32(msg + 4, 8 + arg_size / 4);
    o2n_wr32(msg + 16, SFCI);
    o2n_wr32(msg + 20, 1);
    o2n_wr32(msg + 24, cmd);
    o2n_wr32(msg + 28, CONTEXT);
}

static void handle_reply(Message msg, uint32_t handle, bool copy)
{
    memset(msg, 0, sizeof(Message));
    o2n_wr32(msg + 4, 0x80000008u);
    o2n_wr32(msg + 8, copy ? 2 : 32);
    o2n_wr32(msg + 12, handle);
    o2n_wr32(msg + 16, SFCO);
}

static void begin(O2nIpcCall *call, uint32_t handle, Message msg, size_t cap)
{
    o2n_ipc_begin(call, handle, msg, cap);
    o2n_ipc_translate(call, msg, cap);
}

static bool local(O2nIpcCall *call, Message msg, size_t cap)
{
    uint32_t close_out[O2N_IPC_MAX_HANDLES], n_close;
    bool answered = o2n_ipc_local(call, msg, cap, close_out, &n_close);
    assert(n_close == 0);
    return answered;
}

static uint32_t open_audren(void *ctx, uint32_t handle, void *buf, size_t cap)
{
    (void)ctx;
    assert(handle == SM && cap == sizeof(Message));
    uint8_t *msg = buf;
    assert(o2n_rd32(msg) == 17 && o2n_rd32(msg + 4) == 2);
    assert(memcmp(msg + 8, "audren:u", 8) == 0);
    o2n_wr32(msg, 0);
    o2n_wr32(msg + 4, 0x80000001u);
    o2n_wr32(msg + 8, 32);
    o2n_wr32(msg + 12, MANAGER);
    o2n_wr32(msg + 16, 0);
    return 0;
}

static void open_devices(void)
{
    Message msg;
    O2nIpcCall call;
    o2n_ipc_name_handle(SM, "sm:");
    request(msg, 6, 1, 8);
    memcpy(msg + 32, "aud:u", sizeof("aud:u"));
    begin(&call, SM, msg, sizeof(msg));
    assert(memcmp(msg + 32, "audout:u", 8) == 0);
    handle_reply(msg, AUD, false);
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);

    request(msg, 6, 2, 0);
    begin(&call, AUD, msg, sizeof(msg));
    call.send = open_audren;
    assert(local(&call, msg, sizeof(msg)));
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);
    assert(call.result == 0);

    request(msg, 6, 4, 16);
    o2n_wr32(msg + 32, REv_AT);
    memcpy(msg + 40, cookie, sizeof(cookie));
    begin(&call, MANAGER, msg, sizeof(msg));
    assert(call.arg_changed && o2n_rd32(msg + 32) == REV_AT);
    assert(o2n_rd32(msg + 36) == 0 && memcmp(msg + 40, cookie, sizeof(cookie)) == 0);
    handle_reply(msg, DEVICE, false);
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);

    request(msg, 6, 2, 8);
    o2n_wr32(msg + 32, REv_AT); /* an applet resource user ID, even if it looks like a revision */
    begin(&call, MANAGER, msg, sizeof(msg));
    assert(!call.arg_changed && o2n_rd32(msg + 32) == REv_AT);
    handle_reply(msg, OTHER_DEVICE, false);
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);
}

static void check_acquire(uint32_t handle)
{
    Message msg, expected;
    O2nIpcCall call;
    request(msg, 6, 17, 8);
    memcpy(msg + 32, cookie, sizeof(cookie));
    msg[8] = 0x91;  /* padding before CMIF */
    msg[40] = 0x92; /* padding after the cookie */
    memcpy(expected, msg, sizeof(msg));
    o2n_wr32(expected + 4, 8);
    o2n_wr32(expected + 24, 12);
    memcpy(expected + 32, msg + 40, 8);
    begin(&call, handle, msg, sizeof(msg));
    assert(call.req.cmd == 17 && call.sent_as == 12 && call.arg_changed);
    assert(!local(&call, msg, sizeof(msg)));
    assert(memcmp(msg, expected, sizeof(msg)) == 0);

    handle_reply(msg, EVENT, true);
    memcpy(expected, msg, sizeof(msg));
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);
    assert(call.result == 0 && memcmp(msg, expected, sizeof(msg)) == 0);
    char name[O2N_IPC_NAME_MAX];
    o2n_ipc_handle_name(EVENT, name, sizeof(name));
    assert(strcmp(name, "h9") == 0);
}

static void check_passthrough(uint32_t handle, Message msg, size_t cap)
{
    Message original;
    O2nIpcCall call;
    memcpy(original, msg, sizeof(original));
    begin(&call, handle, msg, cap);
    assert(call.sent_as == -1 && !call.arg_changed && !local(&call, msg, cap));
    assert(memcmp(original, msg, sizeof(original)) == 0);
}

static void check_malformed(void)
{
    Message msg;
    for (uint32_t cmd = 17; cmd <= 18; cmd++) {
        request(msg, 6, cmd, 0);
        check_passthrough(DEVICE, msg, sizeof(msg));
        request(msg, 6, cmd, 8);
        check_passthrough(DEVICE, msg, 47);
        o2n_wr32(msg + 4, 10 | (2u << 10)); /* receive-list descriptor */
        check_passthrough(DEVICE, msg, sizeof(msg));
        request(msg, 6, cmd, 8);
        memmove(msg + 32, msg + 16, 24);
        memset(msg + 16, 0, 16);
        o2n_wr32(msg + 4, 14);
        o2n_wr32(msg + 16, 1 | (24u << 16)); /* domain SendMessage */
        o2n_wr32(msg + 20, 1);
        check_passthrough(DEVICE, msg, sizeof(msg));
    }
}

static void check_release(uint32_t handle)
{
    Message msg;
    O2nIpcCall call;
    request(msg, 6, 18, 8);
    memcpy(msg + 32, cookie, sizeof(cookie));
    begin(&call, handle, msg, sizeof(msg));
    assert(call.sent_as == -1 && local(&call, msg, sizeof(msg)));
    assert(call.local && call.local_kernel_rc == 0);
    assert(o2n_rd32(msg) == 0 && o2n_rd32(msg + 4) == 8);
    assert(o2n_rd32(msg + 8) == 0 && o2n_rd32(msg + 12) == 0);
    assert(o2n_rd32(msg + 16) == SFCO && o2n_rd32(msg + 20) == 0);
    assert(o2n_rd32(msg + 24) == 0 && o2n_rd32(msg + 28) == 0);
}

int main(void)
{
    o2n_ipc_reset();
    open_devices();
    check_malformed();
    check_acquire(DEVICE);
    check_acquire(OTHER_DEVICE);
    check_release(DEVICE);

    Message msg;
    O2nIpcCall call;
    request(msg, 5, 2, 0);
    begin(&call, DEVICE, msg, sizeof(msg));
    handle_reply(msg, CLONE, false);
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);
    request(msg, 5, 4, 4);
    begin(&call, CLONE, msg, sizeof(msg));
    handle_reply(msg, CLONE_EX, false);
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);

    o2n_ipc_forget(DEVICE);
    check_acquire(CLONE);
    check_release(CLONE_EX);
    request(msg, 6, 17, 8);
    check_passthrough(DEVICE, msg, sizeof(msg));
    o2n_ipc_name_handle(DEVICE, "audren:u:4");
    check_passthrough(DEVICE, msg, sizeof(msg));
    o2n_ipc_name_handle(UNRELATED, "other");
    check_passthrough(UNRELATED, msg, sizeof(msg));
    request(msg, 6, 12, 0);
    check_passthrough(OTHER_DEVICE, msg, sizeof(msg));
    request(msg, 6, 16, 8);
    check_passthrough(OTHER_DEVICE, msg, sizeof(msg));
    return 0;
}
