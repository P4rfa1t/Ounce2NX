/* include/o2n/staledesc.h against a plain list of what is registered where. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/staledesc.h"

#define IDS 600u
#define TPS 2u
static O2nStaleDesc g_s;
static uint8_t g_mem[TPS][IDS * 32];
static uint32_t g_has[IDS], g_at[IDS]; /* the memory pool and texture pool of an id's last texture */
static uint32_t g_errors;

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            printf("line %d: %s\n", __LINE__, #x);                                                 \
            g_errors++;                                                                            \
        }                                                                                          \
    } while (0)

typedef struct {
    uint32_t n;
    bool hit[TPS][IDS];
} Put;

static void put(void *ctx, uint32_t tp_slot, uint8_t *desc)
{
    Put *p = ctx;
    const uint32_t t = tp_slot - 100u;
    CHECK(t < TPS);
    const uint64_t off = (uint64_t)(desc - g_mem[t]);
    CHECK(off % 32 == 0 && off / 32 < IDS);
    CHECK(!p->hit[t][off / 32]);
    p->hit[t][off / 32] = true;
    p->n++;
}

int main(void)
{
    static Put p;
    srand(7);
    for (uint32_t i = 0; i < 200000; i++) {
        const uint32_t id = (uint32_t)rand() % IDS, t = (uint32_t)rand() % TPS,
                       pool = 1 + (uint32_t)rand() % 40;
        if (rand() % 50) {
            o2n_sd_note(&g_s, 100 + t, 9, 0x40, g_mem[t], id, pool);
            g_has[id] = pool;
            g_at[id] = t;
            continue;
        }
        memset(&p, 0, sizeof(p));
        const uint32_t n = o2n_sd_mem_gone(&g_s, pool, put, &p);
        uint32_t want = 0;
        for (uint32_t k = 0; k < IDS; k++) {
            if (g_has[k] == pool) {
                CHECK(p.hit[g_at[k]][k]);
                g_has[k] = 0;
                want++;
            }
        }
        CHECK(n == want && p.n == want);
        CHECK(o2n_sd_mem_gone(&g_s, pool, put, &p) == 0);
        if (!(rand() % 40)) { /* a texture pool goes: nothing is written into it later */
            o2n_sd_texpool_gone(&g_s, 100 + t, 0x40);
            for (uint32_t k = 0; k < IDS; k++) {
                g_has[k] = g_at[k] == t ? 0 : g_has[k];
            }
        }
    }
    /* The memory pool that holds a texture pool goes. */
    o2n_sd_note(&g_s, 100, 9, 0x40, g_mem[0], 5, 7);
    memset(&p, 0, sizeof(p));
    CHECK(o2n_sd_mem_gone(&g_s, 100, put, &p) == 0);
    CHECK(o2n_sd_mem_gone(&g_s, 7, put, &p) == 0 || !p.hit[0][5]);
    /* The ends: the last memory pool slot and descriptor, and past them. */
    static uint8_t big[2];
    memset(&g_s, 0, sizeof(g_s));
    o2n_sd_note(&g_s, 3, 1, 0, big, O2N_SD_IDS, 8);
    o2n_sd_note(&g_s, 3, 1, 0, big, 1, O2N_SD_MEMPOOLS + 1);
    CHECK(g_s.top == 0);
    o2n_sd_note(&g_s, 100, 1, 0, g_mem[0], 3, O2N_SD_MEMPOOLS);
    memset(&p, 0, sizeof(p));
    CHECK(o2n_sd_mem_gone(&g_s, O2N_SD_MEMPOOLS, put, &p) == 1 && p.hit[0][3]);
    CHECK(o2n_sd_mem_gone(&g_s, 0, put, &p) == 0);
    /* More texture pools than it follows: those are left alone. */
    for (uint32_t i = 0; i < O2N_SD_TEXPOOLS + 3; i++) {
        o2n_sd_note(&g_s, 100, 1, 0x1000 * i, g_mem[0], 10 + i, 20);
    }
    memset(&p, 0, sizeof(p));
    CHECK(o2n_sd_mem_gone(&g_s, 20, put, &p) == O2N_SD_TEXPOOLS);
    if (!g_errors) {
        printf("staledesc passed\n");
    }
    return g_errors != 0;
}