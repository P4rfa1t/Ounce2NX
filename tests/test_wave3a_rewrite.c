/* Build with -DO2N_TEST_WORKERS -pthread, runtime/{rewrite,rewrite_cache}.c
   and common/{codec,util}.c. */
#include "o2n/rewrite_cache.h"
#include <assert.h>
#include <pthread.h>
#include <string.h>

static bool fail;
static unsigned runs;
static O2nScanWorker work;

static void *worker(void *arg)
{
    work(arg);
    return NULL;
}

bool o2n_scan_workers(O2nScanWorker scan, void *args[3])
{
    runs++;
    pthread_t threads[2];
    work = scan;
    assert(!pthread_create(&threads[0], NULL, worker, args[0]));
    if (!fail) {
        assert(!pthread_create(&threads[1], NULL, worker, args[1]));
        scan(args[2]);
        assert(!pthread_join(threads[1], NULL));
    }
    assert(!pthread_join(threads[0], NULL));
    return !fail;
}

enum { WORDS = 3 * 100 * 1024 + 13, CAP = 65536 };
static uint32_t text[WORDS], copy[WORDS], a[CAP], b[CAP];
static O2nArenaLayout layout;
static O2nRewriteCache parallel, serial;
static O2nRewriteOptions opt = {.scale_ticks = true, .gate_entry = 0x1234, .pacga_entry = 0x5678};

static void compare(bool valid)
{
    fail = false;
    assert(o2n_plan_scan(&parallel, &layout, (uint8_t *)text, &opt) == valid);
    fail = true; /* creation failure after one worker started */
    assert(o2n_plan_scan(&serial, &layout, (uint8_t *)text, &opt) == valid);
    O2nRewritePlan *p = &parallel.mod[0], *s = &serial.mod[0];
    assert(p->count == s->count && parallel.total == serial.total);
    assert(!memcmp(&p->stats, &s->stats, sizeof(p->stats)));
    assert(!memcmp(p->sites, s->sites, p->count * sizeof(uint32_t)));
    for (unsigned i = 1; i < p->count; i++) {
        assert((p->sites[i - 1] & O2N_SITE_MASK) < (p->sites[i] & O2N_SITE_MASK));
    }
}

int main(void)
{
    layout.count = 1;
    layout.mod[0].hdr.seg[0].size = sizeof(text);
    const uint32_t insns[] = {0xd4000421, 0xf8200022, 0xd53be020, 0xd65f0bff, 0x9ac23020};
    for (unsigned i = 0; i < WORDS; i++) {
        text[i] = i % 199 ? 0xd503201f : insns[i % 5];
    }
    text[102399] = text[102400] = text[204800] = text[WORDS - 1] = insns[1];
    text[204799] = 0xd4000fe1;
    text[102401] = text[204801] = 0xf8200400;
    compare(false);
    assert(parallel.mod[0].stats.first_unsupported_off == 102401 * 4);
    text[102401] = text[204801] = insns[2];
    compare(true);
    assert(runs == 4);
    memcpy(copy, text, sizeof(text));
    O2nRewriteTarget x = {text, WORDS, 0x10000000, a, CAP, 0, 0x17800000, NULL, 0};
    O2nRewriteTarget y = {copy, WORDS, x.text_addr, b, CAP, 0, x.patch_addr, NULL, 0};
    O2nRewritePlan *p = &parallel.mod[0];
    char err[160];
    O2nRewriteStats st;
    size_t bound = p->stats.patch_words;
    assert(!o2n_rewrite_planned(&x, &opt, &p->stats, p->sites, p->count, err, sizeof(err)));
    assert(!o2n_rewrite_apply(&y, &opt, &st, err, sizeof(err)));
    assert(x.patch_used == y.patch_used && x.patch_used <= bound);
    assert(!memcmp(text, copy, sizeof(text)) && !memcmp(a, b, sizeof(a)));
    size_t next = 0;
    for (unsigned i = 0; i < p->count; i++) {
        if (p->sites[i] >> O2N_SITE_SHIFT == O2N_SITE_LSE) {
            unsigned k = p->sites[i] & O2N_SITE_MASK;
            assert(x.text_addr + 4 * k + 4 * (text[k] & 0x3ffffff) == x.patch_addr + 4 * next);
            next += o2n_rewrite_stub_words(insns[1], &opt);
        }
    }
    assert(next);
    o2n_plan_free(&parallel);
    o2n_plan_free(&serial);
    puts("Wave 3A rewrite tests passed");
}
