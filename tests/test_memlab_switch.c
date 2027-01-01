#include "../src/memlab/probe.c"
#include <assert.h>

static uint8_t memory[LAB_PROBE + 4 * LAB_MIB + O2N_GB_CHUNK];
static bool mapped[128];
static unsigned verified, wrote;
static uint64_t base;
static bool inject;

static uint32_t map_pages(uint64_t addr, uint64_t bytes)
{
    unsigned index = (addr - base) / O2N_GB_CHUNK;
    assert(addr >= base && index + bytes / O2N_GB_CHUNK <= 128);
    for (unsigned i = 0; i < bytes / O2N_GB_CHUNK; i++) {
        assert(!mapped[index + i]);
        mapped[index + i] = true;
    }
    return 0;
}

static uint32_t unmap_pages(uint64_t addr, uint64_t bytes)
{
    unsigned index = (addr - base) / O2N_GB_CHUNK;
    assert(addr >= base && index + bytes / O2N_GB_CHUNK <= 128);
    for (unsigned i = 0; i < bytes / O2N_GB_CHUNK; i++) {
        assert(mapped[index + i]);
        mapped[index + i] = false;
    }
    memset((void *)(uintptr_t)addr, 0, bytes);
    return 0;
}

static void log_event(const char *event, unsigned id, uint64_t bytes, uint32_t rc)
{
    (void)id;
    (void)bytes;
    if (!strcmp(event, "verify")) verified += !rc;
    if (!strcmp(event, "sd_write")) wrote += !rc;
    if (inject && !strcmp(event, "restore")) {
        *(uint8_t *)(uintptr_t)(base + id * O2N_GB_CHUNK) ^= 1;
        inject = false;
    }
}

int main(void)
{
    O2nLabOps ops = {map_pages, unmap_pages, log_event};
    base = ((uintptr_t)memory + O2N_GB_CHUNK - 1) & ~(O2N_GB_CHUNK - 1);
    FILE *disk = tmpfile();
    assert(disk);
    for (unsigned i = 0; i < 4; i++) {
        inject = i == 1;
        bool ok = o2n_lab_probe(base, disk, &ops, 12345 + i);
        assert(ok == (i != 1));
        for (unsigned j = 0; j < 128; j++) assert(!mapped[j]);
    }
    assert(wrote && verified >= 3 * PAGES);
    fclose(disk);
    assert(LAB_MODE_COUNT == 5);
    assert(o2n_lab_load(0, LAB_BURST, 1).left_mib == 32);
    assert(o2n_lab_load(0, LAB_PILEUP, 1).left_mib == 1040);
    assert(o2n_lab_load(0, LAB_FRAGMENT, 1).rotate == 8);
    for (unsigned i = 0; i < LAB_MODE_COUNT; i++) {
        assert(o2n_lab_seconds(i) <= 3600);
        for (unsigned s = 0; s < o2n_lab_seconds(i); s++) {
            O2nLabLoad load = o2n_lab_load(s, i, 12345);
            assert(!load.left_mib || load.left_mib >= 16);
        }
    }
    assert(o2n_lab_load(72, 0, 1).left_mib == 16);
    assert(!o2n_lab_load(119, 0, 1).left_mib);
    return 0;
}
