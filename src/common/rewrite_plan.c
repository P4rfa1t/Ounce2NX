#include "o2n/rewrite_plan.h"
#include "o2n/util.h"

#include <errno.h>
#include <string.h>
#ifdef __SWITCH__
#include <unistd.h>
#endif

#ifndef __SWITCH__
#ifndef O2N_PLAN_RULES
#define O2N_PLAN_RULES "host-rules"
#define O2N_PLAN_TABLES "host-tables"
#endif
#else
_Static_assert(sizeof(O2N_PLAN_RULES) == 65 && sizeof(O2N_PLAN_TABLES) == 65,
               "missing rewrite fingerprint");
#endif

#define HASH(s, field) o2n_sha256_update(s, &(field), sizeof(field))

void o2n_plan_key_init(O2nPlanKey *key, const O2nArenaLayout *l,
                       const O2nRewriteOptions *opt, O2nSha256 *patch)
{
    /* Bump for semantic changes outside the fingerprinted source files. */
    static const char rules[] = "rules-2/trampoline-1/" O2N_PLAN_STUB_ABI "/" O2N_PLAN_RULES;
    static const uint32_t abi[] = {O2N_SITE_SHIFT, O2N_SITE_KINDS, O2N_HOOK_VENEER_WORDS};
    O2nSha256 sha, layout;
    o2n_sha256_init(&sha);
    HASH(&sha, rules);
    HASH(&sha, abi);
    HASH(&sha, opt->scale_ticks);
    bool spin = opt->spin_entry != 0;
    HASH(&sha, spin);
    o2n_sha256_final(&sha, key->rewriter);
    o2n_sha256_init(&sha);
    o2n_sha256_init(&layout);
    HASH(&layout, l->count);
    for (uint32_t m = 0; m < l->count; m++) {
        const O2nModuleLayout *ml = &l->mod[m];
        const O2nNsoHeader *h = &ml->hdr;
        HASH(&sha, h->module_id);
        HASH(&sha, h->seg[0].hash);
        HASH(&sha, h->seg[1].hash);
        o2n_sha256_update(&layout, ml->name, strlen(ml->name) + 1);
        HASH(&layout, ml->offset);
        HASH(&layout, ml->size);
        HASH(&layout, h->dynstr_off);
        HASH(&layout, h->dynstr_size);
        HASH(&layout, h->dynsym_off);
        HASH(&layout, h->dynsym_size);
        for (unsigned j = 0; j < 3; j++) {
            HASH(&layout, h->seg[j].file_off);
            HASH(&layout, h->seg[j].mem_off);
            HASH(&layout, h->seg[j].size);
        }
    }
    o2n_sha256_final(&sha, key->nso);
    o2n_sha256_final(&layout, key->layout);
    o2n_sha256_init(patch);
    HASH(patch, O2N_PLAN_TABLES);
}

void o2n_plan_key_hooks(O2nSha256 *sha, const O2nHookDef *hooks, uint32_t count)
{
    HASH(sha, count);
    for (uint32_t i = 0; i < count; i++) {
        o2n_sha256_update(sha, hooks[i].name, strlen(hooks[i].name) + 1);
    }
}

/* Hide only stock instructions the rewriter would consume. Both planning
   and emission (including a scan without a cache) see the same NOPs.
   Restore before hooks so the ordinary patch pass still detects conflicts
   and resolves branches against the final cave address. */
