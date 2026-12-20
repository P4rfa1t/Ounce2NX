/* Boot drains on the launcher. The writer owns normal rounds during play. */
#include <switch.h>
#ifdef __SWITCH__
#include "o2n/gamelog.h"
#endif
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#define mkdir(path, mode) _mkdir(path)
#define fsync _commit
#define fileno _fileno
#define LOG_DEVICE "sdmc"
#else
#define LOG_DEVICE "sdmc:"
#endif

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "o2n/boot.h"
#include "o2n/cardq.h"
#include "o2n/config.h"
#include "o2n/log.h"
#include "o2n/logflush.h"
#include "o2n/util.h"

/* Room left in an O2N_PATH_MAX path for a file name after it. */
static char g_log_dir[O2N_PATH_MAX - 64] = O2N_LOG_DIR;

const char *o2n_log_dir(void)
{
    return g_log_dir;
}

void o2n_log_set_dir(const char *game)
{
    char dir[sizeof(g_log_dir)];
    struct stat st;
    if (!game || !game[0]) {
        return;
    }
    int n = snprintf(dir, sizeof(dir), "%s/%s/%s", O2N_GAMES_DIR, game, O2N_GAME_LOG_DIR);
    if (n <= 0 || (size_t)n >= sizeof(dir)) {
        return;
    }
    mkdir(dir, 0777);
    if (stat(dir, &st) == 0 && S_ISDIR(st.st_mode)) {
        memcpy(g_log_dir, dir, (size_t)n + 1);
    }
}

/* The file: through fsdev (a FILE, unbuffered: the lines gather in g_buf), or,
   once o2n_logfile_move gave it one, on a fsp-srv session of the runtime's own
   (the pack store's write session), so a log write holds none of the two
   sessions the shader pack's and the RomFS's reads share. */
static unsigned busy;
static uint32_t g_io_errors;
#ifdef __SWITCH__
static bool g_writer_on, g_writer_stop;
static Thread g_writer;
#define LOG_WRITE_NS 20000000ULL
#define LOG_CLOSE_NS 2000000000ULL
#endif

static FILE *g_file;
static FsFile g_ff;
static bool g_own;
static s64 g_off; /* g_ff's end */
static char g_path[O2N_PATH_MAX];
static void (*g_mirror)(const char *line, size_t len);
static uint64_t g_dropped_seen;

/* Lines that wait in memory for the next write (o2n/logflush.h). */
static char g_buf[O2N_LOG_BUF_BYTES];
static uint32_t g_have;
static O2nLogFlushRule g_rule = {O2N_LOG_WRITE_MS, O2N_LOG_SYNC_MS, O2N_LOG_HIGH_BYTES};
static u64 g_last_write, g_last_sync;
static uint64_t g_unsynced;
static uint32_t g_force_req; /* o2n_logfile_request_sync */
static O2nLogFileStats g_st;

static uint64_t g_pump_bytes; /* bytes the pump under way handed to the file */
static u64 g_pump_write_ticks, g_pump_sync_ticks; /* its writes and fsync */

bool o2n_write_all(int fd, const void *p, size_t n)
{
    if (fd < 0 || (!p && n)) {
        return false;
    }
    const char *c = p;
    while (n) {
        const ssize_t w = write(fd, c, n);
        if (w <= 0 || (size_t)w > n) {
            return false;
        }
        c += w;
        n -= (size_t)w;
    }
    return true;
}

static bool file_open(void)
{
    return g_file || g_own;
}

/* One write of n bytes at the file's end, at the card's low priority (the
   game's reads first). The card queue's counters see it (o2n/cardq.h). */
static void file_put(const char *p, uint32_t n)
{
    if (!n || !file_open()) {
        return;
    }
    fsSetPriority(FsPriority_Low);
    o2n_cardq_file_begin(&g_o2n_cardq);
    const u64 t0 = armGetSystemTick();
    bool ok;
    if (g_own) {
        ok = g_off >= 0 && g_off <= INT64_MAX - n &&
             R_SUCCEEDED(fsFileWrite(&g_ff, g_off, p, n, FsWriteOption_None));
        g_off += ok ? (s64)n : 0;
    } else {
        ok = o2n_write_all(fileno(g_file), p, n);
    }
    const u64 t1 = armGetSystemTick();
    o2n_cardq_file_end(&g_o2n_cardq, t1);
    fsSetPriority(FsPriority_Normal);
    g_st.writes++;
    g_st.bytes += ok ? n : 0;
    g_st.failed += !ok;
    if (!ok) {
        __atomic_add_fetch(&g_io_errors, 1, __ATOMIC_RELAXED);
    }
    g_st.write_ticks += t1 - t0;
    g_st.write_max = t1 - t0 > g_st.write_max ? t1 - t0 : g_st.write_max;
    g_pump_write_ticks += t1 - t0;
    g_unsynced += n;
    g_last_write = t1;
}

