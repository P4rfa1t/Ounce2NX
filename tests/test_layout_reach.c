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

static void check_cave(void)
{
    /* Reproduce the two areas from Elliot's boot with synthetic budgets.
       The load-time main offset grows by the size of the prefix. */
    O2nArenaLayout l = {0};
    add(&l, 0x2000, 0x20000, 0);
    add(&l, 0x6100000, 0x9710000, 0x56f000 / 4);
    add(&l, 0x100000, 0x140000, 0);
    add(&l, 0x800000, 0xff0000, 0x1a000 / 4);
    strcpy(l.mod[1].name, "main");
    strcpy(l.mod[3].name, "sdk");
    const uint32_t bytes = 0x448;
    assert(o2n_layout_plan(&l, 0, bytes / 4 + 4));
    assert(l.patch_count == 2 && l.cave_area == 1);
    assert(l.patch[0].offset == 0 && l.patch[0].size == 0x573000);
    assert(l.patch[1].offset == 0xadd3000 && l.patch[1].size == 0x1f000);
    assert(l.mod[1].offset == 0x593000);
    check(&l);
    O2nRewriteTarget targets[2] = {
        {.patch_cap = l.patch[0].size / 4, .patch_used = 0x56f000 / 4 + 1},
        {.patch_cap = l.patch[1].size / 4, .patch_used = 0x19740 / 4},
    };
    char err[160];
    O2nCode code = {0};
    assert(o2n_code_parse("cave+0x364 bl:main+0x6000000", &code));
    assert(o2n_layout_cave(&l, targets, bytes, &code, NULL, 0, err, sizeof(err)));
    assert(l.cave_area == 1); /* either works, keep the original */

    /* Even with the entry patch disabled, all code lines must encode. */
    assert(o2n_code_parse("cave+0x414 b:main+0x1f0baac", &code));
    uint32_t word;
    assert(!o2n_patch_branch(l.patch[1].offset + 0x19740 + 0x414,
                             l.mod[1].offset + 0x1f0baac, false, &word));
    assert(o2n_layout_cave(&l, targets, bytes, &code, NULL, 0, err, sizeof(err)));
    assert(l.cave_area == 0 && targets[0].patch_used * 4 == 0x56f010);
    assert(targets[1].patch_used * 4 == 0x19740);
    assert(o2n_patch_branch(0x56f010 + 0x414, l.mod[1].offset + 0x1f0baac, false, &word));
    assert(o2n_patch_branch(0x56f010 + 0x364, l.mod[1].offset + 0x6000000, true, &word));

    /* An active entry can constrain placement in the opposite direction.
       Never split local branches or literals across two distant areas. */
    O2nPatch entry;
    assert(o2n_patch_parse("sdk+0x100 0x0 b:cave+0x410", &entry));
    assert(!o2n_layout_cave(&l, targets, bytes, &code, &entry, 1, err, sizeof(err)));
    assert(l.cave_area == 0 && strstr(err, "no common patch cave"));
    code = (O2nCode){0};
    assert(o2n_layout_cave(&l, targets, bytes, &code, &entry, 1, err, sizeof(err)));
    assert(l.cave_area == 1);
    targets[1].patch_cap = targets[1].patch_used + bytes / 4 - 1;
    assert(!o2n_layout_cave(&l, targets, bytes, &code, &entry, 1, err, sizeof(err)));

    /* A B can go back exactly 128 MiB, but cannot go forward that far. */
    targets[1].patch_cap++;
    uint64_t tail = l.patch[1].offset + 0x19740;
    assert(o2n_patch_parse("main+0x0 0x0 b:cave+0x0", &entry));
    entry.offset = (uint32_t)(tail - (1u << 27) - l.mod[1].offset);
    assert(o2n_layout_cave(&l, targets, bytes, &code, &entry, 1, err, sizeof(err)));
    assert(l.cave_area == 0);
    O2nPatch back;
    assert(o2n_patch_parse("cave+0x0 0x0 b:main+0x0", &back));
    back.target_offset = entry.offset;
    l.cave_area = 1;
    assert(o2n_layout_cave(&l, targets, bytes, &code, &back, 1, err, sizeof(err)));
    assert(l.cave_area == 1);
}

int main(void)
{
    check_cave();
    /* Persona 3 Reload, in ExeFS load order. */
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
