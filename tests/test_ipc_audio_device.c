#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "o2n/config.h"
#include "o2n/ipc.h"
#include "o2n/log.h"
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
    REV_15 = 0x3f564552,
    REV_6 = 0x36564552,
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

static uint8_t update_in[0x40 + 0x10 + 0x20 + 2 * 0x70 + 2 * 0x188];
static uint8_t update_out[0x40 + 0x10 + 2 * 0x10 + 0xb0];
static const uint64_t audio_base = 0x4000000000ull, audio_size = 0xfa00000;
static uint64_t missing, remaining;

static bool audio_readable(uint64_t addr, uint64_t size)
{
    uint64_t in = (uintptr_t)update_in, out = (uintptr_t)update_out;
    return (addr >= in && addr - in <= sizeof(update_in) &&
            size <= sizeof(update_in) - (addr - in)) ||
           (addr >= out && addr - out <= sizeof(update_out) &&
            size <= sizeof(update_out) - (addr - out));
}

static uint32_t audio_commit(uint64_t addr, uint64_t size)
{
    assert(addr == audio_base && size == audio_size);
    missing = remaining;
    return remaining ? 0x1234 : 0;
}

static uint64_t audio_uncommitted(uint64_t addr, uint64_t size)
{
    assert(addr == audio_base && size == audio_size);
    return missing;
}

static void map_descriptor(uint8_t *p, uintptr_t addr, uint32_t size)
{
    o2n_wr32(p, size);
    o2n_wr32(p + 4, (uint32_t)addr);
    o2n_wr32(p + 8, (uint32_t)((addr >> 32) & 15) << 28 |
                    (uint32_t)(addr >> 36) << 2);
}

static bool log_contains(const char *part)
{
    char lines[32][O2N_LOG_LINE_MAX];
    size_t n = o2n_log_recent(lines[0], sizeof(lines[0]), 32);
    for (size_t i = 0; i < n; i++) {
        if (strstr(lines[i], part)) {
            return true;
        }
    }
    return false;
}

static void audio_update(uint32_t state, uint32_t consumed, uint32_t result, uint32_t out_size)
{
    Message msg;
    O2nIpcCall call;
    request(msg, 4 | (1u << 20) | (1u << 24), 4, 0);
    memmove(msg + 32, msg + 16, 16);
    map_descriptor(msg + 8, (uintptr_t)update_in, sizeof(update_in));
    map_descriptor(msg + 20, (uintptr_t)update_out, out_size);
    uint32_t revision = o2n_rd32(update_in);
    begin(&call, UNRELATED, msg, sizeof(msg));
    assert(call.aud_in == (uintptr_t)update_in);
    assert(call.aud_out == (out_size ? (uintptr_t)update_out : 0));
    assert(o2n_rd32(update_in) == (revision == REv_AT ? REV_AT : revision));
    o2n_wr32(update_out + 0x40, state);
    o2n_wr32(update_out + 0x68, consumed); /* second voice */
    handle_reply(msg, 0, false);
    o2n_wr32(msg + 24, result);
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);
}

