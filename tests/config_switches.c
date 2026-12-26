/* Link with src/common/{config,util,patch,peek,pgate,bisect,upscale,codec,log}.c.
   Run in an isolated writable directory. */
#include "o2n/config.h"
#include "o2n/packpolicy.h"

#include <assert.h>
#include <stdio.h>

static O2nGameInfo gi;

static void load(const char *settings)
{
    const char *path = "config-switches.ini";
    FILE *file = fopen(path, "wb");
    assert(file);
    assert(fputs("title_id = 1\n", file) >= 0);
    assert(fputs(settings, file) >= 0);
    assert(fclose(file) == 0);
    assert(o2n_game_info_load(&gi, path));
    assert(remove(path) == 0);
}

int main(void)
{
    load("");
    assert(gi.log_write_ms == 1000 && gi.log_sync_ms == 2000 && !gi.log_bad_line);
    assert(gi.memory_pack_card_layout == 1 && gi.memory_pack_card_read == 0);
    assert(gi.memory_pack_card_warm && !gi.memory_pack_card_readahead);
    assert(gi.memory_pack_burst == O2N_PACK_BURST_OFF && !gi.resilience_bad_line);

    load("log_write_ms = 30000\nlog_sync_ms = 120000\n"
         "memory_pack_card_layout = scatter\nmemory_pack_card_read = blob\n"
         "memory_pack_card_warm = off\nmemory_pack_card_readahead = 0\n"
         "memory_pack_burst = auto\n");
    assert(gi.log_write_ms == 30000 && gi.log_sync_ms == 120000 && !gi.log_bad_line);
    assert(gi.memory_pack_card_layout == 0 && !gi.memory_pack_card_read);
    assert(!gi.memory_pack_card_warm && !gi.memory_pack_card_readahead);
    assert(gi.memory_pack_burst == O2N_PACK_BURST_AUTO && !gi.resilience_bad_line);

    load("log_write_ms = 0\nlog_sync_ms = 0\n"
         "memory_pack_card_layout = log\nmemory_pack_card_read = blob\n"
         "memory_pack_card_warm = on\nmemory_pack_card_readahead = 0\n"
         "memory_pack_burst = on\n");
    assert(!gi.log_write_ms && !gi.log_sync_ms && !gi.log_bad_line);
    assert(gi.memory_pack_card_layout == 1 && gi.memory_pack_card_read == 0);
    assert(gi.memory_pack_card_warm && !gi.memory_pack_card_readahead);
    assert(gi.memory_pack_burst == O2N_PACK_BURST_ON && !gi.resilience_bad_line);

    load("memory_pack_burst = on\nmemory_pack_burst = urgent\n");
    assert(gi.memory_pack_burst == O2N_PACK_BURST_URGENT && !gi.resilience_bad_line);
    load("memory_pack_burst = auto\nmemory_pack_burst = off\n");
    assert(gi.memory_pack_burst == O2N_PACK_BURST_OFF && !gi.resilience_bad_line);

    load("log_write_ms = 0x10\nlog_write_ms = 30001\nlog_sync_ms = 120001\n");
    assert(gi.log_write_ms == 16 && gi.log_sync_ms == 2000 && gi.log_bad_line == 3);
    load("log_sync_ms = 017\nlog_sync_ms = -1\n");
    assert(gi.log_sync_ms == 15 && gi.log_bad_line == 3 && !gi.resilience_bad_line);

    load("memory_pack_card_layout = scatter\nmemory_pack_card_layout = flat\n"
         "memory_pack_card_read = since\nlog_write_ms = \n");
    assert(gi.memory_pack_card_layout == 0 && gi.memory_pack_card_read == 0);
    assert(gi.resilience_bad_line == 3 && gi.log_bad_line == 5);
    load("memory_pack_card_read = page\nmemory_pack_card_read = blob\n");
    assert(!gi.memory_pack_card_read && gi.resilience_bad_line == 2);
    load("memory_pack_card_read = \n");
    assert(!gi.memory_pack_card_read && gi.resilience_bad_line == 2);
    load("memory_pack_card_warm = off\nmemory_pack_card_warm = 1\n");
    assert(!gi.memory_pack_card_warm && gi.resilience_bad_line == 3);
    load("memory_pack_card_readahead = 1\nmemory_pack_card_readahead = 0\n");
    assert(!gi.memory_pack_card_readahead && gi.resilience_bad_line == 2);
    load("memory_pack_card_readahead = 18446744073709551616\n");
    assert(!gi.memory_pack_card_readahead && gi.resilience_bad_line == 2);
    load("memory_pack_burst = auto\nmemory_pack_burst = 4\n");
    assert(gi.memory_pack_burst == O2N_PACK_BURST_AUTO && gi.resilience_bad_line == 3);

    puts("config switches passed");
    return 0;
}
