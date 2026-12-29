/* A player's own patch file (o2n/patch_file.h). */
#include "o2n/patch_file.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "o2n/util.h"

/* Where a reason goes, and the line it is about (0: the whole file). */
typedef struct {
    char *text;
    size_t size;
} Why;

__attribute__((format(printf, 3, 4))) static int refuse(Why why, uint32_t line, const char *fmt,
                                                        ...)
{
    size_t n = line ? (size_t)snprintf(why.text, why.size, "line %u: ", line) : 0;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why.text + n, why.size - n, fmt, ap);
    va_end(ap);
    return -1;
}

static bool is_cave(const char *module)
{
    return strcmp(module, O2N_PATCH_CAVE) == 0;
}

static bool same_word(const O2nPatch *a, const O2nPatch *b)
{
    return a->offset == b->offset && strcmp(a->module, b->module) == 0;
}

static char *trim(char *s)
{
    s += strspn(s, " \t");
    size_t n = strlen(s);
    while (n && strchr(" \t\r", s[n - 1])) {
        s[--n] = 0;
    }
    return s;
}

/* --- The text ------------------------------------------------------------- */

static int hex_digit(char c)
{
    return c >= '0' && c <= '9'   ? c - '0'
           : c >= 'a' && c <= 'f' ? c - 'a' + 10
           : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                  : -1;
}

/* <module> <8 to 32 bytes in hex> [# text], as in a profile. */
static bool parse_id(O2nPatchFile *pf, char *v, uint32_t line)
{
    char *note = strstr(v, " #");
    if (note) {
        *note = 0;
        v = trim(v);
    }
    const size_t name = strcspn(v, " \t");
    const char *hex = v + name + strspn(v + name, " \t");
    const size_t digits = strlen(hex);
    if (!name || name >= sizeof(pf->id[0].module) || digits < 16 || digits > 64 || digits % 2 ||
        pf->id_count == O2N_ARRAY_SIZE(pf->id)) {
        return false;
    }
    __typeof__(&pf->id[0]) id = &pf->id[pf->id_count];
    memcpy(id->module, v, name);
    id->module[name] = 0;
    for (uint32_t i = 0; i < pf->id_count; i++) {
        if (strcmp(pf->id[i].module, id->module) == 0) {
            return false;
        }
    }
    for (size_t i = 0; i < digits; i++) {
        const int d = hex_digit(hex[i]);
        if (d < 0) {
            return false;
        }
        id->id[i / 2] = (uint8_t)(id->id[i / 2] << 4 | d);
    }
    id->len = (uint32_t)digits / 2;
    id->line = line;
    pf->id_count++;
    return true;
}

static int parse_patch(O2nPatchFile *pf, const char *v, uint32_t line, Why why)
{
    if (pf->patch_count == O2N_PATCH_MAX) {
        return refuse(why, line, "more than %u patch lines", O2N_PATCH_MAX);
    }
    O2nPatch *p = &pf->patch[pf->patch_count];
    if (!o2n_patch_parse(v, p)) {
        return refuse(why, line, "not 'patch = <module>+0x<offset> 0x<old word> 0x<new word>'");
    }
    if (o2n_patch_is_nro(p->module) || o2n_patch_is_nro(p->target)) {
        return refuse(why, line, "%s is loaded while the game runs; only modules the game starts "
                      "with can be patched here",
                      o2n_patch_is_nro(p->module) ? p->module : p->target);
    }
    if (is_cave(p->module) && (p->offset >= O2N_PATCH_CAVE_MAX || p->old_word)) {
        return refuse(why, line, "a cave word lies below 0x%x and its old word is 0x0",
                      O2N_PATCH_CAVE_MAX);
    }
    for (uint32_t i = 0; i < pf->patch_count; i++) {
        if (same_word(p, &pf->patch[i])) {
            return refuse(why, line, "line %u changes that word too", pf->patch_line[i]);
        }
    }
    pf->patch_line[pf->patch_count++] = line;
    return 0;
}

static int parse_code(O2nPatchFile *pf, const char *v, uint32_t line, Why why)
{
    const uint32_t before = pf->code.branch_count;
    if (!o2n_code_parse(v, &pf->code)) {
        return refuse(why, line, "not 'code = cave+0x<offset> <word> ...' (at most %u words, below "
                      "0x%x, each word once, at most %u branches in all)",
                      O2N_CODE_LINE_WORDS, O2N_PATCH_CAVE_MAX, O2N_CODE_BRANCH_MAX);
    }
    for (uint32_t i = before; i < pf->code.branch_count; i++) {
        if (o2n_patch_is_nro(pf->code.branch[i].target)) {
            return refuse(why, line, "%s is loaded while the game runs; only modules the game "
                          "starts with can be reached from here", pf->code.branch[i].target);
        }
        pf->code_line[i] = line;
    }
    return 0;
}

