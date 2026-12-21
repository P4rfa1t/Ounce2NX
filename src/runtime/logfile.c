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

#include <errno.h>
#include <limits.h>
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

#define LOG_REOPEN_NS 1000000000ULL
#define LOG_DRAIN_LINES 4096u
/* A raw record can use the entire 246-byte ring slot payload. */
#define LOG_RECORD_BYTES 256u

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
/* Lifecycle operations may join the writer. The writer only takes g_busy. */
static bool g_lifecycle_busy, g_busy;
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
static bool g_reopen_pending;
static u64 g_last_reopen;
static s64 g_off; /* g_ff's end */
static char g_path[O2N_PATH_MAX];
static void (*g_mirror)(const char *line, size_t len);
static uint64_t g_dropped_seen;

/* Lines that wait in memory for the next write (o2n/logflush.h). */
static char g_buf[O2N_LOG_BUF_BYTES];
static uint32_t g_have;
static uint64_t g_batch_ms = ((uint64_t)O2N_LOG_SYNC_MS << 32) | O2N_LOG_WRITE_MS;
static u64 g_last_write, g_last_sync;
static bool g_unsynced, g_write_failed;
static uint32_t g_force_req; /* o2n_logfile_request_sync */
static O2nLogFileStats g_st;

static uint64_t g_pump_bytes; /* bytes the pump under way handed to the file */
static u64 g_pump_write_ticks, g_pump_sync_ticks; /* its writes and fsync */

static bool try_lock(bool *lock)
{
    return !__atomic_exchange_n(lock, true, __ATOMIC_ACQUIRE);
}

static void unlock(bool *lock)
{
    __atomic_store_n(lock, false, __ATOMIC_RELEASE);
}

static void io_error(void)
{
    __atomic_add_fetch(&g_io_errors, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_st.failed, 1, __ATOMIC_RELAXED);
}

static size_t write_until_error(int fd, const void *p, size_t n)
{
    if (fd < 0 || !p) {
        return 0;
    }
    const char *c = p;
    size_t done = 0;
    while (done < n) {
        const size_t left = n - done;
        const unsigned chunk = left > INT_MAX ? INT_MAX : (unsigned)left;
        const ssize_t w = write(fd, c + done, chunk);
        if (w < 0 && errno == EINTR) {
            continue;
        }
        if (w <= 0 || (size_t)w > chunk) {
            break;
        }
        done += (size_t)w;
    }
    return done;
}

bool o2n_write_all(int fd, const void *p, size_t n)
{
    return fd >= 0 && (!n || (p && write_until_error(fd, p, n) == n));
}

static bool file_open(void)
{
    return g_file || g_own;
}

/* One write of n bytes at the file's end, at the card's low priority (the
   game's reads first). The card queue's counters see it (o2n/cardq.h). */
static uint32_t file_put(const char *p, uint32_t n)
{
    if (!p || !n || !file_open()) {
        return 0;
    }
    fsSetPriority(FsPriority_Low);
    o2n_cardq_file_begin(&g_o2n_cardq);
    const u64 t0 = armGetSystemTick();
    uint32_t done;
    if (g_own) {
        done = g_off >= 0 && g_off <= INT64_MAX - n &&
               R_SUCCEEDED(fsFileWrite(&g_ff, g_off, p, n, FsWriteOption_None)) ? n : 0;
        g_off += done;
    } else {
        done = (uint32_t)write_until_error(fileno(g_file), p, n);
    }
    const u64 t1 = armGetSystemTick();
    o2n_cardq_file_end(&g_o2n_cardq, t1);
    fsSetPriority(FsPriority_Normal);
    __atomic_add_fetch(&g_st.writes, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_st.bytes, done, __ATOMIC_RELAXED);
    g_write_failed = done != n;
    if (g_write_failed) {
        io_error();
    }
    __atomic_add_fetch(&g_st.write_ticks, t1 - t0, __ATOMIC_RELAXED);
    o2n_cardq_max(&g_st.write_max, t1 - t0);
    g_pump_write_ticks += t1 - t0;
    g_unsynced |= done != 0;
    g_last_write = t1;
    return done;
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
        io_error();
    }
    const u64 t1 = armGetSystemTick();
    o2n_cardq_file_end(&g_o2n_cardq, t1);
    fsSetPriority(FsPriority_Normal);
    __atomic_add_fetch(&g_st.syncs, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_st.sync_ticks, t1 - t0, __ATOMIC_RELAXED);
    o2n_cardq_max(&g_st.sync_max, t1 - t0);
    g_pump_sync_ticks += t1 - t0;
    if (ok) {
        g_unsynced = false;
    }
    g_last_sync = t1;
}

