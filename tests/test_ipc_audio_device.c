#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "o2n/commit.h"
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
    RENDERER = 10,
    MANUAL_RENDERER = 11,
    SFCI = 0x49434653,
    SFCO = 0x4f434653,
    REv_AT = 0x40764552,
    REV_AT = 0x40564552,
    REv_15 = 0x3f764552,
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
static uint32_t audio_commit_rc;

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
    return audio_commit_rc;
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

typedef struct {
    Message expected;
    size_t revision_offset;
    uint32_t retry_revision;
    uint32_t reply_handle;
    unsigned sends;
} RendererRequest;

static uint32_t renderer_send(void *ctx, uint32_t handle, void *buf, size_t cap)
{
    RendererRequest *r = ctx;
    uint8_t *msg = buf;
    assert(handle == MANAGER && cap == sizeof(Message));
    assert(!r->sends || (r->sends == 1 && r->retry_revision));
    if (r->sends) {
        o2n_wr32(r->expected + r->revision_offset, r->retry_revision);
    }
    /* Compare the entire request, including the context and any copy handles. */
    assert(memcmp(msg, r->expected, cap) == 0);
    if (!r->sends++ && r->retry_revision) {
        memset(msg, 0, cap);
        o2n_wr32(msg + 4, 8);
        o2n_wr32(msg + 16, SFCO);
        o2n_wr32(msg + 24, 0xc0299);
    } else if (r->reply_handle) {
        handle_reply(msg, r->reply_handle, false);
    } else {
        memset(msg, 0, cap);
        o2n_wr32(msg + 4, 10);
        o2n_wr32(msg + 16, SFCO);
        o2n_wr64(msg + 32, 0x400000);
    }
    return 0;
}

static void renderer_request(uint32_t cmd, uint32_t revision, uint32_t first,
                             uint32_t retry, uint32_t reply_handle)
{
    Message msg;
    O2nIpcCall call;
    bool open = cmd == 0 || cmd == 3;
    uint32_t args = cmd == 4 ? 16 : open ? 0x48 : 0x34;
    request(msg, 6, cmd, args);
    size_t payload = 32;
    if (open) {
        memmove(msg + 32, msg + 16, 16);
        payload += 16;
        o2n_wr32(msg + 4, o2n_rd32(msg + 4) | 0x80000000u);
        o2n_wr32(msg + 8, 5); /* PID and two copy handles */
        o2n_wr32(msg + 20, 0x1234);
        o2n_wr32(msg + 24, 0xffff8001u);
        o2n_wr64(msg + payload + 0x38, 0x400000);
    }
    size_t rev_off = payload + (cmd == 4 ? 0 : 0x30);
    memcpy(msg + payload + args - 8, cookie, sizeof(cookie));
    o2n_wr32(msg + rev_off, revision);
    RendererRequest r = {.revision_offset = rev_off, .retry_revision = retry,
                         .reply_handle = reply_handle};
    memcpy(r.expected, msg, sizeof(msg));
    o2n_wr32(r.expected + rev_off, first);
    begin(&call, MANAGER, msg, sizeof(msg));
    call.send = renderer_send;
    call.send_ctx = &r;
    uint32_t rc = local(&call, msg, sizeof(msg)) ? call.local_kernel_rc
                                                 : renderer_send(&r, MANAGER, msg, sizeof(msg));
    assert(!rc && !call.local && call.arg_changed);
    o2n_ipc_end(&call, rc, msg, sizeof(msg), O2N_TRACE_OFF);
    assert(!call.result && r.sends == (retry ? 2u : 1u));
    if (cmd == 1) {
        assert(o2n_rd64(msg + 32) == 0x400000);
    }
}

static void check_update_revision(uint32_t handle, uint32_t cmd, uint32_t revision, uint32_t expected)
{
    Message msg;
    O2nIpcCall call;
    memset(update_in, 0, sizeof(update_in));
    memset(update_out, 0, sizeof(update_out));
    o2n_wr32(update_in, REV_AT); /* header already normalized by an earlier update */
    o2n_wr32(update_in + 4, 0x10);
    o2n_wr32(update_in + 0x3c, 0x50);
    o2n_wr32(update_in + 0x40, revision);
    o2n_wr32(update_out, expected);
    o2n_wr32(update_out + 0x3c, 0x40);
    request(msg, 4 | (1u << 20) | (1u << 24), cmd, 0);
    memmove(msg + 32, msg + 16, 16);
    map_descriptor(msg + 8, (uintptr_t)update_in, sizeof(update_in));
    map_descriptor(msg + 20, (uintptr_t)update_out, sizeof(update_out));
    begin(&call, handle, msg, sizeof(msg));
    assert(call.arg_changed && !call.aud_refused && !local(&call, msg, sizeof(msg)));
    assert(o2n_rd32(update_in) == expected && o2n_rd32(update_in + 0x40) == expected);
    handle_reply(msg, 0, false);
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);
    assert(!call.result);
}

