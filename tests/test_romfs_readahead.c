/* Link with common/{romfs,util}.c. Exercise the real read loop and IPC
   descriptors, replacing only Horizon services and diagnostics. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "o2n/ipc.h"
#include "o2n/log.h"
#include "o2n/util.h"

static uint8_t tls[256];
static uint64_t reply, ticks, last_size, last_off;
static unsigned sends;
static bool writable = true, revoke_on_read, short_once;
static void *armGetTls(void) { return tls; }
static uint64_t armGetSystemTick(void) { return ++ticks; }
/* No memory service is available, including when free memory is zero. */
#define svcGetInfo(...) (assert(0 && "static cache queried memory"), 1)

static uint32_t svcSendSyncRequest(uint32_t session)
{
    assert(session == 1);
    if (tls[16] == 2) return 0; /* close */
    uint64_t flags = o2n_rd32(tls + 16);
    uint64_t addr = o2n_rd32(tls + 12) | ((flags >> 28) << 32) |
                    (((flags >> 2) & 0x3fffff) << 36);
    bool storage = o2n_rd32(tls + 4) == 16;
    uint32_t object = o2n_rd32(tls + 36);
    last_off = o2n_rd64(tls + (storage ? 64 : 72));
    last_size = o2n_rd64(tls + (storage ? 72 : 80));
    assert(last_size == o2n_rd32(tls + 8));
    if (!writable) {
        /* A direct IPC fallback must see an untouched guest buffer. */
        for (uint64_t i = 0; i < last_size; i++) {
            assert(((uint8_t *)(uintptr_t)addr)[i] == 0xee);
        }
    }
    sends++;
    if (revoke_on_read) {
        writable = false;
        revoke_on_read = false;
    }
    reply = last_size - short_once;
    short_once = false;
    for (uint64_t i = 0; i < reply; i++) {
        /* Distinguish the second part and allow reads beyond either part. */
        ((uint8_t *)(uintptr_t)addr)[i] = (uint8_t)((last_off + i) / 4096 + (object == 6 ? 8 : 0));
    }
    return 0;
}

int o2n_ipc_parse(const void *msg, size_t cap, int mode, O2nIpcMsg *out)
{
    assert(msg == tls && cap == sizeof(tls) && mode == O2N_IPC_RESPONSE_CMIF);
    *out = (O2nIpcMsg){.cmif = true, .payload = (uint8_t *)&reply, .payload_size = 8};
    return 0;
}

bool o2n_gate_writable(uint64_t addr, uint64_t size) { return addr && size && writable; }
void o2n_log(int level, const char *fmt, ...) { (void)level; (void)fmt; }
void o2n_log_long(int level, const char *fmt, ...) { (void)level; (void)fmt; }

#include "o2n/cardq.h"
O2nCardQ g_o2n_cardq;
#define O2N_ROMFS_HOST_TEST
#include "../src/runtime/romfs_io.c"

#define K 1024u
static uint8_t buf[512 * K];
static O2nRomfsHandle file = {.session = 1, .object = 5};

static void read_at(uint64_t off, uint64_t size)
{
    memset(buf, 0xee, sizeof(buf));
    assert(!o2n_romfs_io_read(o2n_romfs_io_base(), off, (uintptr_t)buf, size));
    for (uint64_t i = 0; i < size; i++) {
        assert(buf[i] == (uint8_t)((off + i) / 4096));
    }
}

static void test_loose_parts(bool lazy)
{
    uint64_t sizes[] = {32 * K, 32 * K};
    O2nRomfsLazy objects[] = {{.lazy = 1, .object = 5}, {.lazy = 1, .object = 6}};
    O2nRomfsHandle parts[] = {file, {.session = 1, .object = 6}};
    O2nRomfsHandle split = {.parts = parts, .part_sizes = sizes, .nparts = 2};
    if (lazy) {
        parts[0].lazy = &objects[0];
        parts[1].lazy = &objects[1];
        o2n_romfs_io_set_lazy(objects, 1, 2, "");
    }
    o2n_romfs_io_set(NULL, &split, NULL, NULL);
    O2nAheadPeak request = {.size = 4 * K};
    for (unsigned i = 5; i < 7; i++) {
        assert(!own_read(&g_base, 0, i * 4 * K, (uintptr_t)buf, 4 * K, 64 * K, &request));
    }
    assert(last_off == 24 * K && last_size == 8 * K);

    o2n_romfs_io_set(NULL, &split, NULL, NULL);
    unsigned before = sends;
    for (unsigned i = 0; i < 16; i++) {
        assert(!own_read(&g_base, 0, i * 4 * K, (uintptr_t)buf, 4 * K, 64 * K, &request));
        for (unsigned j = 0; j < 4 * K; j++) {
            assert(buf[j] == i);
        }
        if (i % 8 == 1) {
            assert(last_off == 4 * K && last_size == 28 * K);
        }
    }
    assert(sends == before + 4 && g_ahead.prefetches == 2 && g_ahead.hits == 12);
    assert(!objects[0].refs && !objects[1].refs);
}

