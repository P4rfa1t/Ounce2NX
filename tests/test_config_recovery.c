/* Run in an empty directory. Link the normal host common library. */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include <assert.h>
#include <errno.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

static unsigned moves, fail_move, interrupt_at, fail_undo;
static const char *no_space;
static jmp_buf interrupted;

static FILE *test_open(const char *path, const char *mode)
{
    if (no_space && strstr(path, no_space) && mode[0] == 'w') {
        errno = ENOSPC;
        return NULL;
    }
    return fopen(path, mode);
}

static int test_move(const char *from, const char *to)
{
    moves++;
    if (moves == fail_move || moves == fail_undo) {
        errno = EIO;
        return -1;
    }
    int rc = rename(from, to);
    if (!rc && moves == interrupt_at) {
        longjmp(interrupted, 1);
    }
    return rc;
}

#define fopen test_open
#define rename test_move
#include "../src/common/config.c"
#undef rename
#undef fopen

#define MAIN "settings.ini"
#define EXT "settings.ext.ini"
static O2nConfig next;

static void write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    assert(f && fputs(text, f) >= 0 && fclose(f) == 0);
}

static void verify_old(void)
{
    O2nConfig readback;
    assert(o2n_config_load(&readback, MAIN));
    assert(readback.fps_limit == 30 && readback.texture_size == 256);
    assert(config_exists(MAIN ".bak", false) == 1 && config_exists(EXT ".bak", false) == 1);
    assert(!config_exists(MAIN PAIR_PENDING, true) && !config_exists(MAIN PAIR_STAGE, true));
}

static void stop_after_move(unsigned index, bool reset)
{
    ConfigPair *pair = config_lock(MAIN);
    assert(pair);
    moves = 0;
    interrupt_at = index;
    if (!setjmp(interrupted)) {
        config_publish(pair, reset ? NULL : &next);
        assert(0 && "simulated exit point was not reached");
    }
    interrupt_at = 0;
    config_unlock(pair); /* model process exit releasing the OS lock */
}

int main(void)
{
    O2nConfig old, check;
    o2n_config_defaults(&old);
    old.texture_size_set = true;
    old.texture_size = 256;
    old.fps_limit = 30;
    next = old;
    next.fps_limit = 40;
    next.texture_size = 512;
    stop_after_move(2, false);
    assert(o2n_config_load(&check, MAIN));
    assert(!config_exists(MAIN, false) && !config_exists(EXT, false));
    assert(o2n_config_save(&old, MAIN));
    write_text(MAIN ".bak", "old primary\n");
    write_text(EXT ".bak", "old extension\n");
    for (unsigned i = 0; i < 3; i++) {
        no_space = i == 2 ? PAIR_VERSION : pair_names[i];
        assert(!o2n_config_save(&next, MAIN));
        no_space = NULL;
        verify_old();
    }
    for (unsigned unmarked = 0; unmarked <= 1; unmarked++) {
        if (unmarked) {
            write_text(MAIN, "fps_limit = 30\ntexture_size = 512\n");
        }
        for (unsigned i = 1; i <= 8; i++) {
            moves = 0;
            fail_move = i;
            assert(!o2n_config_save(&next, MAIN));
            fail_move = 0;
            verify_old();
            if (i < 8) {
                stop_after_move(i, false);
                verify_old();
            }
            if (i < 6) {
                stop_after_move(i, true);
                verify_old();
            }
        }
    }
    /* The second publication fails, then undo fails twice. The record is
       retained, and no partial configuration is returned to the caller. */
    moves = 0;
    fail_move = 7;
    fail_undo = 8;
    assert(!o2n_config_save(&next, MAIN));
    fail_move = 0;
    fail_undo = 10;
    assert(!o2n_config_load(&check, MAIN));
    assert(config_exists(MAIN PAIR_PENDING, true) == 1);
    fail_undo = 0;
    verify_old();
    stop_after_move(6, false);
    assert(o2n_config_save(&next, MAIN));
    write_text(MAIN, "fps_limit = 40\ntexture_size = 512\n");
    assert(o2n_config_load(&check, MAIN) && check.fps_limit == 40 && check.texture_size == 512);
    assert(o2n_config_reset(&check, NULL, MAIN));
    write_text(EXT ".bak", "texture_size = 256\n");
    stop_after_move(3, false);
    assert(o2n_config_load(&check, MAIN));
    assert(!config_exists(EXT, false) && config_exists(EXT ".bak", false) == 1);
    stop_after_move(2, false);
    assert(o2n_config_reset(&check, NULL, MAIN));
    assert(!config_exists(EXT ".bak", false));
    puts("settings: staging, all move failures, interrupted save/reset and repeated undo passed");
    return 0;
}