static void file_sync(void)
{
    if (!file_open()) {
        return;
    }
    fsSetPriority(FsPriority_Low);
    o2n_cardq_file_begin(&g_o2n_cardq);
    const u64 t0 = armGetSystemTick();
    bool ok = g_own ? R_SUCCEEDED(fsFileFlush(&g_ff))
                    : fflush(g_file) == 0 && fsync(fileno(g_file)) == 0;
    if (!ok) {
        __atomic_add_fetch(&g_io_errors, 1, __ATOMIC_RELAXED);
        g_st.failed++;
    }
    const u64 t1 = armGetSystemTick();
    o2n_cardq_file_end(&g_o2n_cardq, t1);
    fsSetPriority(FsPriority_Normal);
    g_st.syncs++;
    g_st.sync_ticks += t1 - t0;
    g_st.sync_max = t1 - t0 > g_st.sync_max ? t1 - t0 : g_st.sync_max;
    g_pump_sync_ticks += t1 - t0;
    if (ok) {
        g_unsynced = 0;
    }
    g_last_sync = t1;
}

static void buf_write(void)
{
    file_put(g_buf, g_have);
    g_have = 0;
}

static void sink(void *ctx, const char *line, size_t len)
{
    (void)ctx;
    if (!line || len >= sizeof(g_buf)) {
        __atomic_add_fetch(&g_io_errors, 1, __ATOMIC_RELAXED);
        return;
    }
    if ((len >= 2 && !memcmp(line, "E ", 2)) || (len >= 8 && !memcmp(line, "I stall:", 8))) {
        o2n_logfile_request_sync();
    }
    g_pump_bytes += len + 1;
    if (file_open()) {
        if (g_have + len + 1 > sizeof(g_buf)) {
            buf_write();
        }
        memcpy(g_buf + g_have, line, len);
        g_buf[g_have + len] = '\n';
        g_have += (uint32_t)len + 1;
    }
    if (g_mirror) {
        g_mirror(line, len);
    }
}

static void file_close(void)
{
    if (g_own) {
        fsFileClose(&g_ff);
        g_own = false;
    }
    if (g_file) {
        fclose(g_file);
        g_file = NULL;
    }
}

bool o2n_logfile_open(const char *path)
{
    if (!path || !*path || strlen(path) >= sizeof(g_path)) {
        return false;
    }
    o2n_logfile_close();
    if (file_open()) {
        return false;
    }
    char prev[O2N_PATH_MAX];
    snprintf(prev, sizeof(prev), "%s/prev.log", g_log_dir);
    remove(prev);
    rename(path, prev);
    /* The diagnostic dumps of an earlier run (nvn_dk.c), so a pull holds
       only this run's. */
    for (int i = 1; i <= 16; i++) {
        char old[O2N_PATH_MAX];
        snprintf(old, sizeof(old), "%s/screen-%d.bmp", g_log_dir, i);
        remove(old);
        snprintf(old, sizeof(old), "%s/rb-%d.bin", g_log_dir, i);
        remove(old);
    }
    g_file = fopen(path, "wb");
    /* No stdio buffer (newlib's is 1 KiB here: a file system write per KiB of
       lines, and an unbuffered fwrite goes in pieces of 1 KiB too): the lines
       gather in g_buf, and each write of the log is one write() to the card. */
    if (g_file) {
        setvbuf(g_file, NULL, _IONBF, 0); /* written through its descriptor */
        o2n_strlcpy(g_path, path, sizeof(g_path));
        g_have = 0;
        g_unsynced = 0;
        g_last_write = g_last_sync = armGetSystemTick();
    }
    return g_file != NULL;
}

void o2n_logfile_set_rule(uint32_t write_ms, uint32_t sync_ms)
{
    g_rule.write_ms = write_ms;
    g_rule.sync_ms = sync_ms;
}