bool o2n_plan_mask_patches(const O2nArenaLayout *layout, uint8_t *arena,
                           const O2nRewriteOptions *opt, const O2nPatch *patches,
                           uint32_t count, bool restore, char *err, size_t errsz)
{
    for (uint32_t i = 0; i < count; i++) {
        const O2nPatch *p = &patches[i];
        for (uint32_t m = 0; m < layout->count; m++) {
            const O2nModuleLayout *ml = &layout->mod[m];
            if (strcmp(ml->name, p->module) || (p->offset & 3) ||
                (uint64_t)p->offset + 4 > ml->hdr.seg[0].size) {
                continue;
            }
            uint8_t *site = arena + ml->offset + p->offset;
            uint32_t word;
            memcpy(&word, site, sizeof(word));
            if (o2n_rewrite_classify(p->old_word, opt) == O2N_SITE_NONE &&
                (restore || o2n_rewrite_classify(word, opt) == O2N_SITE_NONE)) {
                break;
            }
            const uint32_t nop = 0xd503201f;
            uint32_t expected = restore ? nop : p->old_word;
            if (word != expected) {
                o2n_snprintf(err, errsz, "patch %s+0x%x expects 0x%08x, the code has 0x%08x",
                             p->module, p->offset, expected, word);
                return false;
            }
            memcpy(site, restore ? &p->old_word : &nop, sizeof(word));
            break;
        }
    }
    return true;
}

void o2n_plan_key_words(O2nSha256 *sha, const O2nPatch *words, uint32_t count)
{
    HASH(sha, count);
    for (uint32_t i = 0; i < count; i++) {
        const O2nPatch *p = &words[i];
        o2n_sha256_update(sha, p->module, strlen(p->module) + 1);
        HASH(sha, p->offset);
        HASH(sha, p->old_word);
        HASH(sha, p->new_word);
        HASH(sha, p->branch);
        if (p->branch) {
            o2n_sha256_update(sha, p->target, strlen(p->target) + 1);
            HASH(sha, p->target_offset);
        }
    }
}

typedef struct {
    char magic[4];
    uint32_t version, bytes;
    O2nPlanKey key;
} Envelope;

_Static_assert(sizeof(Envelope) == 140, "plan envelope ABI");

const char *o2n_plan_reason(O2nPlanResult result)
{
    static const char *const names[] = {
        "hit", "missing", "io_error", "bad_magic", "version_mismatch", "rewriter_version_mismatch",
        "nso_mismatch", "layout_mismatch", "patch_mismatch", "size_mismatch",
        "sha256_or_site_mismatch", "unverified_nso", "out_of_memory"
    };
    return names[result];
}

/* Bind the envelope key to each module's existing SHA-256 digest through
   its 40-character identity field. No runtime build ID is involved. */
static void identity(const O2nPlanKey *key, char id[41])
{
    static const char hex[] = "0123456789abcdef";
    uint8_t hash[32];
    o2n_sha256(key, sizeof(*key), hash);
    for (unsigned i = 0; i < 20; i++) {
        id[2 * i] = hex[hash[i] >> 4];
        id[2 * i + 1] = hex[hash[i] & 15];
    }
    id[40] = 0;
}

static bool verified(const O2nArenaLayout *l)
{
    for (uint32_t m = 0; m < l->count; m++) {
        if (!l->mod[m].hdr.seg[0].hashed || !l->mod[m].hdr.seg[1].hashed) {
            return false;
        }
    }
    return l->count != 0;
}

static O2nPlanResult decode(FILE *f, const O2nPlanKey *key, O2nRewriteCache *cache,
                            const O2nArenaLayout *l, const uint8_t *arena,
                            const O2nRewriteOptions *opt)
{
    Envelope h;
    if (fread(&h, sizeof(h), 1, f) != 1) {
        return ferror(f) ? O2N_PLAN_IO : O2N_PLAN_SIZE;
    }
    if (!memcmp(h.magic, "O2RP", 4)) {
        return O2N_PLAN_VERSION;
    }
    if (memcmp(h.magic, "O2PK", 4)) {
        return O2N_PLAN_MAGIC;
    }
    if (h.version != 2) {
        return O2N_PLAN_VERSION;
    }
    if (fseek(f, 0, SEEK_END)) {
        return O2N_PLAN_IO;
    }
    long size = ftell(f);
    if (size < 0 || fseek(f, sizeof(h), SEEK_SET)) {
        return O2N_PLAN_IO;
    }
    if ((unsigned long)size != h.bytes) {
        return O2N_PLAN_SIZE;
    }
    if (memcmp(h.key.rewriter, key->rewriter, 32)) {
        return O2N_PLAN_REWRITER;
    }
    if (memcmp(h.key.layout, key->layout, 32)) {
        return O2N_PLAN_LAYOUT;
    }
    if (memcmp(h.key.nso, key->nso, 32)) {
        return O2N_PLAN_NSO;
    }
    if (memcmp(h.key.patch, key->patch, 32)) {
        return O2N_PLAN_PATCH;
    }
    char id[41];
    identity(key, id);
    errno = 0;
    if (o2n_plan_read(f, cache, l, arena, opt, id)) {
        return O2N_PLAN_HIT;
    }
    if (ferror(f)) {
        return O2N_PLAN_IO;
    }
    return errno == ENOMEM ? O2N_PLAN_MEMORY : O2N_PLAN_INTEGRITY;
}

