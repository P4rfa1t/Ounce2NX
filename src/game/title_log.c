/* A title's own log, O2N_TITLE_LOG (title.h): the log ring written
   to the game's logs folder when the runtime's last.log is not, because
   the game does not start in this run. Launcher main thread only. */

#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#include "o2n/boot.h"
#include "o2n/config.h"
#include "o2n/log.h"
#include "title.h"

static FILE *g_file;

static void sink(void *ctx, const char *line, size_t len)
{
    fwrite(line, 1, len, ctx);
    fputc('\n', ctx);
}

void o2n_title_log_open(void)
{
    static bool opened;
    if (g_file || o2n_log_get_level() == O2N_LOG_OFF) {
        return;
    }
    char path[O2N_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", o2n_log_dir(), O2N_TITLE_LOG);
    g_file = fopen(path, opened ? "a" : "w");
    opened = opened || g_file;
    o2n_title_log_pump();
}

void o2n_title_log_pump(void)
{
    if (g_file && o2n_log_drain(sink, g_file, SIZE_MAX)) {
        fflush(g_file);
        fsync(fileno(g_file));
    }
}

void o2n_title_log_close(void)
{
    if (g_file) {
        o2n_title_log_pump();
        fclose(g_file);
        g_file = NULL;
    }
}
