#include "o2n/patch.h"

#include <stdlib.h>
#include <string.h>

#include "o2n/log.h"
#include "o2n/util.h"

static const char *skip_space(const char *s)
{
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    return s;
}

/* A 0x-prefixed hex number that fits in 32 bits, ending at a space or the
   end of the string. */
static bool parse_hex32(const char **s, uint32_t *out)
{
    const char *p = *s;
    if (p[0] != '0' || (p[1] != 'x' && p[1] != 'X')) {
        return false;
    }
    p += 2;
    uint64_t v = 0;
    int digits = 0;
    for (;; p++, digits++) {
        int d;
        if (*p >= '0' && *p <= '9') {
            d = *p - '0';
        } else if (*p >= 'a' && *p <= 'f') {
            d = *p - 'a' + 10;
        } else if (*p >= 'A' && *p <= 'F') {
            d = *p - 'A' + 10;
        } else {
            break;
        }
        if (digits >= 8) {
            return false;
        }
        v = v << 4 | (uint64_t)d;
    }
    if (digits == 0 || (*p && *p != ' ' && *p != '\t')) {
        return false;
    }
    *out = (uint32_t)v;
    *s = p;
    return true;
}

/* <module>+0x<offset>, the offset 4-aligned. */
static bool parse_site(const char **sp, char *module, uint32_t *offset)
{
    const char *s = *sp;
    size_t n = 0;
    while ((s[n] >= 'a' && s[n] <= 'z') || (s[n] >= 'A' && s[n] <= 'Z') ||
           (s[n] >= '0' && s[n] <= '9')) {
        n++;
    }
    if (n == 0 || n >= O2N_PATCH_MODULE_MAX || s[n] != '+') {
        return false;
    }
    memcpy(module, s, n);
    module[n] = 0;
    s += n + 1;
    if (!parse_hex32(&s, offset) || (*offset & 3)) {
        return false;
    }
    *sp = s;
    return true;
}

static bool parse_line(const char *value, O2nPatch *out, bool has_new)
{
    memset(out, 0, sizeof(*out));
    const char *s = skip_space(value);
    if (!parse_site(&s, out->module, &out->offset)) {
        return false;
    }
    s = skip_space(s);
    if (!parse_hex32(&s, &out->old_word)) {
        return false;
    }
    s = skip_space(s);
    if (has_new && (s[0] == 'b' && (s[1] == ':' || (s[1] == 'l' && s[2] == ':')))) {
        out->branch = s[1] == ':' ? O2N_PATCH_B : O2N_PATCH_BL;
        s += out->branch == O2N_PATCH_B ? 2 : 3;
        if (!parse_site(&s, out->target, &out->target_offset) ||
            (*s && *s != ' ' && *s != '\t')) {
            return false;
        }
    } else if (has_new && !parse_hex32(&s, &out->new_word)) {
        return false;
    }
    o2n_strlcpy(out->note, skip_space(s), sizeof(out->note));
    return true;
}

bool o2n_patch_parse(const char *value, O2nPatch *out)
{
    return parse_line(value, out, true);
}

bool o2n_patch_parse_entry(const char *value, O2nPatch *out)
{
    return parse_line(value, out, false);
}

bool o2n_patch_is_nro(const char *module)
{
    if (strncmp(module, "nro", 3) != 0 || !module[3]) {
        return false;
    }
    for (const char *c = module + 3; *c; c++) {
        if (*c < '0' || *c > '9') {
            return false;
        }
    }
    return true;
}

int o2n_patch_split_nro(O2nPatch *patches, uint32_t *count, O2nPatch *out, uint32_t cap)
{
    uint32_t moving = 0;
    for (uint32_t i = 0; i < *count; i++) {
        moving += o2n_patch_is_nro(patches[i].module);
    }
    if (moving > cap) {
        return -1;
    }
    uint32_t keep = 0, moved = 0;
    for (uint32_t i = 0; i < *count; i++) {
        if (o2n_patch_is_nro(patches[i].module)) {
            out[moved++] = patches[i];
        } else {
            patches[keep++] = patches[i];
        }
    }
    *count = keep;
    return (int)moved;
}

uint32_t o2n_patch_cave_bytes(const O2nPatch *patches, uint32_t count)
{
    uint32_t end = 0;
    for (uint32_t i = 0; i < count; i++) {
        const O2nPatch *p = &patches[i];
        if (strcmp(p->module, O2N_PATCH_CAVE) == 0 && p->offset + 4 > end) {
            end = p->offset + 4;
        }
        if (p->branch && strcmp(p->target, O2N_PATCH_CAVE) == 0 && p->target_offset + 4 > end) {
            end = p->target_offset + 4;
        }
    }
    return end;
}

