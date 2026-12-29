#include <assert.h>
#include <string.h>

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
        const O2nPatchArea *a = NULL;
        for (unsigned j = 0; j < l->area_count; j++) {
            const O2nPatchArea *p = &l->area[j];
            uint64_t end = m->offset + m->hdr.seg[0].size;
            if (p->offset + p->size <= m->offset + O2N_BRANCH_REACH &&
                end < p->offset + O2N_BRANCH_REACH) {
                a = p;
                break;
            }
        }
        assert(a);
        assert(!((m->offset | a->offset | a->size) & 4095));
        assert(a->offset + a->size <= l->total_size);
        assert(m->offset + m->size <= l->total_size);
        for (unsigned j = 0; j < l->area_count; j++) {
            const O2nPatchArea *p = &l->area[j];
            assert(p->offset >= m->offset + m->size || p->offset + p->size <= m->offset);
        }
        for (unsigned end = 0; end < 2; end++) {
            const uint64_t site = m->offset + (end ? m->hdr.seg[0].size - 4 : 0);
            const uint64_t stub = a->offset + (end ? 0 : a->size - 4);
            uint32_t word;
            assert(o2n_patch_branch(site, stub, false, &word));
            assert(o2n_patch_branch(stub, site + 4, false, &word));
            uint32_t svc = 0xd4000001, buf[64];
            O2nRewriteStats st;
            char err[128];
            O2nRewriteTarget t = {
                .text = &svc, .text_words = 1,
                .text_addr = site,
                .patch = buf, .patch_cap = 64,
                .patch_addr = a->offset + (end ? 0 : a->size - sizeof(buf)),
            };
            assert(!o2n_rewrite_apply(&t, &opt, &st, err, sizeof(err)));
            assert((svc >> 26) == 5 && t.patch_used);
        }
    }
}

static void check_cave(void)
{
    O2nArenaLayout l = {0};
    add(&l, 0x1000, 0x9800000, 0);
    add(&l, 0x1000, 0x2000, 0);
    strcpy(l.mod[0].name, "main");
    strcpy(l.mod[1].name, "sdk");
    o2n_layout_finish(&l, 64);
    assert(l.area_count == 2);
    O2nRewriteTarget targets[2] = {
        {.patch_cap = l.area[0].size / 4, .patch_used = 1, .next = &targets[1]},
        {.patch_cap = l.area[1].size / 4},
    };
    O2nCode code = {0};
    O2nPatch entry;
    char err[128];
    assert(o2n_patch_parse("sdk+0x100 0x0 b:cave+0x0", &entry));
    assert(o2n_layout_cave(&l, targets, 16, &code, &entry, 1, err, sizeof(err)) == &targets[1]);
    assert(targets[0].patch_used == 1);
    assert(o2n_code_parse("cave+0x4 b:main+0x0", &code));
    assert(!o2n_layout_cave(&l, targets, 16, &code, &entry, 1, err, sizeof(err)));
    assert(strstr(err, "no common patch cave"));
    assert(o2n_layout_cave(&l, targets, 16, &code, NULL, 0, err, sizeof(err)) == targets);
    assert(targets[0].patch_used == 4);
}

int main(void)
{
    /* A large main module followed by two smaller libraries. */
    O2nArenaLayout l = {0};
    add(&l, 0x2040, 0x20000, 70);
    add(&l, 0x5638120, 0x9700000, 2708304);
    add(&l, 0x1843f0, 0x270000, 3648);
    add(&l, 0x776a70, 0xf00000, 38024);
    o2n_layout_finish(&l, 1290);
    assert(l.area_count == 2 && !l.far_bytes);
    check(&l);

    /* A middle module too far from either arena boundary. */
    l = (O2nArenaLayout){0};
    for (unsigned i = 0; i < 3; i++) {
        add(&l, 64u << 20, 150u << 20, 1000);
    }
    o2n_layout_finish(&l, 1290 + 32);
    assert(l.area_count == 3 && !l.far_bytes);
    check(&l);
    /* A return from the prefix to the word after the final site would
       land exactly 128 MiB forward. The suffix must cover that site. */
    l = (O2nArenaLayout){0};
    add(&l, O2N_BRANCH_REACH - 0x4000, O2N_BRANCH_REACH, 0);
    o2n_layout_finish(&l, 0);
    assert(l.area_count == 2 && !l.far_bytes);
    uint32_t word;
    uint64_t end = l.mod[0].offset + l.mod[0].hdr.seg[0].size;
    assert(o2n_patch_branch(end - 4, l.area[0].offset, false, &word));
    assert(!o2n_patch_branch(l.area[0].offset, end, false, &word));
    assert(o2n_patch_branch(l.area[1].offset, end, false, &word));
    check_cave();
    return 0;
}