static bool move_file(void *fs)
{
    static const char k_dev[] = LOG_DEVICE;
    if (!g_file || !fs || strncmp(g_path, k_dev, sizeof(k_dev) - 1) != 0) {
        return false;
    }
    if (g_have || g_unsynced) {
        return false;
    }
    fclose(g_file);
    g_file = NULL;
    Result rc = fsFsOpenFile((FsFileSystem *)fs, g_path + sizeof(k_dev) - 1,
                             FsOpenMode_Write | FsOpenMode_Append, &g_ff);
    s64 size = -1;
    if (R_SUCCEEDED(rc)) {
        rc = fsFileGetSize(&g_ff, &size);
        if (R_FAILED(rc)) {
            fsFileClose(&g_ff);
        }
    }
    if (R_SUCCEEDED(rc) && size < 0) {
        fsFileClose(&g_ff);
    }
    if (R_FAILED(rc) || size < 0) {
        g_file = fopen(g_path, "ab");
        if (g_file) {
            setvbuf(g_file, NULL, _IONBF, 0);
        }
        O2N_ERR("log file: not moved to the pack store's fsp-srv session (0x%x); it stays on "
                "the runtime's",
                rc);
        return false;
    }
    g_off = size;
    g_own = true;
    O2N_INFO("log file: written on the pack store's fsp-srv session from here on (%ld bytes so "
             "far), at the card's low priority",
             (long)size);
    return true;
}

bool o2n_logfile_move(void *fs)
{
    if (!fs) {
        return false;
    }
#ifdef __SWITCH__
    if (__atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE)) {
        return false;
    }
#endif
    o2n_logfile_pump();
    if (__atomic_exchange_n(&busy, 1, __ATOMIC_ACQUIRE)) {
        return false;
    }
    bool moved = move_file(fs);
    __atomic_store_n(&busy, 0, __ATOMIC_RELEASE);
    return moved;
}

void o2n_logfile_request_sync(void)
{
    __atomic_store_n(&g_force_req, 1u, __ATOMIC_RELEASE);
}

void o2n_logfile_stats(O2nLogFileStats *out)
{
    if (out) {
        *out = g_st;
    }
}

#define LOG_PUMP_SLOW_NS 500000000ull

/* The supervisor's round (force false), or a write that must reach the card
   now (force: a stop, a crash, a watchdog, a step that may not end). One at a
   time: a pump already running is not waited for; a forced one that finds one
   running has the next round write and flush everything. Returns whether it
   wrote to the file. */
static bool pump(bool force)
{
    if (__atomic_exchange_n(&busy, 1, __ATOMIC_ACQUIRE)) {
        if (force) {
            o2n_logfile_request_sync();
        }
        return false;
    }
    uint64_t dropped = o2n_log_dropped();
    if (dropped != g_dropped_seen) {
        char line[96];
        int n = snprintf(line, sizeof(line), "E log ring overflow: %llu lines dropped so far",
                         (unsigned long long)dropped);
        if (n > 0 && (size_t)n < sizeof(line)) {
            sink(NULL, line, (size_t)n);
        }
        g_dropped_seen = dropped;
    }
    g_pump_bytes = 0;
    g_pump_write_ticks = g_pump_sync_ticks = 0;
    const uint64_t writes0 = g_st.writes;
    const u64 t0 = armGetSystemTick();
#ifdef __SWITCH__
    o2n_game_log_allocator_tick(armTicksToNs(t0) / 1000000, force);
#endif
    size_t lines = o2n_log_drain(sink, NULL, force ? SIZE_MAX : 4096);
    bool wrote = false;
    if (file_open()) {
        const bool req = __atomic_exchange_n(&g_force_req, 0u, __ATOMIC_ACQ_REL) != 0;
        const u64 now = armGetSystemTick();
        const uint32_t d = o2n_logflush_due(&g_rule, g_have, armTicksToNs(now - g_last_write),
                                            g_unsynced, armTicksToNs(now - g_last_sync),
                                            force || req);
        g_st.forced += (force || req) && d;
        if (d & O2N_LOGF_WRITE) {
            buf_write();
        }
        if (d & O2N_LOGF_SYNC) {
            file_sync();
        }
        wrote = g_st.writes != writes0;
    }
    const u64 t3 = armGetSystemTick();
    /* A slow one (EVT210: 1 to 2.6 s, with the card busy with packed
       memory): its writes and its flush to the card apart. The line goes to
       the file with a later pump. */
    static uint32_t slow_told;
    if (armTicksToNs(t3 - t0) >= LOG_PUMP_SLOW_NS && slow_told < 64) {
        slow_told++;
        O2N_INFO("log file: %lu lines (%lu KiB) in %lu ms: %lu ms in %lu writes to the card (%lu "
                 "KiB written in all), %lu ms in the flush (fsync)",
                 (unsigned long)lines, (unsigned long)(g_pump_bytes >> 10),
                 (unsigned long)(armTicksToNs(t3 - t0) / 1000000ull),
                 (unsigned long)(armTicksToNs(g_pump_write_ticks) / 1000000ull),
                 (unsigned long)(g_st.writes - writes0), (unsigned long)(g_st.bytes >> 10),
                 (unsigned long)(armTicksToNs(g_pump_sync_ticks) / 1000000ull));
    }
    __atomic_store_n(&busy, 0, __ATOMIC_RELEASE);
    return wrote;
}