bool o2n_code_has(const O2nCode *code, uint32_t off)
{
    uint32_t i = off / 4;
    return (off & 3) == 0 && i < O2N_CODE_WORDS && (code->set[i / 8] >> (i % 8) & 1);
}

bool o2n_code_parse(const char *value, O2nCode *code)
{
    const char *s = skip_space(value);
    char module[O2N_PATCH_MODULE_MAX];
    uint32_t off;
    if (!parse_site(&s, module, &off) || strcmp(module, O2N_PATCH_CAVE) != 0) {
        return false;
    }
    /* Parse every word first, so a bad line changes nothing. */
    uint32_t words[O2N_CODE_LINE_WORDS];
    O2nPatch br[O2N_CODE_LINE_WORDS];
    uint32_t n = 0, nb = 0;
    for (s = skip_space(s); *s; s = skip_space(s)) {
        if (n == O2N_CODE_LINE_WORDS) {
            return false;
        }
        uint32_t at = off + n * 4;
        if (at >= O2N_PATCH_CAVE_MAX || o2n_code_has(code, at)) {
            return false;
        }
        if (s[0] == 'b' && (s[1] == ':' || (s[1] == 'l' && s[2] == ':'))) {
            O2nPatch *p = &br[nb++];
            memset(p, 0, sizeof(*p));
            p->branch = s[1] == ':' ? O2N_PATCH_B : O2N_PATCH_BL;
            s += p->branch == O2N_PATCH_B ? 2 : 3;
            if (!parse_site(&s, p->target, &p->target_offset) || (*s && *s != ' ' && *s != '\t')) {
                return false;
            }
            o2n_strlcpy(p->module, O2N_PATCH_CAVE, sizeof(p->module));
            p->offset = at;
            o2n_strlcpy(p->note, "code branch", sizeof(p->note));
            words[n++] = 0;
        } else if (!parse_hex32(&s, &words[n++])) {
            return false;
        }
    }
    if (n == 0 || code->branch_count + nb > O2N_CODE_BRANCH_MAX) {
        return false;
    }
    for (uint32_t k = 0; k < n; k++) {
        uint32_t i = off / 4 + k;
        code->word[i] = words[k];
        code->set[i / 8] |= (uint8_t)(1u << (i % 8));
    }
    memcpy(&code->branch[code->branch_count], br, nb * sizeof(br[0]));
    code->branch_count += nb;
    code->count += n;
    if (off + n * 4 > code->bytes) {
        code->bytes = off + n * 4;
    }
    return true;
}

int o2n_code_clash(const O2nCode *code, const O2nPatch *patches, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        if (strcmp(patches[i].module, O2N_PATCH_CAVE) == 0 &&
            o2n_code_has(code, patches[i].offset)) {
            return (int)i;
        }
    }
    return -1;
}

bool o2n_patch_branch(uint64_t site, uint64_t target, bool link, uint32_t *word)
{
    int64_t d = (int64_t)(target - site);
    if ((site | target) & 3 || d < -(1ll << 27) || d >= (1ll << 27)) {
        return false;
    }
    *word = (link ? 0x94000000u : 0x14000000u) | ((uint32_t)(d >> 2) & 0x03ffffffu);
    return true;
}

int o2n_patch_branches(O2nPatch *patches, uint32_t count, O2nPatchTextFn text, void *ctx,
                       char *err, size_t errsz)
{
    for (uint32_t i = 0; i < count; i++) {
        O2nPatch *p = &patches[i];
        if (!p->branch) {
            continue;
        }
        uint32_t ssize = 0, tsize = 0;
        uint64_t site = text(ctx, p->module, &ssize);
        uint64_t tgt = text(ctx, p->target, &tsize);
        if (!site || p->offset >= ssize || !tgt || p->target_offset >= tsize) {
            o2n_snprintf(err, errsz, "patch %s+0x%x: no code at it or at its branch target %s+0x%x",
                         p->module, p->offset, p->target, p->target_offset);
            return -1;
        }
        if (!o2n_patch_branch(site + p->offset, tgt + p->target_offset, p->branch == O2N_PATCH_BL,
                              &p->new_word)) {
            o2n_snprintf(err, errsz, "patch %s+0x%x: its branch target %s+0x%x is out of reach",
                         p->module, p->offset, p->target, p->target_offset);
            return -1;
        }
    }
    return 0;
}

