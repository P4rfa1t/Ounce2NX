#!/usr/bin/env python3
"""Exercise the native stall report's pause budget without a Switch."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    stall = (ROOT / 'src/runtime/stall.c').read_text(encoding='utf-8')
    start = stall.index('static bool report_pause(void)')
    end = stall.index('\n/* The report\'s body', start)
    source = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

typedef uint64_t u64;
static u64 clock, sleep_ns = 1000000;
static unsigned attempts, waits, release_on;
static bool locked;

static bool o2n_pause_try(void)
{
    attempts++;
    if (locked) {
        return false;
    }
    return locked = true;
}

static u64 armGetSystemTick(void) { return clock; }
static u64 armNsToTicks(u64 ns) { return ns; }

static void svcSleepThread(u64 ns)
{
    assert(ns == 1000000 && ++waits <= 50);
    clock += sleep_ns;
    if (waits == release_on) {
        locked = false;
    }
}
''' + stall[start:end] + r'''

int main(void)
{
    assert(report_pause() && locked && attempts == 1 && !waits);

    attempts = 0;
    release_on = 3;
    clock = UINT64_MAX - 2500000;
    assert(report_pause() && locked && attempts == 4 && waits == 3);

    attempts = waits = 0;
    release_on = 0;
    assert(!report_pause() && locked && attempts == 50 && waits == 50);

    attempts = waits = 0;
    release_on = 1;
    sleep_ns = 50000000;
    assert(!report_pause() && !locked && attempts == 1 && waits == 1);
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix='o2n-stall-pause-') as tmp:
        c = Path(tmp) / 'report_pause.c'
        app = Path(tmp) / ('report_pause.exe' if os.name == 'nt' else 'report_pause')
        c.write_bytes(source.encode())
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=undefined', '-fno-sanitize-recover=undefined', c, '-o', app],
                       check=True)
        subprocess.run([app], check=True)
    print('Native stall pause C11/UBSan test passed')


if __name__ == '__main__':
    main()
