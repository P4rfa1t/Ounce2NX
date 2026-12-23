#include <assert.h>
#include <string.h>

#include "o2n/patch.h"
#include "o2n/util.h"

static uint64_t branch_text(void *ctx, const char *name, uint32_t *size)
{
    if (strcmp(name, "main") != 0) {
        return 0;
    }
    *size = *(const uint32_t *)ctx;
    return 0x10000000;
}

int main(void)
{
    uint8_t image[0x2008] = {0};
    char err[256];
    bool applied[3] = {false};
    O2nPatch patches[3];
    uint32_t rx_size = 0x1000;
    assert(o2n_patch_parse("main+0x0 0x0 b:main+0x120", &patches[0]));
    assert(o2n_patch_parse("main+0x4 0x0 bl:main+0xffc", &patches[1]));
    assert(o2n_patch_parse("main+0xffc 0x0 b:main+0x0", &patches[2]));
    assert(o2n_patch_branches(patches, 3, branch_text, &rx_size, err, sizeof(err)) == 0);
    assert(o2n_patch_apply(image, 0x120, rx_size, 4, "main", patches, 3, applied,
                           err, sizeof(err)) == 3);
    assert(applied[0] && applied[1] && applied[2]);
    assert(o2n_rd32(image) == 0x14000048);
    assert(o2n_rd32(image + 4) == 0x940003fe);
    assert(o2n_rd32(image + 0xffc) == 0x17fffc01);

    patches[0].target_offset = rx_size;
    assert(o2n_patch_branches(patches, 1, branch_text, &rx_size, err, sizeof(err)) == -1);
    patches[0].target_offset = 0xffd;
    assert(o2n_patch_branches(patches, 1, branch_text, &rx_size, err, sizeof(err)) == -1);
    strcpy(patches[0].target, "missing");
    assert(o2n_patch_branches(patches, 1, branch_text, &rx_size, err, sizeof(err)) == -1);

    const struct {
        size_t text, ro, ro_size;
        uint32_t offset, have, old;
        bool ok;
    } cases[] = {
        {0x120, 0x1000, 4, 0x120, 0, 0, true},
        {0x120, 0x1000, 4, 0x120, 1, 0, false},
        {0x120, 0x1000, 4, 0x120, 1, 1, false},
        {0x120, 0x1000, 4, 0x121, 0, 0, false},
        {0x122, 0x1000, 4, 0x120, 0, 0, false},
        {0x120, 0x126, 4, 0x124, 0, 0, false},
        {0x120, 0x128, 0, 0x128, 0, 0, false},
        {0x120, 0x2000, 4, 0x1000, 0, 0, false},
        {0x1000, 0x2000, 4, 0x1000, 0, 0, false},
        {0x120, 0x1000, 4, 0x1000, 1, 1, true},
        {0x120, 0x1000, 4, 0x1004, 0, 0, false},
        {0x120, 0, 0, 0x120, 0, 0, false},
    };
    assert(o2n_patch_parse("main+0x0 0x0 0xd503201f", &patches[0]));
    patches[1] = patches[0];
    for (size_t i = 0; i < O2N_ARRAY_SIZE(cases); i++) {
        memset(image, 0, sizeof(image));
        memset(applied, 0, sizeof(applied));
        patches[1].offset = cases[i].offset;
        patches[1].old_word = cases[i].old;
        o2n_wr32(image + cases[i].offset, cases[i].have);
        assert(o2n_patch_apply(image, cases[i].text, cases[i].ro, cases[i].ro_size,
                               "main", patches, 2, applied, err, sizeof(err)) ==
               (cases[i].ok ? 2 : -1));
        assert(applied[0] == cases[i].ok && applied[1] == cases[i].ok);
        assert(o2n_rd32(image) == (cases[i].ok ? patches[0].new_word : 0));
        assert(o2n_rd32(image + cases[i].offset) ==
               (cases[i].ok ? patches[1].new_word : cases[i].have));
    }
    return 0;
}
