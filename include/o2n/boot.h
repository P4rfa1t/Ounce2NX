#pragma once

/*
 * Boot probe: loads a game dump, rewrites and maps its modules into this
 * process and enters it, logging everything to the SD card.
 *
 * Steps (each one is logged and flushed before the next):
 *   1. self-test: rewrite, map and run a synthetic blob through the same path
 *   2. read the dump: NPDM, module headers, build IDs
 *   3. load: decompress and hash-check every module into the arena source
 *   4. rewrite for the Cortex-A57 and map with per-segment permissions
 *   5. map the game's main thread stack; set up the SVC gate
 *   6. enter the first module (rtld) on a new thread and supervise it
 *
 * cfg->boot_stop ends the run after step 1 (selftest) or 5 (map; everything
 * is unmapped again). If anything fails before step 6, everything is undone
 * and the function returns, so the title can show the reason and close
 * normally. Once the game is entered, the runtime only supervises: when the
 * game stops (exit, abort, crash, retry loop), the report is written and the
 * application exits through am.
 */

#include <stdbool.h>
#include <stddef.h>

#include "o2n/config.h"

typedef struct {
    /* Mirrors log lines on screen while the title shows its console. */
    void (*print)(const char *line, size_t len);
    /* Called right before the game is entered; release the display. */
    void (*release_display)(void);
} O2nBootHooks;

int o2n_boot(const O2nConfig *cfg, const O2nGameInfo *gi, const char *game,
             const O2nBootHooks *hooks, char *err, size_t errsz);

/* Where o2n_boot reads the game's read-only files (ExeFS, RomFS, DLC, shader
   pack, movies.pack): a packed title's O2N_PACKED_GAME_DIR (o2n/packed.h).
   NULL or "" (the default): the game's card folder. Written files always go
   to the card folder. Call before o2n_boot. */
void o2n_boot_set_files(const char *dir);

/* Synthetic-code self-test through the real map/permission/gate path. */
int o2n_selftest(char *err, size_t errsz);

/* Where the logs and captures go: <games>/<game>/logs once
   o2n_log_set_dir(game) made it, O2N_LOG_DIR before or when it could not.
   Set once at boot, before any log file opens. */
const char *o2n_log_dir(void);
void o2n_log_set_dir(const char *game);

/* Log file: boot pumps it, then a dedicated writer handles periodic rounds. */
bool o2n_logfile_open(const char *path);
/* Boot/self-test pump. During play this requests a forced writer round. */
void o2n_logfile_pump(void);
void o2n_logfile_start(void);
/* Stop the writer and force a final write and sync, leaving the file open. */
void o2n_logfile_flush(void);
/* Launcher, crash or watchdog thread: drain one ring snapshot, write it and
   fsync (or FsFileFlush). True when an open log completed the flush. If another
   round owns the file, queue a forced round and return false immediately. */
bool o2n_logfile_flush_now(void);
void o2n_boot_build_id(char *hex, size_t hexsz);
uint32_t o2n_logfile_errors(void);
bool o2n_logfile_tick(void);
/* log_write_ms and log_sync_ms (o2n/logflush.h). */
void o2n_logfile_set_rule(uint32_t write_ms, uint32_t sync_ms);
/* The next writer or supervisor round forces write and sync. Use from any
   thread, including a HOME focus notification. */
void o2n_logfile_request_sync(void);
/* Before start, switch to an FsFileSystem on the caller's independent SD
   write session. Keep that session valid until close. Returns true on switch. */
bool o2n_logfile_move(void *fs);
typedef struct {
    uint64_t bytes, writes, failed, syncs, forced; /* forced: rounds with immediate I/O due */
    uint64_t write_ticks, write_max, sync_ticks, sync_max;
} O2nLogFileStats;
/* Counters can advance while the snapshot is taken. */
void o2n_logfile_stats(O2nLogFileStats *out);
/* True once the writer has stopped and the file is closed. The caller may
   then release the session borrowed by o2n_logfile_move. */
bool o2n_logfile_close(void);
/* All n bytes at p to descriptor fd, in as few write() calls as it takes. */
bool o2n_write_all(int fd, const void *p, size_t n);

void o2n_logfile_set_mirror(void (*print)(const char *line, size_t len));

/* One-line summary of the last run, kept next to the log. */
void o2n_summary_write(const char *text);
bool o2n_summary_read(char *out, size_t outsz);

/* The launcher main thread's (supervisor's) step now, and a memory reclaim
   pass's step (it runs on the supervisor or the graphics service thread),
   constant strings: the run watchdog's heartbeat file names them (boot.c). */
extern const char *volatile g_o2n_step;
extern const char *volatile g_o2n_reclaim_step;
/* 1 while a background reclaim pass has the supervisor below the game's
   threads, 2 once the run watchdog gave it its priority back (reclaim.c). */
extern volatile uint32_t g_o2n_reclaim_low;