size_t o2n_patch_text_end(size_t text_size, size_t ro_off)
{
    const size_t page = O2N_ALIGN_UP(text_size, 0x1000);
    const size_t end = page < ro_off ? page : ro_off;
    return end > text_size ? end : text_size;
}

bool o2n_patch_fits(const O2nPatch *p, size_t text_size, size_t ro_off, size_t ro_size)
{
    const size_t o = p->offset;
    const bool rest = o >= text_size && p->old_word == 0 &&
                      o + 4 <= o2n_patch_text_end(text_size, ro_off);
    return o + 4 <= text_size || rest || (o >= ro_off && o + 4 <= ro_off + ro_size);
}

int o2n_patch_apply(uint8_t *image, size_t text_size, size_t ro_off, size_t ro_size,
                    const char *name, const O2nPatch *patches, uint32_t count, bool *applied,
                    char *err, size_t errsz)
{
    uint8_t *text = image;
    for (uint32_t i = 0; i < count; i++) {
        const O2nPatch *p = &patches[i];
        if (strcmp(p->module, name) != 0) {
            continue;
        }
        size_t o = p->offset;
        /* Only whole, aligned words in the last text page are padding. */
        size_t page_tail = (0 - text_size) & 0xfffu;
        bool padding = !(o & 3) && o >= text_size && o - text_size < page_tail &&
                       o < ro_off && ro_off - o >= 4;
        if ((o > text_size || text_size - o < 4) && !padding &&
            (o < ro_off || o - ro_off > ro_size || ro_size - (o - ro_off) < 4)) {
            o2n_snprintf(err, errsz,
                         "patch %s+0x%x is outside its text (0x%lx bytes) and read-only data "
                         "(0x%lx..0x%lx)",
                         p->module, p->offset, (unsigned long)text_size, (unsigned long)ro_off,
                         (unsigned long)(ro_off + ro_size));
            return -1;
        }
        if (padding && p->old_word != 0) {
            o2n_snprintf(err, errsz, "patch %s+0x%x: text padding requires an old word of zero",
                         p->module, p->offset);
            return -1;
        }
        uint32_t w;
        memcpy(&w, text + p->offset, 4);
        if (w != p->old_word) {
            o2n_snprintf(err, errsz, "patch %s+0x%x expects 0x%08x, the code has 0x%08x",
                         p->module, p->offset, p->old_word, w);
            return -1;
        }
    }
    int done = 0;
    for (uint32_t i = 0; i < count; i++) {
        const O2nPatch *p = &patches[i];
        if (strcmp(p->module, name) != 0) {
            continue;
        }
        memcpy(text + p->offset, &p->new_word, 4);
        applied[i] = true;
        done++;
        O2N_INFO("patch %s+0x%x: 0x%08x -> 0x%08x%s%s", p->module, p->offset, p->old_word,
                 p->new_word, p->note[0] ? " " : "", p->note);
    }
    return done;
}

uint32_t o2n_cave_need(const O2nCode *code, const O2nPatch *patches, uint32_t count)
{
    uint32_t end = o2n_patch_cave_bytes(patches, count);
    return code->bytes > end ? code->bytes : end;
}

int o2n_code_place(const O2nCode *code, uint32_t *cave, uint32_t cave_bytes, O2nPatchTextFn text,
                   void *ctx, char *err, size_t errsz)
{
    if (code->bytes > cave_bytes) {
        o2n_snprintf(err, errsz, "code lines need 0x%x bytes of cave, it has 0x%x", code->bytes,
                     cave_bytes);
        return -1;
    }
    for (uint32_t i = 0; i < code->bytes / 4; i++) {
        if (o2n_code_has(code, i * 4)) {
            cave[i] = code->word[i];
        }
    }
    static O2nPatch br[O2N_CODE_BRANCH_MAX];
    static bool done[O2N_CODE_BRANCH_MAX];
    uint32_t n = code->branch_count;
    if (n == 0) {
        return 0;
    }
    memcpy(br, code->branch, n * sizeof(br[0]));
    memset(done, 0, sizeof(done));
    if (o2n_patch_branches(br, n, text, ctx, err, errsz) < 0 ||
        o2n_patch_apply((uint8_t *)cave, cave_bytes, 0, 0, O2N_PATCH_CAVE, br, n, done, err,
                        errsz) < 0) {
        return -1;
    }
    return 0;
}
