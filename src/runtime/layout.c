#include "o2n/layout.h"

#include <string.h>

#include "o2n/util.h"

void o2n_layout_add(O2nArenaLayout *l, const char *name, const O2nNsoHeader *hdr)
{
    if (l->count >= O2N_MAX_MODULES) {
        return;
    }
    uint64_t off = 0;
    if (l->count) {
        const O2nModuleLayout *p = &l->mod[l->count - 1];
        off = p->offset + p->size;
    }
    O2nModuleLayout *m = &l->mod[l->count++];
    o2n_strlcpy(m->name, name, sizeof(m->name));
    m->hdr = *hdr;
    m->offset = off;
    m->size = o2n_nso_image_size(hdr);
    m->patch_words = 0;
}

/* Check both directions, including the return to the instruction after
   a site. Requiring the full spans to fit also covers hooks and padding. */
static bool reaches(const O2nModuleLayout *m, const O2nPatchArea *area)
{
    const uint64_t reach = 1ull << 27;
    uint64_t text_end = m->offset + m->hdr.seg[0].size;
    return text_end < area->offset + reach && area->offset + area->size < m->offset + reach;
}

static uint64_t patch_bytes(uint64_t words)
{
    /* Slack for alignment padding the scan cannot predict exactly. */
    return O2N_ALIGN_UP(words * 4 + 0x4000, 0x1000);
}

static bool finish(O2nArenaLayout *l, uint64_t hook_words, uint64_t cave_words, bool partition)
{
    if (!l->count) {
        return false;
    }
    uint64_t modules = 0, rewrite = 0;
    for (uint32_t i = 0; i < l->count; i++) {
        modules += l->mod[i].size;
        rewrite += l->mod[i].patch_words;
    }

    l->modules_end = modules;
    /* Keep the original layout, patch addresses and cave order when they fit. */
    l->patch[0] = (O2nPatchArea){modules, patch_bytes(rewrite + hook_words + cave_words), l->count};
    uint32_t fits = 0;
    for (uint32_t i = 0; i < l->count; i++) {
        fits += reaches(&l->mod[i], &l->patch[0]);
    }
    if (fits == l->count) {
        l->patch_count = 1;
        l->cave_area = 0;
        l->total_size = modules + l->patch[0].size;
        return true;
    }

    /* Try patch areas at the two ends first, so the guest's static modules
       still form one contiguous run starting at rtld. */
    uint64_t before_words = 0;
    for (uint32_t split = 1; split <= l->count; split++) {
        before_words += l->mod[split - 1].patch_words;
        bool suffix = split < l->count;
        uint64_t prefix = patch_bytes(before_words + hook_words + (suffix ? 0 : cave_words));
        O2nPatchArea first = {0, prefix, 0};
        O2nPatchArea last = {prefix + modules, patch_bytes(rewrite - before_words + hook_words +
                                                           cave_words), l->count};
        fits = 0;
        for (uint32_t i = 0; i < l->count; i++) {
            O2nModuleLayout m = l->mod[i];
            m.offset += prefix;
            fits += reaches(&m, i < split ? &first : &last);
        }
        if (fits == l->count) {
            for (uint32_t i = 0; i < l->count; i++) {
                l->mod[i].offset += prefix;
                l->mod[i].patch_area = i >= split;
            }
            l->patch[0] = first;
            l->patch[1] = last;
            l->patch_count = suffix ? 2 : 1;
            l->cave_area = l->patch_count - 1;
            l->modules_end = prefix + modules;
            l->total_size = suffix ? last.offset + last.size : prefix + modules;
            return true;
        }
    }

    /* For wider layouts, give each module a nearby area without shifting
       any of its internal segments. Keep rtld's area before rtld. */
    uint64_t end = 0;
    l->patch_count = l->count;
    l->cave_area = l->count - 1;
    for (uint32_t i = 0; i < l->count; i++) {
        O2nModuleLayout *m = &l->mod[i];
        uint64_t words = m->patch_words + hook_words + (i == l->cave_area ? cave_words : 0);
        l->patch[i] = (O2nPatchArea){end, patch_bytes(words), i};
        m->offset = end + l->patch[i].size;
        m->patch_area = i;
        m->partitioned = !reaches(m, &l->patch[i]);
        if (m->partitioned && !partition) {
            return false;
        }
        end = m->offset + m->size;
    }
    l->modules_end = end;
    l->total_size = end;
    return true;
}

