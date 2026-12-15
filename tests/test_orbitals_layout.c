/* Link with runtime/{rewrite,layout}.c and common/{nso,codec,util}.c. */
#include "o2n/layout.h"
#include "o2n/rewrite.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void check_site(uint32_t i)
{
    int kind = o2n_rewrite_classify(i, NULL);
    assert(kind == O2N_SITE_LSE);
    O2nRewriteStats st = {0};
    o2n_rewrite_account(&st, i, kind);
    size_t n = o2n_rewrite_stub_words(i, NULL);
    assert(st.sites[kind] == 1 && st.patch_words == n && n > 0 && n < 32);
    for (unsigned pad = 0; pad <= 4; pad += 4) {
        uint32_t buf[32] = {0};
        size_t used;
        assert(o2n_rewrite_emit(i, 0x2000, 0x1000 + pad, NULL, buf, n, &used) == 0);
        assert(used == n && !buf[n] && buf[n - 1] >> 26 == 5);
        buf[n - 1] = 0;
        assert(o2n_rewrite_emit(i, 0x2000, 0x1000 + pad, NULL, buf, n - 1, &used) < 0);
        assert(used == n && !buf[n - 1]);
    }
}

static void check_lse(void)
{
    for (unsigned size = 0; size < 4; size++) {
        for (unsigned order = 0; order < 4; order++) {
            unsigned acq = order >> 1, rel = order & 1;
            for (unsigned regs = 0; regs < 8; regs++) {
                unsigned rn = regs & 1 ? 31 : 12;
                unsigned rs = regs & 2 ? 31 : 10;
                unsigned rt = regs & 4 ? 31 : 14;
                uint32_t operands = (size << 30) | (rs << 16) | (rn << 5) | rt;
                /* LDADD, LDCLR, LDEOR, LDSET, LDSMAX/MIN, LDUMAX/MIN, SWP. */
                for (unsigned op = 0; op <= 8; op++) {
                    check_site(0x38200000u | operands | (op << 12) | (acq << 23) | (rel << 22));
                }
                uint32_t cas = operands | (acq << 22) | (rel << 15);
                check_site(0x08a07c00u | cas);
                if (size < 2) { /* CASP W and X, including pairs ending in ZR. */
                    check_site(0x08207c00u | (cas & ~0x10001u));
                }
            }
        }
    }
    assert(o2n_rewrite_classify(0x08217c00u, NULL) == O2N_SITE_UNSUPPORTED);
    assert(o2n_rewrite_classify(0x48207c01u, NULL) == O2N_SITE_UNSUPPORTED);

    /* Independently assembled retry loop for CASPAL X0,X1,X2,X3,[X4].
       Check both ordering bits, pair comparison and mismatch writeback. */
    static const uint32_t loop[] = {
        0xc87fa889, 0xeb00013f, 0xfa410140, 0x9a89004b, 0x9a8a006c, 0xc82db08b, 0x35ffff4d,
    };
    uint32_t buf[32];
    size_t used;
    assert(o2n_rewrite_emit(0x4860fc82, 0x2000, 0x1000, NULL, buf, 32, &used) == 0);
    assert(used == 18 && !memcmp(buf + 4, loop, sizeof(loop)));
}

static void add(O2nArenaLayout *l, const char *name, uint32_t text, uint32_t bss)
{
    O2nNsoHeader h = {0};
    h.seg[0].size = text;
    h.seg[1].mem_off = h.seg[2].mem_off = (text + 4095) & ~4095u;
    h.bss_size = bss;
    o2n_layout_add(l, name, &h);
}

int main(void)
{
    check_lse();
    O2nArenaLayout l = {0};
    add(&l, "rtld", 0x2740, 0x1d000);
    add(&l, "main", 0x70c5b20, 32u << 20);
    add(&l, "subsdk0", 0x64620, 0);
    add(&l, "sdk", 0x879b50, 0);

    /* Synthetic mix and non-text sizes. Match the measured site count
       and page-rounded prefix while forcing a separate suffix area. */
    O2nRewriteStats st = {0};
    for (unsigned k = 0; k < 187116; k++) {
        uint32_t i = k % 38 ? 0xb8210043u : 0xc8a17c43u;
        o2n_rewrite_account(&st, i, o2n_rewrite_classify(i, NULL));
    }
    assert(st.sites[O2N_SITE_LSE] == 187116);
    O2nArenaLayout old = l;
    old.mod[1].patch_words = 187116u * 24;
    assert(!o2n_layout_finish(&old, 1290, 32));
    l.mod[1].patch_words = st.patch_words;
    assert(o2n_layout_finish(&l, 1290, 32));
    assert(l.patch_count == 2 && l.cave_area == 1 && l.mod[1].patch_area == 0);
    assert(l.patch[0].size == 0x741000);
    for (unsigned j = 0; j < l.count; j++) {
        O2nModuleLayout *m = &l.mod[j];
        O2nPatchArea *p = &l.patch[m->patch_area];
        uint64_t limit = (128u - 7u) << 20;
        assert(m->offset + m->hdr.seg[0].size < p->offset + limit);
        assert(p->offset + p->size < m->offset + limit);
    }
    puts("Orbitals layout and LSE sizing passed");
    return 0;
}
