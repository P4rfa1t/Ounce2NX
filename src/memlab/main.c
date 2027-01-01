/* Shared controls and workload for the baseline and the O2N-loaded guest. */
#include <switch.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include "lab.h"
#include "o2n/zram.h"
#include "o2n/reclaim_sched.h"

#ifdef O2N_LAB_GUEST
#include "guest.h"
#include "guest_io.h"
#include "payload.h"
#include "guest_audio.h"
#include <stdatomic.h>
#define DIR_PATH "sdmc:/switch/ounce2nx/games/o2n-runtime-lab/logs"
#define POOL_LABEL "NVN pools"
#else
#define DIR_PATH "sdmc:/switch/O2N-MemoryLab"
#define POOL_LABEL "NVMap"
#endif
#define MAX_BLOCKS 512u
#define PAGE_SIZE_LAB 4096u
#define BLOCK_PAGES (LAB_BLOCK / PAGE_SIZE_LAB)
#define LOG_LIMIT (32u * LAB_MIB)
#define LOG_RESERVE (96u * LAB_MIB)
#define SEED 12345u

#ifdef O2N_LAB_GUEST
/* Logical guest heap includes the 64 MiB worker and the display pool.
 * The host launcher's own heap is unchanged. */
size_t __nx_heap_size = 512 * LAB_MIB;
#else
size_t __nx_heap_size = 48 * LAB_MIB;
#endif
u32 __nx_applet_type = AppletType_Application;
u32 __nx_fs_num_sessions = 2;

static struct {
    bool live, registered;
#ifdef O2N_LAB_GUEST
    NvnPool map;
    unsigned density, dirty;
#else
    NvMap map;
#endif
    uint32_t token;
} blocks[MAX_BLOCKS];
static const char *modes[] = {"Full cycle / 2 min", "Endurance / 1 h",
                              "Repeated bursts / 10 min", "Accumulation / 10 min", "Fragment + " POOL_LABEL " / 10 min",
#ifdef O2N_LAB_GUEST
    "Dense / incompressible data / 5 min", "RomFS contention / 5 min", "Hot pages + writes / 5 min",
    "NVN rendering + pools / 10 min", "Zone A / B streaming / 10 min", "Audio DSP / 5 min",
    "Reserve + recovery / 5 min", "Game mix / 15 min", "All systems / 2 h (4 x 30 min)",
#endif
};
_Static_assert(sizeof(modes) / sizeof(*modes) == LAB_MODE_COUNT, "mode table");
static uint64_t base, total, used, lowest, start, last_op, max_op, last_frame, max_gap;
static unsigned mode, active, gpu_count, serial, cursor, failures, refusals, probes, part, cycles;
static unsigned stage, tick, tier, recovered, last_trial = UINT32_MAX;
static bool nv_ready, failed, log_error, aborted;
static FILE *log_file;
#ifndef O2N_LAB_GUEST
static FILE *disk;
static char scratch[160];
#else
static Handle limits;
static unsigned density, hot_checks, dirty_writes, pressure_misses, workload;
static struct {
    unsigned leg, draws, checks, revisits, workers, ipc, edges, samples;
    uint64_t low, gap, begin, audio, reads[3];
} soak;
static bool warnings;
static Thread background;
static atomic_bool stop_worker, corrupt;
static atomic_uint passes;
static atomic_ulong worst_access_us;
static unsigned char *worker_heap;
static u64 guest_total, guest_used;
static unsigned char *ipc_data;
static char ipc_path[160];
#define IPC_BYTES 0x374000u
#endif
static char path[128];
static const char *phase = "Boot";
static PadState pad;

static uint64_t us(void)
{
    return armTicksToNs(armGetSystemTick() - start) / 1000;
}

#ifdef O2N_LAB_GUEST
/* This thread owns a disjoint lazy heap allocation. No log locks or concurrent
 * unmaps. Check again after sleeping so a cold page can leave resident RAM. */
#define WORKER_BYTES (64 * LAB_MIB)
static void worker(void *unused)
{
    (void)unused;
    unsigned seq = 0;
    while (!atomic_load(&stop_worker)) {
        unsigned index = (seq * 73u) % (WORKER_BYTES / O2N_GB_CHUNK);
        volatile uint32_t *page = (volatile uint32_t *)(worker_heap + index * O2N_GB_CHUNK);
        uint64_t begin = us();
        if (page[0] != (SEED ^ index) || page[16383] != ~(SEED ^ index)) {
            atomic_store(&corrupt, true);
            break;
        }
        page[32] = ++seq;
        unsigned long elapsed = us() - begin;
        if (elapsed > atomic_load(&worst_access_us)) atomic_store(&worst_access_us, elapsed);
        atomic_store(&passes, seq);
        svcSleepThread(4000000);
    }
}