static void check_renderer_downgrade(void)
{
    o2n_ipc_set_readable(audio_readable);
    o2n_ipc_set_writable(audio_readable);
    o2n_ipc_reset();
    open_devices();
    renderer_request(1, REv_AT, REV_AT, 0, 0);
    renderer_request(0, REv_AT, REV_AT, 0, RENDERER);
    check_update_revision(RENDERER, 4, REv_AT, REV_AT);

    const uint32_t commands[] = {1, 0, 3, 4};
    const uint32_t handles[] = {0, RENDERER, MANUAL_RENDERER, DEVICE};
    for (unsigned i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
        o2n_ipc_reset();
        open_devices();
        renderer_request(commands[i], REv_AT, REV_AT, REV_15, handles[i]);
        assert(log_contains("REV@ rejected (0xc0299), clamping to REV?"));
        for (unsigned j = 0; j < sizeof(commands) / sizeof(commands[0]); j++) {
            renderer_request(commands[j], REV_AT, REV_15, 0, handles[j]);
        }
        check_acquire(DEVICE);
        check_update_revision(RENDERER, 4, REv_AT, REV_15);
        check_update_revision(MANUAL_RENDERER, 10, REV_AT, REV_15);
    }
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
    assert(call.aud_refused == audio_commit_rc);
    if (call.aud_refused) {
        assert(local(&call, msg, sizeof(msg)) && call.local_kernel_rc == audio_commit_rc);
    }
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

    audio_commit_rc = O2N_COMMIT_RC_CARD;
    audio_update(5, 0, audio_commit_rc, sizeof(update_out));
    assert(missing == remaining && log_contains("newly backed 0x1000000 (unbacked 0xf000000 -> 0xe000000)"));
    audio_commit_rc = O2N_COMMIT_RC_NOMEM;
    audio_update(5, 0, audio_commit_rc, sizeof(update_out));
    audio_commit_rc = 0;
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

#define MIB (1u << 20)
static _Alignas(4096) uint8_t guest[48 * MIB], compact[12 * MIB];
static unsigned allocated, released, direct;
static Message staged_msg;
static O2nIpcCall staged_call;

static void *stage_alloc(size_t bytes)
{
    assert(bytes == sizeof(compact) && allocated++ == released);
    return compact;
}

static bool stage_free(void *p)
{
    assert(p == compact && ++released == allocated);
    return true;
}

static bool stage_read(uint64_t addr, uint64_t size)
{
    return audio_readable(addr, size) ||
           (size <= sizeof(guest) && addr - (uintptr_t)guest <= sizeof(guest) - size);
}

static uint32_t stage_commit(uint64_t addr, uint64_t size)
{
    assert(stage_read(addr, size));
    direct += size == sizeof(guest);
    return 0;
}

static uint64_t stage_missing(uint64_t addr, uint64_t size)
{
    assert(addr == (uintptr_t)guest && size == sizeof(guest));
    return size;
}

static void stage_send(void)
{
    Message *m = &staged_msg;
    request(*m, 4 | (1u << 20) | (1u << 24), 4, 0);
    memmove(*m + 32, *m + 16, 16);
    map_descriptor(*m + 8, (uintptr_t)update_in, sizeof(update_in));
    map_descriptor(*m + 20, (uintptr_t)update_out, sizeof(update_out));
    begin(&staged_call, UNRELATED, *m, sizeof(*m));
    assert(!staged_call.aud_refused);
}

static void stage_reply(uint32_t state, uint32_t spare, uint32_t rc)
{
    o2n_wr32(update_out + 0x40, state);
    o2n_wr32(update_out + 0x50, spare);
    handle_reply(staged_msg, 0, false);
    o2n_ipc_end(&staged_call, rc, staged_msg, sizeof(staged_msg), O2N_TRACE_OFF);
    assert(o2n_rd64(update_in + 0x50) == (uintptr_t)guest);
    assert(o2n_rd64(update_in + 0x58) == sizeof(guest));
    assert(!o2n_rd64(update_in + 0x70));
}

static void slice(uint8_t *field, unsigned off, unsigned len)
{
    o2n_wr64(field, (uintptr_t)guest + off);
    o2n_wr64(field + 8, len);
}

static void check_stage(uint32_t rev, unsigned shift, bool downgrade)
{
    o2n_ipc_reset();
    if (downgrade) {
        open_devices();
        renderer_request(1, REv_AT, REV_AT, REV_15, 0);
    }
    o2n_ipc_name_handle(UNRELATED, "audren:u:0");
    o2n_ipc_set_readable(stage_read);
    o2n_ipc_set_writable(stage_read);
    o2n_ipc_set_commit(stage_commit);
    o2n_ipc_set_uncommitted(stage_missing);
    o2n_ipc_audio_allocator(stage_alloc, stage_free);
    memset(update_in, 0, sizeof(update_in));
    memset(update_out, 0, sizeof(update_out));
    direct = 0;
    o2n_wr32(update_in, rev);
    o2n_wr32(update_in + 4, 16);
    o2n_wr32(update_in + 8, 64);
    o2n_wr32(update_in + 12, 0x170 + shift);
    o2n_wr32(update_in + 0x3c, sizeof(update_in));
    o2n_wr32(update_in + 0x40, rev);
    slice(update_in + 0x50, 0, sizeof(guest));
    o2n_wr32(update_in + 0x60, 4);
    o2n_wr32(update_out, REV_15);
    o2n_wr32(update_out + 8, 32);
    o2n_wr32(update_out + 12, 16);
    o2n_wr32(update_out + 0x3c, sizeof(update_out));
    stage_send();
    if (downgrade) {
        assert(o2n_rd32(update_in) == REV_15 && o2n_rd32(update_in + 0x40) == REV_15);
    }
    assert(o2n_rd64(update_in + 0x50) == (uintptr_t)compact);
    assert(o2n_rd64(update_in + 0x58) == sizeof(compact) && !direct);
    stage_reply(5, 0, 0);
    o2n_wr32(update_in + 0x60, 5);

    uint8_t *v = update_in + 0x90, *w = v + 0x60 + shift, *loop = w + 3 * 0x38;
    v[9] = 1;
    v[11] = 6;
    o2n_wr32(v + 0x3c + shift, 2);
    o2n_wr32(v + 0x40 + shift, 3);
    slice(v + 0x48 + shift, 64, 32);
    slice(loop, 128, 1024);
    slice(loop + 32, 32, 6);
    loop[24] = 1;
    slice(w, 128, 1024);
    memset(guest, 42, 2048);
    stage_send();
    uint64_t pin = o2n_rd64(loop);
    assert(pin == o2n_rd64(w) && pin >= (uintptr_t)compact && pin < (uintptr_t)compact + 2048);
    assert(*(uint8_t *)(uintptr_t)o2n_rd64(v + 0x48 + shift) == 42);
    assert(o2n_rd64(loop + 32) != (uintptr_t)guest + 32);
    assert(!memcmp((void *)(uintptr_t)pin, guest + 128, 1024));
    stage_reply(0, 0, 0);
    assert(o2n_rd64(w) == (uintptr_t)guest + 128 && o2n_rd64(loop + 32) == (uintptr_t)guest + 32);
    loop[26] = 1;
    v[10] = 2;
    stage_send();
    assert(o2n_rd64(loop) == pin);
    stage_reply(0, 0, 0xd001);
    assert(o2n_rd64(loop) == (uintptr_t)guest + 128);

    /* Reuse the same source address for another voice slot while the
       original sent loop is still queued. Each must keep its own bytes. */
    guest[128] = 77;
    stage_send();
    uint64_t replacement = o2n_rd64(w);
    assert(replacement != pin && *(uint8_t *)(uintptr_t)replacement == 77);
    assert(o2n_rd64(loop) == pin && *(uint8_t *)(uintptr_t)pin == 42);
    stage_reply(0, 0, 0);
    w[26] = 1;
    stage_send();
    assert(o2n_rd64(w) == replacement && o2n_rd64(loop) == pin);
    stage_reply(0, 0, 0);
    w[26] = 0;

    /* Churn more than the entire arena. The paused loop must survive
       replacement of the least recently used streaming slices. */
    uint64_t first = 0;
    for (unsigned i = 1; i <= 8; i++) {
        slice(w, i * 3 * MIB, 3 * MIB);
        guest[i * 3 * MIB] = (uint8_t)i;
        stage_send();
        assert(o2n_rd64(loop) == pin && *(uint8_t *)(uintptr_t)pin == 42);
        uint64_t addr = o2n_rd64(w);
        assert(*(uint8_t *)(uintptr_t)addr == i);
        if (i == 1) {
            first = addr;
        }
        if (i == 4) {
            /* The older 1 KiB replacement abuts the first 3 MiB
               slice. First-fit coalesces the two holes on eviction. */
            assert(addr == replacement && addr + 1024 == first);
            assert(*(uint8_t *)(uintptr_t)first == guest[i * 3 * MIB + 1024]);
        }
        stage_reply(0, 0, 0);
    }
    assert(!direct);
    v[11] = 2;
    slice(w, MIB, sizeof(compact) + 1);
    stage_send();
    assert(direct == 1 && o2n_rd64(loop) == (uintptr_t)guest + 128);
    assert(o2n_rd64(update_in + 0x70) == (uintptr_t)guest && o2n_rd32(update_in + 0x80) == 4);
    stage_reply(0, 5, 0);
    assert(!o2n_rd32(update_out + 0x50) && allocated > released);

    /* Once the full pool is acknowledged, the next normal update retires the
       compact slot and frees its memory while keeping the guest slot attached. */
    stage_send();
    assert(o2n_rd32(update_in + 0x60) == 2 && o2n_rd32(update_in + 0x80) == 5);
    stage_reply(3, 0, 0);
    assert(!o2n_rd32(update_out + 0x40) && allocated == released);
    stage_send();
    assert(!o2n_rd64(update_in + 0x50) && !o2n_rd64(update_in + 0x58) &&
           o2n_rd32(update_in + 0x60) == 3 && o2n_rd32(update_in + 0x80) == 5);
    stage_reply(0, 0, 0);

    o2n_wr32(update_in + 0x60, 2);
    stage_send();
    assert(o2n_rd32(update_in + 0x80) == 2);
    stage_reply(0, 3, 0);
    assert(o2n_rd32(update_out + 0x40) == 3 && allocated == released);

    /* A normal detach needs no spare. An occupied spare cannot be
       hijacked to satisfy an update with an out-of-bounds splitter section. */
    o2n_wr32(update_in + 0x60, 4);
    v[9] = 0;
    stage_send();
    stage_reply(5, 0, 0);
    o2n_wr32(update_in + 0x60, 5);
    o2n_wr32(update_in + 0x80, 5);
    o2n_wr32(update_in + 36, sizeof(update_in));
    request(staged_msg, 4 | (1u << 20) | (1u << 24), 4, 0);
    memmove(staged_msg + 32, staged_msg + 16, 16);
    map_descriptor(staged_msg + 8, (uintptr_t)update_in, sizeof(update_in));
    map_descriptor(staged_msg + 20, (uintptr_t)update_out, sizeof(update_out));
    begin(&staged_call, UNRELATED, staged_msg, sizeof(staged_msg));
    assert(staged_call.aud_refused && local(&staged_call, staged_msg, sizeof(staged_msg)));
    assert(staged_call.local_kernel_rc && direct == 1);
    stage_reply(0, 0, staged_call.local_kernel_rc);
    o2n_wr32(update_in + 36, 0);
    o2n_wr32(update_in + 0x80, 0);
    o2n_wr32(update_in + 0x60, 2);
    stage_send();
    stage_reply(3, 0, 0);
    assert(allocated == released);

    /* An auxiliary destination cannot use a read-only staged snapshot. */
    o2n_wr32(update_in + 0x60, 4);
    v[9] = 0;
    slice(update_in + sizeof(update_in) - 16, 4096, 64);
    stage_send();
    assert(direct == 2 && allocated == released);
    stage_reply(5, 0, 0);
}

static _Alignas(4096) uint8_t mp_guest1[10 * MIB], mp_guest2[16 * MIB];
static _Alignas(4096) uint8_t mp_compact1[1 * MIB], mp_compact2[2 * MIB];
static uint8_t mp_in[0x40 + 0x10 + 4 * 0x20 + 0x170];
static uint8_t mp_out[0x40 + 0x10 + 4 * 0x10 + 0x20];
static unsigned mp_alloc_1, mp_alloc_2, mp_alloc_12, mp_freed, mp_transient_commits, mp_pin_commits;

static bool close_during_alloc;
static void *mp_alloc(size_t bytes)
{
    if (close_during_alloc) {
        close_during_alloc = false;
        o2n_ipc_forget(UNRELATED);
    }
    if (bytes == sizeof(mp_compact1)) {
        mp_alloc_1++;
        return mp_compact1;
    }
    if (bytes == sizeof(mp_compact2)) {
        mp_alloc_2++;
        return mp_compact2;
    }
    if (bytes == sizeof(compact)) {
        mp_alloc_12++;
        return compact;
    }
    return NULL;
}

static bool mp_free(void *p)
{
    assert(p == mp_compact1 || p == mp_compact2 || p == compact);
    mp_freed++;
    return true;
}

static bool mp_read(uint64_t addr, uint64_t size)
{
    uint64_t in = (uintptr_t)mp_in, out = (uintptr_t)mp_out;
    return stage_read(addr, size) ||
           (addr >= in && addr - in <= sizeof(mp_in) && size <= sizeof(mp_in) - (addr - in)) ||
           (addr >= out && addr - out <= sizeof(mp_out) && size <= sizeof(mp_out) - (addr - out)) ||
           (size <= sizeof(mp_guest1) && addr - (uintptr_t)mp_guest1 <= sizeof(mp_guest1) - size) ||
           (size <= sizeof(mp_guest2) && addr - (uintptr_t)mp_guest2 <= sizeof(mp_guest2) - size);
}

static uint32_t mp_commit(uint64_t addr, uint64_t size)
{
    assert(mp_read(addr, size));
    mp_pin_commits++;
    return 0;
}

static uint32_t mp_commit_transient(uint64_t addr, uint64_t size)
{
    assert(mp_read(addr, size));
    mp_transient_commits++;
    return 0;
}

static uint64_t mp_missing(uint64_t addr, uint64_t size)
{
    (void)addr;
    return size;
}

static void begin_update(O2nIpcCall *call, Message msg, uint8_t *in, size_t in_size,
                         uint8_t *out, size_t out_size)
{
    request(msg, 4 | (1u << 20) | (1u << 24), 4, 0);
    memmove(msg + 32, msg + 16, 16);
    map_descriptor(msg + 8, (uintptr_t)in, in_size);
    map_descriptor(msg + 20, (uintptr_t)out, out_size);
    begin(call, UNRELATED, msg, sizeof(Message));
}

static void check_stage_multipool(void)
{
    o2n_ipc_reset();
    o2n_ipc_name_handle(UNRELATED, "audren:u:0");
    o2n_ipc_set_readable(mp_read);
    o2n_ipc_set_writable(mp_read);
    o2n_ipc_set_commit(mp_commit);
    o2n_ipc_set_commit_transient(mp_commit_transient);
    o2n_ipc_set_uncommitted(mp_missing);
    o2n_ipc_audio_allocator(mp_alloc, mp_free);
    mp_alloc_1 = mp_alloc_2 = mp_alloc_12 = mp_freed = mp_transient_commits = mp_pin_commits = 0;

    memset(mp_in, 0, sizeof(mp_in));
    memset(mp_out, 0, sizeof(mp_out));
    o2n_wr32(mp_in, REV_6);
    o2n_wr32(mp_in + 4, 16);
    o2n_wr32(mp_in + 8, 4 * 0x20);
    o2n_wr32(mp_in + 12, 0x170);
    o2n_wr32(mp_in + 0x3c, sizeof(mp_in));
    o2n_wr32(mp_in + 0x40, REV_6);
    /* Pool 0: 10 MiB -> 1 MiB compact, Pool 1: 16 MiB -> 2 MiB compact,
       Pool 2: 48 MiB -> 12 MiB compact. */
    o2n_wr64(mp_in + 0x50, (uintptr_t)mp_guest1);
    o2n_wr64(mp_in + 0x58, sizeof(mp_guest1));
    o2n_wr32(mp_in + 0x60, 4);
    o2n_wr64(mp_in + 0x70, (uintptr_t)mp_guest2);
    o2n_wr64(mp_in + 0x78, sizeof(mp_guest2));
    o2n_wr32(mp_in + 0x80, 4);
    o2n_wr64(mp_in + 0x90, (uintptr_t)guest);
    o2n_wr64(mp_in + 0x98, sizeof(guest));
    o2n_wr32(mp_in + 0xa0, 4);
    o2n_wr32(mp_out, REV_15);
    o2n_wr32(mp_out + 8, 4 * 0x10);
    o2n_wr32(mp_out + 12, 0x10);
    o2n_wr32(mp_out + 0x3c, sizeof(mp_out));

    /* Put a voice slice in pool 1 (16 MiB) and verify transient commit is used. */
    uint8_t *v = mp_in + 0x50 + 4 * 0x20;
    uint8_t *w = v + 0x60;
    v[9] = 1;
    v[11] = 2;
    o2n_wr32(v + 0x3c, 1);
    o2n_wr32(v + 0x40, 0);
    o2n_wr64(v + 0x48, (uintptr_t)mp_guest1 + 128);
    o2n_wr64(v + 0x50, 64);
    o2n_wr64(w, (uintptr_t)mp_guest2 + 256);
    o2n_wr64(w + 8, 512);
    memset(mp_guest2 + 256, 0x5a, 512);

    Message msg;
    O2nIpcCall call;
    request(msg, 4 | (1u << 20) | (1u << 24), 4, 0);
    memmove(msg + 32, msg + 16, 16);
    map_descriptor(msg + 8, (uintptr_t)mp_in, sizeof(mp_in));
    map_descriptor(msg + 20, (uintptr_t)mp_out, sizeof(mp_out));
    begin(&call, UNRELATED, msg, sizeof(msg));
    assert(!call.aud_refused && call.aud_stage);
    assert(mp_alloc_1 == 1 && mp_alloc_2 == 1 && mp_alloc_12 == 1);
    assert(mp_transient_commits == 2 && mp_pin_commits == 0);
    assert(o2n_rd64(v + 0x48) >= (uintptr_t)mp_compact1 &&
           o2n_rd64(v + 0x48) < (uintptr_t)mp_compact1 + sizeof(mp_compact1));
    assert(o2n_rd64(mp_in + 0x50) == (uintptr_t)mp_compact1 && o2n_rd64(mp_in + 0x58) == sizeof(mp_compact1));
    assert(o2n_rd64(mp_in + 0x70) == (uintptr_t)mp_compact2 && o2n_rd64(mp_in + 0x78) == sizeof(mp_compact2));
    assert(o2n_rd64(mp_in + 0x90) == (uintptr_t)compact && o2n_rd64(mp_in + 0x98) == sizeof(compact));
    uint64_t staged_wave = o2n_rd64(w);
    assert(staged_wave >= (uintptr_t)mp_compact2 && staged_wave < (uintptr_t)mp_compact2 + 1024);
    assert(*(uint8_t *)(uintptr_t)staged_wave == 0x5a);
    /* A transport failure can occur after the DSP has consumed the request.
       Its arena must remain live and the guest addresses must be restored. */
    handle_reply(msg, 0, false);
    o2n_ipc_end(&call, 0xd001, msg, sizeof(msg), O2N_TRACE_OFF);
    assert(mp_freed == 0 && o2n_rd64(w) == (uintptr_t)mp_guest2 + 256);
    request(msg, 4 | (1u << 20) | (1u << 24), 4, 0);
    memmove(msg + 32, msg + 16, 16);
    map_descriptor(msg + 8, (uintptr_t)mp_in, sizeof(mp_in));
    map_descriptor(msg + 20, (uintptr_t)mp_out, sizeof(mp_out));
    begin(&call, UNRELATED, msg, sizeof(msg));
    assert(!call.aud_refused && call.aud_stage && mp_freed == 0);
    assert(o2n_rd64(w) == staged_wave);
    o2n_wr32(mp_out + 0x40, 5);
    o2n_wr32(mp_out + 0x50, 5);
    o2n_wr32(mp_out + 0x60, 5);
    handle_reply(msg, 0, false);
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);
    /* Guest buffer restored cleanly. */
    assert(o2n_rd64(mp_in + 0x50) == (uintptr_t)mp_guest1);
    assert(o2n_rd64(mp_in + 0x70) == (uintptr_t)mp_guest2);
    assert(o2n_rd64(mp_in + 0x90) == (uintptr_t)guest);
    assert(o2n_rd64(w) == (uintptr_t)mp_guest2 + 256);

    /* A later pool fails after the earlier pool copied a new wave. Repeating
       the refused update must not consume its compact arena or slice slots. */
    o2n_wr64(mp_in + 0x90, (uintptr_t)guest + 4096);
    for (unsigned i = 0; i < 1100; i++) {
        memset(mp_guest2 + 256, 0x5a, 512);
        o2n_wr32(mp_guest2 + 256, i);
        request(msg, 4 | (1u << 20) | (1u << 24), 4, 0);
        memmove(msg + 32, msg + 16, 16);
        map_descriptor(msg + 8, (uintptr_t)mp_in, sizeof(mp_in));
        map_descriptor(msg + 20, (uintptr_t)mp_out, sizeof(mp_out));
        begin(&call, UNRELATED, msg, sizeof(msg));
        assert(call.aud_refused && call.aud_stage);
        assert(o2n_rd64(w) == (uintptr_t)mp_guest2 + 256);
        o2n_ipc_end(&call, 0xd001, msg, sizeof(msg), O2N_TRACE_OFF);
    }
    o2n_wr64(mp_in + 0x90, (uintptr_t)guest);
    request(msg, 4 | (1u << 20) | (1u << 24), 4, 0);
    memmove(msg + 32, msg + 16, 16);
    map_descriptor(msg + 8, (uintptr_t)mp_in, sizeof(mp_in));
    map_descriptor(msg + 20, (uintptr_t)mp_out, sizeof(mp_out));
    begin(&call, UNRELATED, msg, sizeof(msg));
    assert(!call.aud_refused && call.aud_stage);
    handle_reply(msg, 0, false);
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);

    /* Detach all 3 pools and verify all 3 compact arenas are freed. */
    v[9] = 0;
    o2n_wr32(mp_in + 0x60, 2);
    o2n_wr32(mp_in + 0x80, 2);
    o2n_wr32(mp_in + 0xa0, 2);
    request(msg, 4 | (1u << 20) | (1u << 24), 4, 0);
    memmove(msg + 32, msg + 16, 16);
    map_descriptor(msg + 8, (uintptr_t)mp_in, sizeof(mp_in));
    map_descriptor(msg + 20, (uintptr_t)mp_out, sizeof(mp_out));
    begin(&call, UNRELATED, msg, sizeof(msg));
    assert(!call.aud_refused && call.aud_stage);
    o2n_wr32(mp_out + 0x40, 3);
    o2n_wr32(mp_out + 0x50, 3);
    o2n_wr32(mp_out + 0x60, 3);
    handle_reply(msg, 0, false);
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);
    assert(mp_freed == 3);

    /* Model a successful close while the update owns the stage lock. */
    o2n_wr32(mp_in + 0x60, 4);
    o2n_wr32(mp_in + 0x80, 4);
    o2n_wr32(mp_in + 0xa0, 4);
    request(msg, 4 | (1u << 20) | (1u << 24), 4, 0);
    memmove(msg + 32, msg + 16, 16);
    map_descriptor(msg + 8, (uintptr_t)mp_in, sizeof(mp_in));
    map_descriptor(msg + 20, (uintptr_t)mp_out, sizeof(mp_out));
    begin(&call, UNRELATED, msg, sizeof(msg));
    assert(call.aud_stage && !call.aud_refused);
    o2n_ipc_forget(UNRELATED);
    assert(mp_freed == 3);
    handle_reply(msg, 0, false);
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);
    assert(mp_freed == 6);

    /* A close before the first allocation returns must also be remembered. */
    o2n_ipc_name_handle(UNRELATED, "audren:u:0");
    close_during_alloc = true;
    request(msg, 4 | (1u << 20) | (1u << 24), 4, 0);
    memmove(msg + 32, msg + 16, 16);
    map_descriptor(msg + 8, (uintptr_t)mp_in, sizeof(mp_in));
    map_descriptor(msg + 20, (uintptr_t)mp_out, sizeof(mp_out));
    begin(&call, UNRELATED, msg, sizeof(msg));
    assert(!close_during_alloc && mp_freed == 6);
    o2n_ipc_end(&call, 0xd001, msg, sizeof(msg), O2N_TRACE_OFF);
    assert(mp_freed == 9);

    /* Repeated uncertain sends fill a compact pool. Fall back to a full
       attachment rather than overwrite either buffer the DSP may still use. */
    o2n_ipc_name_handle(UNRELATED, "audren:u:0");
    o2n_wr32(mp_in + 0x80, 0);
    o2n_wr64(mp_in + 0x70, 0);
    o2n_wr64(mp_in + 0x78, 0);
    o2n_wr32(mp_in + 0xa0, 0);
    o2n_wr64(mp_in + 0x90, 0);
    o2n_wr64(mp_in + 0x98, 0);
    v[9] = 1;
    o2n_wr64(v + 0x48, 0);
    o2n_wr64(v + 0x50, 0);
    o2n_wr64(w, (uintptr_t)mp_guest1);
    o2n_wr64(w + 8, 600 * 1024);
    mp_guest1[0] = 11;
    request(msg, 4 | (1u << 20) | (1u << 24), 4, 0);
    memmove(msg + 32, msg + 16, 16);
    map_descriptor(msg + 8, (uintptr_t)mp_in, sizeof(mp_in));
    map_descriptor(msg + 20, (uintptr_t)mp_out, sizeof(mp_out));
    begin(&call, UNRELATED, msg, sizeof(msg));
    assert(call.aud_stage && !call.aud_refused);
    uint64_t uncertain = o2n_rd64(w);
    o2n_ipc_end(&call, 0xd001, msg, sizeof(msg), O2N_TRACE_OFF);
    assert(mp_freed == 9 && *(uint8_t *)(uintptr_t)uncertain == 11);
    mp_guest1[0] = 22;
    request(msg, 4 | (1u << 20) | (1u << 24), 4, 0);
    memmove(msg + 32, msg + 16, 16);
    map_descriptor(msg + 8, (uintptr_t)mp_in, sizeof(mp_in));
    map_descriptor(msg + 20, (uintptr_t)mp_out, sizeof(mp_out));
    begin(&call, UNRELATED, msg, sizeof(msg));
    assert(!call.aud_refused && call.aud_stage);
    assert(*(uint8_t *)(uintptr_t)uncertain == 11);
    assert(o2n_rd64(w) == (uintptr_t)mp_guest1 && mp_pin_commits);
    o2n_ipc_end(&call, 0xd001, msg, sizeof(msg), O2N_TRACE_OFF);
    assert(mp_freed == 9 && *(uint8_t *)(uintptr_t)uncertain == 11);
    o2n_ipc_forget(UNRELATED);
    assert(mp_freed == 10);
    o2n_ipc_set_commit_transient(NULL);
}