static bool suffix(char *out, size_t cap, const char *path, const char *ext)
{
    int n = snprintf(out, cap, "%s%s", path, ext);
    return n > 0 && (size_t)n < cap;
}

O2nPlanResult o2n_plan_load(const char *path, const O2nPlanKey *key, O2nRewriteCache *cache,
                            const O2nArenaLayout *l, const uint8_t *arena,
                            const O2nRewriteOptions *opt)
{
    o2n_plan_free(cache);
    if (!verified(l)) {
        return O2N_PLAN_UNVERIFIED;
    }
    char bak[O2N_PATH_MAX + 64] = {0};
    FILE *f = fopen(path, "rb");
    if (!f && errno == ENOENT) {
        /* Recover an interrupted no-replace rename on SD. */
        if (!suffix(bak, sizeof(bak), path, ".bak")) {
            return O2N_PLAN_IO;
        }
        f = fopen(bak, "rb");
    }
    if (!f) {
        return errno == ENOENT ? O2N_PLAN_MISSING : O2N_PLAN_IO;
    }
    O2nPlanResult result = decode(f, key, cache, l, arena, opt);
    fclose(f);
    if (bak[0] && result == O2N_PLAN_HIT) {
        rename(bak, path);
    }
    return result;
}

O2nPlanResult o2n_plan_save(const char *path, const O2nPlanKey *key, const O2nRewriteCache *cache,
                            const O2nArenaLayout *l, const uint8_t *arena,
                            const O2nRewriteOptions *opt)
{
    if (!verified(l)) {
        return O2N_PLAN_UNVERIFIED;
    }
    char tmp[O2N_PATH_MAX + 64], bak[sizeof(tmp)], id[41];
    if (!suffix(tmp, sizeof(tmp), path, ".tmp") || !suffix(bak, sizeof(bak), path, ".bak")) {
        return O2N_PLAN_IO;
    }
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        return O2N_PLAN_IO;
    }
    Envelope h = {.magic = {'O', '2', 'P', 'K'}, .version = 2, .key = *key};
    identity(key, id);
    bool ok = fwrite(&h, sizeof(h), 1, f) == 1 && o2n_plan_write(f, cache, l, opt, id);
    long size = ftell(f);
    h.bytes = (uint32_t)size;
    ok = ok && size > 0 && !fseek(f, 0, SEEK_SET) && fwrite(&h, sizeof(h), 1, f) == 1 &&
         !fflush(f);
#ifdef __SWITCH__
    ok = ok && !fsync(fileno(f));
#endif
    O2nPlanResult result = O2N_PLAN_IO;
    if (!fclose(f) && ok) {
        O2nRewriteCache check = {0};
        f = fopen(tmp, "rb");
        if (!f) {
            remove(tmp);
            return O2N_PLAN_IO;
        }
        result = decode(f, key, &check, l, arena, opt);
        fclose(f);
        o2n_plan_free(&check);
        if (result == O2N_PLAN_HIT) {
            if (!rename(tmp, path)) {
                return result;
            }
            /* Some SD filesystems refuse replacement. Keep a recoverable
               previous generation until the verified file is in place. */
            remove(bak);
            if (!rename(path, bak)) {
                if (!rename(tmp, path)) {
                    remove(bak);
                    return result;
                }
                rename(bak, path);
            }
            result = O2N_PLAN_IO;
        }
    }
    remove(tmp);
    return result;
}
