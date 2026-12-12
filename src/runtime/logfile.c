/* Log ring consumer: boot thread, then the writer during game execution. */

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <switch.h>

#include "o2n/boot.h"
#include "o2n/config.h"
#include "o2n/gamelog.h"
#include "o2n/log.h"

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

static FILE *g_file;
static void (*g_mirror)(const char *line, size_t len);
static uint64_t g_dropped_seen;
static uint64_t g_last_sync;
static uint32_t g_io_errors;
static bool g_unsynced, g_urgent, g_pumping, g_writer_on, g_writer_stop;
static Thread g_writer;
static char g_batch[16 * 1024];
static size_t g_used;

#define LOG_BATCH_LINES 256u
#define LOG_WRITE_NS 20000000ULL
#define LOG_SYNC_NS 1000000000ULL
#define LOG_CLOSE_NS 2000000000ULL

static void io_error(void)
{
    __atomic_add_fetch(&g_io_errors, 1, __ATOMIC_RELAXED);
    clearerr(g_file);
}

uint32_t o2n_logfile_errors(void)
{
    return __atomic_load_n(&g_io_errors, __ATOMIC_RELAXED);
}

static void write_batch(void)
{
    if (g_used) {
        if (fwrite(g_batch, 1, g_used, g_file) != g_used) {
            io_error();
        }
        g_used = 0;
        g_unsynced = true;
    }
}

static void sync_file(bool force)
{
    uint64_t now = armGetSystemTick();
    if (!force && !g_urgent && armTicksToNs(now - g_last_sync) < LOG_SYNC_NS) {
        return;
    }
    write_batch();
    if (g_unsynced) {
        int buffered = fflush(g_file);
        int synced = fsync(fileno(g_file));
        if (buffered || synced) {
            io_error();
        }
        g_unsynced = synced != 0;
    }
    g_last_sync = now;
    g_urgent = false;
}

static void sink(void *ctx, const char *line, size_t len)
{
    (void)ctx;
    if (g_file) {
        if (len + 1 > sizeof(g_batch)) {
            write_batch();
            if (fwrite(line, 1, len, g_file) != len || fputc('\n', g_file) == EOF) {
                io_error();
            } else {
                g_unsynced = true;
            }
        } else {
            if (len + 1 > sizeof(g_batch) - g_used) {
                write_batch();
            }
            memcpy(g_batch + g_used, line, len);
            g_used += len;
            g_batch[g_used++] = '\n';
        }
        g_urgent |= (len >= 2 && memcmp(line, "E ", 2) == 0) ||
                    (len >= 8 && memcmp(line, "I stall:", 8) == 0);
    }
    if (g_mirror) {
        g_mirror(line, len);
    }
}

bool o2n_logfile_open(const char *path)
{
    o2n_logfile_close();
    if (__atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE)) {
        return false;
    }
    g_used = 0;
    g_unsynced = false;
    g_urgent = false;
    g_dropped_seen = o2n_log_dropped();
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
    g_file = fopen(path, "w");
    /* newlib's buffer is 1 KiB here: a file system write per KiB of lines.
       Each pump still ends with a flush. */
    if (g_file) {
        setvbuf(g_file, NULL, _IOFBF, 16u << 10);
    }
    g_last_sync = armGetSystemTick();
    return g_file != NULL;
}

static void pump(size_t max_lines, bool force)
{
    o2n_game_log_allocator_tick(armTicksToNs(armGetSystemTick()) / 1000000, force);
    o2n_log_drain(sink, NULL, max_lines);
    uint64_t dropped = o2n_log_dropped();
    if (dropped != g_dropped_seen) {
        char line[96];
        int n = snprintf(line, sizeof(line), "E log ring overflow: %llu lines dropped so far",
                         (unsigned long long)dropped);
        sink(NULL, line, (size_t)n);
        g_dropped_seen = dropped;
    }
    if (g_file) {
        sync_file(force);
    }
}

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

void o2n_logfile_pump(void)
{
    /* The boot watchdog can report while the launcher is busy. It may take
       over an idle consumer, but must never wait on the thread it sampled. */
    if (__atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE) ||
        __atomic_exchange_n(&g_pumping, true, __ATOMIC_ACQUIRE)) {
        return;
    }
    pump(LOG_BATCH_LINES, false);
    __atomic_store_n(&g_pumping, false, __ATOMIC_RELEASE);
}

void o2n_logfile_flush(void)
{
    stop_writer();
    if (__atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE) || !g_file) {
        return;
    }
    for (int i = 0; i < 4; i++) {
        pump(SIZE_MAX, true);
    }
}

static void writer_main(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
        pump(LOG_BATCH_LINES, false);
        svcSleepThread(LOG_WRITE_NS);
    }
    /* The ring limits even a full drain to a single snapshot. */
    pump(SIZE_MAX, true);
}

void o2n_logfile_start(void)
{
    if (!g_file || __atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE)) {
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

void o2n_logfile_close(void)
{
    if (!g_file) {
        return;
    }
    stop_writer();
    if (__atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE)) {
        /* The writer still owns the file, possibly in fsdev. Process
           exit will close it. Never fclose from under a live writer. */
        return;
    }
    pump(SIZE_MAX, true);
    if (fclose(g_file)) {
        __atomic_add_fetch(&g_io_errors, 1, __ATOMIC_RELAXED);
    }
    g_file = NULL;
    g_used = 0;
    g_unsynced = false;
    g_urgent = false;
}

void o2n_logfile_set_mirror(void (*print)(const char *line, size_t len))
{
    g_mirror = print;
}

void o2n_summary_write(const char *text)
{
    char path[O2N_PATH_MAX];
    snprintf(path, sizeof(path), "%s/last-summary.txt", g_log_dir);
    FILE *f = fopen(path, "w");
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
    size_t n = fread(out, 1, outsz - 1, f);
    out[n] = 0;
    fclose(f);
    return n > 0;
}