static void test_storage_base(void)
{
    O2nRomfsHandle parts[] = {
        {.session = 1, .object = 5, .storage = true, .base = 64 * K},
        {.session = 1, .object = 5, .storage = true, .base = 128 * K},
    };
    uint64_t got;
    assert(!o2n_romfs_file_read(&parts[0], 4 * K, (uintptr_t)buf, 4 * K, &got));
    assert(got == 4 * K && last_off == 68 * K && buf[0] == 17);
    o2n_romfs_io_init_image(&parts[0], 32 * K);
    assert(!o2n_romfs_io_read(&g_base, 4 * K, (uintptr_t)buf, 4 * K));
    assert(last_off == 68 * K && buf[0] == 17);

    uint64_t sizes[] = {32 * K, 32 * K};
    O2nRomfsHandle split = {.parts = parts, .part_sizes = sizes, .nparts = 2, .base = 28 * K};
    o2n_romfs_io_set(NULL, &split, NULL, NULL);
    assert(!o2n_romfs_io_read_file(0, 0, (uintptr_t)buf, 8 * K));
    assert(buf[0] == 23 && buf[4 * K] == 32 && last_off == 128 * K && last_size == 4 * K);
}

int main(void)
{
    O2nRomfsStreams overlap = {0};
    overlap.stream[0] = (O2nRomfsStream){.key = 7, .stamp = 1, .valid = 4096};
    overlap.stream[1] = (O2nRomfsStream){.key = 7, .stamp = 2, .start = 2048, .valid = 8192};
    O2nRomfsWindow hit = o2n_romfs_window(&overlap, 7, 3072, 16384, 4096, 4096);
    assert(hit.slot == 1 && hit.skip == 1024 && hit.cached == 4096 && !hit.fetch);
    assert(sizeof(g_ahead_bytes) == 1u << 20);
    o2n_romfs_io_init_image(&file, 4096 * K);
    read_at(0, 4 * K);
    assert(sends == 1 && last_size == 4 * K);
    read_at(20 * K, 4 * K);
    assert(sends == 2 && last_size == 256 * K && g_ahead.prefetches == 1);
    read_at(24 * K, 128 * K);
    assert(sends == 2 && g_ahead.hits == 1);
    read_at(152 * K, 128 * K);
    assert(sends == 3 && last_off == 276 * K && g_ahead.partial_hits == 1);
    assert(g_ahead.coalesced_bytes == 252 * K);
    read_at(280 * K, 256 * K);
    assert(sends == 4 && last_off == 280 * K && last_size == 256 * K);
    read_at(280 * K, 512 * K);
    assert(sends == 5 && last_size == 512 * K);
    /* The partial refill still covers this range after large direct reads. */
    read_at(280 * K, 4 * K);
    read_at(284 * K, 4 * K);
    assert(sends == 5 && g_ahead.hits == 3 && !g_ahead.lowmem_bypasses && !g_ahead.evictions);
    o2n_romfs_io_init_image(&file, 4096 * K);
    read_at(284 * K, 4 * K);
    read_at(305 * K, 4 * K);
    assert(last_size == 4 * K); /* gap too large */
    short_once = true;
    unsigned before = sends;
    read_at(309 * K, 4 * K);
    assert(sends == before + 2 && last_size == 4 * K);
    read_at(313 * K, 4 * K);
    assert(last_size == 256 * K);
    writable = false;
    before = sends;
    read_at(317 * K, 4 * K);
    assert(sends == before + 1 && last_size == 4 * K && !g_ahead.hits);
    writable = true;
    read_at(321 * K, 4 * K);
    assert(sends == before + 1 && g_ahead.hits == 1 && !g_ahead.lowmem_bypasses);

    /* Losing write permission during a refill must force direct IPC. */
    read_at(1024 * K, 4 * K);
    before = sends;
    revoke_on_read = true;
    read_at(1028 * K, 4 * K);
    assert(!writable && sends == before + 2 && last_size == 4 * K);
    writable = true;
    read_at(4080 * K, 4 * K);
    read_at(4084 * K, 4 * K);
    assert(last_size == 12 * K);
    read_at(4088 * K, 8 * K);
    assert(last_size == 12 * K);
    assert(o2n_romfs_io_read(o2n_romfs_io_base(), 4096 * K, (uintptr_t)buf, 1) == O2N_FS_RC_OUT_OF_RANGE);
    assert(!g_o2n_cardq.readers && g_o2n_cardq.reads[O2N_CARDQ_ROMFS]);

    o2n_romfs_io_init_image(&file, 4096 * K);
    for (unsigned i = 0; i < 4; i++) read_at(i * 512 * K, 4 * K);
    for (unsigned i = 0; i < 4; i++) read_at(i * 512 * K + 4 * K, 4 * K);
    assert(g_ahead.prefetches == 4);
    read_at(8 * K, 4 * K);
    read_at(2048 * K, 4 * K);
    assert(g_ahead.evictions == 1);
    read_at(12 * K, 4 * K);
    assert(g_ahead.hits == 2);
    assert(o2n_spin_trylock(&g_ahead_lock));
    read_at(16 * K, 4 * K);
    o2n_spin_unlock(&g_ahead_lock);
    assert(last_size == 4 * K && g_ahead.hits == 2);

    uint64_t sizes[] = {32 * K, 32 * K};
    O2nRomfsHandle parts[] = {file, file};
    O2nRomfsHandle split = {.parts = parts, .part_sizes = sizes, .nparts = 2};
    o2n_romfs_io_init_image(&split, 64 * K);
    read_at(16 * K, 4 * K);
    read_at(20 * K, 4 * K);
    assert(last_size == 12 * K);
    assert(!o2n_romfs_io_read(o2n_romfs_io_base(), 28 * K, (uintptr_t)buf, 8 * K));
    assert(buf[0] == 7 && buf[4096] == 0 && last_off == 0);

    test_storage_base();
    test_loose_parts(false);
    test_loose_parts(true);

    O2nRomfsLazy lazy = {.lazy = 1, .object = 5};
    file.lazy = &lazy;
    o2n_romfs_io_set_lazy(&lazy, 1, 2, "");
    o2n_romfs_io_set(NULL, &file, NULL, NULL);
    O2nAheadPeak request = {.size = 4 * K};
    for (unsigned n = 0; n < 2; n++) {
        assert(!own_read(o2n_romfs_io_base(), 0, n * 4 * K, (uintptr_t)buf, 4 * K, 24 * K, &request));
    }
    assert(last_size == 20 * K && !lazy.refs);
    o2n_romfs_io_lazy_close(0);
    assert(!lazy.object && g_ahead.evictions == 1);
    lazy.object = 5;
    assert(!own_read(o2n_romfs_io_base(), 0, 8 * K, (uintptr_t)buf, 4 * K, 24 * K, &request));
    assert(last_size == 4 * K);
    /* Closing while another stream owns the try-lock defers invalidation. */
    assert(!own_read(o2n_romfs_io_base(), 0, 12 * K, (uintptr_t)buf, 4 * K, 24 * K, &request));
    assert(o2n_spin_trylock(&g_ahead_lock));
    o2n_romfs_io_lazy_close(0);
    o2n_spin_unlock(&g_ahead_lock);
    lazy.object = 5;
    assert(!own_read(o2n_romfs_io_base(), 0, 16 * K, (uintptr_t)buf, 4 * K, 24 * K, &request));
    assert(last_size == 4 * K && g_ahead.evictions == 2);

    /* A base window can cover an overlay, but never serves its bytes. */
    o2n_romfs_io_init_image(&file, 1024 * K);
    O2nRovl range = {.offset = 12 * K, .length = 4 * K, .data = 64 * K};
    o2n_romfs_io_set_overlay(&range, 1, &file);
    read_at(0, 4 * K);
    read_at(4 * K, 4 * K);
    before = sends;
    assert(!o2n_romfs_io_read(o2n_romfs_io_base(), 8 * K, (uintptr_t)buf, 12 * K));
    assert(sends == before + 1 && buf[0] == 2 && buf[4 * K] == 16 && buf[8 * K] == 4);
    puts("RomFS read-ahead passed");
    O2nRomfsStreams streams = {0};
    O2nRomfsWindow w = o2n_romfs_window(&streams, 1, 0, 1024 * K, 4 * K, 4 * K);
    assert(!w.fetch);
    w = o2n_romfs_window(&streams, 1, 4 * K, 1020 * K, 4 * K, 4 * K);
    assert(w.fetch == 256 * K);
    streams.stream[w.slot].valid = w.fetch;
    w = o2n_romfs_window(&streams, 1, 256 * K, 768 * K, 4 * K, 4 * K);
    assert(w.cached == 4 * K);
    w = o2n_romfs_window(&streams, 1, 292 * K, 732 * K, 4 * K, 4 * K);
    assert(w.fetch == 64 * K);
    return 0;
}