static bool start_worker(void)
{
    ipc_data = aligned_alloc(O2N_GB_CHUNK, 4 * LAB_MIB);
    if (!ipc_data) return false;
    snprintf(ipc_path, sizeof(ipc_path), "%s/ipc.tmp", path);
    worker_heap = aligned_alloc(O2N_GB_CHUNK, WORKER_BYTES);
    if (!worker_heap) return false;
    for (unsigned i = 0; i < WORKER_BYTES / O2N_GB_CHUNK; i++) {
        uint32_t *page = (uint32_t *)(worker_heap + i * O2N_GB_CHUNK);
        page[0] = SEED ^ i;
        page[16383] = ~(SEED ^ i);
    }
    if (threadCreate(&background, worker, NULL, NULL, 0x10000, 0x2c, 1)) return false;
    if (!threadStart(&background)) return true;
    threadClose(&background);
    return false;
}
#endif

static uint64_t available(void)
{
#ifdef O2N_LAB_GUEST
    /* The runtime virtualizes GetInfo(6/7). Use the application resource
     * limit for pressure control and log the guest view separately. */
    s64 t, u;
    if (!limits || svcGetResourceLimitLimitValue(&t, limits, LimitableResource_Memory) ||
        svcGetResourceLimitCurrentValue(&u, limits, LimitableResource_Memory) ||
        t <= 0 || u < 0 || u > t) {
#else
    u64 t, u;
    if (svcGetInfo(&t, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0) ||
        svcGetInfo(&u, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0) || !t || u > t) {
#endif
        failed = true;
        return 0;
    }
    total = t;
    used = u;
    if (total - used < lowest) lowest = total - used;
#ifdef O2N_LAB_GUEST
    if (soak.leg && total - used < soak.low) soak.low = total - used;
#endif
    return t - u;
}

static bool room_on_sd(void)
{
    struct statvfs st;
    return !statvfs("sdmc:/", &st) && (uint64_t)st.f_bavail * st.f_frsize >= LOG_RESERVE;
}

static bool open_log(void)
{
    char name[180];
    snprintf(name, sizeof(name), "%s/trace-%03u.csv", path, part++);
    if (!room_on_sd() || !(log_file = fopen(name, "wb"))) return false;
    return fprintf(log_file, "elapsed_us,mode,phase,event,id,bytes,rc,total_bytes,used_bytes,free_bytes,"
                   "live_blocks,gpu_blocks,tier,op_us,max_gap_us,errors,refused,checks"
#ifdef O2N_LAB_GUEST
                   ",guest_total,guest_used,frames,worker_checks,worker_peak_us"
#endif
                   "\n") > 0;
}

static void record(const char *event, unsigned id, uint64_t bytes, uint32_t rc)
{
    if (!log_file || log_error) return;
    uint64_t left = available();
    int n = fprintf(log_file, "%" PRIu64 ",%u,%s,%s,%u,%" PRIu64 ",0x%08x,%" PRIu64 ",%" PRIu64
                    ",%" PRIu64 ",%u,%u,%u,%" PRIu64 ",%" PRIu64 ",%u,%u,%u",
                    us(), mode, phase, event, id, bytes, rc, total, used, left, active, gpu_count,
                    tier, last_op, max_gap, failures, refusals, probes);
#ifdef O2N_LAB_GUEST
    if (fprintf(log_file, ",%lu,%lu,%u,%u,%lu", (unsigned long)guest_total, (unsigned long)guest_used,
                o2n_lab_frames(), atomic_load(&passes), atomic_load(&worst_access_us)) < 0) log_error = true;
#endif
    if (fputc('\n', log_file) == EOF) log_error = true;
    last_op = 0;
    if (n < 0) log_error = true;
}

#ifdef O2N_LAB_GUEST
void o2n_lab_metric(const char *event, unsigned id, uint64_t bytes, uint32_t rc)
{
    if (rc) warnings = true;
    record(event, id, bytes, rc);
}

/* Exercise normal libnx FSP IPC with both observed buffer alignments.
 * Keep independent file handles so a read cannot reuse stdio's write buffer. */
static void ipc_trial(unsigned cycle)
{
    unsigned offset = (cycle & 1) ? 0xf000 : 0x3000;
    unsigned char *buf = ipc_data + offset;
    unsigned char value = (unsigned char)(cycle * 17u + 43);
    memset(buf, value, IPC_BYTES);
    uint64_t before = us();
    FILE *file = fopen(ipc_path, "wb");
    bool ok = file && !setvbuf(file, NULL, _IONBF, 0) &&
              fwrite(buf, 1, IPC_BYTES, file) == IPC_BYTES && !fsync(fileno(file));
    if (file && fclose(file)) ok = false;
    last_op = us() - before;
    record("ipc_write", offset, IPC_BYTES, !ok);
    if (ok) {
        memset(buf, 0, IPC_BYTES);
        before = us();
        file = fopen(ipc_path, "rb");
        ok = file && !setvbuf(file, NULL, _IONBF, 0) && fread(buf, 1, IPC_BYTES, file) == IPC_BYTES;
        if (file && fclose(file)) ok = false;
        last_op = us() - before;
        record("ipc_read", offset, IPC_BYTES, !ok);
        for (unsigned j = 0; ok && j < IPC_BYTES; j++) ok = buf[j] == value;
        record("ipc_verify", offset, IPC_BYTES, !ok);
    }
    if (!ok) {
        failures++;
        failed = true;
    }
}
#endif

static void checkpoint(void)
{
    if (!log_file || log_error) return;
    if (fflush(log_file) || fsync(fileno(log_file))) {
        log_error = true;
        return;
    }
    long pos = ftell(log_file);
    if (pos < 0) log_error = true;
    else if ((uint64_t)pos >= LOG_LIMIT) {
        int rc = fclose(log_file);
        log_file = NULL;
        if (rc || !open_log()) log_error = true;
    }
}

#ifdef O2N_LAB_GUEST
/* A leg is an observation window, not a reset. Track progress separately
 * for each lane so an idle subsystem cannot hide behind a busy one. */
static void soak_report(uint64_t now, unsigned draws, bool partial)
{
    if (!soak.leg) return;
    unsigned inactive = 0;
    uint64_t bytes = o2n_lab_audio_bytes() - soak.audio;
    if (!bytes) inactive |= 1u;
    record("leg_audio", soak.leg, bytes, 0);
    for (unsigned i = 0; i < 3; i++) {
        bytes = o2n_lab_io_bytes(i) - soak.reads[i];
        if (!bytes) inactive |= 2u << i;
        record("leg_read", i, bytes, 0);
    }
    if (draws == soak.draws) inactive |= 16u;
    if (atomic_load(&passes) == soak.workers) inactive |= 32u;
    if (hot_checks == soak.revisits) inactive |= 64u;
    if (probes == soak.checks) inactive |= 128u;
    if (!soak.ipc) inactive |= 256u;
    if (soak.samples < 90) inactive |= 512u;
    if (workload == LAB_EDGE && pressure_misses == soak.edges) inactive |= 1024u;
    record("leg_gpu", draws - soak.draws, now - soak.begin, 0);
    record("leg_gap_us", soak.samples, soak.gap, 0);
    o2n_lab_metric(partial ? "leg_partial" : "leg_end", soak.leg, soak.low, partial ? 0 : inactive);
}

static void soak_begin(unsigned leg, uint64_t now, unsigned draws)
{
    if (leg > soak.leg + 1) o2n_lab_metric("legs_missed", leg - soak.leg - 1, 0, 1);
    soak.leg = leg;
    soak.begin = now;
    soak.low = available();
    soak.samples = soak.ipc = 0;
    soak.gap = 0;
    soak.draws = draws;
    soak.checks = probes;
    soak.workers = atomic_load(&passes);
    soak.revisits = hot_checks;
    soak.edges = pressure_misses;
    soak.audio = o2n_lab_audio_bytes();
    for (unsigned i = 0; i < 3; i++) soak.reads[i] = o2n_lab_io_bytes(i);
    record("leg_begin", leg, workload, 0);
    checkpoint();
}
#endif

static void timed(uint64_t before)
{
    last_op = us() - before;
    if (last_op > max_op) max_op = last_op;
}

/* Find a vacant, aligned slice of the alias region. Check again before each map. */
static bool vacant(uint64_t addr, uint64_t size)
{
    MemoryInfo info;
    u32 page;
    return !svcQueryMemory(&info, &page, addr) && info.type == MemType_Unmapped &&
           info.addr <= addr && info.size >= size && addr - info.addr <= info.size - size;
}

static bool locate(void)
{
    u64 alias, size;
    if (svcGetInfo(&alias, InfoType_AliasRegionAddress, CUR_PROCESS_HANDLE, 0) ||
        svcGetInfo(&size, InfoType_AliasRegionSize, CUR_PROCESS_HANDLE, 0)) return false;
    uint64_t span = MAX_BLOCKS * LAB_BLOCK;
#ifndef O2N_LAB_GUEST
    span += LAB_PROBE + O2N_ZRAM_CAP;
#endif
    if (size < span) return false;
    for (uint64_t a = (alias + LAB_BLOCK - 1) & ~(LAB_BLOCK - 1); a - alias <= size - span; a += LAB_BLOCK) {
        if (vacant(a, span)) {
            base = a;
            return true;
        }
    }
    return false;
}

static uint32_t map_range(uint64_t a, uint64_t n)
{
    if (!o2n_gb_phys_fits(available(), n) || !vacant(a, n)) return O2N_COMMIT_RC_LIMIT;
    return svcMapPhysicalMemory((void *)(uintptr_t)a, n);
}

static uint32_t unmap_range(uint64_t a, uint64_t n)
{
    return svcUnmapPhysicalMemory((void *)(uintptr_t)a, n);
}

static bool acquire(unsigned i, bool gpu)
{
    uint64_t addr = base + i * LAB_BLOCK;
    uint64_t before = us();
    Result rc = map_range(addr, LAB_BLOCK);
    timed(before);
    if (rc) {
        refusals++;
        record("map_refused", i, LAB_BLOCK, rc);
        return false;
    }
    active++;
    blocks[i].live = true;
    blocks[i].token = (++serial * 2654435761u) ^ SEED;
    record("map", i, LAB_BLOCK, 0);
#ifdef O2N_LAB_GUEST
    /* Make a fraction of blocks hard to compress. The other blocks keep
     * sparse markers, so the same run encounters both classes of data. */
    blocks[i].density = workload >= LAB_RAW ? density : (i % 5 == 0 ? 100 : 0);
    blocks[i].dirty = 0;
#endif
    before = us();
    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)addr;
    for (unsigned j = 0; j < BLOCK_PAGES; j++) {
        unsigned offset = j * (PAGE_SIZE_LAB / 4);
#ifdef O2N_LAB_GUEST
        o2n_lab_fill(p + offset, blocks[i].token ^ j, blocks[i].density);
#endif
        p[offset] = blocks[i].token ^ j;
        p[offset + PAGE_SIZE_LAB / 4 - 1] = ~(blocks[i].token ^ j);
    }
    timed(before);
    record("touch", i, LAB_BLOCK, 0);
    if (gpu && nv_ready && gpu_count < 24) {
        before = us();
#ifdef O2N_LAB_GUEST
        rc = !o2n_lab_pool_open(&blocks[i].map, (void *)(uintptr_t)addr, LAB_BLOCK);
#else
        rc = nvMapCreate(&blocks[i].map, (void *)(uintptr_t)addr, LAB_BLOCK, O2N_GB_CHUNK, NvKind_Pitch, true);
#endif
        timed(before);
        blocks[i].registered = R_SUCCEEDED(rc);
        if (!rc) gpu_count++;
        else refusals++;
        record(POOL_LABEL, i, LAB_BLOCK, rc);
    }
    return true;
}

