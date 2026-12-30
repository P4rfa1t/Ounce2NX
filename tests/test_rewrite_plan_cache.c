/* Link with common/{rewrite_plan,codec,util}.c and runtime/{rewrite,rewrite_cache}.c. */
#include "o2n/rewrite_plan.h"

#include <assert.h>
#include <string.h>

static uint32_t words[] = {0xb8210043, 0xd65f0bff, 0xd4000421, 0xd53be020, 0xc8a07c22, 0x08e0ffe0, 0x6ef8f800};
static const uint8_t *arena = (const uint8_t *)words;
static O2nArenaLayout layout;
static O2nRewriteOptions opt = {.scale_ticks = true, .spin_entry = 0x12340000};
static O2nRewriteCache scan, loaded;
static O2nPatch patch = {.module = "main", .offset = 4, .branch = O2N_PATCH_B,
                         .target = "cave", .target_offset = 12};
static O2nHookDef hook = {"example", 1};
static O2nPlanKey key;
static const char *path;

static void refresh(void)
{
    O2nSha256 sha;
    o2n_plan_key_init(&key, &layout, &opt, &sha);
    o2n_plan_key_words(&sha, &patch, 1);
    o2n_plan_key_hooks(&sha, &hook, 1);
    o2n_sha256_final(&sha, key.patch);
}

static void expect(O2nPlanResult result, const char *name)
{
    assert(o2n_plan_load(path, &key, &loaded, &layout, arena, &opt) == result);
    assert(!strcmp(o2n_plan_reason(result), name));
    if (result == O2N_PLAN_HIT) {
        assert(loaded.total == sizeof(words) / sizeof(words[0]));
        assert(!memcmp(loaded.mod[0].sites, scan.mod[0].sites, sizeof(words)));
        assert(loaded.mod[0].stats.patch_words == scan.mod[0].stats.patch_words);
        size_t budget = O2N_REWRITE_SPIN_WORDS;
        for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
            budget += o2n_rewrite_stub_words(words[i], &opt);
        }
        assert(loaded.mod[0].stats.patch_words == budget);
        assert(loaded.mod[0].stats.sites[O2N_SITE_SIMD] == 1);
        assert(loaded.mod[0].stats.cas == 2);
        uint32_t text[sizeof(words) / sizeof(words[0])], code[256];
        memcpy(text, words, sizeof(text));
        O2nRewriteTarget target = {text, loaded.total, 0x1000, code, 256, 0, 0x2000, NULL, 0};
        O2nRewriteStats stats = loaded.mod[0].stats;
        char err[160];
        assert(!o2n_rewrite_planned(&target, &opt, &stats, loaded.mod[0].sites,
                                    loaded.total, err, sizeof(err)));
        assert(target.patch_used == stats.patch_words && target.patch_used <= loaded.mod[0].stats.patch_words);
    } else {
        assert(!loaded.total && !loaded.mod[0].sites);
    }
}

static void save(void)
{
    assert(o2n_plan_save(path, &key, &scan, &layout, arena, &opt) == O2N_PLAN_HIT);
}

static void flip(long at)
{
    FILE *f = fopen(path, "r+b");
    assert(f && !fseek(f, at, at < 0 ? SEEK_END : SEEK_SET));
    int c = fgetc(f);
    assert(c != EOF && !fseek(f, -1, SEEK_CUR));
    assert(fputc(c ^ 1, f) != EOF && !fclose(f));
}

