/* The lines the graphics service thread hands to the supervisor for the shader
 * lists (o2n/linering.h): a ring that takes lines whole, in order, across its
 * end, from another thread. Built by tests/test_linering.py. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/linering.h"

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            printf("%s:%d: %s\n", __FILE__, __LINE__, #x);                                         \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static void ring_one_thread(void)
{
    char mem[64];
    O2nLineRing r = {.buf = mem, .size = sizeof(mem)};
    const char *a, *b;
    uint32_t an, bn;
    CHECK(o2n_linering_peek(&r, &a, &an, &b, &bn) == 0 && !an && !bn);
    CHECK(o2n_linering_put(&r, "0123456789abcdef0123456789abcdef0123456789\n", 43));
    CHECK(!o2n_linering_put(&r, "0123456789abcdef0123456\n", 24)); /* 21 free: dropped whole */
    CHECK(r.dropped == 1 && r.lines == 1);
    CHECK(o2n_linering_peek(&r, &a, &an, &b, &bn) == 43 && an == 43 && !bn && a == mem);
    o2n_linering_take(&r, 43);
    /* Across the end: two spans, in order. */
    CHECK(o2n_linering_put(&r, "zyxwvutsrqponmlkjihgfedcba\n", 27));
    CHECK(o2n_linering_peek(&r, &a, &an, &b, &bn) == 27 && an == 21 && bn == 6);
    char got[32];
    memcpy(got, a, an);
    memcpy(got + an, b, bn);
    CHECK(!memcmp(got, "zyxwvutsrqponmlkjihgfedcba\n", 27));
    o2n_linering_take(&r, 27);
    CHECK(o2n_linering_put(&r, mem, 0) && o2n_linering_peek(&r, &a, &an, &b, &bn) == 0);
    O2nLineRing none = {0};
    CHECK(!o2n_linering_put(&none, "x\n", 2) && none.dropped == 1); /* no buffer */
}

/* A writer thread puts numbered lines while this one takes them: every line
   arrives whole and in order, or was counted as dropped. */
static O2nLineRing g_r;
static char g_mem[256];
#define LINES 200000u

static void *writer(void *arg)
{
    (void)arg;
    for (uint32_t i = 0; i < LINES; i++) {
        char line[16];
        int n = snprintf(line, sizeof(line), "%08x\n", i);
        (void)o2n_linering_put(&g_r, line, (uint32_t)n);
    }
    return NULL;
}

static void ring_two_threads(void)
{
    g_r = (O2nLineRing){.buf = g_mem, .size = sizeof(g_mem)};
    pthread_t t;
    CHECK(pthread_create(&t, NULL, writer, NULL) == 0);
    char line[9];
    uint32_t have = 0, got = 0, last = 0;
    bool any = false, done = false;
    while (!done) {
        done = __atomic_load_n(&g_r.lines, __ATOMIC_ACQUIRE) +
                   __atomic_load_n(&g_r.dropped, __ATOMIC_ACQUIRE) ==
               LINES;
        const char *a, *b;
        uint32_t an, bn;
        uint32_t n = o2n_linering_peek(&g_r, &a, &an, &b, &bn);
        for (uint32_t i = 0; i < n; i++) {
            line[have++] = i < an ? a[i] : b[i - an];
            if (have == 9) {
                CHECK(line[8] == '\n');
                line[8] = 0;
                uint32_t v = (uint32_t)strtoul(line, NULL, 16);
                CHECK(!any || v > last);
                any = true;
                last = v;
                got++;
                have = 0;
            }
        }
        o2n_linering_take(&g_r, n);
    }
    pthread_join(t, NULL);
    CHECK(!have && got == g_r.lines && got + g_r.dropped == LINES && got > 0);
}

int main(void)
{
    O2nLineRing empty = {0};
    const char *a, *b;
    uint32_t an, bn;
    CHECK(!o2n_linering_put(NULL, "x", 1));
    CHECK(!o2n_linering_put(&empty, NULL, 1));
    CHECK(!o2n_linering_peek(&empty, &a, &an, &b, &bn) && !a && !b && !an && !bn);
    o2n_linering_take(&empty, 1);
    CHECK(!empty.tail);
    ring_one_thread();
    ring_two_threads();
    printf("linering: ok\n");
    return 0;
}
