#include <assert.h>
#include <string.h>
#include "o2n/config.h"
#include "o2n/ipc.h"
#include "o2n/util.h"

static uint8_t msg[256], config[0x120], tasks[32];
static _Alignas(4096) uint8_t work[0x24000];
static unsigned resets, decodes;

static uint32_t idle(uint32_t *h)
{
    *h = 88;
    return 0;
}

static uint64_t size_fn(const uint64_t *a)
{
    assert(a[0] == 48000 && a[1] == 1);
    return 128;
}

static uint64_t init_fn(const uint64_t *a)
{
    assert(a[1] == 48000 && a[2] == 1 && a[3] == a[0] + 64 && a[4] == 128);
    return 0;
}

static uint64_t decode_fn(const uint64_t *a)
{
    assert(a[4] == 0x800 && a[6] == 12);
    *(int32_t *)a[2] = 120;
    *(uint8_t *)a[3] = *(uint8_t *)a[5];
    decodes++;
    return 0;
}

static uint64_t reset_fn(const uint64_t *a)
{
    assert(a[0]);
    resets++;
    return 0;
}

static bool unmapped(uint64_t addr, uint64_t size)
{
    assert(addr && size);
    return false;
}

static uint8_t *request(uint32_t obj, uint32_t cmd, uint32_t bytes, void *in, unsigned size)
{
    memset(msg, 0, sizeof(msg));
    bool open = bytes == 128;
    o2n_wr32(msg, 6 | (in ? 1u << 20 : 0));
    o2n_wr32(msg + 4, (12 + bytes / 4) | (open ? 1u << 31 : 0));
    if (in) {
        uintptr_t addr = (uintptr_t)in;
        o2n_wr32(msg + 8, size);
        o2n_wr32(msg + 12, (uint32_t)addr);
        o2n_wr32(msg + 16, ((addr >> 32) << 28) | ((addr >> 36) << 2));
    } else if (open) {
        o2n_wr32(msg + 8, 4);
        o2n_wr32(msg + 12, 55);
        o2n_wr32(msg + 16, 0xffff8001);
    }
    uint8_t *d = msg + ((in || open) ? 32 : 16);
    o2n_wr32(d, 1 | ((16 + bytes) << 16));
    o2n_wr32(d + 4, obj);
    o2n_wr32(d + 16, 0x49434653);
    o2n_wr32(d + 24, cmd);
    return d + 32;
}

static bool exchange(bool local)
{
    O2nIpcCall c;
    O2nIpcMsg r;
    uint32_t closes[O2N_IPC_MAX_HANDLES], count;
    o2n_ipc_begin(&c, 3, msg, sizeof(msg));
    c.make_idle_handle = idle;
    o2n_ipc_translate(&c, msg, sizeof(msg));
    assert(o2n_ipc_local(&c, msg, sizeof(msg), closes, &count) == local);
    if (!local) {
        return false;
    }
    assert(!c.local_kernel_rc && !count);
    assert(!o2n_ipc_parse(msg, sizeof(msg), O2N_IPC_RESPONSE_CMIF, &r));
    o2n_ipc_end(&c, 0, msg, sizeof(msg), O2N_TRACE_OFF);
    return !r.result;
}

static void open_request(uint32_t client, uint32_t ring)
{
    uint8_t *p = request(client, 10, 128, NULL, 0);
    o2n_wr32(p, 1);
    o2n_wr32(p + 44, ring);
    o2n_wr32(p + 52, 256);
    o2n_wr32(p + 56, 2);
    o2n_wr32(p + 60, 0x600);
    o2n_wr32(p + 64, 0x800);
    o2n_wr32(p + 68, 2);
    o2n_wr64(p + 96, 0x21000);
    o2n_wr64(p + 104, (uintptr_t)(work + 0x21000));
    o2n_wr64(p + 112, 0x3000);
}

