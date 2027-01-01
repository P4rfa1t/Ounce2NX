"""Exercise the gate's actual SVC table and invocation with a mock kernel."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


class MemoryPin(unittest.TestCase):
    @unittest.skipUnless(shutil.which('gcc'), 'needs host gcc')
    def test_persistent_memory_svc(self):
        root = Path(__file__).resolve().parents[1]
        gate = (root / 'src/runtime/gate.c').read_text(encoding='utf-8')

        def section(start, end):
            return gate[gate.index(start):gate.index(end, gate.index(start))]

        code = '''
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <assert.h>
#include "o2n/commit.h"
#define O2N_ARRAY_SIZE(x) (sizeof(x) / sizeof(x[0]))
static struct { bool lazy; } g_o2n_gate = {true};
typedef struct { uint64_t base, arena; } O2nZram;
static O2nZram g_o2n_zram = {0x10000, 0x50000};
typedef struct { uint8_t svc; int8_t addr, size; uint16_t unit; bool attr; } LazyArg;
static unsigned held, pins, rc, refuse, calls;
static bool phys_lock(int budget)
{
    assert(!held && budget > 0);
    held = !refuse;
    return held;
}
static void phys_unlock(void) { assert(held); held = 0; }
static void o2n_svc_invoke(uint64_t *r, unsigned n)
{
    assert(held && n);
    calls++;
    r[0] = rc;
}
static void o2n_zram_pin(O2nZram *z, uint64_t addr, uint64_t size)
{
    assert(held && z && addr == 0x20000 && size == 4096);
    pins++;
}
'''
        code += section('static const LazyArg k_lazy_args', 'static uint32_t g_lazy_fail_logged')
        code += section('static bool svc_needs_pin', 'static uint32_t gate_gb_attempt')
        code += section('static void invoke_memory_svc', 'static void limited_call')
        code += '''
int main(void)
{
    unsigned count = 0;
    for (unsigned i = 0; i < O2N_ARRAY_SIZE(k_lazy_args); i++) {
        const LazyArg *a = k_lazy_args + i;
        if (!svc_needs_pin(a->svc)) continue;
        count++;
        assert(a->size >= 0 && a->unit == 1 && a->attr);
        uint64_t args[8] = {0}, r[8] = {0};
        args[a->addr] = 0x20000;
        args[a->size] = 4096;
        pins = calls = 0;
        refuse = 1;
        invoke_memory_svc(a->svc, args, r);
        assert(!pins && !held && !calls && r[0] == O2N_COMMIT_RC_LOCK);
        refuse = 0;
        rc = 7;
        invoke_memory_svc(a->svc, args, r);
        assert(!pins && !held && calls == 1 && r[0] == 7);
        rc = 0;
        invoke_memory_svc(a->svc, args, r);
        assert(pins == 1 && !held && calls == 2 && !r[0]);
        rc = 5;
        invoke_memory_svc(a->svc, args, r);
        assert(pins == 1 && !held && calls == 3);
    }
    assert(count == 5);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'memory-pin.exe'
            subprocess.run(['gcc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', root / 'include',
                            '-x', 'c', '-', '-o', exe], input=code.encode(), check=True)
            subprocess.run([exe], check=True)
