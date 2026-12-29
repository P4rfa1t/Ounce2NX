#include "o2n/rewrite_cache.h"

#include <stdlib.h>
#include <string.h>

/* Little endian. Each module has a header, packed sites and SHA-256 of both.
 * This detects corruption, not a malicious writer with access to the SD.
 * Refuse unverified NSO hashes. Never persist addresses or generated code. */
#define PLAN_VERSION 2u
#define PLAN_LIMIT (2u << 20) /* 8 MiB across modules */
typedef struct {
    char magic[4], build[40];
    uint32_t version, modules, index, flags, file_off, mem_off, size;
    uint8_t id[32], text[32], ro[32];
    uint32_t count, kinds[O2N_SITE_KINDS];
} PlanHeader;

_Static_assert(sizeof(PlanHeader) == 204 && O2N_SITE_KINDS == 8, "update plan ABI");

void o2n_plan_free(O2nRewriteCache *c)
{
    for (unsigned m = 0; m < O2N_MAX_MODULES; m++) {
        free(c->mod[m].sites);
    }
    memset(c, 0, sizeof(*c));
}

typedef struct {
    O2nRewritePlan *plan;
    uint32_t remaining;
    bool failed;
} Collector;

static bool append(void *ctx, size_t word, unsigned kind)
{
    Collector *a = ctx;
    O2nRewritePlan *p = a->plan;
    if (word > O2N_SITE_MASK || p->count >= a->remaining) {
        a->failed = true;
        return false;
    }
    if (p->count == p->capacity) {
        uint32_t cap = p->capacity ? p->capacity * 2 : 1024;
        if (cap > a->remaining) {
            cap = a->remaining;
        }
        uint32_t *next = realloc(p->sites, cap * sizeof(*next));
        if (!next) {
            a->failed = true;
            return false;
        }
        p->sites = next;
        p->capacity = cap;
    }
    p->sites[p->count++] = (kind << O2N_SITE_SHIFT) | (uint32_t)word;
    return true;
}

#if defined(__SWITCH__) || defined(O2N_TEST_WORKERS)
typedef struct {
    O2nRewritePlan part;
    const uint32_t *text;
    const O2nRewriteOptions *opt;
    size_t start, words;
    uint32_t limit;
    bool failed;
} ScanJob;

static void scan_part(void *arg)
{
    ScanJob *j = arg;
    Collector a = {&j->part, j->limit, false};
    o2n_rewrite_collect(j->text + j->start, j->words, j->opt, &j->part.stats, append, &a);
    j->failed = a.failed;
}

static bool parallel_scan(O2nRewritePlan *out, const uint32_t *text, size_t words,
                          const O2nRewriteOptions *opt, uint32_t limit)
{
    if (words < (1u << 18) || words > O2N_SITE_MASK || limit < 3) {
        return false;
    }
    ScanJob jobs[3] = {0};
    void *args[3];
    size_t stride = (words / 3) & ~(size_t)1023;
    for (unsigned i = 0; i < 3; i++) {
        jobs[i].text = text;
        jobs[i].opt = opt;
        jobs[i].start = i * stride;
        jobs[i].words = i == 2 ? words - 2 * stride : stride;
        jobs[i].limit = limit / 3;
        args[i] = &jobs[i];
    }
    bool ok = o2n_scan_workers(scan_part, args);
    uint32_t count = 0;
    for (unsigned i = 0; i < 3; i++) {
        ok = ok && !jobs[i].failed;
        count += jobs[i].part.count;
    }
    if (ok && count) {
        out->sites = malloc(count * sizeof(*out->sites));
        ok = out->sites != NULL;
    }
    if (ok) {
        out->capacity = count;
        O2nRewriteStats *st = &out->stats;
        for (unsigned i = 0; i < 3; i++) {
            const O2nRewritePlan *part = &jobs[i].part;
            const O2nRewriteStats *s = &part->stats;
            for (uint32_t k = 0; k < part->count; k++) {
                out->sites[out->count++] = part->sites[k] + (uint32_t)jobs[i].start;
            }
            for (unsigned k = 0; k < O2N_SITE_KINDS; k++) {
                st->sites[k] += s->sites[k];
            }
            for (size_t k = 0; k < sizeof(st->svc_seen); k++) {
                st->svc_seen[k] |= s->svc_seen[k];
            }
            if (!st->unsupported && s->unsupported) {
                st->first_unsupported_off = s->first_unsupported_off + 4 * jobs[i].start;
                st->first_unsupported_insn = s->first_unsupported_insn;
            }
            st->unsupported += s->unsupported;
            st->patch_words += s->patch_words;
            if (s->cas && st->cas && opt && opt->spin_entry) {
                st->patch_words -= O2N_REWRITE_SPIN_WORDS;
            }
            st->cas += s->cas;
        }
    }
    for (unsigned i = 0; i < 3; i++) {
        free(jobs[i].part.sites);
    }
    return ok;
}
#endif

