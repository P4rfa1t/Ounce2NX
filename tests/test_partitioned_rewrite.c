/* Link with runtime/{layout,rewrite}.c and common/{nso,codec,util,patch,log}.c. */
#include "o2n/layout.h"
#include "o2n/rewrite.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static uint64_t dest(uint64_t pc, uint32_t branch)
{
    assert(branch >> 26 == 5);
    return pc + ((int32_t)(branch << 6) >> 4);
}

int main(void)
{
    const uint32_t reach = 1u << 27, lse = 0xb8210043;
    O2nNsoHeader h = {0};
    h.seg[0].size = h.seg[1].mem_off = h.seg[2].mem_off = reach - 4096;
    O2nArenaLayout l = {0};
    o2n_layout_add(&l, "wide", &h);
    O2nModuleLayout *m = &l.mod[0];
    size_t step = o2n_rewrite_stub_words(lse, NULL);
    m->patch_words = 4 * step;
    assert(o2n_layout_plan(&l, 0, 0) && m->partitioned && l.patch_count == 1);
    size_t cap = l.patch[0].size / 4, n = h.seg[0].size / 4;
    uint32_t *text = calloc(n, 4), *patch = calloc(cap, 4);
    assert(text && patch);
    /* Last reachable return, then three runs exactly at the old limit. */
    uint32_t edge = (reach - m->offset) / 4 - 1;
    uint32_t pos[] = {edge - 1, edge, edge + step, edge + 2 * step};
    uint32_t sites[4];
    char err[160];
    O2nRewriteStats st = {0};
    for (int cached = 0; cached <= 1; cached++) {
        O2nRewriteTarget t = {text, n, m->offset, patch, cap, 0, 0, NULL, 0};
        for (unsigned i = 0; i < 4; i++) {
            text[pos[i]] = lse;
            sites[i] = pos[i] | (O2N_SITE_LSE << O2N_SITE_SHIFT);
        }
        assert(!o2n_rewrite_partitioned(&t, NULL, &st, cached ? sites : NULL,
                                        cached ? 4 : n, err, sizeof(err)));
        assert(t.patch_used == 4 * step);
        for (unsigned i = 0; i < 4; i++) {
            uint64_t pc = m->offset + pos[i] * 4;
            size_t last = (i + 1) * step - 1;
            assert(dest(pc, text[pos[i]]) == i * step * 4);
            assert(dest(last * 4, patch[last]) == pc + 4);
        }
    }
    /* Without preceding stubs, the return at exactly +128 MiB fails. */
    O2nRewriteTarget bad = {text, n, m->offset, patch, cap, 0, 0, NULL, 0};
    text[edge] = lse;
    assert(o2n_rewrite_partitioned(&bad, NULL, &st, sites + 1, 1, err, sizeof(err)) < 0);
    assert(strstr(err, "text+0x") && strstr(err, "span 0x8000000") && strstr(err, "patch+0x0"));
    assert(text[edge] == lse && !bad.patch_used);
    free(text);
    free(patch);
    return 0;
}