static void release(unsigned i)
{
    uint64_t addr = base + i * LAB_BLOCK;
    if (blocks[i].registered) {
        uint64_t before = us();
#ifdef O2N_LAB_GUEST
        o2n_lab_pool_close(&blocks[i].map);
#else
        nvMapClose(&blocks[i].map);
#endif
        timed(before);
        blocks[i].registered = false;
        gpu_count--;
        record("gpu_close", i, LAB_BLOCK, 0);
    }
#ifdef O2N_LAB_GUEST
    uint64_t verify_start = us();
#endif
    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)addr;
    for (unsigned j = 0; j < BLOCK_PAGES; j++) {
        unsigned offset = j * (PAGE_SIZE_LAB / 4);
#ifdef O2N_LAB_GUEST
        if (!o2n_lab_verify(p + offset, blocks[i].token ^ j, blocks[i].density,
                            j == 0 ? blocks[i].dirty : 0)) {
            failures++;
            failed = true;
            record("payload_mismatch", i, j * PAGE_SIZE_LAB, 1);
            break;
        }
#endif
        if (p[offset] != (blocks[i].token ^ j) || p[offset + PAGE_SIZE_LAB / 4 - 1] != ~(blocks[i].token ^ j)) {
            failures++;
            failed = true;
            record("page_mismatch", i, j * PAGE_SIZE_LAB, 1);
            break;
        }
    }