/* A branch into the file's area ends on a word the file sets. */
static int check_cave_target(const O2nPatchFile *pf, const O2nPatch *p, uint32_t line, Why why)
{
    bool set = !p->branch || !is_cave(p->target) || o2n_code_has(&pf->code, p->target_offset);
    for (uint32_t i = 0; i < pf->patch_count && !set; i++) {
        set = is_cave(pf->patch[i].module) && pf->patch[i].offset == p->target_offset;
    }
    return set ? 0 : refuse(why, line, "no line sets cave+0x%x, where it branches to",
                            p->target_offset);
}

int o2n_patch_file_parse(O2nPatchFile *pf, char *text, size_t len, char *why_text, size_t whysz)
{
    const Why why = {why_text, whysz};
    memset(pf, 0, sizeof(*pf));
    if (len >= 3 && memcmp(text, "\xef\xbb\xbf", 3) == 0) {
        text += 3; /* the byte order mark some editors write */
        len -= 3;
    }
    bool ended = false;
    uint32_t line = 0;
    char *const stop = text + len;
    for (char *s = text, *next; s < stop; s = next) {
        line++;
        char *eol = memchr(s, '\n', (size_t)(stop - s));
        eol = eol ? eol : stop;
        next = eol + 1;
        for (const char *c = s; c < eol; c++) {
            if ((unsigned char)*c < ' ' && *c != '\t' && *c != '\r') {
                return refuse(why, line, "not text: the file is damaged, or not UTF-8");
            }
        }
        *eol = 0;
        s = trim(s);
        if (!*s || *s == '#' || *s == ';') {
            continue;
        }
        if (ended) {
            return refuse(why, line, "text after the 'end' line");
        }
        if (strcmp(s, "end") == 0) {
            ended = true;
            continue;
        }
        char *eq = strchr(s, '=');
        if (!eq) {
            return refuse(why, line, "neither '<key> = <value>' nor 'end'");
        }
        *eq = 0;
        const char *key = trim(s);
        char *v = trim(eq + 1);
        int rc = 0;
        if (strcmp(key, "module_id") == 0) {
            if (!parse_id(pf, v, line)) {
                rc = refuse(why, line, "not 'module_id = <module> <build ID>' (16 to 64 hex "
                            "digits, a line per module)");
            }
        } else if (strcmp(key, "patch") == 0) {
            rc = parse_patch(pf, v, line, why);
        } else if (strcmp(key, "code") == 0) {
            rc = parse_code(pf, v, line, why);
        } else {
            rc = refuse(why, line, "an unknown key: only module_id, patch and code are read");
        }
        if (rc) {
            return rc;
        }
    }
    if (!ended) {
        return refuse(why, 0, "it does not close with an 'end' line: it may be cut short");
    }
    bool main_id = false;
    for (uint32_t i = 0; i < pf->id_count; i++) {
        main_id |= strcmp(pf->id[i].module, "main") == 0;
    }
    if (!main_id) {
        return refuse(why, 0, "it has no 'module_id = main <build ID>' line");
    }
    if (!pf->patch_count && !pf->code.count) {
        return refuse(why, 0, "it has no patch line");
    }
    const int clash = o2n_code_clash(&pf->code, pf->patch, pf->patch_count);
    if (clash >= 0) {
        return refuse(why, pf->patch_line[clash], "a code line sets that word too");
    }
    for (uint32_t i = 0; i < pf->patch_count; i++) {
        if (check_cave_target(pf, &pf->patch[i], pf->patch_line[i], why)) {
            return -1;
        }
    }
    for (uint32_t i = 0; i < pf->code.branch_count; i++) {
        if (check_cave_target(pf, &pf->code.branch[i], pf->code_line[i], why)) {
            return -1;
        }
    }
    pf->area = o2n_cave_need(&pf->code, pf->patch, pf->patch_count);
    return 0;
}

