/* The logs of earlier runs (o2n/logkeep.h). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/config.h"
#include "o2n/logkeep.h"
#include "o2n/settings_model.h"

/* How much of the log's end is read. The line comes after the final report;
   only the lines of the exit and of game threads still running follow. */
#define TAIL (32u << 10)

/* In a log's last len bytes: the last run-end line's summary failed. */
static bool tail_failed(const char *tail, size_t len)
{
    static const char MARK[] = " " O2N_LOG_RUN_END; /* after the level letter */
    const size_t mark = sizeof(MARK) - 1;
    bool failed = false;
    for (size_t at = 0; at < len;) {
        const char *line = tail + at;
        const char *end = memchr(line, '\n', len - at);
        size_t n = end ? (size_t)(end - line) : len - at;
        if (n > 1 + mark && memcmp(line + 1, MARK, mark) == 0) {
            char summary[96]; /* its start tells how the run ended */
            size_t k = n - 1 - mark;
            k = k < sizeof(summary) ? k : sizeof(summary) - 1;
            memcpy(summary, line + 1 + mark, k);
            summary[k] = 0;
            failed = o2n_run_failed(summary);
        }
        at += n + 1;
    }
    return failed;
}

bool o2n_log_run_failed(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    bool failed = false;
    char *tail = malloc(TAIL);
    if (tail && fseek(f, 0, SEEK_END) == 0) {
        long size = ftell(f);
        long from = size > (long)TAIL ? size - (long)TAIL : 0;
        if (size > 0 && fseek(f, from, SEEK_SET) == 0) {
            failed = tail_failed(tail, fread(tail, 1, TAIL, f));
        }
    }
    free(tail);
    fclose(f);
    return failed;
}

void o2n_log_rotate(const char *dir)
{
    char last[O2N_PATH_MAX], prev[O2N_PATH_MAX], crash[O2N_PATH_MAX];
    snprintf(last, sizeof(last), "%s/last.log", dir);
    snprintf(prev, sizeof(prev), "%s/prev.log", dir);
    snprintf(crash, sizeof(crash), "%s/crash.log", dir);
    const char *to = o2n_log_run_failed(last) ? crash : prev;
    remove(prev);
    if (to == crash) {
        remove(crash); /* on the SD card a rename does not replace a file */
    }
    rename(last, to);
}