#ifdef O2N_LAB_GUEST
    probes++;
    timed(verify_start);
    record("verify_block", i, LAB_BLOCK, failed);
#endif
    uint64_t before = us();
    Result rc = unmap_range(addr, LAB_BLOCK);
    timed(before);
    if (!rc) {
        blocks[i].live = false;
        active--;
    } else {
        failures++;
        failed = true;
    }
    record("unmap", i, LAB_BLOCK, rc);
}

static unsigned find_slot(bool live)
{
    for (unsigned j = 0; j < MAX_BLOCKS; j++) {
        cursor = (cursor + 73) % MAX_BLOCKS;
        if (blocks[cursor].live == live) return cursor;
    }
    return MAX_BLOCKS;
}

#ifdef O2N_LAB_GUEST
/* Main thread owns the mappings. Never touch a block during unmap or GPU use. */
static void revisit(unsigned sec)
{
    static unsigned next;
    unsigned zone = (sec / 15) & 1;
    unsigned span = workload == LAB_HOT ? 16u << ((sec / 10) % 5) : 256;
    uint64_t begin = us();
    for (unsigned n = 0; n < 64; n++) {
        unsigned i = zone * 256 + (next++ * 73 % span);
        if (!blocks[i].live || blocks[i].registered) continue;
        unsigned j = ((next * 97u) % 128) * 16;
        volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)(base + i * LAB_BLOCK);
        unsigned off = j * 1024;
        if (p[off] != (blocks[i].token ^ j) || p[off + 1023] != ~(blocks[i].token ^ j) ||
            p[2] != blocks[i].dirty) {
            failures++;
            failed = true;
            record("hot_mismatch", i, j * PAGE_SIZE_LAB, 1);
            break;
        }
        hot_checks++;
        p[2] = blocks[i].dirty = ++dirty_writes;
        p[off] = blocks[i].token ^ j;
        if (us() - begin >= 4000) break;
    }
}
#endif