int main(void)
{
    o2n_ipc_reset();
    o2n_ipc_name_handle(3, "hwopus:2:2");
    request(1, 0, 0, NULL, 0);
    exchange(false);
    request(1, 100, 0, NULL, 0);
    assert(exchange(true));
    uint32_t client = o2n_rd32(msg + 48);
    assert(client);
    o2n_wr32(config, 1);
    o2n_wr32(config + 8, 48000);
    o2n_wr32(config + 12, 1);
    request(client, 0, 0, config, sizeof(config));
    assert(!exchange(true));
    o2n_opus_sdk[0] = (uintptr_t)size_fn;
    o2n_opus_sdk[1] = (uintptr_t)init_fn;
    o2n_opus_sdk[2] = (uintptr_t)decode_fn;
    o2n_opus_sdk[3] = (uintptr_t)reset_fn;
    o2n_ipc_set_readable(unmapped);
    request(client, 0, 0, config, sizeof(config));
    assert(!exchange(true));
    o2n_ipc_set_readable(NULL);
    o2n_wr32(config + 8, 123);
    request(client, 0, 0, config, sizeof(config));
    assert(!exchange(true));
    o2n_wr32(config + 8, 48000);
    request(client, 0, 0, config, sizeof(config) - 1);
    assert(!exchange(true));
    request(client, 0, 0, config, sizeof(config));
    assert(exchange(true) && o2n_rd32(msg + 48) == 256);
    o2n_wr32(request(client, 1, 4, NULL, 0), 2);
    assert(exchange(true) && o2n_rd32(msg + 48) == 0x20000);
    open_request(client, 0x2000);
    assert(!exchange(true));
    o2n_opus_transfer(55, (uintptr_t)work, 0x21000);
    o2n_ipc_set_writable(unmapped);
    open_request(client, 0x2000);
    assert(!exchange(true));
    o2n_ipc_set_writable(NULL);
    open_request(client, 0xffffffc0);
    assert(!exchange(true));
    open_request(client, 0x2000);
    assert(exchange(true) && o2n_rd32(msg + 12) == 88);
    uint32_t manager = o2n_rd32(msg + 52), rc;
    assert(manager && o2n_opus_clear(88, true, &rc) && rc);
    request(manager, 0, 4, config, sizeof(config));
    assert(exchange(true));
    uint8_t *io = work + 0x21000, *ring = io + 0x2000;
    io[0] = 42;
    tasks[8] = tasks[24] = 12;
    tasks[12] = 1;
    tasks[20] = 2;
    request(manager, 10, 0, tasks, 32);
    assert(!exchange(true) && !decodes);
    tasks[20] = 1;
    request(manager, 10, 0, tasks, 32);
    assert(exchange(true) && decodes == 2 && resets == 1 && io[0x600] == 42);
    assert(ring[4] == 2 && o2n_rd32(ring + 144) == 240 && !o2n_rd32(ring + 148));
    assert(o2n_opus_clear(88, true, &rc) && !rc);
    request(manager, 10, 0, tasks, 16);
    assert(!exchange(true));
    ring[68] = 2;
    request(manager, 1, 4, NULL, 0);
    assert(exchange(true));
    request(manager, 10, 0, tasks, 16);
    assert(exchange(true) && ring[4] == 0 && o2n_rd32(ring + 276) && decodes == 2);
    request(manager, 99, 0, NULL, 0);
    assert(!exchange(true));
    o2n_wr32(config, 2);
    o2n_wr32(config + 24, 1);
    memcpy(o2n_opus_sdk + 4, o2n_opus_sdk, 4 * sizeof(uintptr_t));
    request(client, 0, 0, config, sizeof(config));
    assert(exchange(true) && o2n_rd32(msg + 48) == 256);
    o2n_wr32(config + 28, 2);
    request(client, 0, 0, config, sizeof(config));
    assert(!exchange(true));
    o2n_wr32(config, 0);
    request(manager, 0, 4, config, sizeof(config));
    assert(exchange(true));
    ring[68] = 0;
    request(manager, 10, 0, tasks, 16);
    assert(exchange(true) && o2n_rd32(ring + 144) == 12 && decodes == 2);
    request(manager, 0, 0, NULL, 0);
    o2n_wr32(msg + 4, 8);
    o2n_wr32(msg + 16, 2);
    assert(exchange(true) && !o2n_opus_clear(88, false, &rc));
    request(manager, 1, 4, NULL, 0);
    assert(!exchange(true));
    return 0;
}
