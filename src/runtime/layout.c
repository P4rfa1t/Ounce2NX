#include "o2n/layout.h"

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

    /* Keep the original layout, patch addresses and cave order when they fit. */
    l->patch[0] = (O2nPatchArea){modules, patch_bytes(rewrite + hook_words + cave_words)};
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
        O2nPatchArea first = {0, prefix};
        O2nPatchArea last = {prefix + modules, patch_bytes(rewrite - before_words + hook_words +
                                                           cave_words)};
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
        l->patch[i] = (O2nPatchArea){end, patch_bytes(words)};
        m->offset = end + l->patch[i].size;
        m->patch_area = i;
        m->partitioned = !reaches(m, &l->patch[i]);
        if (m->partitioned && !partition) {
            return false;
        }
        end = m->offset + m->size;
    }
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