int o2n_patch_file_load(const char *path, O2nPatchFile **out, char *why_text, size_t whysz)
{
    const Why why = {why_text, whysz};
    *out = NULL;
    FILE *f = fopen(path, "rb");
    if (!f) {
        return errno == ENOENT || errno == ENOTDIR
                   ? 0
                   : refuse(why, 0, "it cannot be opened (%s)", strerror(errno));
    }
    setvbuf(f, NULL, _IONBF, 0); /* one read of the SD card */
    struct stat sb;
    char *text = NULL;
    O2nPatchFile *pf = NULL;
    int rc = -1;
    if (fstat(fileno(f), &sb) != 0 || !S_ISREG(sb.st_mode)) {
        refuse(why, 0, "it is not a file that can be read");
    } else if (sb.st_size > (off_t)O2N_PATCH_FILE_MAX) {
        refuse(why, 0, "it is larger than %u KiB", O2N_PATCH_FILE_MAX >> 10);
    } else {
        const size_t len = (size_t)sb.st_size;
        text = malloc(len + 1);
        pf = malloc(sizeof(*pf));
        if (!text || !pf) {
            refuse(why, 0, "no memory to read it");
        } else if (fread(text, 1, len, f) != len) {
            refuse(why, 0, "it cannot be read from the SD card");
        } else {
            rc = o2n_patch_file_parse(pf, text, len, why_text, whysz);
        }
    }
    fclose(f);
    free(text);
    if (rc) {
        free(pf);
        return -1;
    }
    *out = pf;
    return 1;
}

/* --- Against the game ----------------------------------------------------- */

static const O2nModuleLayout *find_module(const O2nArenaLayout *lay, const char *name)
{
    for (uint32_t m = 0; m < lay->count; m++) {
        if (strcmp(lay->mod[m].name, name) == 0) {
            return &lay->mod[m];
        }
    }
    return NULL;
}

static uint32_t text_end(const O2nModuleLayout *ml)
{
    return (uint32_t)o2n_patch_text_end(ml->hdr.seg[0].size, ml->hdr.seg[1].mem_off);
}

/* Whether the profile uses the word p changes, with any choice of its
   options and of the render sizes. */
static bool profile_uses(const O2nGameInfo *gi, const O2nPatch *p)
{
    const struct {
        const O2nPatch *list;
        uint32_t count;
    } used[] = {
        {gi->patch, gi->patch_count},
        {gi->game_log, gi->game_log_count},
        {gi->probe, gi->probe_count},
        {&gi->present_gate, gi->has_present_gate},
        {&gi->frame_steps, gi->has_frame_steps},
        {&gi->scene_gpu_time, gi->has_scene_gpu_time},
        {&gi->heap_free, gi->has_heap_free},
    };
    for (size_t k = 0; k < O2N_ARRAY_SIZE(used); k++) {
        for (uint32_t i = 0; i < used[k].count; i++) {
            if (same_word(&used[k].list[i], p)) {
                return true;
            }
        }
    }
    for (uint32_t i = 0; i < gi->scene_site_count; i++) {
        if (same_word(&gi->scene_site[i].site, p)) {
            return true;
        }
    }
    return false;
}

/* A branch of the file starts in code and ends in a module's code. */
static int check_branch(const O2nArenaLayout *lay, const O2nPatch *p, uint32_t line, Why why)
{
    if (!p->branch) {
        return 0;
    }
    if (!is_cave(p->module) && p->offset >= text_end(find_module(lay, p->module))) {
        return refuse(why, line, "%s+0x%x is no code, so no branch can go there", p->module,
                      p->offset);
    }
    if (is_cave(p->target)) {
        return 0; /* check_cave_target */
    }
    const O2nModuleLayout *to = find_module(lay, p->target);
    if (!to || p->target_offset >= text_end(to)) {
        return refuse(why, line, "the game has no code at %s+0x%x, where it branches to",
                      p->target, p->target_offset);
    }
    return 0;
}