static void buf_write(void)
{
    const uint32_t done = file_put(g_buf, g_have);
    g_have -= done;
    if (done && g_have) {
        memmove(g_buf, g_buf + done, g_have);
    }
}

static void sink(void *ctx, const char *line, size_t len)
{
    bool *force = ctx;
    if (!line || len >= sizeof(g_buf)) {
        io_error();
        return;
    }
    if (force && ((len >= 2 && !memcmp(line, "E ", 2)) ||
                  (len >= 8 && !memcmp(line, "I stall:", 8)))) {
        *force = true;
    }
    g_pump_bytes += len + 1;
    if (file_open()) {
        if (len < sizeof(g_buf) - g_have) {
            memcpy(g_buf + g_have, line, len);
            g_buf[g_have + len] = '\n';
            g_have += (uint32_t)len + 1;
        } else {
            io_error();
        }
    }
    void (*mirror)(const char *, size_t) = __atomic_load_n(&g_mirror, __ATOMIC_ACQUIRE);
    if (mirror) {
        mirror(line, len);
    }
}

static bool file_close(void)
{
    if (g_own) {
        fsFileClose(&g_ff);
        g_own = false;
    }
    if (g_file) {
        const int rc = fclose(g_file);
        g_file = NULL;
        return rc == 0;
    }
    return true;
}

static bool stop_writer(void);
static void finish_locked(bool close);

static bool open_file(const char *path)
{
    if (file_open() || g_reopen_pending) {
        finish_locked(true);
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
        g_unsynced = false;
        g_last_write = g_last_sync = armGetSystemTick();
    }
    return g_file != NULL;
}

bool o2n_logfile_open(const char *path)
{
    if (!path || !*path || strlen(path) >= sizeof(g_path) || !try_lock(&g_lifecycle_busy)) {
        return false;
    }
    bool opened = false;
    if (stop_writer() && try_lock(&g_busy)) {
        opened = open_file(path);
        unlock(&g_busy);
    }
    unlock(&g_lifecycle_busy);
    return opened;
}

void o2n_logfile_set_rule(uint32_t write_ms, uint32_t sync_ms)
{
    if (write_ms > O2N_LOG_WRITE_MAX_MS) {
        write_ms = O2N_LOG_WRITE_MAX_MS;
    }
    if (sync_ms > O2N_LOG_SYNC_MAX_MS) {
        sync_ms = O2N_LOG_SYNC_MAX_MS;
    }
    __atomic_store_n(&g_batch_ms, ((uint64_t)sync_ms << 32) | write_ms, __ATOMIC_RELAXED);
}

static void reopen_file(void)
{
    g_file = fopen(g_path, "ab");
    g_last_reopen = armGetSystemTick();
    g_reopen_pending = !g_file;
    if (g_file) {
        setvbuf(g_file, NULL, _IONBF, 0);
    } else {
        io_error();
    }
}

static bool move_file(void *fs)
{
    if (!fs || !g_file || g_have || g_unsynced) {
        return false;
    }
    if (!file_close()) {
        io_error();
        reopen_file();
        return false;
    }
    Result rc = fsFsOpenFile((FsFileSystem *)fs, g_path + sizeof(LOG_DEVICE) - 1,
                             FsOpenMode_Write | FsOpenMode_Append, &g_ff);
    s64 size = -1;
    if (R_SUCCEEDED(rc)) {
        rc = fsFileGetSize(&g_ff, &size);
        if (R_FAILED(rc) || size < 0) {
            fsFileClose(&g_ff);
        }
    }
    if (R_FAILED(rc) || size < 0) {
        reopen_file();
        O2N_ERR("log file: not moved to the SD write session (0x%x, size %lld, fsdev %s)",
                rc, (long long)size, g_file ? "open" : "unavailable");
        return false;
    }
    g_off = size;
    g_own = true;
    O2N_INFO("log file: using the SD write session at low priority (%lld bytes so far)",
             (long long)size);
    return true;
}

static bool pump_locked(bool force);

bool o2n_logfile_move(void *fs)
{
    if (!fs || !try_lock(&g_busy)) {
        return false;
    }
    bool ready = g_file && !strncmp(g_path, LOG_DEVICE "/", sizeof(LOG_DEVICE));
#ifdef __SWITCH__
    ready = ready && !__atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE);
#endif
    bool moved = false;
    if (ready) {
        (void)pump_locked(true);
        moved = move_file(fs);
    }
    unlock(&g_busy);
    return moved;
}