uint32_t o2n_logfile_errors(void)
{
    return __atomic_load_n(&g_io_errors, __ATOMIC_RELAXED);
}

#ifdef __SWITCH__
static void stop_writer(void)
{
    if (!__atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE)) {
        return;
    }
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    if (R_FAILED(svcWaitSynchronizationSingle(g_writer.handle, LOG_CLOSE_NS))) {
        return;
    }
    threadClose(&g_writer);
    __atomic_store_n(&g_writer_on, false, __ATOMIC_RELEASE);
}

static void writer_main(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
        (void)pump(false);
        svcSleepThread(LOG_WRITE_NS);
    }
    /* The ring limits even a full drain to a single snapshot. */
    (void)pump(true);
}

void o2n_logfile_start(void)
{
    if (!file_open() || __atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE)) {
        return;
    }
    o2n_logfile_pump();
    __atomic_store_n(&g_writer_stop, false, __ATOMIC_RELAXED);
    Result rc = threadCreate(&g_writer, writer_main, NULL, NULL, 0x4000, 40, -2);
    if (R_SUCCEEDED(rc)) {
        rc = svcSetThreadCoreMask(g_writer.handle, -1, 0x7);
        if (R_SUCCEEDED(rc)) {
            __atomic_store_n(&g_writer_on, true, __ATOMIC_RELEASE);
            rc = threadStart(&g_writer);
            if (R_FAILED(rc)) {
                __atomic_store_n(&g_writer_on, false, __ATOMIC_RELEASE);
            }
        }
        if (R_FAILED(rc)) {
            threadClose(&g_writer);
        }
    }
    if (R_FAILED(rc)) {
        O2N_ERR("log: could not start the SD writer: 0x%x", rc);
        o2n_logfile_pump();
    }
}

#endif

void o2n_logfile_flush(void)
{
#ifdef __SWITCH__
    stop_writer();
    if (__atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE)) {
        o2n_logfile_request_sync();
        return;
    }
#endif
    for (int i = 0; i < 4; i++) {
        (void)pump(true);
    }
}

void o2n_logfile_pump(void)
{
#ifdef __SWITCH__
    if (__atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE)) {
        o2n_logfile_request_sync();
        return;
    }
#endif
    (void)pump(true);
}

bool o2n_logfile_tick(void)
{
#ifdef __SWITCH__
    if (__atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE)) {
        return false;
    }
#endif
    return pump(false);
}

void o2n_logfile_close(void)
{
    if (!file_open()) {
        return;
    }
    o2n_logfile_flush();
#ifdef __SWITCH__
    if (__atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE)) {
        return;
    }
#endif
    if (!__atomic_exchange_n(&busy, 1, __ATOMIC_ACQUIRE)) {
        file_close();
        __atomic_store_n(&busy, 0, __ATOMIC_RELEASE);
    }
}

void o2n_logfile_set_mirror(void (*print)(const char *line, size_t len))
{
    g_mirror = print;
}

void o2n_summary_write(const char *text)
{
    char path[O2N_PATH_MAX];
    snprintf(path, sizeof(path), "%s/last-summary.txt", g_log_dir);
    FILE *f = fopen(path, "wb");
    if (!f) {
        return;
    }
    fputs(text, f);
    fputc('\n', f);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
}

bool o2n_summary_read(char *out, size_t outsz)
{
    char path[O2N_PATH_MAX];
    snprintf(path, sizeof(path), "%s/last-summary.txt", g_log_dir);
    FILE *f = fopen(path, "r");
    if (!f) {
        return false;
    }
    if (!out || !outsz) {
        fclose(f);
        return false;
    }
    size_t n = fread(out, 1, outsz - 1, f);
    out[n] = 0;
    fclose(f);
    return n > 0;
}