static uint8_t raiders_in[0x20350], raiders_out[0x40 + 400 * 0x10 + 96 * 0x10];
static bool update_during_probe;

static bool raiders_read(uint64_t addr, uint64_t size)
{
    return mp_read(addr, size) ||
           (size <= sizeof(raiders_in) && addr - (uintptr_t)raiders_in <= sizeof(raiders_in) - size) ||
           (size <= sizeof(raiders_out) && addr - (uintptr_t)raiders_out <= sizeof(raiders_out) - size);
}

static uint32_t raiders_commit(uint64_t addr, uint64_t size)
{
    assert((addr == (uintptr_t)guest && size == 0xb80000) ||
           (addr == audio_base && size == 0x4b00000));
    mp_pin_commits++;
    return 0;
}

static uint64_t raiders_missing(uint64_t addr, uint64_t size)
{
    if (update_during_probe && addr == audio_base) {
        update_during_probe = false;
        /* Model an ordinary update while the optional stage lock is held
           to check a new candidate. The previously attached pool is direct. */
        Message msg;
        O2nIpcCall call;
        begin_update(&call, msg, mp_in, sizeof(mp_in), mp_out, sizeof(mp_out));
        /* The first owner is not yet known; this update must not bypass a
           staging decision made by the outer update. */
        assert(!call.aud_stage && call.aud_refused && local(&call, msg, sizeof(msg)));
        handle_reply(msg, 0, false);
        o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);
    }
    return size;
}