void o2n_logfile_request_sync(void)
{
    __atomic_store_n(&g_force_req, 1u, __ATOMIC_RELEASE);
}

void o2n_logfile_stats(O2nLogFileStats *out)
{
    if (out) {
        *out = (O2nLogFileStats){
            .bytes = __atomic_load_n(&g_st.bytes, __ATOMIC_RELAXED),
            .writes = __atomic_load_n(&g_st.writes, __ATOMIC_RELAXED),
            .failed = __atomic_load_n(&g_st.failed, __ATOMIC_RELAXED),
            .syncs = __atomic_load_n(&g_st.syncs, __ATOMIC_RELAXED),
            .forced = __atomic_load_n(&g_st.forced, __ATOMIC_RELAXED),
            .write_ticks = __atomic_load_n(&g_st.write_ticks, __ATOMIC_RELAXED),
            .write_max = __atomic_load_n(&g_st.write_max, __ATOMIC_RELAXED),
            .sync_ticks = __atomic_load_n(&g_st.sync_ticks, __ATOMIC_RELAXED),
            .sync_max = __atomic_load_n(&g_st.sync_max, __ATOMIC_RELAXED),
        };
    }
}

#define LOG_PUMP_SLOW_NS 500000000ull

static size_t drain_lines(bool *force)
{
    if (!force) {
        return 0;
    }
    const size_t limit = *force ? 2 * LOG_DRAIN_LINES : LOG_DRAIN_LINES;
    if (!file_open()) {
        return o2n_log_drain(sink, force, limit);
    }
    size_t lines = 0;
    while (lines < limit && !g_write_failed) {
        size_t batch = (sizeof(g_buf) - g_have) / LOG_RECORD_BYTES;
        if (!batch) {
            buf_write();
            continue;
        }
        if (batch > limit - lines) {
            batch = limit - lines;
        }
        /* The ring advances before invoking the sink. Reserve room for every
           line in this batch so no write can fail inside the callback. */
        const size_t drained = o2n_log_drain(sink, force, batch);
        lines += drained;
        if (drained < batch) {
            break;
        }
    }
    return lines;
}

/* g_busy covers the ring consumer, the buffer and both file backends. */
static bool pump_locked(bool force)
{
    /* Take the request before the drain captures its head. A request arriving
       during the drain belongs to the next snapshot. */
    force |= __atomic_exchange_n(&g_force_req, 0u, __ATOMIC_ACQ_REL) != 0;
    g_pump_bytes = 0;
    g_pump_write_ticks = g_pump_sync_ticks = 0;
    const uint64_t writes0 = __atomic_load_n(&g_st.writes, __ATOMIC_RELAXED);
    const u64 t0 = armGetSystemTick();
    if (g_reopen_pending) {
        if (armTicksToNs(t0 - g_last_reopen) >= LOG_REOPEN_NS) {
            reopen_file();
        }
        if (g_reopen_pending) {
            if (force) {
                o2n_logfile_request_sync();
            }
            return false;
        }
    }
    if (g_write_failed) {
        buf_write();
    }
    uint64_t dropped = o2n_log_dropped();
    if (!g_write_failed && dropped != g_dropped_seen) {
        char line[96];
        int n = snprintf(line, sizeof(line), "E log ring overflow: %llu lines dropped so far",
                         (unsigned long long)dropped);
        if (n > 0 && (size_t)n < sizeof(line)) {
            sink(&force, line, (size_t)n);
        }
        g_dropped_seen = dropped;
    }
#ifdef __SWITCH__
    o2n_game_log_allocator_tick(armTicksToNs(t0) / 1000000, force);
#endif
    size_t lines = drain_lines(&force);
    if (file_open()) {
        const uint64_t ms = __atomic_load_n(&g_batch_ms, __ATOMIC_RELAXED);
        const O2nLogFlushRule rule = {(uint32_t)ms, (uint32_t)(ms >> 32), O2N_LOG_HIGH_BYTES};
        const u64 now = armGetSystemTick();
        const uint32_t d = o2n_logflush_due(&rule, g_have, armTicksToNs(now - g_last_write),
                                            g_unsynced, armTicksToNs(now - g_last_sync), force);
        if (force && d) {
            __atomic_add_fetch(&g_st.forced, 1, __ATOMIC_RELAXED);
        }
        if ((d & O2N_LOGF_WRITE) && !g_write_failed) {
            buf_write();
        }
        if ((d & O2N_LOGF_SYNC) && g_unsynced) {
            file_sync();
        }
        if (force && g_write_failed) {
            o2n_logfile_request_sync();
        }
    }
    const uint64_t writes = __atomic_load_n(&g_st.writes, __ATOMIC_RELAXED) - writes0;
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
                 (unsigned long)writes,
                 (unsigned long)(__atomic_load_n(&g_st.bytes, __ATOMIC_RELAXED) >> 10),
                 (unsigned long)(armTicksToNs(g_pump_sync_ticks) / 1000000ull));
    }
    return writes != 0;
}