static void check_dsp_pool(uint32_t revision, uint32_t output_revision, uint32_t stride)
{
    o2n_ipc_reset();
    o2n_ipc_name_handle(UNRELATED, "audren:u:0");
    o2n_ipc_set_readable(audio_readable);
    o2n_ipc_set_writable(audio_readable);
    o2n_ipc_set_commit(audio_commit);
    o2n_ipc_set_uncommitted(audio_uncommitted);
    memset(update_in, 0, sizeof(update_in));
    memset(update_out, 0, sizeof(update_out));
    missing = 0xf000000;
    remaining = 0xe000000;
    o2n_wr32(update_in, revision);
    o2n_wr32(update_in + 4, 0x10);
    o2n_wr32(update_in + 8, 0x20);
    o2n_wr32(update_in + 12, 2 * stride);
    o2n_wr32(update_in + 16, 2 * 0x70);
    o2n_wr32(update_in + 0x3c, 0x70 + 2 * 0x70 + 2 * stride);
    o2n_wr32(update_in + 0x40, revision);
    o2n_wr64(update_in + 0x50, audio_base);
    o2n_wr64(update_in + 0x58, audio_size);
    o2n_wr32(update_in + 0x60, 4);
    o2n_wr32(update_out, output_revision);
    o2n_wr32(update_out + 4, 0xb0); /* output behavior trails the voice results */
    o2n_wr32(update_out + 8, 0x10);
    o2n_wr32(update_out + 12, 0x20);
    o2n_wr32(update_out + 0x3c, sizeof(update_out));

    uint8_t *voice = update_in + 0x70 + 2 * 0x70 + stride;
    uint32_t shift = stride - 0x170;
    voice[8] = voice[9] = 1;
    uint8_t *waves = voice + 0x60 + shift;
    o2n_wr32(voice + 0x3c + shift, 3);
    o2n_wr32(voice + 0x40 + shift, 3);
    o2n_wr64(waves + 3 * 0x38, audio_base + 0x2000);
    o2n_wr64(waves + 3 * 0x38 + 8, 0x1000);
    o2n_wr64(waves, audio_base + 0x9000);
    o2n_wr64(waves + 8, 0x1000);
    o2n_wr64(waves + 0x20, audio_base + 0x9ff0);
    o2n_wr64(waves + 0x28, 0x20); /* shares one page with the wave */
    o2n_wr64(waves + 0x38, audio_base + audio_size - 1);
    o2n_wr64(waves + 0x38 + 8, 2); /* out-of-pool wave */

    audio_update(5, 0, 0x1234, sizeof(update_out));
    assert(missing == remaining && log_contains("newly backed 0x1000000 (unbacked 0xf000000 -> 0xe000000)"));
    remaining = 0;
    audio_update(5, 1, 0, sizeof(update_out));
    assert(!missing && log_contains("newly backed 0xe000000 (unbacked 0xe000000 -> 0x0)"));
    assert(log_contains("newly backed 0xf000000, 1 updates"));
    o2n_ipc_audio_status(false);
    assert(log_contains("wave active [0x9000,0xa000), observed [0x2000,0xa000)"));
    assert(log_contains("ADPCM active [0x9ff0,0xa010), observed [0x9ff0,0xa010)"));
    assert(log_contains("highest offset 0xa00f, peak active/queued span 0x1010/0x8010"));
    assert(log_contains("4 KiB pages active/queued 2/3, peaks 2/3 of 64000"));
    if (revision == REv_AT) {
        assert(log_contains("first input header rev 0x40764552"));
        assert(log_contains("first output header rev 0x3f564552"));
    }
    o2n_wr32(update_in + 0x60, 2);
    o2n_wr32(voice + 0x3c + shift, 2);
    o2n_wr32(voice + 0x40 + shift, 0);
    voice[8] = 0;
    audio_update(0, 2, 0, sizeof(update_out));
    o2n_ipc_audio_status(true);
    assert(log_contains("wave active [0x0,0x0), observed [0x2000,0xa000)"));
    /* The pool's detach is valid even if the voice section is unsupported. */
    o2n_wr32(update_in + 12, 2 * stride - 1);
    audio_update(3, 2, 0, sizeof(update_out));
    assert(log_contains("audio DSP: detached"));

    o2n_wr32(update_in + 12, 2 * stride);
    audio_update(0, 2, 0, 0);
    o2n_wr32(update_out, 0x12345678);
    audio_update(0, 2, 0, sizeof(update_out));
    if (revision == REv_AT) {
        audio_update(0, 2, 0, sizeof(update_out));
    }
    o2n_wr32(update_out, output_revision);
    audio_update(0, 2, 0, sizeof(update_out) - 1);
    o2n_ipc_audio_status(false);
    assert(log_contains(revision == REv_AT
        ? "skipped descriptor 1, revision 2, bounds 1, sections 1, lock 0, capacity 0"
        : "skipped descriptor 1, revision 1, bounds 1, sections 1, lock 0, capacity 0"));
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
    check_dsp_pool(REV_6, REV_6, 0x170);
    check_dsp_pool(REv_AT, REV_15, 0x188);
    return 0;
}