static void check_raiders_audio(bool direct2, bool direct3)
{
    uint8_t *in = raiders_in, *out = raiders_out;
    const uint64_t pool2_size = 0xb80000, pool3_size = 0x4b00000;
    const uint64_t pool2_base = (uintptr_t)guest, pool3_base = audio_base;
    uint8_t *pool2 = in + 0x90, *pool3 = in + 0xb0;
    uint8_t *wave = in + 0x50 + 0x3200 + 0x2a00 + 0x78;
    Message msg;
    O2nIpcCall call;

    o2n_ipc_reset();
    o2n_ipc_name_handle(UNRELATED, "audren:u:0");
    o2n_ipc_set_readable(raiders_read);
    o2n_ipc_set_writable(raiders_read);
    o2n_ipc_set_commit(raiders_commit);
    o2n_ipc_set_commit_transient(mp_commit_transient);
    o2n_ipc_set_uncommitted(raiders_missing);
    o2n_ipc_audio_allocator(mp_alloc, mp_free);
    mp_alloc_1 = mp_alloc_12 = mp_freed = mp_pin_commits = mp_transient_commits = 0;
    update_during_probe = false;
    const size_t in_size = sizeof(raiders_in), out_size = sizeof(raiders_out);
    memset(in, 0, in_size);
    memset(out, 0, out_size);
    o2n_wr32(in, REv_15);
    o2n_wr32(in + 4, 0x10);
    o2n_wr32(in + 8, 0x3200);
    o2n_wr32(in + 12, 0x9300);
    o2n_wr32(in + 16, 0x2a00);
    o2n_wr32(in + 20, 0xc00);
    o2n_wr32(in + 24, 0x950);
    o2n_wr32(in + 28, 0x280);
    o2n_wr32(in + 32, 0x10);
    o2n_wr32(in + 36, 0xfc20);
    o2n_wr32(in + 0x3c, in_size);
    o2n_wr32(in + 0x40, REv_15);
    o2n_wr32(out, REV_15);
    o2n_wr32(out + 8, 400 * 0x10);
    o2n_wr32(out + 12, 96 * 0x10);
    o2n_wr32(out + 0x3c, out_size);

    o2n_wr64(pool2, pool2_base);
    o2n_wr64(pool2 + 8, pool2_size);
    o2n_wr32(pool2 + 16, 4);
    if (direct2) {
        o2n_wr64(in + in_size - 8, pool2_base + 4096);
    }
    begin_update(&call, msg, in, in_size, out, out_size);
    assert(!call.aud_refused && !local(&call, msg, sizeof(msg)));
    assert(call.aud_stage == !direct2 && mp_alloc_1 == 1 && mp_pin_commits == direct2);
    assert(o2n_rd64(pool2) == (direct2 ? pool2_base : (uintptr_t)mp_compact1));
    assert(o2n_rd64(pool2 + 8) == (direct2 ? pool2_size : sizeof(mp_compact1)));
    o2n_wr32(out + 0x60, 5);
    handle_reply(msg, 0, false);
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);
    assert(o2n_rd64(pool2) == pool2_base && o2n_rd64(pool2 + 8) == pool2_size);

    o2n_wr32(pool2 + 16, 5);
    if (direct2) {
        memcpy(mp_in, in, 0x50 + 4 * 0x20);
        o2n_wr32(mp_in + 8, 4 * 0x20);
        o2n_wr32(mp_in + 12, 0);
        o2n_wr32(mp_in + 16, 0);
        o2n_wr32(mp_in + 0x3c, 0x50 + 4 * 0x20);
        update_during_probe = true;
    }
    o2n_wr64(pool3, pool3_base);
    o2n_wr64(pool3 + 8, pool3_size);
    o2n_wr32(pool3 + 16, 4);
    o2n_wr64(in + in_size - 8, direct3 ? pool3_base + 4096 : 0);
    begin_update(&call, msg, in, in_size, out, out_size);
    assert(!call.aud_refused && !local(&call, msg, sizeof(msg)));
    bool staged = !direct2 || !direct3;
    unsigned direct_pools = (unsigned)direct2 + direct3;
    assert(call.aud_stage == staged && mp_alloc_12 == 1 && mp_pin_commits == direct_pools);
    assert(!update_during_probe);
    assert(o2n_rd64(pool3) == (direct3 ? pool3_base : (uintptr_t)compact));
    assert(o2n_rd64(pool3 + 8) == (direct3 ? pool3_size : sizeof(compact)));
    o2n_wr32(out + 0x60, 0);
    o2n_wr32(out + 0x70, 5);
    handle_reply(msg, 0, false);
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);
    assert(o2n_rd64(pool3) == pool3_base && o2n_rd64(pool3 + 8) == pool3_size);

    o2n_wr32(pool3 + 16, 5);
    o2n_wr32(out + 0x70, 0);
    uint8_t *v = wave - 0x78;
    v[9] = 1;
    v[11] = 2;
    o2n_wr32(v + 0x54, 1);
    slice(wave, 4096, 1024);
    guest[4096] = 0x5a;
    begin_update(&call, msg, in, in_size, out, out_size);
    assert(!call.aud_refused && !local(&call, msg, sizeof(msg)));
    assert(call.aud_stage == staged && mp_pin_commits == direct_pools);
    assert(mp_transient_commits == !direct2);
    assert(o2n_rd64(wave) == (direct2 ? pool2_base + 4096 : (uintptr_t)mp_compact1));
    if (!direct2) {
        assert(mp_compact1[0] == 0x5a);
    }
    handle_reply(msg, 0, false);
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);
    assert(o2n_rd64(wave) == pool2_base + 4096);

    v[9] = 0;
    o2n_wr32(pool2 + 16, 2);
    o2n_wr32(pool3 + 16, 2);
    begin_update(&call, msg, in, in_size, out, out_size);
    assert(!call.aud_refused && !local(&call, msg, sizeof(msg)));
    o2n_wr32(out + 0x60, 3);
    o2n_wr32(out + 0x70, 3);
    handle_reply(msg, 0, false);
    o2n_ipc_end(&call, 0, msg, sizeof(msg), O2N_TRACE_OFF);
    assert(mp_freed == 2 && mp_pin_commits == direct_pools);
    o2n_ipc_forget(UNRELATED);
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
    check_renderer_downgrade();
    check_dsp_pool(REV_6, REV_6, 0x170);
    check_dsp_pool(REv_AT, REV_15, 0x188);
    check_stage(REV_6, 0, false);
    check_stage(REv_AT, 0x18, false);
    check_stage(REv_AT, 0x18, true);
    check_stage_multipool();
    check_raiders_audio(true, true);
    check_raiders_audio(false, false);
    check_raiders_audio(true, false);
    check_raiders_audio(false, true);
    return 0;
}