/* Exercise reserve denial without making an unsafe kernel allocation. */
static void retry_trial(unsigned second)
{
    if (last_trial == second || !active || active == MAX_BLOCKS || failed || log_error) return;
    uint64_t left = available();
    if (o2n_gb_phys_fits(left, LAB_BLOCK)) return;
    last_trial = second;
    unsigned request = find_slot(false);
    record("reserve_denied", request, LAB_BLOCK, O2N_COMMIT_RC_LIMIT);
    checkpoint();
    uint64_t before = us();
    release(find_slot(true));
    if (failed || log_error) return;
    bool ok = acquire(request, false);
    timed(before);
    if (ok) recovered++;
    record(ok ? "retry_ok" : "retry_failed", request, LAB_BLOCK, ok ? 0 : O2N_COMMIT_RC_LIMIT);
}

static void load_step(O2nLabLoad load, bool new_second)
{
    uint64_t target = load.left_mib * LAB_MIB;
    if (new_second) {
        for (unsigned i = 0; i < load.rotate && active && !failed; i++) release(find_slot(true));
    }
    unsigned batch = 24;
#ifdef O2N_LAB_GUEST
    if (workload >= LAB_RAW) batch = 3;
#endif
    for (unsigned j = 0; j < batch && !failed && !log_error; j++) {
        uint64_t left = available();
        if (!target || left < target) {
            if (!active) break;
            release(find_slot(true));
        } else if (left >= target + LAB_BLOCK && active < MAX_BLOCKS) {
            if (!acquire(find_slot(false), load.gpu)) {
                if (!active) failed = true;
                else release(find_slot(true));
                break;
            }
        } else break;
    }
}

static void display(unsigned sec, bool done)
{
    printf("\x1b[2J\x1b[HOunce2NX  /  Memory Lab  " LAB_VERSION "\n\n");
    printf("%s\n%s    %u / %u s\n\n", modes[mode], phase, sec, o2n_lab_seconds(mode));
    printf("Free   %5lu MiB       Low   %5lu MiB\n", (unsigned long)((total - used) >> 20), (unsigned long)(lowest >> 20));
    printf("Used   %5lu MiB       Total %5lu MiB\n", (unsigned long)(used >> 20), (unsigned long)(total >> 20));
    printf("Blocks %5u           " POOL_LABEL " %5u\n", active, gpu_count);
    printf("Refused %4u           Errors %4u\n", refusals, failures);
#ifdef O2N_LAB_GUEST
    printf("Block checks %u    Worker %u    Retry OK %u    Frames %u\n", probes,
           atomic_load(&passes), recovered, o2n_lab_frames());
#else
    printf("ZRAM + SD checks  %u      Tier %u     Retry OK %u\n", probes, tier, recovered);
#endif
    printf("Max op %lu us   Loop gap %lu ms\n\n", (unsigned long)max_op, (unsigned long)(max_gap / 1000));
    printf("%s\n\n", path);
#ifdef O2N_LAB_GUEST
    printf("Payload %u%%   Revisited %u   Writes %u\n", density, hot_checks, dirty_writes);
    if (mode == LAB_SOAK && soak.leg) {
        const char *label = modes[workload], *end = strrchr(label, '/');
        printf("Round %u/%u  Leg %u/%u  %.*s\n", (soak.leg - 1) / LAB_ROUND_LEGS + 1,
               LAB_ROUNDS, (soak.leg - 1) % LAB_ROUND_LEGS + 1, LAB_ROUND_LEGS,
               end ? (int)(end - label) : (int)strlen(label), label);
    }
    if (warnings) printf("Coverage warning - check trace events\n");
#endif
    bool caution = refusals || !nv_ready;
#ifdef O2N_LAB_GUEST
    caution |= warnings;
#endif
    if (done) printf("%s\n\n[+] Exit\n", log_error ? "SD log failed or too little space" :
                     failed ? "FAILED - inspect trace" : aborted ? "Stopped" :
                     caution ? "Finished with warnings" : "Completed");
    else printf("[B] Stop and save     [+] Stop and exit\n");
    consoleUpdate(NULL);
}

