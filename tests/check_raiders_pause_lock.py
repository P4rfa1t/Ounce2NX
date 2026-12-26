#!/usr/bin/env python3
"""Run the C11/UBSan pause-lock test against a generated Raiders reference tree."""
import argparse
from pathlib import Path
import subprocess
import tempfile


MOCKS = r"""
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "o2n/reclaim.h"

static uint64_t tick;
static unsigned sleeps, release_at;
static uint64_t sleep_ms = 1;

static uint64_t armGetSystemTick(void)
{
    return tick;
}

static uint64_t armNsToTicks(uint64_t ns)
{
    assert(ns % 1000000ull == 0);
    return ns / 1000000ull * 19200ull;
}

static void svcSleepThread(int64_t ns)
{
    assert(ns == 1000000);
    assert(++sleeps <= 500);
    assert(strcmp(o2n_pause_owner(), "reclaim") == 0);
    tick += sleep_ms * 19200ull;
    if (release_at && sleeps == release_at) {
        o2n_pause_unlock();
    }
}
"""

CASES = r"""
int main(void)
{
    assert(strcmp(o2n_pause_owner(), "none") == 0);
    assert(o2n_pause_trylock_ms(0, "report"));
    assert(strcmp(o2n_pause_owner(), "report") == 0);
    o2n_pause_unlock();
    assert(strcmp(o2n_pause_owner(), "none") == 0);

    o2n_pause_lock_as("reclaim");
    assert(strcmp(o2n_pause_owner(), "reclaim") == 0);
    assert(!o2n_pause_trylock_ms(0, "gap_sample"));
    assert(sleeps == 0);
    assert(!o2n_pause_trylock_ms(500, "report"));
    assert(sleeps == 500 && tick == 500ull * 19200);
    assert(strcmp(o2n_pause_owner(), "reclaim") == 0);
    o2n_pause_unlock();

    o2n_pause_lock_as("reclaim");
    sleeps = 0;
    release_at = 4;
    assert(o2n_pause_trylock_ms(500, "prof_tick"));
    assert(sleeps == 4);
    assert(strcmp(o2n_pause_owner(), "prof_tick") == 0);
    o2n_pause_unlock();

    /* A release exactly at the deadline must not acquire on a late retry. */
    o2n_pause_lock_as("reclaim");
    sleeps = 0;
    release_at = 1;
    sleep_ms = 500;
    assert(!o2n_pause_trylock_ms(500, "play_tick"));
    assert(sleeps == 1);
    assert(strcmp(o2n_pause_owner(), "none") == 0);
    assert(o2n_pause_trylock_ms(0, "play_tick"));
    o2n_pause_unlock();

    /* Unsigned elapsed-tick subtraction also works across wraparound. */
    o2n_pause_lock_as("reclaim");
    tick = UINT64_MAX - 100;
    sleeps = release_at = 0;
    sleep_ms = 1;
    assert(!o2n_pause_trylock_ms(3, "prof_start"));
    assert(sleeps == 3);
    assert(strcmp(o2n_pause_owner(), "reclaim") == 0);
    o2n_pause_unlock();

    o2n_pause_lock();
    assert(strcmp(o2n_pause_owner(), "unknown") == 0);
    o2n_pause_unlock();
    assert(strcmp(o2n_pause_owner(), "none") == 0);
    return 0;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('reference', type=Path)
    parser.add_argument('--cc', default='gcc')
    args = parser.parse_args()
    source = (args.reference / 'src/runtime/reclaim.c').read_text(encoding='utf-8')
    state = source[source.index('static uint32_t g_pause_lock;'):
                   source.index('static bool g_ready;')]
    methods = source[source.index('void o2n_pause_lock_as('):
                     source.index('static uint64_t free_bytes(void)')]
    with tempfile.TemporaryDirectory() as tmp:
        test = Path(tmp) / 'pause_lock.c'
        binary = Path(tmp) / 'pause_lock'
        test.write_bytes((MOCKS + state + methods + CASES).encode('utf-8'))
        subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=undefined', '-fno-sanitize-recover=undefined',
                        '-I', str(args.reference / 'include'), str(test),
                        '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True, timeout=10)
    print('Raiders pause lock C11/UBSan test passed')


if __name__ == '__main__':
    main()