int o2n_patch_file_check(const O2nPatchFile *pf, const O2nArenaLayout *lay, const uint8_t *image,
                         const O2nRewriteOptions *opt, const O2nGameInfo *gi, char *why_text,
                         size_t whysz)
{
    const Why why = {why_text, whysz};
    for (uint32_t i = 0; i < pf->id_count; i++) {
        const O2nModuleLayout *ml = find_module(lay, pf->id[i].module);
        if (!ml) {
            return refuse(why, pf->id[i].line, "the game has no module %s", pf->id[i].module);
        }
        if (memcmp(ml->hdr.module_id, pf->id[i].id, pf->id[i].len) != 0) {
            return refuse(why, pf->id[i].line, "it is for another version of the game (%s has "
                          "another build ID)", pf->id[i].module);
        }
    }
    for (uint32_t i = 0; i < pf->patch_count; i++) {
        const O2nPatch *p = &pf->patch[i];
        const uint32_t line = pf->patch_line[i];
        if (!is_cave(p->module)) {
            const O2nModuleLayout *ml = find_module(lay, p->module);
            if (!ml) {
                return refuse(why, line, "the game has no module %s", p->module);
            }
            const O2nNsoSegment *text = &ml->hdr.seg[0], *ro = &ml->hdr.seg[1];
            if (!o2n_patch_fits(p, text->size, ro->mem_off, ro->size)) {
                return refuse(why, line, "%s+0x%x is outside its code and read-only data",
                              p->module, p->offset);
            }
            const uint32_t have = o2n_rd32(image + ml->offset + p->offset);
            if (have != p->old_word) {
                return refuse(why, line, "%s+0x%x holds 0x%08x, not 0x%08x", p->module, p->offset,
                              have, p->old_word);
            }
            if (profile_uses(gi, p) ||
                (p->offset < text->size && o2n_rewrite_classify(have, opt) != O2N_SITE_NONE)) {
                return refuse(why, line, "Ounce2NX uses %s+0x%x itself", p->module, p->offset);
            }
            if (p->offset < text_end(ml) && !p->branch &&
                o2n_rewrite_classify(p->new_word, opt) != O2N_SITE_NONE) {
                return refuse(why, line, "0x%08x is an instruction the Switch 1 cannot run as it "
                              "is", p->new_word);
            }
        }
        if (check_branch(lay, p, line, why)) {
            return -1;
        }
    }
    for (uint32_t i = 0; i < pf->code.branch_count; i++) {
        if (check_branch(lay, &pf->code.branch[i], pf->code_line[i], why)) {
            return -1;
        }
    }
    return 0;
}

/* --- Into the image ------------------------------------------------------- */

typedef struct {
    const O2nArenaLayout *lay;
    uint64_t addr, area_addr;
    uint32_t area;
} Places;

static uint64_t text_at(void *ctx, const char *module, uint32_t *size)
{
    const Places *at = ctx;
    if (is_cave(module)) {
        *size = at->area;
        return at->area_addr;
    }
    const O2nModuleLayout *ml = find_module(at->lay, module);
    *size = ml ? text_end(ml) : 0;
    return ml ? at->addr + ml->offset : 0;
}

int o2n_patch_file_place(O2nPatchFile *pf, const O2nArenaLayout *lay, uint8_t *image,
                         uint64_t addr, uint32_t *area, uint64_t area_addr, char *why_text,
                         size_t whysz)
{
    const Why why = {why_text, whysz};
    Places at = {lay, addr, area_addr, pf->area};
    char err[O2N_PATCH_FILE_WHY];
    for (uint32_t i = 0; i < pf->patch_count; i++) {
        O2nPatch *p = &pf->patch[i];
        if (!is_cave(p->module) &&
            o2n_rd32(image + find_module(lay, p->module)->offset + p->offset) != p->old_word) {
            return refuse(why, pf->patch_line[i], "Ounce2NX uses %s+0x%x itself", p->module,
                          p->offset);
        }
        if (o2n_patch_branches(p, 1, text_at, &at, err, sizeof(err)) < 0) {
            return refuse(why, pf->patch_line[i], "%s", err);
        }
    }
    for (uint32_t i = 0; i < pf->code.branch_count; i++) {
        if (o2n_patch_branches(&pf->code.branch[i], 1, text_at, &at, err, sizeof(err)) < 0) {
            return refuse(why, pf->code_line[i], "%s", err);
        }
    }
    /* Nothing can fail from here on. */
    if (pf->area) {
        memset(area, 0, pf->area);
        memcpy(area, pf->code.word, pf->code.bytes);
    }
    for (uint32_t i = 0; i < pf->code.branch_count; i++) {
        area[pf->code.branch[i].offset / 4] = pf->code.branch[i].new_word;
    }
    for (uint32_t i = 0; i < pf->patch_count; i++) {
        const O2nPatch *p = &pf->patch[i];
        o2n_wr32(is_cave(p->module) ? (uint8_t *)area + p->offset
                                    : image + find_module(lay, p->module)->offset + p->offset,
                 p->new_word);
    }
    return (int)(pf->patch_count + pf->code.count);
}