bool o2n_logfile_flush_now(void)
{
    if (!try_lock(&g_busy)) {
        o2n_logfile_request_sync();
        return false;
    }
    const uint32_t errors = o2n_logfile_errors();
    (void)pump_locked(true);
    const bool synced = file_open() && !g_have && !g_unsynced && errors == o2n_logfile_errors();
    unlock(&g_busy);
    return synced;
}

uint32_t o2n_logfile_errors(void)
{
    return __atomic_load_n(&g_io_errors, __ATOMIC_RELAXED);
}

static bool stop_writer(void)
{
#ifdef __SWITCH__
    if (!__atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE)) {
        return true;
    }
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    if (R_FAILED(svcWaitSynchronizationSingle(g_writer.handle, LOG_CLOSE_NS))) {
        return false;
    }
    threadClose(&g_writer);
    __atomic_store_n(&g_writer_on, false, __ATOMIC_RELEASE);
#endif
    return true;
}

#ifdef __SWITCH__
static void writer_main(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
        if (try_lock(&g_busy)) {
            (void)pump_locked(false);
            unlock(&g_busy);
        }
        svcSleepThread(LOG_WRITE_NS);
    }
    /* A forced drain has a bounded line budget. */
    (void)o2n_logfile_flush_now();
}

void o2n_logfile_start(void)
{
    if (!try_lock(&g_lifecycle_busy)) {
        return;
    }
    if (!try_lock(&g_busy)) {
        unlock(&g_lifecycle_busy);
        return;
    }
    if ((!file_open() && !g_reopen_pending) || __atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE)) {
        unlock(&g_busy);
        unlock(&g_lifecycle_busy);
        return;
    }
    (void)pump_locked(true);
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
        (void)pump_locked(true);
    }
    unlock(&g_busy);
    unlock(&g_lifecycle_busy);
}

#endif

static void finish_locked(bool close)
{
    for (int i = 0; i < 4; i++) {
        (void)pump_locked(true);
    }
    if (close) {
        const bool synced = !g_have && !g_unsynced && !g_reopen_pending;
        const bool closed_cleanly = file_close();
        /* fclose releases the stream even when it reports an I/O error.
           Durability errors must not keep the independent session alive. */
        if (!synced) {
            io_error();
#ifdef __SWITCH__
            static const char unsynced[] = "log file closed with data not synced";
            svcOutputDebugString(unsynced, sizeof(unsynced) - 1);
#endif
        }
        if (!closed_cleanly) {
            io_error();
#ifdef __SWITCH__
            static const char close_error[] = "log file released after close I/O error";
            svcOutputDebugString(close_error, sizeof(close_error) - 1);
#endif
        }
        g_have = 0;
        g_unsynced = g_write_failed = g_reopen_pending = false;
    }
}

static bool finish(bool close)
{
    if (!try_lock(&g_lifecycle_busy)) {
        o2n_logfile_request_sync();
        return false;
    }
    bool finished = stop_writer() && try_lock(&g_busy);
    if (finished) {
        if (!close || file_open() || g_reopen_pending) {
            finish_locked(close);
        }
        unlock(&g_busy);
    } else {
        o2n_logfile_request_sync();
    }
    unlock(&g_lifecycle_busy);
    return finished;
}

void o2n_logfile_flush(void)
{
    finish(false);
}

void o2n_logfile_pump(void)
{
#ifdef __SWITCH__
    if (__atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE)) {
        o2n_logfile_request_sync();
        return;
    }
#endif
    (void)o2n_logfile_flush_now();
}

bool o2n_logfile_tick(void)
{
#ifdef __SWITCH__
    if (__atomic_load_n(&g_writer_on, __ATOMIC_ACQUIRE)) {
        return false;
    }
#endif
    if (!try_lock(&g_busy)) {
        return false;
    }
    const bool wrote = pump_locked(false);
    unlock(&g_busy);
    return wrote;
}

bool o2n_logfile_close(void)
{
    return finish(true);
}

void o2n_logfile_set_mirror(void (*print)(const char *line, size_t len))
{
    __atomic_store_n(&g_mirror, print, __ATOMIC_RELEASE);
}

void o2n_summary_write(const char *text)
{
    if (!text) {
        return;
    }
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