bool o2n_plan_scan(O2nRewriteCache *c, const O2nArenaLayout *layout, const uint8_t *arena,
                   const O2nRewriteOptions *opt)
{
    o2n_plan_free(c);
    bool ok = true;
    uint32_t remaining = PLAN_LIMIT;
    for (uint32_t m = 0; m < layout->count; m++) {
        const O2nModuleLayout *ml = &layout->mod[m];
        O2nRewritePlan *p = &c->mod[m];
        Collector a = {p, remaining, false};
        const uint32_t *text = (const uint32_t *)(arena + ml->offset);
        size_t words = ml->hdr.seg[0].size / 4;
        bool scanned = false;
#if defined(__SWITCH__) || defined(O2N_TEST_WORKERS)
        scanned = ok && parallel_scan(p, text, words, opt, remaining);
#endif
        if (!scanned) {
            o2n_rewrite_collect(text, words, opt, &p->stats, ok ? append : NULL, &a);
        }
        remaining -= p->capacity;
        c->total += p->count;
        if (a.failed || p->stats.unsupported) {
            ok = false;
        }
    }
    return ok;
}

static PlanHeader header(const O2nArenaLayout *l, uint32_t m, const O2nRewriteOptions *opt,
                         const char *build)
{
    const O2nNsoHeader *h = &l->mod[m].hdr;
    PlanHeader b = {.magic = {'O', '2', 'R', 'P'}, .version = PLAN_VERSION, .modules = l->count,
                    .index = m, .flags = opt->scale_ticks | (!!opt->spin_entry << 1), .file_off = h->seg[0].file_off,
                    .mem_off = h->seg[0].mem_off, .size = h->seg[0].size};
    memcpy(b.build, build, sizeof(b.build));
    memcpy(b.id, h->module_id, 32);
    memcpy(b.text, h->seg[0].hash, 32);
    memcpy(b.ro, h->seg[1].hash, 32);
    return b;
}

static void digest(const PlanHeader *b, const O2nRewritePlan *p, uint8_t out[32])
{
    O2nSha256 sha;
    o2n_sha256_init(&sha);
    o2n_sha256_update(&sha, b, sizeof(*b));
    if (p->count) {
        o2n_sha256_update(&sha, p->sites, p->count * sizeof(uint32_t));
    }
    o2n_sha256_final(&sha, out);
}

static bool eligible(const O2nArenaLayout *l, const char *build)
{
    if (!l->count || strlen(build) != 40) {
        return false;
    }
    for (uint32_t m = 0; m < l->count; m++) {
        const O2nNsoSegment *s = l->mod[m].hdr.seg;
        if (!s[0].hashed || !s[1].hashed) {
            return false;
        }
    }
    return true;
}

bool o2n_plan_write(FILE *f, const O2nRewriteCache *c, const O2nArenaLayout *l,
                    const O2nRewriteOptions *opt, const char build[41])
{
    if (!eligible(l, build)) {
        return false;
    }
    for (uint32_t m = 0; m < l->count; m++) {
        const O2nRewritePlan *p = &c->mod[m];
        PlanHeader b = header(l, m, opt, build);
        b.count = p->count;
        memcpy(b.kinds, p->stats.sites, sizeof(b.kinds));
        uint8_t hash[32];
        digest(&b, p, hash);
        if (fwrite(&b, sizeof(b), 1, f) != 1 ||
            (p->count && fwrite(p->sites, 4, p->count, f) != p->count) ||
            fwrite(hash, 32, 1, f) != 1) {
            return false;
        }
    }
    return true;
}

bool o2n_plan_read(FILE *f, O2nRewriteCache *c, const O2nArenaLayout *l,
                   const uint8_t *arena, const O2nRewriteOptions *opt, const char build[41])
{
    o2n_plan_free(c);
    if (!eligible(l, build)) {
        return false;
    }
    for (uint32_t m = 0; m < l->count; m++) {
        PlanHeader b, key = header(l, m, opt, build);
        if (fread(&b, sizeof(b), 1, f) != 1 || memcmp(&b, &key, offsetof(PlanHeader, count)) ||
            b.count > PLAN_LIMIT - c->total || b.count > key.size / 4) {
            goto invalid;
        }
        O2nRewritePlan *p = &c->mod[m];
        p->count = b.count;
        c->total += b.count;
        if (b.count) {
            p->sites = malloc(b.count * sizeof(uint32_t));
            if (!p->sites || fread(p->sites, 4, b.count, f) != b.count) {
                goto invalid;
            }
        }
        uint8_t hash[32], stored[32];
        digest(&b, p, hash);
        if (fread(stored, 32, 1, f) != 1 || memcmp(hash, stored, 32)) {
            goto invalid;
        }
        /* Derive the budget from verified live opcodes. PACGA to XZR
         * needs no stub, and the SVC bitmap depends on immediates. */
        const uint32_t *text = (const uint32_t *)(arena + l->mod[m].offset);
        for (uint32_t n = 0; n < b.count; n++) {
            uint32_t k = p->sites[n] & O2N_SITE_MASK;
            int kind = p->sites[n] >> O2N_SITE_SHIFT;
            if (k >= key.size / 4 || (n && k <= (p->sites[n - 1] & O2N_SITE_MASK)) ||
                kind >= O2N_SITE_KINDS || o2n_rewrite_classify(text[k], opt) != kind) {
                goto invalid;
            }
            o2n_rewrite_account(&p->stats, text[k], kind, opt);
        }
        o2n_rewrite_spin_budget(&p->stats, opt);
        if (memcmp(b.kinds, p->stats.sites, sizeof(b.kinds))) {
            goto invalid;
        }
    }
    if (fgetc(f) == EOF && !ferror(f)) {
        return true;
    }
invalid:
    o2n_plan_free(c);
    return false;
}