static bool begin_files(void)
{
    mkdir("sdmc:/switch", 0777);
    mkdir(DIR_PATH, 0777);
    snprintf(path, sizeof(path), DIR_PATH "/run-%016lx", (unsigned long)start);
    if (mkdir(path, 0777) || !open_log()) return false;
#ifdef O2N_LAB_GUEST
    return true;
#else
    snprintf(scratch, sizeof(scratch), "%s/probe.tmp", path);
    disk = fopen(scratch, "w+b");
    return disk != NULL;
#endif
}

int main(void)
{
#ifdef O2N_LAB_GUEST
    extern u32 __nx_applet_exit_mode;
    __nx_applet_exit_mode = 2; /* Return through svcExitProcess and the supervisor report. */
    static const char marker[] = "O2N-LAB guest main entered " LAB_VERSION;
    svcOutputDebugString(marker, sizeof(marker) - 1);
    u64 h = 0;
    if (!svcGetInfo(&h, InfoType_ResourceLimit, INVALID_HANDLE, 0)) limits = (Handle)h;
#endif
    consoleInit(NULL);
#ifdef O2N_LAB_GUEST
    if (!o2n_lab_video_ready()) {
        static const char msg[] = "O2N-LAB NVN setup failed";
        svcOutputDebugString(msg, sizeof(msg) - 1);
        return 1;
    }
#endif
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    bool run = false, exit_now = false;
    while (appletMainLoop()) {
        padUpdate(&pad);
        u64 down = padGetButtonsDown(&pad);
        if (down & HidNpadButton_Plus) break;
        if (down & HidNpadButton_AnyUp) mode = (mode + LAB_MODE_COUNT - 1) % LAB_MODE_COUNT;
        if (down & HidNpadButton_AnyDown) mode = (mode + 1) % LAB_MODE_COUNT;
        if (down & HidNpadButton_A) {
            run = true;
            break;
        }
        printf("\x1b[2J\x1b[HOunce2NX  /  Memory Lab  " LAB_VERSION "\n\n");
        for (unsigned i = 0; i < LAB_MODE_COUNT; i++) printf(" %s  %s\n", i == mode ? ">" : " ", modes[i]);
#ifdef O2N_LAB_GUEST
        printf("\nRunning inside o2n-game  /  NVN + lazy heap + physical maps\n");
        printf("16 MiB allocation reserve. SD logging required.\n");
#else
        printf("\nPhysical RAM + NVMap + ZRAM + SD readback\n16 MiB allocation reserve. SD logging required.\n");
#endif
        printf("\n[Up/Down] Select     [A] Start     [+] Exit\n");
        consoleUpdate(NULL);
#ifdef O2N_LAB_GUEST
        if (!o2n_lab_video_ready()) break;
        svcSleepThread(32000000);
#endif
    }
    if (!run) {
        consoleExit(NULL);
        return 0;
    }
    start = armGetSystemTick();
    lowest = UINT64_MAX;
    log_error = !begin_files();
    if (!log_error) {
        record("start_" LAB_VERSION, SEED, LAB_BLOCK, 0);
        if (!locate() || available() < 256 * LAB_MIB) {
            failed = true;
            record("alias_or_budget_error", 0, 0, 1);
        }
        checkpoint();
    }
#ifdef O2N_LAB_GUEST
    nv_ready = o2n_lab_video_ready();
    bool started = !log_error && !failed && start_worker();
    if (!started) failed = true;
    record("worker_start", 0, WORKER_BYTES, !started);
#else
    bool nv = !log_error && !failed && R_SUCCEEDED(nvInitialize());
    nv_ready = nv && R_SUCCEEDED(nvMapInit());
    record("nv_ready", 0, 0, !nv_ready);
    const O2nLabOps ops = {map_range, unmap_range, record};
    unsigned last_probe = UINT32_MAX;
#endif
#ifdef O2N_LAB_GUEST
    unsigned ipc_cycle = UINT32_MAX;
    bool mixed = mode == LAB_GAME || mode == LAB_SOAK;
    bool io = started && (mode == LAB_IO || mixed || mode == LAB_MAPS);
    bool audio = started && (mode == LAB_SOUND || mixed);
    bool gpu = started && (mode == LAB_RENDER || mixed || mode == LAB_IO);
    bool hot = mode == LAB_HOT || mode == LAB_MAPS || mixed;
    if (io && !o2n_lab_io_start()) failed = true;
    if (!failed && audio && !o2n_lab_audio_start()) failed = true;
    if (!failed && gpu && !o2n_lab_gpu_start()) failed = true;
    record("workload_start", mode, us(), failed);
    checkpoint();
    uint64_t next_gpu = 0, previous_gpu = 0;
    unsigned gpu_steps = 0;
#endif
    unsigned last_sec = UINT32_MAX, last_space_check = UINT32_MAX;
    uint64_t next_tick = 0, previous = available();
    bool awake = !log_error && !failed && R_SUCCEEDED(appletSetAutoSleepDisabled(true));
    record("sleep_guard", 0, 0, !awake);
#ifdef O2N_LAB_GUEST
    if (!awake && mode == LAB_SOAK) warnings = true;
#endif
    while (!failed && !log_error) {
        if (!appletMainLoop()) {
            aborted = exit_now = true;
            break;
        }
        padUpdate(&pad);
        u64 down = padGetButtonsDown(&pad);
        if (down & (HidNpadButton_B | HidNpadButton_Plus)) {
            aborted = true;
            exit_now = !!(down & HidNpadButton_Plus);
            break;
        }
        uint64_t now = us();
        if (last_frame && now - last_frame > max_gap) max_gap = now - last_frame;
#ifdef O2N_LAB_GUEST
        if (soak.leg && now - last_frame > soak.gap) soak.gap = now - last_frame;
#endif
        last_frame = now;
        unsigned sec = now / 1000000;
        if (sec >= o2n_lab_seconds(mode)) break;
#ifdef O2N_LAB_GUEST
        unsigned leg = sec / LAB_LEG_SECONDS + 1;
        bool transition = mode == LAB_SOAK && leg != soak.leg;
        if (transition) soak_report(now, gpu_steps, false);
        workload = o2n_lab_workload(mode, sec);
        unsigned local = mode == LAB_SOAK ? sec % LAB_LEG_SECONDS : sec;
        O2nLabLoad load = o2n_lab_load(local, workload, SEED);
        if (transition) {
            phase = load.name;
            soak_begin(leg, now, gpu_steps);
        }
#else
        bool transition = false;
        O2nLabLoad load = o2n_lab_load(sec, mode, SEED);
#endif
        if (transition || phase != load.name) {
            phase = load.name;
            record("stage", ++stage, load.left_mib * LAB_MIB, 0);
            checkpoint();
        }
        if (sec / 10 != last_space_check) {
            last_space_check = sec / 10;
            if (!room_on_sd()) log_error = true;
        }
        if (log_error) break;
#ifdef O2N_LAB_GUEST
        if (sec != last_sec) {
            density = o2n_lab_density(local, workload);
            if (mode == LAB_SOAK) soak.samples++;
            record("payload_percent", density, 0, 0);
            if (io && !o2n_lab_io_step(sec)) failed = true;
            if (audio && !o2n_lab_audio_step(sec)) failed = true;
            if (hot) record("revisits", hot_checks, dirty_writes, 0);
        }
        if (failed) break;
        if (gpu && (now >= next_gpu || sec != last_sec)) {
            uint64_t before = us();
            bool ok = o2n_lab_gpu_step(sec, sec != last_sec, available());
            timed(before);
            record("gpu_step", ++gpu_steps, previous_gpu ? before - previous_gpu : 0, !ok);
            previous_gpu = before;
            next_gpu = before + 33333;
            if (!ok) {
                failed = true;
                break;
            }
        }
#endif
        load_step(load, sec != last_sec);
#ifdef O2N_LAB_GUEST
        if (hot && !failed && load.left_mib) revisit(local);
        if (sec != last_sec && load.left_mib == 16 && available() < 24 * LAB_MIB) pressure_misses++;
#endif
        if (load.left_mib == 16) retry_trial(sec);
#ifdef O2N_LAB_GUEST
        if (!failed && !log_error && ipc_cycle != sec / 60 && available() >= 40 * LAB_MIB) {
            ipc_cycle = sec / 60;
            ipc_trial(ipc_cycle);
            if (mode == LAB_SOAK && !failed) soak.ipc++;
        }
        if (atomic_load(&corrupt) || !o2n_lab_video_ready()) {
            failed = true;
            failures++;
            record(atomic_load(&corrupt) ? "worker_corrupt" : "present_error", 0, 0, 1);
        }
#else
        if (!failed && !log_error && last_probe != sec / 30 && available() >= 24 * LAB_MIB) {
            last_probe = sec / 30;
            record("probe_begin", probes, LAB_PROBE, 0);
            checkpoint();
            uint64_t before = us();
            if (!log_error && !o2n_lab_probe(base + MAX_BLOCKS * LAB_BLOCK, disk, &ops, SEED + probes)) {
                failed = true;
                failures++;
            } else if (!log_error) probes++;
            timed(before);
            record("probe_time", probes, LAB_PROBE, failed);
        }
#endif
        if (now >= next_tick || sec != last_sec) {
#ifdef O2N_LAB_GUEST
            svcGetInfo(&guest_total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
            svcGetInfo(&guest_used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
            if (sec != last_sec) {
                char msg[180];
                int n = snprintf(msg, sizeof(msg), "O2N-LAB mode=%u sec=%u phase=%s free_kib=%lu blocks=%u pools=%u worker=%u errors=%u",
                                 mode, sec, phase, (unsigned long)(available() >> 10), active, gpu_count, atomic_load(&passes), failures);
                if (n > 0 && n < (int)sizeof(msg)) svcOutputDebugString(msg, n);
            }
#endif
            uint64_t left = available();
            bool fall = o2n_reclaim_predict(left, previous > left ? previous - left : 0, 250);
            tier = o2n_reclaim_sched_tier(left, fall, false, false);
            previous = left;
            record("sample", ++tick, load.left_mib * LAB_MIB, 0);
            if (sec != last_sec) checkpoint();
            display(sec, false);
            next_tick = now + 250000;
        } else svcSleepThread(1000000);
        last_sec = sec;
    }
#ifdef O2N_LAB_GUEST
    if (mode == LAB_SOAK) {
        bool partial = failed || aborted || log_error;
        soak_report(us(), gpu_steps, partial);
        if (!partial && soak.leg < LAB_ROUNDS * LAB_ROUND_LEGS)
            o2n_lab_metric("legs_missed", LAB_ROUNDS * LAB_ROUND_LEGS - soak.leg, 0, 1);
    }
#endif
    phase = "Cleanup";
    if (awake) appletSetAutoSleepDisabled(false);
    record("cleanup", 0, 0, 0);
    checkpoint();
#ifdef O2N_LAB_GUEST
    if (io && !o2n_lab_io_stop() && !aborted) failed = true;
    if (audio) o2n_lab_audio_stop();
    if (gpu) o2n_lab_gpu_stop();
    if (!aborted && ((gpu && !gpu_steps) || (hot && !hot_checks))) failed = true;
    if ((mode == LAB_EDGE || mode == LAB_SOAK) && !aborted && !pressure_misses) o2n_lab_metric("edge_not_seen", 0, lowest, 1);
    uint64_t refresh = us();
#endif
    for (unsigned i = 0; i < MAX_BLOCKS; i++) if (blocks[i].live) {
        release(i);
#ifdef O2N_LAB_GUEST
        if (!exit_now && us() - refresh >= 60000) {
            refresh = us();
            display(refresh / 1000000, false);
        }
#endif
    }
#ifdef O2N_LAB_GUEST
    if (ipc_cycle != UINT32_MAX && remove(ipc_path)) log_error = true;
    free(ipc_data);
    if (started) {
        atomic_store(&stop_worker, true);
        Result rc = threadWaitForExit(&background);
        if (!rc) {
            threadClose(&background);
            free(worker_heap);
        }
        if (rc || atomic_load(&corrupt) || !atomic_load(&passes)) failed = true;
        record("worker_stop", atomic_load(&passes), WORKER_BYTES, rc);
    }
#else
    if (nv_ready) nvMapExit();
    if (nv) nvExit();
    if (disk) {
        if (fclose(disk) || remove(scratch)) log_error = true;
    }
#endif
    if (!aborted && (!probes || !serial || active)) failed = true;
    cycles = us() / 1000000;
    phase = "Finished";
    record("retry_total", recovered, 0, 0);
#ifdef O2N_LAB_GUEST
    if (warnings) record("coverage_warning", 0, 0, 1);
#endif
    record(failed ? "failed" : aborted ? "aborted" : "finished", cycles, lowest, failed);
    checkpoint();
    if (log_file && fclose(log_file)) log_error = true;
#ifdef O2N_LAB_GUEST
    if (limits) svcCloseHandle(limits);
    const char *result = failed || log_error ? "O2N-LAB failed" : aborted ? "O2N-LAB stopped" : "O2N-LAB finished";
    svcOutputDebugString(result, strlen(result));
#endif
    if (!exit_now) {
        display(cycles, true);
        while (appletMainLoop()) {
            padUpdate(&pad);
            if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
#ifdef O2N_LAB_GUEST
            consoleUpdate(NULL);
            svcSleepThread(32000000);
#else
            svcSleepThread(16000000);
#endif
        }
    }
    consoleExit(NULL);
    return 0;
}