int main(int argc, char **argv)
{
    assert(argc == 2); /* unique unused temporary path */
    path = argv[1];
    layout.count = 1;
    O2nModuleLayout *ml = layout.mod;
    strcpy(ml->name, "main");
    ml->size = 4096;
    ml->hdr.seg[0].size = sizeof(words);
    ml->hdr.seg[0].hashed = ml->hdr.seg[1].hashed = true;
    o2n_sha256(words, sizeof(words), ml->hdr.seg[0].hash);
    assert(o2n_plan_scan(&scan, &layout, arena, &opt));
    refresh();
    expect(O2N_PLAN_MISSING, "missing");
    /* Write a valid v2 envelope with the previous host stub ABI. */
    static const char rules[] = "rules-1/trampoline-1/stubs-3/host-rules";
    static const uint32_t abi[] = {O2N_SITE_SHIFT, O2N_SITE_KINDS, O2N_HOOK_VENEER_WORDS};
    O2nSha256 sha;
    o2n_sha256_init(&sha);
    o2n_sha256_update(&sha, rules, sizeof(rules));
    o2n_sha256_update(&sha, abi, sizeof(abi));
    o2n_sha256_update(&sha, &opt.scale_ticks, sizeof(opt.scale_ticks));
    bool spin = opt.spin_entry != 0;
    o2n_sha256_update(&sha, &spin, sizeof(spin));
    o2n_sha256_final(&sha, key.rewriter);
    save();
    refresh();
    expect(O2N_PLAN_REWRITER, "rewriter_version_mismatch");
    save();
    expect(O2N_PLAN_HIT, "hit");
    /* An unrelated relink moves every absolute entry. Only symbolic
       targets and the rule and table fingerprints participate. */
    O2nPlanKey old = key;
    opt.gate_entry += 4096;
    opt.pacga_entry += 8192;
    hook.target += 16384;
    strcpy(patch.note, "new comment");
    refresh();
    assert(!memcmp(&key, &old, sizeof(old)));
    expect(O2N_PLAN_HIT, "hit");
    key.rewriter[31] ^= 1;
    expect(O2N_PLAN_REWRITER, "rewriter_version_mismatch");
#define CHANGE(field, result, reason) do { \
    (field) ^= 1; refresh(); expect(result, reason); (field) ^= 1; refresh(); \
} while (0)
    CHANGE(opt.scale_ticks, O2N_PLAN_REWRITER, "rewriter_version_mismatch");
    opt.spin_entry = 0;
    refresh();
    expect(O2N_PLAN_REWRITER, "rewriter_version_mismatch");
    opt.spin_entry = 0x12340000;
    refresh();
    CHANGE(ml->hdr.module_id[31], O2N_PLAN_NSO, "nso_mismatch");
    CHANGE(ml->hdr.seg[0].hash[3], O2N_PLAN_NSO, "nso_mismatch");
    CHANGE(ml->hdr.seg[1].hash[3], O2N_PLAN_NSO, "nso_mismatch");
    CHANGE(ml->hdr.seg[1].hashed, O2N_PLAN_UNVERIFIED, "unverified_nso");
    CHANGE(ml->hdr.seg[0].size, O2N_PLAN_LAYOUT, "layout_mismatch");
    CHANGE(ml->hdr.seg[0].mem_off, O2N_PLAN_LAYOUT, "layout_mismatch");
    CHANGE(ml->offset, O2N_PLAN_LAYOUT, "layout_mismatch");
    CHANGE(ml->hdr.dynsym_off, O2N_PLAN_LAYOUT, "layout_mismatch");
    CHANGE(patch.new_word, O2N_PLAN_PATCH, "patch_mismatch");
    CHANGE(patch.target_offset, O2N_PLAN_PATCH, "patch_mismatch");
    CHANGE(patch.module[0], O2N_PLAN_PATCH, "patch_mismatch");
    hook.name = "another";
    refresh();
    expect(O2N_PLAN_PATCH, "patch_mismatch");
    hook.name = "example";
    refresh();
    flip(0);
    expect(O2N_PLAN_MAGIC, "bad_magic");
    flip(0);
    flip(4);
    expect(O2N_PLAN_VERSION, "version_mismatch");
    flip(4);
    flip(-1);
    expect(O2N_PLAN_INTEGRITY, "sha256_or_site_mismatch");
    flip(-1);
    flip(-33);
    expect(O2N_PLAN_INTEGRITY, "sha256_or_site_mismatch");
    flip(-33);
    FILE *f = fopen(path, "ab");
    assert(f && fputc(0, f) == 0 && !fclose(f));
    expect(O2N_PLAN_SIZE, "size_mismatch");
    save();
    expect(O2N_PLAN_HIT, "hit");
    /* A bad new generation must never replace a working file. */
    scan.mod[0].sites[0] ^= 1;
    assert(o2n_plan_save(path, &key, &scan, &layout, arena, &opt) == O2N_PLAN_INTEGRITY);
    scan.mod[0].sites[0] ^= 1;
    expect(O2N_PLAN_HIT, "hit");
    char bak[O2N_PATH_MAX + 64];
    assert(snprintf(bak, sizeof(bak), "%s.bak", path) > 0);
    assert(!rename(path, bak));
    expect(O2N_PLAN_HIT, "hit");
    expect(O2N_PLAN_HIT, "hit");
    f = fopen(path, "wb");
    assert(f && o2n_plan_write(f, &scan, &layout, &opt, "0123456789abcdef0123456789abcdef01234567"));
    assert(!fclose(f));
    expect(O2N_PLAN_VERSION, "version_mismatch");
    f = fopen(path, "wb");
    assert(f && !fclose(f));
    expect(O2N_PLAN_SIZE, "size_mismatch");
    assert(!remove(path));
    char long_path[O2N_PATH_MAX + 128];
    memset(long_path, 'x', sizeof(long_path) - 1);
    long_path[sizeof(long_path) - 1] = 0;
    assert(o2n_plan_save(long_path, &key, &scan, &layout, arena, &opt) == O2N_PLAN_IO);
    assert(!strcmp(o2n_plan_reason(O2N_PLAN_IO), "io_error"));
    o2n_plan_free(&scan);
    o2n_plan_free(&loaded);
    patch = (O2nPatch){.module = "main", .old_word = 0xb8ea0129, .new_word = 0xd503201f};
    words[0] = patch.old_word;
    o2n_sha256(words, sizeof(words), ml->hdr.seg[0].hash);
    refresh();
    char err[160];
    for (unsigned warm = 0; warm < 2; warm++) {
        uint32_t image[7], code[256];
        memcpy(image, words, sizeof(words));
        uint8_t *bytes = (uint8_t *)image;
        assert(o2n_plan_mask_patches(&layout, bytes, &opt, &patch, 1, false, err, sizeof(err)));
        if (!warm) {
            assert(o2n_plan_scan(&loaded, &layout, bytes, &opt));
            assert(o2n_plan_save(path, &key, &loaded, &layout, bytes, &opt) == O2N_PLAN_HIT);
        } else {
            assert(o2n_plan_load(path, &key, &loaded, &layout, bytes, &opt) == O2N_PLAN_HIT);
        }
        assert(loaded.total == 6);
        O2nRewriteTarget target = {image, 7, 0x1000, code, 256, 0, 0x2000, NULL, 0};
        O2nRewritePlan *plan = &loaded.mod[0];
        assert(!o2n_rewrite_planned(&target, &opt, &plan->stats, plan->sites,
                                    plan->count, err, sizeof(err)));
        assert(o2n_plan_mask_patches(&layout, bytes, &opt, &patch, 1, true, err, sizeof(err)));
        bool done = false;
        assert(o2n_patch_apply(bytes, sizeof(image), 0, 0, "main", &patch, 1, &done,
                               err, sizeof(err)) == 1);
        assert(done && image[0] == patch.new_word);
        o2n_plan_free(&loaded);
    }
    patch.old_word = 0xd503201f;
    assert(!o2n_plan_mask_patches(&layout, (uint8_t *)words, &opt, &patch, 1, false,
                                  err, sizeof(err)));
    assert(words[0] == 0xb8ea0129);
    o2n_plan_key_init(&key, &layout, &opt, &sha);
    o2n_plan_key_words(&sha, NULL, 0);
    o2n_plan_key_hooks(&sha, &hook, 1);
    o2n_sha256_final(&sha, key.patch);
    expect(O2N_PLAN_PATCH, "patch_mismatch");
    assert(!remove(path));
    puts("rewrite plan persistence passed");
    return 0;
}
