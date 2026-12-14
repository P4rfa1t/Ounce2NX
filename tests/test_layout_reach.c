#include <assert.h>

#include "o2n/layout.h"
#include "o2n/rewrite.h"

static void add(O2nArenaLayout *l, uint32_t text, uint32_t image, uint64_t words)
{
    O2nNsoHeader h = {0};
    h.seg[0].size = text;
    h.seg[1].mem_off = h.seg[2].mem_off = (text + 4095) & ~4095u;
    h.bss_size = image - h.seg[2].mem_off;
    o2n_layout_add(l, "module", &h);
    l->mod[l->count - 1].patch_words = words;
}

/* Exercise the real branch emitter at both extremes without allocating a
   game-sized image. Every intermediate displacement lies between these. */
static void check(const O2nArenaLayout *l)
{
    const O2nRewriteOptions opt = {.gate_entry = 0x100000};
    for (unsigned i = 0; i < l->count; i++) {
        const O2nModuleLayout *m = &l->mod[i];
        assert(m->patch_area < l->patch_count);
        const O2nPatchArea *a = &l->patch[m->patch_area];
        assert(!((m->offset | a->offset | a->size) & 4095));
        assert(a->offset + a->size <= l->total_size);
        assert(m->offset + m->size <= l->total_size);
        for (unsigned j = 0; j < l->patch_count; j++) {
            const O2nPatchArea *p = &l->patch[j];
            assert(p->offset >= m->offset + m->size || p->offset + p->size <= m->offset);
        }
        for (unsigned end = 0; end < 2; end++) {
            uint32_t svc = 0xd4000001, buf[64];
            O2nRewriteStats st;
            char err[128];
            O2nRewriteTarget t = {
                .text = &svc, .text_words = 1,
                .text_addr = m->offset + (end ? m->hdr.seg[0].size - 4 : 0),
                .patch = buf, .patch_cap = 64,
                .patch_addr = a->offset + (end ? 0 : a->size - sizeof(buf)),
            };
            assert(!o2n_rewrite_apply(&t, &opt, &st, err, sizeof(err)));
            assert((svc >> 26) == 5 && t.patch_used);
        }
    }
}

int main(void)
{
    /* A large main module followed by two smaller libraries. */
    O2nArenaLayout l = {0};
    add(&l, 0x2040, 0x20000, 70);
    add(&l, 0x5638120, 0x9700000, 2708304);
    add(&l, 0x1843f0, 0x270000, 3648);
    add(&l, 0x776a70, 0xf00000, 38024);
    assert(o2n_layout_finish(&l, 1290, 0));
    assert(l.patch_count == 2 && l.total_size == 0xb319000);
    check(&l);

    /* A middle module too far from either arena boundary. */
    l = (O2nArenaLayout){0};
    for (unsigned i = 0; i < 3; i++) {
        add(&l, 64u << 20, 150u << 20, 1000);
    }
    assert(o2n_layout_finish(&l, 1290, 32));
    assert(l.patch_count == 3);
    check(&l);
    return 0;
}