bool o2n_layout_finish(O2nArenaLayout *l, uint64_t hook_words, uint64_t cave_words)
{
    return finish(l, hook_words, cave_words, false);
}

bool o2n_layout_plan(O2nArenaLayout *l, uint64_t hook_words, uint64_t cave_words)
{
    return finish(l, hook_words, cave_words, true);
}

/* Only edges crossing the cave boundary depend on placement. Use final
   arena offsets (including any prefix), in the actual branch direction.
   The patch encoder still checks module existence and text bounds. */
static const O2nPatch *cave_miss(const O2nArenaLayout *l, uint64_t cave,
                                 const O2nPatch *patches, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        const O2nPatch *p = &patches[i];
        if (!p->branch) {
            continue;
        }
        bool from_cave = strcmp(p->module, O2N_PATCH_CAVE) == 0;
        bool to_cave = strcmp(p->target, O2N_PATCH_CAVE) == 0;
        if (from_cave == to_cave) {
            continue;
        }
        const char *name = from_cave ? p->target : p->module;
        for (uint32_t j = 0; j < l->count; j++) {
            const O2nModuleLayout *m = &l->mod[j];
            if (strcmp(m->name, name) == 0) {
                uint64_t site = (from_cave ? cave : m->offset) + p->offset;
                uint64_t target = (to_cave ? cave : m->offset) + p->target_offset;
                uint32_t word;
                if (!o2n_patch_branch(site, target, p->branch == O2N_PATCH_BL, &word)) {
                    return p;
                }
                break;
            }
        }
    }
    return NULL;
}

bool o2n_layout_cave(O2nArenaLayout *l, O2nRewriteTarget *targets, uint32_t bytes,
                     const O2nCode *code, const O2nPatch *patches, uint32_t count,
                     char *err, size_t errsz)
{
    /* Preserve the budgeted placement when possible. Other areas may have
       room after emission too. Keep literal pools and local branches intact
       by moving the cave as a unit. */
    const O2nPatch *miss = NULL;
    for (uint32_t n = 0; n < l->patch_count; n++) {
        uint32_t i = (l->cave_area + n) % l->patch_count;
        O2nRewriteTarget *t = &targets[i];
        size_t start = O2N_ALIGN_UP(t->patch_used, 4);
        if (start + bytes / 4 > t->patch_cap) {
            continue;
        }
        uint64_t cave = l->patch[i].offset + start * 4;
        miss = cave_miss(l, cave, code->branch, code->branch_count);
        if (!miss) {
            miss = cave_miss(l, cave, patches, count);
        }
        if (!miss) {
            l->cave_area = i;
            t->patch_used = start;
            return true;
        }
    }
    if (miss) {
        o2n_snprintf(err, errsz, "no common patch cave: %s+0x%x cannot reach %s+0x%x",
                     miss->module, miss->offset, miss->target, miss->target_offset);
    } else {
        o2n_snprintf(err, errsz, "no room in any patch area for the cave (0x%x bytes)", bytes);
    }
    return false;
}

void o2n_layout_move(const O2nArenaLayout *l, uint8_t *base)
{
    /* From the last: each goes to where only later ones were. */
    uint64_t from = 0;
    for (uint32_t m = 0; m < l->count; m++) {
        from += l->mod[m].size;
    }
    for (uint32_t m = l->count; m-- > 0;) {
        from -= l->mod[m].size;
        if (l->mod[m].offset != from) {
            memmove(base + l->mod[m].offset, base + from, l->mod[m].size);
        }
    }
    for (uint32_t a = 0; a < l->patch_count; a++) {
        memset(base + l->patch[a].offset, 0, l->patch[a].size);
    }
}
