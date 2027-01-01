/* Exercise the guest IStorage path. Workers never write the shared trace. */
#include <switch.h>
#include <stdatomic.h>
#include <stdlib.h>
#include "guest_io.h"

extern void o2n_lab_metric(const char *, unsigned, uint64_t, uint32_t);

typedef struct {
    FsStorage storage;
    Thread thread;
    uint32_t *data;
    unsigned lane;
    bool opened, running;
    atomic_uint calls, error, peak, slow;
    atomic_ulong bytes;
} Reader;

static Reader readers[3];
static atomic_bool stopping;
static atomic_uint second;
static const unsigned pages[] = {256, 16, 1};
static const char *const names[] = {"zone_stream", "texture_random", "small_random"};

static void stream(void *arg)
{
    Reader *r = arg;
    unsigned lane = r->lane, count = pages[lane], n = count * 4096;
    uint32_t x = 12345 + lane, pos = 0;
    while (!atomic_load(&stopping)) {
        unsigned sec = atomic_load(&second);
        unsigned zone = ((sec / 15) & 1) * 4096;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        unsigned page = zone + (lane ? (x % (4096 / count)) * count : pos);
        pos = (pos + count) % 4096;
        u64 start = armGetSystemTick();
        Result rc = fsStorageRead(&r->storage, 0x200 + (u64)page * 4096, r->data, n);
        unsigned elapsed = armTicksToNs(armGetSystemTick() - start) / 1000;
        if (elapsed > atomic_load(&r->peak)) atomic_store(&r->peak, elapsed);
        if (elapsed > 33000) atomic_fetch_add(&r->slow, 1);
        for (unsigned i = 0; !rc && i < n / 4; i += 4) {
            uint32_t p = page + i / 1024;
            uint32_t *v = r->data + i;
            if (v[0] != p || v[1] != ~p || v[2] != p * 7919 || v[3] != 0x3342414c) rc = 1;
        }
        if (rc) {
            atomic_store(&r->error, rc);
            break;
        }
        atomic_fetch_add(&r->bytes, n);
        atomic_fetch_add(&r->calls, 1);
        unsigned rate = (sec / 20) % 3;
        unsigned hz = lane == 0 ? 8 : lane == 1 ? 64 : rate == 0 ? 50 : rate == 1 ? 200 : 500;
        u64 ns = armTicksToNs(armGetSystemTick() - start);
        if (ns < 1000000000u / hz) svcSleepThread(1000000000u / hz - ns);
    }
}

bool o2n_lab_io_start(void)
{
    for (unsigned i = 0; i < 3; i++) {
        Reader *r = &readers[i];
        r->lane = i;
        r->data = aligned_alloc(4096, pages[i] * 4096);
        Result rc = r->data ? fsOpenDataStorageByCurrentProcess(&r->storage) : 1;
        r->opened = !rc;
        if (!rc) rc = threadCreate(&r->thread, stream, r, NULL, 0x10000, 0x2d, -2);
        if (!rc) {
            rc = threadStart(&r->thread);
            if (rc) threadClose(&r->thread);
        }
        o2n_lab_metric("romfs_open", i, pages[i] * 4096, rc);
        if (rc) return false;
        r->running = true;
    }
    return true;
}

uint64_t o2n_lab_io_bytes(unsigned lane)
{
    return lane < 3 ? atomic_load(&readers[lane].bytes) : 0;
}

bool o2n_lab_io_step(unsigned sec)
{
    atomic_store(&second, sec);
    bool ok = true;
    for (unsigned i = 0; i < 3; i++) {
        Reader *r = &readers[i];
        unsigned rc = atomic_load(&r->error);
        o2n_lab_metric(names[i], atomic_load(&r->calls), atomic_load(&r->bytes), rc);
        o2n_lab_metric("read_peak_us", i, atomic_load(&r->peak), 0);
        o2n_lab_metric("read_over_33ms", i, atomic_load(&r->slow), 0);
        if (rc) ok = false;
    }
    return ok;
}

bool o2n_lab_io_stop(void)
{
    atomic_store(&stopping, true);
    bool ok = true;
    for (unsigned i = 0; i < 3; i++) {
        Reader *r = &readers[i];
        if (r->running) {
            Result rc = threadWaitForExit(&r->thread);
            if (rc) {
                o2n_lab_metric("reader_join", i, 0, rc);
                ok = false;
                continue;
            }
            threadClose(&r->thread);
        }
        if (r->opened) fsStorageClose(&r->storage);
        free(r->data);
        if (!atomic_load(&r->calls)) ok = false;
    }
    return o2n_lab_io_step(atomic_load(&second)) && ok;
}
