"""Run production queue and Flush code against a paused SDK signal."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(sys.platform.startswith('linux') and shutil.which('gcc'), 'Linux pthreads')
class Flush(unittest.TestCase):
    def test_delivery(self):
        code = (ROOT / 'src/runtime/movie.c').read_text()
        def section(a, b):
            return code[code.index(a):code.index(b, code.index(a))]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'flush'
            source = PRE + section('void o2n_movie_post(', 'static bool notifier_up')
            source += section('static void events_mute(', 'static void events_drop(')
            source += section('static uint32_t hk_flush(', '/* --- input') + POST
            subprocess.run(['gcc', '-std=c11', '-Werror', '-Wall', '-Wextra', '-pthread',
                            '-Iinclude', 'src/common/movie_core.c', '-x', 'c', '-', '-o', exe],
                           input=source.encode(), check=True, cwd=ROOT)
            subprocess.run([exe], timeout=10, check=True)


PRE = r"""
#include <pthread.h>
#include <assert.h>
#include <stdatomic.h>
#include <sched.h>
#include "o2n/movie_core.h"
#define MV_MAX_DEC 2
#define O2N_INFO(...) ((void)0)
#define O2N_ERR(...) ((void)0)
#define once(d,b) 0
#define trace(d,b) 0
#define request(d,r) ((void)0)
#define svcSignalToAddress(...) ((void)0)
#define svcWaitForAddress(a,b,c,d) do { (void)(c); (void)(d); return; } while (0)
#define svcSleepThread(n) sched_yield()
#define o2n_spin_lock pthread_mutex_lock
#define o2n_spin_unlock pthread_mutex_unlock
#define o2n_movie_now() 100u
typedef int32_t s32;
typedef struct { unsigned key, epoch; bool fmt_delivered; pthread_mutex_t lk; O2nMvCore c; } O2nMovieDec;
static struct { O2nMovieDec dec[2]; } g_o2n_movie;
static pthread_mutex_t g_dq_lk = PTHREAD_MUTEX_INITIALIZER;
static O2nMvDefer g_dq;
static O2nMovieDec *g_sig_dec;
static unsigned g_dq_seq;
static atomic_int entered, release_signal, flushed, count;
static O2nMovieDec *dec_of(void **self) { return *self; }
static void deliver(O2nMovieDec *d, int ev) {
    assert(d && !ev);
    entered = 1;
    while (!release_signal) sched_yield();
    ++count;
}
"""
POST = r"""
static void *notify(void *p) { notifier_main(p); return NULL; }
static void *flush(void *p) { assert(!hk_flush(p)); flushed = 1; return NULL; }
int main(void) {
    O2nMovieDec *d = g_o2n_movie.dec;
    void *self = d;
    pthread_mutex_init(&d->lk, NULL);
    d->key = d->epoch = 1;
    d->c.started = true;
    o2n_movie_post(d, 1, 0, 0);
    pthread_t a, b;
    assert(!pthread_create(&a, NULL, notify, NULL));
    while (!entered) sched_yield();
    assert(!pthread_create(&b, NULL, flush, &self));
    for (;;) {
        pthread_mutex_lock(&d->lk);
        int muted = !(d->epoch & 1);
        pthread_mutex_unlock(&d->lk);
        if (muted) break;
    }
    assert(!flushed);
    release_signal = 1;
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    assert(count == 1 && flushed && d->c.started);
    assert(!hk_flush(&self));
    d->epoch |= 1;
    o2n_movie_post(d, 1, 0, 0);
    assert(!g_dq.n);
    o2n_movie_post(d, d->epoch, 0, 0);
    notifier_main(NULL);
    assert(count == 2);
    events_mute(d, true);
    assert(!d->c.started && !g_sig_dec);
}
"""
