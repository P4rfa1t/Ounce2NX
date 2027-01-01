#include "o2n/cardq.h"
#include "o2n/logflush.h"
#if !defined(_WIN32) && !defined(__SWITCH__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE
#endif
#include "o2n/config.h"
#include "o2n/packpolicy.h"
#include "o2n/vibration.h"
#include "o2n/pgate.h"
#include "o2n/upscale.h"
#include "o2n/bisect.h"

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#else
#include <unistd.h>
#ifndef __SWITCH__
#include <fcntl.h>
#include <sys/file.h>
#endif
#endif

#include "o2n/log.h"
#include "o2n/util.h"

_Static_assert(sizeof(((O2nGameInfo *)0)->bisect) / sizeof(uint64_t) == O2N_BISECT_MAX,
               "gpu_bisect list size");

static const char *const k_trace[] = {"off", "first", "all"};
static const char *const k_stop[] = {"selftest", "map", "run"};
static const char *const k_level[] = {"error", "info", "debug", "trace"};
static const char *const k_vibration[] = {"on", "half", "low", "soft", "off"};
static const char *const k_onoff[] = {"off", "on"};
static const char k_fps_high[] = "fps_high";
/* fourth_core, in both files: 0 off, 1 on, 2 service. */
static const char *const k_fourth_core[] = {"off", "on", "service"};
/* frame_generation, in both files, by O2nFrameGen. */
static const char *const k_frame_gen[] = {"off", "quality", "performance"};
/* console_mode, by O2nConsoleMode. */
static const char *const k_console[] = {"auto", "handheld", "docked"};

/* CPU, GPU and memory MHz by switchbrew's PerformanceConfiguration table.
   0x92220007 is the default: the retail maximum's CPU and GPU (0x92220008:
   1020 and 460.8 MHz) with memory at 1600 instead of 1331.2 MHz. 0x92220008
   is the retail maximum itself. */
const O2nPerfProfile o2n_perf_profiles[O2N_PERF_PROFILE_COUNT] = {
    {0x92220007u, "Cpu1020MhzGpu460MhzEmc1600Mhz"},
    {0x92220008u, "Cpu1020MhzGpu460MhzEmc1331Mhz"},
    {0x00020004u, "Cpu1020MhzGpu384MhzEmc1331Mhz"},
    {0x00010000u, "Cpu1020MhzGpu384Mhz"},
};

int o2n_perf_profile_index(uint32_t id)
{
    for (int i = 0; i < O2N_PERF_PROFILE_COUNT; i++) {
        if (o2n_perf_profiles[i].id == id) {
            return i;
        }
    }
    return -1;
}

const char *o2n_trace_name(O2nTraceMode m)
{
    return (unsigned)m < 3 ? k_trace[m] : "?";
}

const char *o2n_stop_name(O2nBootStop s)
{
    return (unsigned)s < 3 ? k_stop[s] : "?";
}

const char *o2n_level_name(int level)
{
    return (unsigned)level < 4 ? k_level[level] : level == O2N_LOG_OFF ? "off" : "?";
}

void o2n_config_defaults(O2nConfig *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->selftest_cache = true;
    /* Set up for playing: no logs or traces, no overlay, 30 fps with
       dynamic resolution down to 640x360. The upscaler comes from the
       game's profile (o2n_config_game_defaults). */
    cfg->version = O2N_CONFIG_VERSION;
    cfg->log_level = O2N_LOG_OFF;
    cfg->console_mode = O2N_CONSOLE_HANDHELD;
    cfg->perf_profile = o2n_perf_profiles[0].id;
    cfg->docked_output = 720;
    cfg->render_w = O2N_OUTPUT_WIDTH;
    cfg->render_h = O2N_OUTPUT_HEIGHT;
    cfg->dynamic = true;
    cfg->live_model = cfg->live_fg_budget = cfg->raw_spill_adaptive = true;
    cfg->floor_w = 640;
    cfg->floor_h = 360;
    cfg->fps_limit = 30;
    cfg->frame_generation_target = 60;
    cfg->svc_trace = O2N_TRACE_OFF;
    cfg->ipc_trace = O2N_TRACE_OFF;
    cfg->boot_stop = O2N_STOP_RUN;
    cfg->retry_stop = O2N_RETRY_STOP_DEFAULT;
    cfg->overlay = false;
    cfg->start_screen = true;
    cfg->video_capture = false;
}

const uint32_t o2n_texture_sizes[O2N_TEXTURE_SIZE_COUNT] = {2048, 1024, 512, 256, 128};

/* "full" (0) or one of o2n_texture_sizes; false otherwise. */
static bool parse_texture_size(const char *v, uint32_t *out)
{
    if (strcmp(v, "full") == 0) {
        *out = 0;
        return true;
    }
    for (uint32_t i = 0; i < O2N_TEXTURE_SIZE_COUNT; i++) {
        char t[8];
        o2n_snprintf(t, sizeof(t), "%u", o2n_texture_sizes[i]);
        if (strcmp(v, t) == 0) {
            *out = o2n_texture_sizes[i];
            return true;
        }
    }
    return false;
}

/* Profile keys the runtime no longer takes, and what replaced them (all
   gone profile keys: scripts/o2n_profile.py GONE_KEYS). */
static const struct {
    const char *key, *why;
} k_gone[] = {
    {"reclaim_own", "the runtime gives back what the game maps itself on its own now"},
    {"gpu_compute_order", "the runtime no longer adds those barriers"},
};

static int gone_index(const char *key)
{
    for (size_t i = 0; i < sizeof(k_gone) / sizeof(k_gone[0]); i++) {
        if (strcmp(key, k_gone[i].key) == 0) {
            return (int)i;
        }
    }
    return -1;
}

const char *o2n_config_gone(uint32_t key, const char **why)
{
    if (key >= sizeof(k_gone) / sizeof(k_gone[0])) {
        key = 0;
    }
    if (why) {
        *why = k_gone[key].why;
    }
    return k_gone[key].key;
}

uint32_t o2n_config_framegen(const O2nConfig *cfg, bool network)
{
    return cfg->frame_generation_set || network ? cfg->frame_generation : (uint32_t)O2N_FG_OFF;
}

void o2n_config_game_defaults(O2nConfig *cfg, const O2nGameInfo *gi)
{
    if (!cfg->log_level_set && gi->log_level_set) {
        cfg->log_level_set = true;
        cfg->log_level = gi->log_level;
    }
    if (!cfg->console_mode_set && gi->console_mode_set) {
        cfg->console_mode_set = true;
        cfg->console_mode = gi->console_mode;
    }
    if (!cfg->texture_size_set) {
        cfg->texture_size_set = true;
        cfg->texture_size = gi->texture_size;
    }
    if (!cfg->vibration_set) {
        cfg->vibration_set = true;
        cfg->vibration = gi->vibration < O2N_ARRAY_SIZE(k_vibration) ? gi->vibration : 0;
    }
    if (!cfg->ram_compression_set) {
        cfg->ram_compression_set = true;
        cfg->ram_compression = gi->ram_compression;
    }
    if (!cfg->fourth_core_set) {
        cfg->fourth_core_set = true;
        cfg->fourth_core = gi->fourth_core;
    }
    /* frame_generation_set stays: it counts only where the network is
       (o2n_config_framegen), and is not saved as the player's choice. */
    if (!cfg->frame_generation_set) {
        cfg->frame_generation = gi->frame_generation;
    }
    if (!cfg->frame_generation_target_set) {
        cfg->frame_generation_target_set = true;
        if (gi->frame_generation_target == 30 || gi->frame_generation_target == 45 ||
            gi->frame_generation_target == 60 ||
            gi->frame_generation_target == O2N_FG_TARGET_AUTO) {
            cfg->frame_generation_target = gi->frame_generation_target;
        }
    }
    if (!cfg->perf_profile_set) {
        cfg->perf_profile_set = true;
        /* A zeroed O2nGameInfo (no game.ini read) has no valid one. */
        cfg->perf_profile = o2n_perf_profile_index(gi->perf_profile) >= 0
                                ? gi->perf_profile
                                : o2n_perf_profiles[0].id;
    }
    if (!cfg->render_set) {
        cfg->render_set = true;
        if (gi->render_w) {
            cfg->render_w = gi->render_w;
            cfg->render_h = gi->render_h;
        }
    }
    if (!cfg->dynamic_set) {
        cfg->dynamic_set = true;
        cfg->dynamic = !gi->dynamic_off;
    }
    if (!cfg->floor_set) {
        cfg->floor_set = true;
        if (gi->floor_w) {
            cfg->floor_w = gi->floor_w;
            cfg->floor_h = gi->floor_h;
        }
    }
    if (!cfg->language_set) {
        cfg->language_set = true;
        o2n_strlcpy(cfg->language, gi->language, sizeof(cfg->language));
    }
    if (!cfg->upscaling_set) {
        cfg->upscaling_set = true;
        for (uint32_t k = 0; gi->upscale_group[0] && k < gi->option_count; k++) {
            const char *name = gi->option[k].name;
            size_t g = o2n_option_group_len(name);
            if (gi->option[k].default_on && name[g] == ':' &&
                strlen(gi->upscale_group) == g && strncmp(name, gi->upscale_group, g) == 0) {
                o2n_strlcpy(cfg->upscaling, name + g + 1, sizeof(cfg->upscaling));
                break;
            }
        }
    }
    cfg->shader_replay = gi->shader_replay;
    cfg->shader_replay.shader_skip_n = 0;
    for (uint32_t i = 0; i < gi->shader_skip_count; i++) {
        const O2nShaderSkip *skip = &gi->shader_skip[i];
        if (!skip->option || o2n_option_on(gi, cfg, skip->option - 1u, NULL)) {
            cfg->shader_replay.shader_skip[cfg->shader_replay.shader_skip_n++] = skip->key;
        }
    }
}

/* Decimal or 0x hex; the whole string must be a number. */
static bool parse_u64(const char *v, uint64_t *out)
{
    if (!*v || *v == '-') {
        return false;
    }
    char *end = NULL;
    unsigned long long x = strtoull(v, &end, 0);
    if (!end || *end) {
        return false;
    }
    *out = x;
    return true;
}

static int lookup(const char *v, const char *const *names, int count)
{
    for (int i = 0; i < count; i++) {
        if (strcmp(v, names[i]) == 0) {
            return i;
        }
    }
    return -1;
}

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) {
        s[--n] = 0;
    }
    return s;
}

/* A language code as the system writes them ("en-US", "ja", "zh-Hans"):
   letters, digits and '-', starting with a letter, at most 7 bytes. */
static bool language_valid(const char *v)
{
    size_t n = strlen(v);
    if (n == 0 || n > 7 || !((v[0] >= 'a' && v[0] <= 'z') || (v[0] >= 'A' && v[0] <= 'Z'))) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = v[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-')) {
            return false;
        }
    }
    return true;
}

/* An option name: letters, digits and '_', 1..O2N_OPTION_NAME_MAX - 1 bytes. */
static bool option_name_valid(const char *v, size_t n)
{
    if (n == 0 || n >= O2N_OPTION_NAME_MAX) {
        return false;
    }
    uint32_t colons = 0;
    for (size_t i = 0; i < n; i++) {
        char c = v[i];
        if (c == ':' && i > 0 && i + 1 < n && ++colons == 1) {
            continue; /* <group>:<value> */
        }
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_')) {
            return false;
        }
    }
    return true;
}

size_t o2n_option_group_len(const char *name)
{
    const char *colon = strchr(name, ':');
    return colon ? (size_t)(colon - name) : 0;
}

bool o2n_option_same_group(const char *a, const char *b)
{
    size_t n = o2n_option_group_len(a);
    return n && n == o2n_option_group_len(b) && strncmp(a, b, n) == 0;
}

/* The length of the first word of v (up to a space, a tab or the end). */
static size_t word_len(const char *v)
{
    size_t n = 0;
    while (v[n] && v[n] != ' ' && v[n] != '\t') {
        n++;
    }
    return n;
}

/* A pack key: exactly 16 hex digits at v, ended by a space, a tab or the
   end; *end after it. */
static bool parse_key16(const char *v, uint64_t *key, const char **end)
{
    uint64_t k = 0;
    size_t i = 0;
    for (; v[i] && v[i] != ' ' && v[i] != '\t'; i++) {
        char c = v[i];
        int d = c >= '0' && c <= '9'   ? c - '0'
                : c >= 'a' && c <= 'f' ? c - 'a' + 10
                : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                       : -1;
        if (d < 0 || i >= 16) {
            return false;
        }
        k = k << 4 | (uint64_t)d;
    }
    if (i != 16) {
        return false;
    }
    *key = k;
    *end = v + i;
    return true;
}

/* Parse a complete list before publishing any part of it. Pack keys are
   exactly 16 hex digits, matching shader_swap and gpu_half_rate_shader. */
static uint32_t replay_keys(const char *v, uint64_t *keys, uint32_t max)
{
    uint32_t n = 0;
    while (*v) {
        if (n == max || !parse_key16(v, &keys[n], &v) || !keys[n]) {
            return 0;
        }
        n++;
        v += strspn(v, " \t");
    }
    return n;
}

static bool shader_replay_parse(O2nGameInfo *gi, const char *key, const char *val)
{
    O2nShaderReplay *r = &gi->shader_replay;
    if (!strcmp(key, "gpu_2pass_blur") || !strcmp(key, "gpu_unseen") ||
        !strcmp(key, "gpu_quad_clear") || !strcmp(key, "gpu_present_direct")) {
        int on = lookup(val, k_onoff, 2);
        if (on < 0) {
            return false;
        }
        if (!strcmp(key, "gpu_2pass_blur")) {
            gi->gpu_2pass_blur_set = true;
            r->gpu_2pass_blur = on != 0;
        } else if (!strcmp(key, "gpu_quad_clear")) {
            r->gpu_quad_clear = on != 0;
        } else if (!strcmp(key, "gpu_present_direct")) {
            r->gpu_present_direct = on != 0;
        } else {
            r->gpu_unseen = on != 0;
        }
        return true;
    }
    uint64_t keys[O2N_SHADER_SPLIT_PASSES + 1];
    uint32_t n = replay_keys(val, keys, O2N_ARRAY_SIZE(keys));
    if (!strcmp(key, "quad_clear_zero")) {
        if (n != 2 || r->quad_clear_n == O2N_SHADER_REPLAY_MAX) {
            return false;
        }
        for (uint32_t i = 0; i < r->quad_clear_n; i++) {
            if (r->quad_clear_zero[i].ps == keys[0]) {
                return false;
            }
        }
        uint32_t i = r->quad_clear_n++;
        r->quad_clear_zero[i].ps = keys[0];
        r->quad_clear_zero[i].vs = keys[1];
        return true;
    }
    if (!strcmp(key, "unseen_cover_ps")) {
        if (n != 2 || r->unseen_cover_ps_n == O2N_SHADER_REPLAY_MAX) {
            return false;
        }
        for (uint32_t j = 0; j < r->unseen_cover_ps_n; j++) {
            if (r->unseen_cover_ps[j].ps == keys[0]) {
                return false;
            }
        }
        uint32_t i = r->unseen_cover_ps_n++;
        r->unseen_cover_ps[i].ps = keys[0];
        r->unseen_cover_ps[i].vs = keys[1];
        return true;
    }
    /* One replacement per original, even across the two mechanisms. */
    if (!n) {
        return false;
    }
    for (uint32_t i = 0; i < r->shader_2pass_n; i++) {
        if (r->shader_2pass[i].original == keys[0]) {
            return false;
        }
    }
    for (uint32_t i = 0; i < r->shader_split_n; i++) {
        if (r->shader_split[i].original == keys[0]) {
            return false;
        }
    }
    if (!strcmp(key, "shader_2pass")) {
        if (n != 3 || r->shader_2pass_n == O2N_SHADER_REPLAY_MAX) {
            return false;
        }
        r->shader_2pass[r->shader_2pass_n++] = (O2nShader2Pass){keys[0], {keys[1], keys[2]}};
        if (!gi->gpu_2pass_blur_set) {
            r->gpu_2pass_blur = true;
        }
        return true;
    }
    if (n < 3 || r->shader_split_n == O2N_SHADER_REPLAY_MAX) {
        return false;
    }
    O2nShaderSplit *split = &r->shader_split[r->shader_split_n++];
    split->original = keys[0];
    split->count = n - 1;
    memcpy(split->pass, keys + 1, split->count * sizeof(keys[0]));
    return true;
}

/* An "@<option> " prefix at *v: false when it names no option declared
   above; else true, with *opt the option's index + 1 (0 without a prefix)
   and *v past the prefix and its blanks. */
static bool parse_option_prefix(const O2nGameInfo *gi, const char **v, uint8_t *opt)
{
    *opt = 0;
    if (**v != '@') {
        return true;
    }
    size_t n = word_len(*v + 1);
    uint32_t k = 0;
    for (uint32_t i = 0; i < gi->option_count; i++) {
        if (strlen(gi->option[i].name) == n && strncmp(gi->option[i].name, *v + 1, n) == 0) {
            k = i + 1;
        }
    }
    if (!k) {
        return false;
    }
    *opt = (uint8_t)k;
    *v += 1 + n;
    while (**v == ' ' || **v == '\t') {
        (*v)++;
    }
    return true;
}

/* "shader_swap = [@<option>] <key> <key> [note]" after the key: true when
   it parses, with the option (index + 1, 0 without one) declared above. */
static bool parse_shader_swap(const O2nGameInfo *gi, const char *v, O2nShaderSwap *sw)
{
    if (!parse_option_prefix(gi, &v, &sw->option)) {
        return false;
    }
    const char *e;
    if (!parse_key16(v, &sw->from, &e) || (*e != ' ' && *e != '\t')) {
        return false;
    }
    while (*e == ' ' || *e == '\t') {
        e++;
    }
    if (!parse_key16(e, &sw->to, &e) || sw->to == sw->from) {
        return false;
    }
    return *e == 0 || *e == ' ' || *e == '\t'; /* then a note */
}

/* "shader_depth_off = [@<option>] <key> [note]" after the key: true when it
   parses, with the option declared above and a key no line before named. */
static bool parse_shader_depth_off(const O2nGameInfo *gi, const char *v, O2nShaderDepthOff *d)
{
    const char *e;
    if (!parse_option_prefix(gi, &v, &d->option) || !parse_key16(v, &d->key, &e) ||
        (*e != 0 && *e != ' ' && *e != '\t')) {
        return false;
    }
    for (uint32_t i = 0; i < gi->shader_depth_off_count; i++) {
        if (gi->shader_depth_off[i].key == d->key) {
            return false;
        }
    }
    return true;
}

static bool parse_shader_skip(O2nGameInfo *gi, const char *v)
{
    const char *end;
    O2nShaderSkip skip;
    if (gi->shader_skip_count >= O2N_SHADER_SKIP_MAX ||
        !parse_option_prefix(gi, &v, &skip.option) || !parse_key16(v, &skip.key, &end) ||
        !skip.key || (*end && *end != ' ' && *end != '\t')) {
        return false;
    }
    gi->shader_skip[gi->shader_skip_count++] = skip;
    return true;
}

/* The option named by the first n bytes of v: its index + 1, 0 if none. */
static uint32_t option_ref(const O2nGameInfo *gi, const char *v, size_t n)
{
    for (uint32_t k = 0; k < gi->option_count; k++) {
        if (strlen(gi->option[k].name) == n && strncmp(gi->option[k].name, v, n) == 0) {
            return k + 1;
        }
    }
    return 0;
}

/* A decimal number of 1..4 digits from *s, 16..4096. */
static bool parse_dim(const char **s, uint16_t *out)
{
    const char *p = *s;
    uint32_t v = 0;
    int digits = 0;
    while (*p >= '0' && *p <= '9' && digits < 5) {
        v = v * 10 + (uint32_t)(*p++ - '0');
        digits++;
    }
    if (digits == 0 || digits > 4 || v < 16 || v > 4096) {
        return false;
    }
    *out = (uint16_t)v;
    *s = p;
    return true;
}

/* A decimal number of 1..3 digits from *s, lo..hi. */
static bool parse_small(const char **s, uint32_t lo, uint32_t hi, uint32_t *out)
{
    const char *p = *s;
    uint32_t v = 0;
    int digits = 0;
    while (*p >= '0' && *p <= '9' && digits < 4) {
        v = v * 10 + (uint32_t)(*p++ - '0');
        digits++;
    }
    if (digits == 0 || digits > 3 || v < lo || v > hi) {
        return false;
    }
    *out = v;
    *s = p;
    return true;
}

static bool o2n_parse_mem_calm(O2nGameInfo *gi, bool page, const char *val)
{
    bool *seen = page ? &gi->page_cache_set : &gi->collect_calm_set;
    if (*seen) {
        return false;
    }
    *seen = true;
    if (!strcmp(val, "off")) {
        return true;
    }
    if (strncmp(val, "on ", 3) || strlen(val) >= O2N_PATCH_NOTE_MAX) {
        return false;
    }
    O2nPatch a, b;
    uint32_t mib = 256;
    if (page) {
        if (!o2n_patch_parse(val + 3, &a) || a.branch || !a.new_word || (a.new_word & 3)) {
            return false;
        }
        b = (O2nPatch){.module = "main", .offset = a.new_word};
    } else if (!o2n_patch_parse_entry(val + 3, &a) || !o2n_patch_parse_entry(a.note, &b) ||
               strcmp(b.module, "main") || !b.old_word) {
        return false;
    }
    const char *s = page ? a.note : b.note;
    if (strcmp(a.module, "main") || !a.old_word || a.offset == b.offset ||
        ((page || *s) && (!parse_small(&s, 1, 999, &mib) || *s))) {
        return false;
    }
    if (page) {
        gi->page_cache = a;
        gi->page_flush = b;
        gi->page_min_mib = mib;
    } else {
        gi->gc_enter = a;
        gi->gc_try = b;
        gi->gc_min_mib = mib;
    }
    return true;
}

/* size_step = <width>x<height>, each 1..512 */
static bool parse_scene_step(const char *val, O2nGameInfo *gi)
{
    uint32_t w, h;
    const char *d = val;
    if (gi->scene_step_w || !parse_small(&d, 1, 512, &w) || *d++ != 'x' ||
        !parse_small(&d, 1, 512, &h) || *d) {
        return false;
    }
    gi->scene_step_w = (uint16_t)w;
    gi->scene_step_h = (uint16_t)h;
    return true;
}

/* <width>x<height>, each 16..4096, and nothing after it. */
static bool parse_wxh(const char *v, uint16_t *w, uint16_t *h)
{
    return parse_dim(&v, w) && *v++ == 'x' && parse_dim(&v, h) && !*v;
}

/* scene_size = <module>+0x<offset> 0x<old> 0x<new> <value> [note] */
static bool parse_scene_site(const char *val, O2nSceneSite *out)
{
    memset(out, 0, sizeof(*out));
    /* The value is the fourth word: take it out, so the note keeps its full
       length, and parse the rest as a patch line. */
    char line[640];
    o2n_strlcpy(line, val, sizeof(line));
    char *v = line;
    for (int w = 0; w < 3; w++) {
        while (*v == ' ' || *v == '\t') {
            v++;
        }
        v += word_len(v);
    }
    while (*v == ' ' || *v == '\t') {
        v++;
    }
    char value[24];
    size_t n = word_len(v);
    if (n == 0 || n >= sizeof(value)) {
        return false;
    }
    memcpy(value, v, n);
    value[n] = 0;
    memmove(v, v + n, strlen(v + n) + 1);
    if (!o2n_patch_parse(line, &out->site)) {
        return false;
    }
    /* A rank suffix: -<rank>/<ranks>. */
    char *dash = memchr(value, '-', n);
    if (dash) {
        const char *r = dash + 1;
        uint32_t rank, ranks;
        if (!parse_small(&r, 0, O2N_SCENE_RANK_MAX, &rank) || *r++ != '/' ||
            !parse_small(&r, 1, O2N_SCENE_RANK_MAX, &ranks) || *r || rank > ranks) {
            return false;
        }
        out->rank = (uint8_t)rank;
        out->ranks = (uint8_t)ranks;
        n = (size_t)(dash - value);
        *dash = 0;
    }
    static const struct {
        const char *name;
        uint8_t mode, height;
    } k_values[] = {
        {"handheld.w", O2N_SCENE_HANDHELD, 0},
        {"handheld.h", O2N_SCENE_HANDHELD, 1},
        {"docked.w", O2N_SCENE_DOCKED, 0},
        {"docked.h", O2N_SCENE_DOCKED, 1},
        {"display.w", O2N_SCENE_DISPLAY, 0},
        {"display.h", O2N_SCENE_DISPLAY, 1},
        {"fps", O2N_SCENE_FPS, 0},
    };
    bool found = n == 5 && strncmp(value, "fixed", 5) == 0;
    if (!found && n == 3 && strncmp(value, "dyn", 3) == 0) {
        out->mode = O2N_SCENE_DYN;
        found = true;
    }
    if (!found && n == 8 && (strcmp(value, "floor.lo") == 0 || strcmp(value, "floor.hi") == 0)) {
        out->mode = O2N_SCENE_FLOOR;
        out->half = value[7] == 'i';
        found = true;
    }
    if (!found && n == 8 && strncmp(value, "interval", 8) == 0) {
        out->mode = O2N_SCENE_INTERVAL;
        found = true;
    }
    if (!found && n == 5 && strncmp(value, "limit", 5) == 0) {
        out->mode = O2N_SCENE_LIMIT;
        found = true;
    }
    if (!found && n == 7 && (strcmp(value, "live.lo") == 0 || strcmp(value, "live.hi") == 0)) {
        out->mode = O2N_SCENE_LIVE;
        out->half = value[6] == 'i';
        found = true;
    }
    if (!found && n == 11 &&
        (strcmp(value, "framegen.lo") == 0 || strcmp(value, "framegen.hi") == 0)) {
        out->mode = O2N_SCENE_FRAMEGEN;
        out->half = value[10] == 'i';
        found = true;
    }
    for (size_t i = 0; !found && i < sizeof(k_values) / sizeof(k_values[0]); i++) {
        size_t len = strlen(k_values[i].name);
        if ((n == len || (n == len + 1 && value[len] == 'f')) &&
            strncmp(value, k_values[i].name, len) == 0) {
            out->mode = k_values[i].mode;
            out->height = k_values[i].height;
            out->as_float = n == len + 1;
            found = true;
        }
    }
    bool sized = out->mode == O2N_SCENE_HANDHELD || out->mode == O2N_SCENE_DOCKED;
    if (!found || (dash && !sized)) {
        return false;
    }
    /* A branch (b:/bl:) only as a word written as is: the runtime builds
       the others from the sizes or the fps limit. */
    if (out->site.branch && out->mode != O2N_SCENE_FIXED && out->mode != O2N_SCENE_DYN) {
        return false;
    }
    if (out->mode == O2N_SCENE_LIVE || out->mode == O2N_SCENE_FRAMEGEN) {
        /* Half of an address: a data word, written whole. */
        return out->site.new_word == 0;
    }
    if (out->mode == O2N_SCENE_FLOOR) {
        /* Half of a float built in two moves: a movz or movk (32 or 64
           bit) at shift 0 for the low half, 16 for the high one. No data
           word. */
        uint32_t w = out->site.new_word;
        uint32_t op = w & 0x7f800000;
        return (op == 0x52800000 || op == 0x72800000) && ((w >> 21) & 3) == out->half;
    }
    if (out->mode != O2N_SCENE_FIXED && out->mode != O2N_SCENE_DYN && out->site.new_word != 0) {
        /* A movz (32 or 64 bit) whose shift fits the value: 0 for a size,
           16 for the top half of a float. For a size also a movk at its own
           shift: the size goes into that half of a register built in parts
           (width | height << 32, say). (0: a data word.) */
        uint32_t w = out->site.new_word;
        uint32_t hw = (w >> 21) & 3;
        bool movz = (w & 0x7f800000) == 0x52800000;
        bool movk = (w & 0x7f800000) == 0x72800000 && ((w >> 31) || hw < 2);
        bool dimension = sized || out->mode == O2N_SCENE_DISPLAY;
        if (out->as_float ? !(movz && hw == 1) : !((movz && hw == 0) || (movk && dimension))) {
            return false;
        }
    }
    return true;
}

static uint32_t config_option_index(const O2nConfig *cfg, const char *name)
{
    for (uint32_t k = 0; k < cfg->option_count; k++) {
        if (strcmp(cfg->option_name[k], name) == 0) {
            return k;
        }
    }
    return cfg->option_count;
}

bool o2n_config_set_option(O2nConfig *cfg, const char *name, bool on)
{
    if (!option_name_valid(name, strlen(name))) {
        return false;
    }
    uint32_t k = config_option_index(cfg, name);
    if (k < cfg->option_count) {
        cfg->option_on[k] = on;
        return true;
    }
    if (cfg->option_count >= O2N_OPTION_MAX) {
        return false;
    }
    o2n_strlcpy(cfg->option_name[cfg->option_count], name, O2N_OPTION_NAME_MAX);
    cfg->option_on[cfg->option_count++] = on;
    return true;
}

#define CONFIG_MARKER "# Ounce2NX fork settings (sidecar: " O2N_SETTINGS_EXT_NAME ")"
#define EXT_SUFFIX ".ext.ini"

bool o2n_config_ext_path(const char *path, char *out, size_t cap)
{
    if (!path || !*path || !out) {
        return false;
    }
    size_t n = strlen(path);
    if (n >= 4 && strcmp(path + n - 4, ".ini") == 0) {
        n -= 4;
    }
    if (cap < sizeof(EXT_SUFFIX) || n > cap - sizeof(EXT_SUFFIX)) {
        return false;
    }
    memmove(out, path, n);
    memcpy(out + n, EXT_SUFFIX, sizeof(EXT_SUFFIX));
    return true;
}

/* Settings and its compatibility sidecar form one generation. All changes
   are same-volume renames to empty destinations (also required by libnx).
   A directory rename makes the undo record visible before the first move.
   Renaming it back commits both files. A reset stages two empty placeholders
   but never publishes them. Old .bak files participate in the same rollback. */
#define PAIR_STAGE ".o2n-stage"
#define PAIR_PENDING O2N_SETTINGS_PENDING_SUFFIX
#define PAIR_VERSION "/o2n-settings-v1"
typedef struct {
    char path[4][O2N_PATH_MAX + 16];
    char stage[O2N_PATH_MAX + 32], pending[O2N_PATH_MAX + 32];
#ifdef _WIN32
    HANDLE lock;
#elif defined(__SWITCH__)
    FILE *lock;
    char lock_path[O2N_PATH_MAX + 16];
#else
    int lock;
#endif
} ConfigPair;

/* 0 absent, 1 present, -1 unexpected type or I/O error. Never treat a
   directory or a link to a directory as a settings file or undo record. */
static int config_exists(const char *path, bool directory)
{
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? 0 : -1;
    }
    return !(attr & FILE_ATTRIBUTE_REPARSE_POINT) &&
           !!(attr & FILE_ATTRIBUTE_DIRECTORY) == directory ? 1 : -1;
#else
    struct stat st;
#ifdef __SWITCH__
    int rc = stat(path, &st);
#else
    int rc = lstat(path, &st);
#endif
    if (rc != 0) {
        return errno == ENOENT ? 0 : -1;
    }
    return (directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode)) ? 1 : -1;
#endif
}

static void config_unlock(ConfigPair *p)
{
#ifdef _WIN32
    ReleaseMutex(p->lock);
    CloseHandle(p->lock);
#elif defined(__SWITCH__)
    fclose(p->lock);
    remove(p->lock_path);
#else
    close(p->lock);
#endif
    free(p);
}

static ConfigPair *config_lock(const char *path)
{
    if (!path || !*path || strlen(path) >= O2N_PATH_MAX) {
        return NULL;
    }
    ConfigPair *p = calloc(1, sizeof(*p));
    if (!p || !o2n_config_ext_path(path, p->path[1], sizeof(p->path[1]))) {
        free(p);
        return NULL;
    }
    strcpy(p->path[0], path);
    for (unsigned i = 0; i < 2; i++) {
        strcpy(p->path[i + 2], p->path[i]);
        strcat(p->path[i + 2], ".bak");
    }
    snprintf(p->stage, sizeof(p->stage), "%s" PAIR_STAGE, path);
    snprintf(p->pending, sizeof(p->pending), "%s" PAIR_PENDING, path);
#ifdef _WIN32
    p->lock = CreateMutexA(NULL, FALSE, "Local\\Ounce2NX-SettingsWriter");
    if (p->lock) {
        DWORD rc = WaitForSingleObject(p->lock, INFINITE);
        if (rc == WAIT_OBJECT_0 || rc == WAIT_ABANDONED) {
            return p;
        }
        CloseHandle(p->lock);
    }
#elif defined(__SWITCH__)
    /* Horizon refuses a second writable open. A stale empty file is fine. */
    snprintf(p->lock_path, sizeof(p->lock_path), "%s.o2n-lock", path);
    /* Check a stale lock before taking it. A path stat after opening can
       itself require a second open on the Switch filesystem. */
    struct stat st;
    if (stat(p->lock_path, &st) == 0) {
        if (S_ISREG(st.st_mode) && st.st_size == 0) {
            p->lock = fopen(p->lock_path, "r+b");
        }
    } else if (errno == ENOENT) {
        p->lock = fopen(p->lock_path, "wbx");
    }
    if (p->lock) {
        return p;
    }
#else
    char parent[O2N_PATH_MAX];
    strcpy(parent, path);
    char *sep = strrchr(parent, '/');
    if (sep) {
        *(sep == parent ? sep + 1 : sep) = 0;
    }
    p->lock = open(sep ? parent : ".", O_RDONLY);
    if (p->lock >= 0) {
        if (flock(p->lock, LOCK_EX) == 0) {
            return p;
        }
        close(p->lock);
    }
#endif
    free(p);
    return NULL;
}

static const char *const pair_names[] = {"/new0", "/new1", "/old0", "/old1", "/old2", "/old3", PAIR_VERSION};

static bool config_discard(const char *dir)
{
    int exists = config_exists(dir, true);
    if (exists != 1) {
        return exists == 0;
    }
    char name[O2N_PATH_MAX + 64];
    snprintf(name, sizeof(name), "%s" PAIR_VERSION, dir);
    int owned = config_exists(name, false);
    if (owned < 0) {
        return false;
    }
    for (unsigned i = 0; owned && i < O2N_ARRAY_SIZE(pair_names); i++) {
        snprintf(name, sizeof(name), "%s%s", dir, pair_names[i]);
        int file = config_exists(name, false);
        if (file < 0 || (file && remove(name) != 0)) {
            return false;
        }
    }
#ifdef _WIN32
    return _rmdir(dir) == 0;
#else
    return rmdir(dir) == 0;
#endif
}

static bool config_recover(ConfigPair *p)
{
    int pending = config_exists(p->pending, true);
    if (pending != 1) {
        return pending == 0;
    }
    char name[O2N_PATH_MAX + 64];
    snprintf(name, sizeof(name), "%s" PAIR_VERSION, p->pending);
    if (config_exists(name, false) != 1 || config_exists(p->stage, true) != 0) {
        return false;
    }
    /* Undo published files first. Moving back to the staging slot records
       progress even if recovery itself stops before restoring the originals. */
    for (unsigned i = 0; i < 2; i++) {
        snprintf(name, sizeof(name), "%s%s", p->pending, pair_names[i]);
        int staged = config_exists(name, false);
        if (staged < 0 || (!staged && (config_exists(p->path[i], false) != 1 ||
                                      rename(p->path[i], name) != 0))) {
            return false;
        }
    }
    for (unsigned i = 0; i < 4; i++) {
        snprintf(name, sizeof(name), "%s%s", p->pending, pair_names[i + 2]);
        int saved = config_exists(name, false);
        if (saved < 0 || (saved && (config_exists(p->path[i], false) != 0 ||
                                    rename(name, p->path[i]) != 0))) {
            return false;
        }
    }
    if (rename(p->pending, p->stage) != 0) {
        return false;
    }
    config_discard(p->stage);
    return true;
}

typedef struct {
    bool from_fork_writer;
    bool live_model, live_fg_budget, raw_spill_adaptive;
    bool diagnostics, draw_timing, video_capture;
    bool selftest_cache, docked_as_handheld, diag_hold_frame, diag_ui_dst_alpha_bypass;
} ConfigKeys;

static const char *const raw_rates[] = {"auto", "1", "2", "4", "8"};

static bool parse_raw_rate(const char *val, uint8_t *rate)
{
    int i = lookup(val, raw_rates, O2N_ARRAY_SIZE(raw_rates));
    if (i < 0) {
        return false;
    }
    *rate = i ? 1u << (i - 1) : 0;
    return true;
}

static const char *raw_rate_text(uint8_t rate)
{
    for (unsigned i = 1; i < O2N_ARRAY_SIZE(raw_rates); ++i) {
        if (rate == 1u << (i - 1)) {
            return raw_rates[i];
        }
    }
    return raw_rates[0];
}

static bool config_read(O2nConfig *cfg, const char *path, ConfigKeys *keys)
{
    o2n_config_defaults(cfg);
    FILE *f = fopen(path, "r");
#ifdef __SWITCH__
    if (!f && errno == ENOENT) {
        char backup[O2N_PATH_MAX + 16];
        snprintf(backup, sizeof(backup), "%s.bak", path);
        f = fopen(backup, "r");
    }
#endif
    if (!f) {
        return errno == ENOENT;
    }
    char line[640];
    while (fgets(line, sizeof(line), f)) {
        char *s = trim(line);
        if (strcmp(s, CONFIG_MARKER) == 0) {
            keys->from_fork_writer = true;
        }
        if (!*s || *s == '#' || *s == ';') {
            continue;
        }
        char *eq = strchr(s, '=');
        if (!eq) {
            continue;
        }
        *eq = 0;
        char *key = trim(s);
        char *val = trim(eq + 1);
        int i;
        uint64_t u;
        uint32_t u32;
        uint16_t w, h;
        if (strcmp(key, "docked_output") == 0) {
            if (strcmp(val, "1080") == 0 || strcmp(val, "720") == 0) {
                cfg->docked_output = val[0] == '1' ? 1080u : 720u;
            }
        } else if (strcmp(key, "render") == 0 && parse_wxh(val, &w, &h)) {
            cfg->render_w = w;
            cfg->render_h = h;
            cfg->render_set = true;
        } else if (strcmp(key, "dynamic_floor") == 0 && parse_wxh(val, &w, &h)) {
            cfg->floor_w = w;
            cfg->floor_h = h;
            cfg->floor_set = true;
        } else if (strcmp(key, "dynamic") == 0 && (i = lookup(val, k_onoff, 2)) >= 0) {
            cfg->dynamic = i == 1;
            cfg->dynamic_set = true;
        } else if (!strcmp(key, "live_model") && (i = lookup(val, k_onoff, 2)) >= 0) {
            keys->live_model = true;
            cfg->live_model = i == 1;
        } else if (!strcmp(key, "live_fg_budget") && (i = lookup(val, k_onoff, 2)) >= 0) {
            keys->live_fg_budget = true;
            cfg->live_fg_budget = i == 1;
        } else if (!strcmp(key, "raw_spill_adaptive") && (i = lookup(val, k_onoff, 2)) >= 0) {
            keys->raw_spill_adaptive = true;
            cfg->raw_rate_conflict = cfg->raw_spill_rate_set;
            cfg->raw_spill_adaptive = i == 1;
        } else if (!strcmp(key, "raw_spill_rate")) {
            if (parse_raw_rate(val, &cfg->raw_spill_rate)) {
                cfg->raw_spill_rate_set = true;
                cfg->raw_rate_conflict = keys->raw_spill_adaptive;
            } else {
                cfg->raw_rate_invalid = true;
            }
        } else if (strcmp(key, "texture_size") == 0 && parse_texture_size(val, &u32)) {
            cfg->texture_size = u32;
            cfg->texture_size_set = true;
        } else if (strcmp(key, "vibration") == 0 &&
                   (i = lookup(val, k_vibration, O2N_ARRAY_SIZE(k_vibration))) >= 0) {
            cfg->vibration = (uint32_t)i;
            cfg->vibration_set = true;
        } else if (strcmp(key, "ram_compression") == 0 && (i = lookup(val, k_onoff, 2)) >= 0) {
            cfg->ram_compression = i == 1;
            cfg->ram_compression_set = true;
        } else if (strcmp(key, "fourth_core") == 0 && (i = lookup(val, k_fourth_core, 3)) >= 0) {
            cfg->fourth_core = (uint32_t)i;
            cfg->fourth_core_set = true;
        } else if (strcmp(key, "frame_generation") == 0 &&
                   (i = lookup(val, k_frame_gen, 3)) >= 0) {
            cfg->frame_generation = (uint32_t)i;
            cfg->frame_generation_set = true;
        } else if (strcmp(key, "frame_generation_target") == 0) {
            if (strcmp(val, "60") == 0 || strcmp(val, "45") == 0 || strcmp(val, "30") == 0) {
                cfg->frame_generation_target = val[0] == '6' ? 60u : val[0] == '4' ? 45u : 30u;
                cfg->frame_generation_target_set = true;
            } else if (strcmp(val, "auto") == 0) {
                cfg->frame_generation_target = O2N_FG_TARGET_AUTO;
                cfg->frame_generation_target_set = true;
            }
        } else if (strcmp(key, "console_mode") == 0 && (i = lookup(val, k_console, 3)) >= 0) {
            cfg->console_mode = (uint32_t)i;
            cfg->console_mode_set = true;
        } else if (strcmp(key, "performance_profile") == 0 && parse_u64(val, &u) &&
                   u <= UINT32_MAX && o2n_perf_profile_index((uint32_t)u) >= 0) {
            cfg->perf_profile = (uint32_t)u;
            cfg->perf_profile_set = true;
        } else if (strcmp(key, "language") == 0) {
            /* console, or a language code. */
            if (strcmp(val, "console") == 0) {
                cfg->language[0] = 0;
                cfg->language_set = true;
            } else if (language_valid(val)) {
                o2n_strlcpy(cfg->language, val, sizeof(cfg->language));
                cfg->language_set = true;
            }
        } else if (strcmp(key, "upscaling") == 0) {
            /* none, or the value part of an upscale group member's name. */
            size_t n = strlen(val);
            if (strcmp(val, "none") == 0) {
                cfg->upscaling[0] = 0;
                cfg->upscaling_set = true;
            } else if (option_name_valid(val, n) && !strchr(val, ':')) {
                memcpy(cfg->upscaling, val, n + 1);
                cfg->upscaling_set = true;
            }
        } else if (strcmp(key, "retry_stop") == 0) {
            if (strcmp(val, "off") == 0) {
                cfg->retry_stop = 0;
            } else if (parse_u64(val, &u) && u <= O2N_RETRY_STOP_MAX) {
                cfg->retry_stop = (uint32_t)u;
            }
        } else if (strcmp(key, "log_level") == 0 && strcmp(val, "off") == 0) {
            cfg->log_level = O2N_LOG_OFF;
            cfg->log_level_set = true;
        } else if (strcmp(key, "log_level") == 0 && (i = lookup(val, k_level, 4)) >= 0) {
            cfg->log_level = i;
            cfg->log_level_set = true;
        } else if (strcmp(key, "svc_trace") == 0 && (i = lookup(val, k_trace, 3)) >= 0) {
            cfg->svc_trace = (O2nTraceMode)i;
        } else if (strcmp(key, "ipc_trace") == 0 && (i = lookup(val, k_trace, 3)) >= 0) {
            cfg->ipc_trace = (O2nTraceMode)i;
        } else if (strcmp(key, "boot_stop") == 0 && (i = lookup(val, k_stop, 3)) >= 0) {
            cfg->boot_stop = (O2nBootStop)i;
        } else if (strcmp(key, "overlay") == 0 && (i = lookup(val, k_onoff, 2)) >= 0) {
            cfg->overlay = i == 1;
        } else if (strcmp(key, "start_screen") == 0 && (i = lookup(val, k_onoff, 2)) >= 0) {
            cfg->start_screen = i == 1;
        } else if (strcmp(key, "video_capture") == 0 && (i = lookup(val, k_onoff, 2)) >= 0) {
            keys->video_capture = true;
            cfg->video_capture = i == 1;
        } else if (strcmp(key, "selftest_cache") == 0 && (i = lookup(val, k_onoff, 2)) >= 0) {
            keys->selftest_cache = true;
            cfg->selftest_cache = i == 1;
        } else if (strcmp(key, "docked_as_handheld") == 0 && (i = lookup(val, k_onoff, 2)) >= 0) {
            keys->docked_as_handheld = true;
            cfg->docked_as_handheld = i == 1;
        } else if (strcmp(key, "diagnostics") == 0 && (i = lookup(val, k_onoff, 2)) >= 0) {
            keys->diagnostics = true;
            cfg->diagnostics = i == 1;
        } else if (strcmp(key, "diag_hold_frame") == 0 && parse_u64(val, &u) && u <= UINT32_MAX) {
            keys->diag_hold_frame = true;
            cfg->diag_hold_frame = (uint32_t)u;
        } else if (strcmp(key, "diag_ui_dst_alpha_bypass") == 0 && (i = lookup(val, k_onoff, 2)) >= 0) {
            keys->diag_ui_dst_alpha_bypass = true;
            cfg->diag_ui_dst_alpha_bypass = i == 1;
        } else if (strcmp(key, "draw_timing") == 0 && (i = lookup(val, k_onoff, 2)) >= 0) {
            keys->draw_timing = true;
            cfg->draw_timing = i == 1;
        } else if (strcmp(key, "draw_dump_sticks") == 0 && (i = lookup(val, k_onoff, 2)) >= 0) {
            cfg->draw_dump_sticks = i == 1;
        } else if (strcmp(key, "fps_limit") == 0) {
            uint64_t n;
            if (strcmp(val, "off") == 0) {
                cfg->fps_limit = 0;
            } else if (parse_u64(val, &n) &&
                       (n == 0 || (n >= O2N_FPS_LIMIT_MIN && n <= O2N_FPS_LIMIT_MAX))) {
                cfg->fps_limit = (uint32_t)n;
            }
        } else if (strcmp(key, "option") == 0) {
            /* option = <name> on|off; anything else is ignored. */
            size_t n = word_len(val);
            char name[O2N_OPTION_NAME_MAX];
            if (option_name_valid(val, n)) {
                memcpy(name, val, n);
                name[n] = 0;
                if ((i = lookup(trim(val + n), k_onoff, 2)) >= 0) {
                    o2n_config_set_option(cfg, name, i == 1);
                }
            }
        }
    }
    bool ok = !ferror(f);
    return fclose(f) == 0 && ok;
}

static bool extended_vibration(uint32_t mode)
{
    return mode == O2N_VIB_HALF || mode == O2N_VIB_LOW || mode == O2N_VIB_SOFT;
}

static bool extended_texture(const O2nConfig *cfg)
{
    return cfg->texture_size_set && (cfg->texture_size == 256 || cfg->texture_size == 128);
}

static bool extended_upscaler(const char *name)
{
    return *name && strcmp(name, "none") && strcmp(name, "bilinear") &&
           strcmp(name, "sharp") && strcmp(name, "fsr1");
}

static const char *extended_aa(const O2nConfig *cfg)
{
    for (uint32_t i = 0; i < cfg->option_count; i++) {
        const char *name = cfg->option_name[i];
        if (cfg->option_on[i] &&
            (!strcmp(name, "aa:fxaa_console") || !strcmp(name, "aa:smaa") ||
             !strcmp(name, "aa:smaa_fast"))) {
            return name;
        }
    }
    return NULL;
}

/* Additional profile options absent from upstream/main. Ordinary options
   stay under primary-file control, even when explicitly switched off. */
static bool extended_option(const char *name)
{
    static const char *const groups[] = {
        "audiopool:", "contact:", "env:", "gbuf:", "gbuffer:", "ibl:", "output:",
        "post:", "reflect:", "spcf:", "temporal:", "texpool:", "trans:",
    };
    static const char *const members[] = {
        "ao:3tap", "ao:fast", "cshadow:on", "shadow:1024", "shadow:1536",
        "shadow:256", "shadow:512", "shadow:768", "shadow:game", "ue_limit",
    };
    for (size_t i = 0; i < O2N_ARRAY_SIZE(groups); i++) {
        if (!strncmp(name, groups[i], strlen(groups[i]))) {
            return true;
        }
    }
    return lookup(name, members, O2N_ARRAY_SIZE(members)) >= 0 ||
           (!strncmp(name, "up:", 3) && extended_upscaler(name + 3));
}

static bool merge_options(O2nConfig *cfg, const O2nConfig *ext)
{
    /* Only a missing selection indicates a dropped AA mode. An explicit
       off for that name must survive even when another mode is selected. */
    const char *aa = extended_aa(ext);
    bool restore_aa = aa && config_option_index(cfg, aa) == cfg->option_count;
    if (restore_aa) {
        if (!o2n_config_set_option(cfg, aa, true)) {
            return false;
        }
        for (uint32_t i = 0; i < cfg->option_count; i++) {
            if (o2n_option_same_group(cfg->option_name[i], aa)) {
                cfg->option_on[i] = !strcmp(cfg->option_name[i], aa);
            }
        }
    }
    for (uint32_t i = 0; i < ext->option_count; i++) {
        const char *name = ext->option_name[i];
        if (!(restore_aa && o2n_option_same_group(name, aa)) && !extended_option(name)) {
            continue;
        }
        if (config_option_index(cfg, name) < cfg->option_count) {
            continue;
        }
        bool on = ext->option_on[i];
        for (uint32_t k = 0; on && k < cfg->option_count; k++) {
            if (cfg->option_on[k] && o2n_option_same_group(name, cfg->option_name[k])) {
                on = false;
            }
        }
        if (!o2n_config_set_option(cfg, name, on)) {
            return false;
        }
    }
    return true;
}

static bool config_load_pair(O2nConfig *cfg, const ConfigPair *p)
{
    ConfigKeys main_keys = {0}, ext_keys = {0};
    if (!config_read(cfg, p->path[0], &main_keys)) {
        return false;
    }
    if (main_keys.from_fork_writer) {
        return true;
    }
    O2nConfig ext;
    if (!config_read(&ext, p->path[1], &ext_keys)) {
        return false;
    }
    /* Explicit sidecar overrides apply only to unmarked settings. Missing
       or invalid keys must leave the primary values and profile defaults intact. */
    if (ext_keys.diagnostics) {
        cfg->diagnostics = ext.diagnostics;
    }
    if (ext_keys.draw_timing) {
        cfg->draw_timing = ext.draw_timing;
    }
    if (ext_keys.video_capture) {
        cfg->video_capture = ext.video_capture;
    }
    if (ext.log_level_set) {
        cfg->log_level = ext.log_level;
        cfg->log_level_set = true;
    }
    if (cfg->vibration == O2N_VIB_ON && extended_vibration(ext.vibration)) {
        cfg->vibration = ext.vibration;
        cfg->vibration_set = true;
    }
    if ((!cfg->texture_size_set || cfg->texture_size == 512) && extended_texture(&ext)) {
        cfg->texture_size = ext.texture_size;
        cfg->texture_size_set = true;
    }
    if (!extended_upscaler(cfg->upscaling) && ext.upscaling_set && extended_upscaler(ext.upscaling)) {
        memcpy(cfg->upscaling, ext.upscaling, sizeof(cfg->upscaling));
        cfg->upscaling_set = true;
    }
    cfg->ext_raw_rate_invalid = ext.raw_rate_invalid;
    cfg->ext_raw_rate_conflict = ext.raw_rate_conflict;
    if (!cfg->raw_spill_rate_set && ext.raw_spill_rate_set) {
        cfg->raw_spill_rate = ext.raw_spill_rate;
        cfg->raw_spill_rate_set = true;
    }
    if (!main_keys.raw_spill_adaptive && ext_keys.raw_spill_adaptive) {
        cfg->raw_spill_adaptive = ext.raw_spill_adaptive;
    }
    if (!main_keys.live_model && ext_keys.live_model) {
        cfg->live_model = ext.live_model;
    }
    if (!main_keys.live_fg_budget && ext_keys.live_fg_budget) {
        cfg->live_fg_budget = ext.live_fg_budget;
    }
    if (!main_keys.selftest_cache && ext_keys.selftest_cache) {
        cfg->selftest_cache = ext.selftest_cache;
    }
    if (!main_keys.docked_as_handheld && ext_keys.docked_as_handheld) {
        cfg->docked_as_handheld = ext.docked_as_handheld;
    }
    if (!main_keys.diag_hold_frame && ext_keys.diag_hold_frame) {
        cfg->diag_hold_frame = ext.diag_hold_frame;
    }
    if (!main_keys.diag_ui_dst_alpha_bypass && ext_keys.diag_ui_dst_alpha_bypass) {
        cfg->diag_ui_dst_alpha_bypass = ext.diag_ui_dst_alpha_bypass;
    }
    return merge_options(cfg, &ext);
}

static bool write_fork_scalars(FILE *f, const O2nConfig *cfg)
{
    bool ok = true;
    if (cfg->raw_spill_rate_set) {
        ok &= fprintf(f, "raw_spill_rate = %s\n", raw_rate_text(cfg->raw_spill_rate)) >= 0;
    } else {
        ok &= fprintf(f, "raw_spill_adaptive = %s\n", k_onoff[cfg->raw_spill_adaptive]) >= 0;
    }
    ok &= fprintf(f, "live_model = %s\n", k_onoff[cfg->live_model]) >= 0;
    ok &= fprintf(f, "live_fg_budget = %s\n", k_onoff[cfg->live_fg_budget]) >= 0;
    ok &= fprintf(f, "selftest_cache = %s\n", k_onoff[cfg->selftest_cache]) >= 0;
    ok &= fprintf(f, "docked_as_handheld = %s\n", k_onoff[cfg->docked_as_handheld]) >= 0;
    ok &= fprintf(f, "diag_hold_frame = %u\n", (unsigned)cfg->diag_hold_frame) >= 0;
    ok &= fprintf(f, "diag_ui_dst_alpha_bypass = %s\n", k_onoff[cfg->diag_ui_dst_alpha_bypass ? 1 : 0]) >= 0;
    return ok;
}

/* Rewrite even at defaults so a later unmarked save cannot revive old choices. */
static bool config_write_ext(FILE *f, const O2nConfig *cfg)
{
    bool ok = fprintf(f, "version = %d\n", O2N_CONFIG_VERSION) >= 0;
    ok &= write_fork_scalars(f, cfg);
    if (extended_vibration(cfg->vibration)) {
        ok &= fprintf(f, "vibration = %s\n", k_vibration[cfg->vibration]) >= 0;
    }
    if (extended_texture(cfg)) {
        ok &= fprintf(f, "texture_size = %u\n", cfg->texture_size) >= 0;
    }
    if (cfg->upscaling_set && extended_upscaler(cfg->upscaling)) {
        ok &= fprintf(f, "upscaling = %s\n", cfg->upscaling) >= 0;
    }
    const char *aa = extended_aa(cfg);
    for (uint32_t k = 0; k < cfg->option_count; k++) {
        const char *name = cfg->option_name[k];
        if ((aa && !strncmp(name, "aa:", 3)) || extended_option(name)) {
            ok &= fprintf(f, "option = %s %s\n", name, k_onoff[cfg->option_on[k]]) >= 0;
        }
    }
    return ok;
}

static bool config_write(FILE *f, const O2nConfig *cfg)
{
    bool ok = true;
    ok &= fprintf(f, "# Ounce2NX game settings. Written by the settings app.\n" CONFIG_MARKER "\n") >= 0;
    ok &= fprintf(f, "version = %d\n", O2N_CONFIG_VERSION) >= 0;
    ok &= fprintf(f, "log_level = %s\n", o2n_level_name(cfg->log_level)) >= 0;
    ok &= fprintf(f, "svc_trace = %s\n", o2n_trace_name(cfg->svc_trace)) >= 0;
    ok &= fprintf(f, "ipc_trace = %s\n", o2n_trace_name(cfg->ipc_trace)) >= 0;
    ok &= fprintf(f, "boot_stop = %s\n", o2n_stop_name(cfg->boot_stop)) >= 0;
    if (cfg->retry_stop) {
        ok &= fprintf(f, "retry_stop = %u\n", cfg->retry_stop) >= 0;
    } else {
        ok &= fprintf(f, "retry_stop = off\n") >= 0;
    }
    ok &= fprintf(f, "overlay = %s\n", k_onoff[cfg->overlay ? 1 : 0]) >= 0;
    ok &= fprintf(f, "video_capture = %s\n", k_onoff[cfg->video_capture ? 1 : 0]) >= 0;
    ok &= fprintf(f, "render = %ux%u\n", cfg->render_w, cfg->render_h) >= 0;
    ok &= fprintf(f, "upscaling = %s\n", cfg->upscaling[0] ? cfg->upscaling : "none") >= 0;
    ok &= fprintf(f, "dynamic = %s\n", k_onoff[cfg->dynamic ? 1 : 0]) >= 0;
    ok &= fprintf(f, "dynamic_floor = %ux%u\n", cfg->floor_w, cfg->floor_h) >= 0;
    if (cfg->texture_size) {
        ok &= fprintf(f, "texture_size = %u\n", cfg->texture_size) >= 0;
    } else {
        ok &= fprintf(f, "texture_size = full\n") >= 0;
    }
    ok &= fprintf(f, "vibration = %s\n",
                  k_vibration[cfg->vibration < O2N_ARRAY_SIZE(k_vibration) ? cfg->vibration : 0]) >= 0;
    ok &= fprintf(f, "ram_compression = %s\n", k_onoff[cfg->ram_compression ? 1 : 0]) >= 0;
    ok &= fprintf(f, "fourth_core = %s\n", k_fourth_core[cfg->fourth_core < 3 ? cfg->fourth_core : 0]) >= 0;
    ok &= fprintf(f, "console_mode = %s\n", k_console[cfg->console_mode < 3 ? cfg->console_mode : 0]) >= 0;
    ok &= fprintf(f, "performance_profile = 0x%08x\n",
                  o2n_perf_profile_index(cfg->perf_profile) >= 0 ? cfg->perf_profile
                                                                 : o2n_perf_profiles[0].id) >= 0;
    if (cfg->docked_output == 1080) {
        /* Not in the settings app: written only when set by hand. */
        ok &= fprintf(f, "docked_output = 1080\n") >= 0;
    }
    if (cfg->fps_limit) {
        ok &= fprintf(f, "fps_limit = %u\n", cfg->fps_limit) >= 0;
    } else {
        ok &= fprintf(f, "fps_limit = off\n") >= 0;
    }
    if (cfg->frame_generation_set) {
        ok &= fprintf(f, "frame_generation = %s\n", k_frame_gen[cfg->frame_generation < 3 ? cfg->frame_generation : 0]) >= 0;
    }
    if (cfg->frame_generation_target_set) {
        ok &= fprintf(f, "frame_generation_target = %s\n", cfg->frame_generation_target == 30 ? "30" :
                      cfg->frame_generation_target == 45 ? "45" :
                      cfg->frame_generation_target == O2N_FG_TARGET_AUTO ? "auto" : "60") >= 0;
    }
    if (cfg->language_set) {
        ok &= fprintf(f, "language = %s\n", cfg->language[0] ? cfg->language : "console") >= 0;
    }
    ok &= write_fork_scalars(f, cfg);
    ok &= fprintf(f, "diagnostics = %s\n", k_onoff[cfg->diagnostics ? 1 : 0]) >= 0;
    ok &= fprintf(f, "draw_timing = %s\n", k_onoff[cfg->draw_timing ? 1 : 0]) >= 0;
    ok &= fprintf(f, "draw_dump_sticks = %s\n", k_onoff[cfg->draw_dump_sticks ? 1 : 0]) >= 0;
    for (uint32_t k = 0; k < cfg->option_count; k++) {
        ok &= fprintf(f, "option = %s %s\n", cfg->option_name[k], k_onoff[cfg->option_on[k] ? 1 : 0]) >= 0;
    }
    return ok;
}

bool o2n_config_load(O2nConfig *cfg, const char *path)
{
    ConfigPair *p = config_lock(path);
    bool ok = p && config_recover(p) && config_load_pair(cfg, p);
    bool locked = p != NULL;
    if (locked) {
        config_unlock(p);
    }
    if (!ok) {
        o2n_config_defaults(cfg);
        /* A missing parent cannot contain either settings file. */
        if (!locked && path && *path && strlen(path) < O2N_PATH_MAX) {
            char dir[O2N_PATH_MAX];
            strcpy(dir, path);
            char *slash = strrchr(dir, '/');
            if (slash && slash != dir) {
                *slash = 0;
                return config_exists(dir, true) == 0;
            }
        }
    }
    return ok;
}

static bool config_write_changed(FILE *f, const O2nConfig *cfg, const O2nConfig *def, const char *path);

static bool config_publish_changed(ConfigPair *p, const O2nConfig *cfg, const O2nConfig *def)
{
    if (!config_recover(p) || !config_discard(p->stage)) {
        return false;
    }
#ifdef _WIN32
    if (_mkdir(p->stage) != 0) {
#else
    if (mkdir(p->stage, 0700) != 0) {
#endif
        return false;
    }
    char name[O2N_PATH_MAX + 64];
    bool ok = true;
    for (unsigned step = 0; ok && step < 3; step++) {
        unsigned i = step == 0 ? 2 : step - 1;
        snprintf(name, sizeof(name), "%s%s", p->stage, i == 2 ? PAIR_VERSION : pair_names[i]);
        FILE *f = fopen(name, "wbx");
        if (!f) {
            ok = false;
            break;
        }
        if (cfg && i < 2) {
            ok = i ? config_write_ext(f, cfg)
                   : def ? config_write_changed(f, cfg, def, p->path[0]) : config_write(f, cfg);
        }
        ok &= fflush(f) == 0;
        ok &= fclose(f) == 0;
    }
    if (!ok || rename(p->stage, p->pending) != 0) {
        config_discard(p->stage);
        return false;
    }
    for (unsigned i = 0; ok && i < 4; i++) {
        int exists = config_exists(p->path[i], false);
        snprintf(name, sizeof(name), "%s%s", p->pending, pair_names[i + 2]);
        ok = exists == 0 || (exists == 1 && rename(p->path[i], name) == 0);
    }
    for (unsigned i = 0; cfg && ok && i < 2; i++) {
        snprintf(name, sizeof(name), "%s%s", p->pending, pair_names[i]);
        ok = rename(name, p->path[i]) == 0;
    }
    if (!ok || rename(p->pending, p->stage) != 0) {
        config_recover(p);
        return false;
    }
    /* The pair is committed. Only obsolete undo files can remain here. */
    config_discard(p->stage);
    return true;
}

/* The settings, a line each: "key = value", or "key =" for a key the file
   gets no line of. */
typedef struct {
    char text[5120];
    size_t len;
} Lines;

_Static_assert(O2N_OPTION_MAX < O2N_OPTION_FPS_HIGH, "reserve built-in patch conditions");
_Static_assert(2048 + O2N_OPTION_MAX * (O2N_OPTION_NAME_MAX + 16) <= sizeof(((Lines *)0)->text),
               "room for every key and option");

__attribute__((format(printf, 4, 5))) static void put(Lines *l, bool set, const char *key,
                                                      const char *fmt, ...)
{
    l->len += (size_t)snprintf(l->text + l->len, sizeof(l->text) - l->len, "%s =%s", key,
                               set ? " " : "\n");
    if (set) {
        va_list ap;
        va_start(ap, fmt);
        l->len += (size_t)vsnprintf(l->text + l->len, sizeof(l->text) - l->len, fmt, ap);
        va_end(ap);
        l->text[l->len++] = '\n';
        l->text[l->len] = 0;
    }
}

static bool is_key(const char *line, const char *key)
{
    size_t n = strlen(key);
    return n && strncmp(line, key, n) == 0 && line[n] == ' ';
}

static bool has_key(const Lines *l, const char *key)
{
    for (const char *s = l->text; *s; s = strchr(s, '\n') + 1) {
        if (is_key(s, key)) {
            return true;
        }
    }
    return false;
}

/* Takes the lines with this key (NULL: all) out of l and writes them to f. */
static void take(Lines *l, const char *key, FILE *f)
{
    char *kept = l->text;
    for (char *s = l->text, *next; *s; s = next) {
        next = strchr(s, '\n') + 1;
        size_t n = (size_t)(next - s);
        if (key && !is_key(s, key)) {
            memmove(kept, s, n);
            kept += n;
        } else if (next[-2] != '=') {
            fwrite(s, 1, n, f);
        }
    }
    *kept = 0;
}

/* The key of a line of the file; false for a comment and for what is no
   "key = value". */
static bool line_key(const char *line, char *key, size_t size)
{
    char copy[640];
    o2n_strlcpy(copy, line, sizeof(copy));
    char *s = trim(copy);
    char *eq = strchr(s, '=');
    if (*s == '#' || *s == ';' || !eq) {
        return false;
    }
    *eq = 0;
    return o2n_strlcpy(key, trim(s), size) < size;
}

static void config_lines(const O2nConfig *cfg, Lines *l)
{
    l->text[0] = 0;
    l->len = 0;
    put(l, true, "version", "%d", O2N_CONFIG_VERSION);
    put(l, true, "log_level", "%s", o2n_level_name(cfg->log_level));
    put(l, true, "svc_trace", "%s", o2n_trace_name(cfg->svc_trace));
    put(l, true, "ipc_trace", "%s", o2n_trace_name(cfg->ipc_trace));
    put(l, true, "boot_stop", "%s", o2n_stop_name(cfg->boot_stop));
    if (cfg->retry_stop) {
        put(l, true, "retry_stop", "%u", cfg->retry_stop);
    } else {
        put(l, true, "retry_stop", "off");
    }
    put(l, true, "overlay", "%s", k_onoff[cfg->overlay ? 1 : 0]);
    put(l, true, "start_screen", "%s", k_onoff[cfg->start_screen ? 1 : 0]);
    put(l, true, "video_capture", "%s", k_onoff[cfg->video_capture ? 1 : 0]);
    /* What the game's profile decides has a line only when it is set. */
    put(l, cfg->render_set, "render", "%ux%u", cfg->render_w, cfg->render_h);
    put(l, cfg->upscaling_set, "upscaling", "%s", cfg->upscaling[0] ? cfg->upscaling : "none");
    put(l, cfg->dynamic_set, "dynamic", "%s", k_onoff[cfg->dynamic ? 1 : 0]);
    put(l, cfg->floor_set, "dynamic_floor", "%ux%u", cfg->floor_w, cfg->floor_h);
    if (cfg->texture_size) {
        put(l, cfg->texture_size_set, "texture_size", "%u", cfg->texture_size);
    } else {
        put(l, cfg->texture_size_set, "texture_size", "full");
    }
    put(l, cfg->ram_compression_set, "ram_compression", "%s",
        k_onoff[cfg->ram_compression ? 1 : 0]);
    put(l, cfg->fourth_core_set, "fourth_core", "%s",
        k_fourth_core[cfg->fourth_core < 3 ? cfg->fourth_core : 0]);
    put(l, cfg->frame_generation_set, "frame_generation", "%s",
        k_frame_gen[cfg->frame_generation < 3 ? cfg->frame_generation : 0]);
    put(l, cfg->frame_generation_target_set, "frame_generation_target", "%s",
        cfg->frame_generation_target == 30                   ? "30"
        : cfg->frame_generation_target == 45                   ? "45"
        : cfg->frame_generation_target == O2N_FG_TARGET_AUTO ? "auto"
                                                             : "60");
    put(l, true, "console_mode", "%s", k_console[cfg->console_mode < 3 ? cfg->console_mode : 0]);
    put(l, cfg->perf_profile_set, "performance_profile", "0x%08x",
        o2n_perf_profile_index(cfg->perf_profile) >= 0 ? cfg->perf_profile
                                                       : o2n_perf_profiles[0].id);
    put(l, cfg->language_set, "language", "%s", cfg->language[0] ? cfg->language : "console");
    /* Not in the settings app: written only when set by hand. */
    put(l, cfg->docked_output == 1080, "docked_output", "1080");
    if (cfg->fps_limit) {
        put(l, true, "fps_limit", "%u", cfg->fps_limit);
    } else {
        put(l, true, "fps_limit", "off");
    }
    put(l, true, "vibration", "%s", k_vibration[cfg->vibration < O2N_ARRAY_SIZE(k_vibration) ? cfg->vibration : 0]);
    put(l, cfg->raw_spill_rate_set, "raw_spill_rate", "%s", raw_rate_text(cfg->raw_spill_rate));
    put(l, !cfg->raw_spill_rate_set, "raw_spill_adaptive", "%s", k_onoff[cfg->raw_spill_adaptive]);
    put(l, true, "live_model", "%s", k_onoff[cfg->live_model]);
    put(l, true, "live_fg_budget", "%s", k_onoff[cfg->live_fg_budget]);
    put(l, true, "selftest_cache", "%s", k_onoff[cfg->selftest_cache]);
    put(l, true, "docked_as_handheld", "%s", k_onoff[cfg->docked_as_handheld]);
    put(l, true, "diag_hold_frame", "%u", (unsigned)cfg->diag_hold_frame);
    put(l, true, "diag_ui_dst_alpha_bypass", "%s", k_onoff[cfg->diag_ui_dst_alpha_bypass]);
    put(l, true, "diagnostics", "%s", k_onoff[cfg->diagnostics ? 1 : 0]);
    put(l, true, "draw_timing", "%s", k_onoff[cfg->draw_timing ? 1 : 0]);
    put(l, true, "draw_dump_sticks", "%s", k_onoff[cfg->draw_dump_sticks ? 1 : 0]);
    put(l, false, "option", " "); /* the key, also without a choice */
    for (uint32_t k = 0; k < cfg->option_count; k++) {
        put(l, true, "option", "%s %s", cfg->option_name[k], k_onoff[cfg->option_on[k] ? 1 : 0]);
    }
}

/* Where a save writes the new file: beside the one at path. */
static bool part_of(const char *path, char *next, size_t size)
{
    return snprintf(next, size, "%s.part", path) < (int)size;
}

void o2n_config_repair(const char *path)
{
    char next[O2N_PATH_MAX + 8];
    struct stat st;
    FILE *f = part_of(path, next, sizeof(next)) ? fopen(next, "r") : NULL;
    if (!f) {
        return;
    }
    /* A save ends its file with a line's end: without one it is not whole. */
    bool whole = fseek(f, -1, SEEK_END) == 0 && fgetc(f) == '\n';
    fclose(f);
    if (whole && stat(path, &st) != 0) {
        rename(next, path);
    } else {
        remove(next);
    }
}

/* Takes the lines out of l that def has too: what is as the defaults. */
static void drop_same(Lines *l, const Lines *def)
{
    char *kept = l->text;
    for (char *s = l->text, *next; *s; s = next) {
        next = strchr(s, '\n') + 1;
        size_t n = (size_t)(next - s);
        bool same = false;
        for (const char *d = def->text; *d && !same; d = strchr(d, '\n') + 1) {
            same = strncmp(d, s, n) == 0;
        }
        if (!same || is_key(s, "version")) {
            memmove(kept, s, n);
            kept += n;
        }
    }
    *kept = 0;
}

static bool config_publish(ConfigPair *p, const O2nConfig *cfg)
{
    return config_publish_changed(p, cfg, NULL);
}

bool o2n_config_save(const O2nConfig *cfg, const char *path)
{
    ConfigPair *p = config_lock(path);
    if (!p) {
        return false;
    }
    bool ok = cfg && config_publish(p, cfg);
    config_unlock(p);
    return ok;
}

bool o2n_config_reset(O2nConfig *cfg, const O2nGameInfo *gi, const char *path)
{
    ConfigPair *p = config_lock(path);
    if (!p) {
        return false;
    }
    bool ok = config_publish(p, NULL);
    config_unlock(p);
    if (ok) {
        o2n_config_defaults(cfg);
        if (gi) {
            o2n_config_game_defaults(cfg, gi);
        }
    }
    return ok;

}

static bool config_write_changed(FILE *f, const O2nConfig *cfg, const O2nConfig *def, const char *path)
{
    Lines all, left;
    config_lines(cfg, &all);
    left = all;
    char line[640], key[32];
    fprintf(f, CONFIG_MARKER "\n");
    FILE *old = fopen(path, "r");
    bool ok = old || errno == ENOENT;
    if (!old) {
        fprintf(f, "# Ounce2NX game settings. Written by the settings app.\n");
    }
    /* Comments and keys the app does not know stay where they are. */
    bool more = false; /* the line before goes on: longer than one read */
    while (old && fgets(line, sizeof(line), old)) {
        if (!more && strncmp(line, CONFIG_MARKER, strlen(CONFIG_MARKER)) == 0) {
            continue;
        }
        if (!more && line_key(line, key, sizeof(key)) && has_key(&all, key)) {
            take(&left, key, f);
            continue;
        }
        fputs(line, f);
        more = !strchr(line, '\n');
    }
    if (old) {
        ok = !ferror(old); /* what it cannot read is not lost either */
        fclose(old);
    }
    if (more) {
        fputc('\n', f);
    }
    if (def) {
        config_lines(def, &all);
        drop_same(&left, &all);
    }
    take(&left, NULL, f);
    return ok && !ferror(f);
}

bool o2n_config_save_changed(const O2nConfig *cfg, const O2nConfig *def, const char *path)
{
    ConfigPair *p = config_lock(path);
    if (!p) {
        return false;
    }
    bool ok = cfg && config_publish_changed(p, cfg, def);
    config_unlock(p);
    return ok;
}

/* present_gate = <module>+0x<offset> 0x<word there> w<n> [max<k>] [note]: the entry
   form of a patch line, then the register (w0..w15, or x0..x15: the ones the
   probe veneer puts back from what the runtime wrote) at the start of what
   would be the note. */
/* A hook line's register at the start of n (what the entry form left as the
   note): one of kinds ("wx" or "x") and 0..15, the ones the probe veneer puts
   back from what the runtime wrote. *used: the bytes up to what follows,
   blanks included. */
static bool hook_reg_parse(const char *n, const char *kinds, uint32_t *reg, uint32_t *used)
{
    if (!n[0] || !strchr(kinds, n[0]) || n[1] < '0' || n[1] > '9') {
        return false;
    }
    uint32_t r = (uint32_t)(n[1] - '0'), u = 2;
    if (n[2] >= '0' && n[2] <= '9') {
        r = r * 10u + (uint32_t)(n[2] - '0');
        u = 3;
    }
    if (r > 15 || (n[u] && n[u] != ' ' && n[u] != '\t')) {
        return false;
    }
    while (n[u] == ' ' || n[u] == '\t') {
        u++;
    }
    *reg = r;
    *used = u;
    return true;
}

/* The line of a hook with a register and a most: the entry form, the
   register (one of kinds) and max<k> (1 to O2N_PGATE_KMAX; 0 when not
   given) at the start of what would be the note. */
static bool hook_max_parse(const char *val, const char *kinds, O2nPatch *out, uint8_t *reg_out,
                           uint8_t *kmax_out)
{
    O2nPatch p;
    if (!o2n_patch_parse_entry(val, &p)) {
        return false;
    }
    const char *n = p.note;
    uint32_t reg, used;
    if (!hook_reg_parse(n, kinds, &reg, &used)) {
        return false;
    }
    uint32_t kmax = 0;
    if (n[used] == 'm' && n[used + 1] == 'a' && n[used + 2] == 'x') {
        char d = n[used + 3], after = n[used + 4];
        if (d < '1' || d > '0' + (char)O2N_PGATE_KMAX || (after && after != ' ' && after != '\t')) {
            return false;
        }
        kmax = (uint32_t)(d - '0');
        used += 4;
        while (n[used] == ' ' || n[used] == '\t') {
            used++;
        }
    }
    char rest[O2N_PATCH_NOTE_MAX];
    o2n_strlcpy(rest, n + used, sizeof(rest));
    o2n_strlcpy(p.note, rest, sizeof(p.note));
    *out = p;
    *reg_out = (uint8_t)reg;
    *kmax_out = (uint8_t)kmax;
    return true;
}

/* max<n>: the most frames a shown one may end. */
static bool present_gate_parse(const char *val, O2nGameInfo *gi)
{
    return hook_max_parse(val, "wx", &gi->present_gate, &gi->present_gate_reg,
                          &gi->present_gate_kmax);
}

/* frame_steps = <module>+0x<offset> 0x<word there> x<n> [max<k>] [note]: the
   whole register is written, so only x. max<n>: the most steps of a frame. */
static bool frame_steps_parse(const char *val, O2nGameInfo *gi)
{
    return hook_max_parse(val, "x", &gi->frame_steps, &gi->frame_steps_reg,
                          &gi->frame_steps_kmax);
}

/* One word of a hold at *pp: name, a blank, then a percent with at most one
   decimal (1 to 300) as per mille, and with n a / and a count (1 to 255).
   Then blanks. */
static bool hold_word(const char **pp, const char *name, uint32_t *pm, uint32_t *n)
{
    const char *q = *pp;
    size_t len = strlen(name);
    if (strncmp(q, name, len) != 0 || (q[len] != ' ' && q[len] != '\t')) {
        return false;
    }
    q += len;
    while (*q == ' ' || *q == '\t') {
        q++;
    }
    uint32_t v = 0, digits = 0;
    while (*q >= '0' && *q <= '9' && digits < 4) {
        v = v * 10u + (uint32_t)(*q++ - '0');
        digits++;
    }
    if (!digits) {
        return false;
    }
    v *= 10u;
    if (*q == '.') {
        q++;
        if (*q < '0' || *q > '9') {
            return false;
        }
        v += (uint32_t)(*q++ - '0');
    }
    if (v < 10 || v > 3000) {
        return false;
    }
    *pm = v;
    if (n) {
        if (*q++ != '/') {
            return false;
        }
        uint32_t c = 0, cd = 0;
        while (*q >= '0' && *q <= '9' && cd < 3) {
            c = c * 10u + (uint32_t)(*q++ - '0');
            cd++;
        }
        if (!cd || c < 1 || c > 255) {
            return false;
        }
        *n = c;
    }
    if (*q && *q != ' ' && *q != '\t') {
        return false;
    }
    while (*q == ' ' || *q == '\t') {
        q++;
    }
    *pp = q;
    return true;
}

/* Whether q starts with the word w (then a blank or the end). */
static bool word_at(const char *q, const char *w)
{
    size_t n = strlen(w);
    return strncmp(q, w, n) == 0 && (q[n] == ' ' || q[n] == '\t' || !q[n]);
}

/* scene_gpu_time = <module>+0x<offset> 0x<word there> x<n>
   [over <p>/<n> under <p>/<n> hold <p>] [note]: the entry form of a patch
   line, the 64-bit register (x0..x15) that holds the frame's GPU time in
   nanoseconds, then the controller's hold (o2n/config.h). */
static bool scene_gpu_time_parse(const char *val, O2nGameInfo *gi)
{
    O2nPatch p;
    uint32_t reg, used;
    if (!o2n_patch_parse_entry(val, &p) || !hook_reg_parse(p.note, "x", &reg, &used)) {
        return false;
    }
    const char *q = p.note + used;
    uint32_t over = 0, over_n = 0, under = 0, under_n = 0, hold = 0;
    if (word_at(q, "over")) {
        if (!hold_word(&q, "over", &over, &over_n) || !hold_word(&q, "under", &under, &under_n) ||
            !hold_word(&q, "hold", &hold, NULL) || !(under < hold && hold < over) ||
            word_at(q, "over") || word_at(q, "under") || word_at(q, "hold")) {
            return false;
        }
    } else if (word_at(q, "under") || word_at(q, "hold")) {
        return false; /* a hold starts with over */
    }
    char rest[O2N_PATCH_NOTE_MAX];
    o2n_strlcpy(rest, q, sizeof(rest));
    o2n_strlcpy(p.note, rest, sizeof(p.note));
    gi->scene_gpu_time = p;
    gi->scene_gpu_time_reg = (uint8_t)reg;
    gi->scene_gpu_over = (uint16_t)over;
    gi->scene_gpu_under = (uint16_t)under;
    gi->scene_gpu_hold = (uint16_t)hold;
    gi->scene_gpu_over_n = (uint8_t)over_n;
    gi->scene_gpu_under_n = (uint8_t)under_n;
    return true;
}

/* A romfs_hide value: a relative path with non-empty components, no "." or
   "..", that fits. */
static bool romfs_hide_valid(const char *v)
{
    size_t n = strlen(v);
    if (n == 0 || n >= O2N_ROMFS_HIDE_LEN || v[0] == '/' || v[n - 1] == '/') {
        return false;
    }
    const char *c = v;
    while (*c) {
        const char *e = strchr(c, '/');
        size_t len = e ? (size_t)(e - c) : strlen(c);
        if (len == 0 || (len == 1 && c[0] == '.') || (len == 2 && c[0] == '.' && c[1] == '.')) {
            return false;
        }
        c += len + (e ? 1 : 0);
    }
    return true;
}

static bool parse_record_trace(const char *s, O2nRecordTrace *out)
{
    O2nRecordTrace t = {0};
    if (out->build[0] || strspn(s, "0123456789abcdef") != 32 || s[32] != ' ') {
        return false;
    }
    memcpy(t.build, s, 32);
    s += 32;
    uint32_t *fields[] = {&t.put, &t.put_word, &t.read, &t.read_word, &t.fault, &t.fault_word,
                          &t.index, &t.dest, &t.source, &t.root, &t.data, &t.cursor, &t.bytes,
                          &t.object, &t.table, &t.node_sp, &t.inline_bytes, &t.stride, &t.version};
    for (unsigned i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        if (*s != ' ') {
            return false;
        }
        while (*s == ' ') {
            s++;
        }
        char *end;
        if (*s < '0' || *s > '9') {
            return false;
        }
        unsigned long long v = strtoull(s, &end, 0);
        if (end == s || v > UINT32_MAX || (i >= 6 && i < 14 && v > 30)) {
            return false;
        }
        *fields[i] = (uint32_t)v;
        s = end;
    }
    if (strcmp(s, " hold") == 0) {
        t.hold = true;
        s += 5;
    }
    if (*s || !t.version || ((t.put | t.read | t.fault) & 3) || t.put == t.read || t.put == t.fault ||
        t.read == t.fault || ((t.table | t.node_sp | t.inline_bytes | t.stride) & 7) ||
        t.stride < 16 || t.stride > 4096 || t.inline_bytes < t.stride ||
        t.inline_bytes > (1u << 20) || t.inline_bytes % t.stride ||
        t.table > 65536 || t.node_sp > 4096) {
        return false;
    }
    *out = t;
    return true;
}

bool o2n_game_info_load(O2nGameInfo *gi, const char *path)
{
    if (!gi || !path) {
        return false;
    }
    memset(gi, 0, sizeof(*gi));
    gi->live_model = gi->live_fg_budget = gi->raw_spill_adaptive = true;
    gi->memory_pack_card_piece_kib = O2N_CARDQ_PIECE_KIB;
    gi->log_write_ms = O2N_LOG_WRITE_MS;
    gi->log_sync_ms = O2N_LOG_SYNC_MS;
    gi->shader_code_ahead = 2;
    gi->shader_code_small = true;
    gi->shader_code_giveback = true;
    gi->memory_pack_card_below = 128;
    gi->memory_pack_card_layout = 1; /* log */
    gi->memory_pack_card_warm = true;
    gi->zram_store_mib = 32;
    gi->memory = O2N_MEMORY_LAZY;
    gi->lazy_heap_mib = O2N_LAZY_HEAP_MIB_DEFAULT;
    gi->lazy_chunk_kib = O2N_LAZY_CHUNK_KIB_DEFAULT;
    gi->perf_profile = o2n_perf_profiles[0].id;
    gi->lazy_alias = false;
    gi->memory_hide_runtime = true;
    gi->gpu_event_wake = true;
    gi->channel_entries = 32768;
    gi->queue_memory_times = 8;
    gi->ring_spill = true;
    gi->replay_keep = O2N_REPLAY_KEEP_ON;
    gi->zram_pools = true;
    gi->map_headroom_mib = 128;
    gi->shader_prefetch_mib = 0;
    gi->shader_memory_compact = false;
    gi->reclaim_urgent_below_mib = 0;
    gi->memory_wait_wake = false;
    gi->gs_fold = O2N_GS_FOLD_ON;
    gi->caller_prio_own = 1;
    gi->spin_sleep = 1;
    FILE *f = fopen(path, "r");
    if (!f) {
        return false;
    }
    char line[640];
    uint32_t lineno = 0, keep_line = 0;
    for (;;) {
        memset(line, 0, sizeof(line));
        if (!fgets(line, sizeof(line), f)) {
            break;
        }
        lineno++;
        if (!memchr(line, '\n', sizeof(line))) {
            /* A full buffer can be followed by a line ending or EOF. */
            int c = fgetc(f);
            const bool at_eof = c == EOF;
            if (c == '\r') {
                c = fgetc(f);
            }
            if (!at_eof && c != '\n') {
                while (c != '\n' && c != EOF) {
                    c = fgetc(f);
                }
                if (!gi->resilience_bad_line) {
                    gi->resilience_bad_line = lineno;
                }
                continue;
            }
        }
        char *s = trim(line);
        if (!*s || *s == '#' || *s == ';') {
            continue;
        }
        char *eq = strchr(s, '=');
        if (!eq) {
            continue;
        }
        *eq = 0;
        char *key = trim(s);
        char *val = trim(eq + 1);
        uint64_t u;
        if (strcmp(key, "title_id") == 0 && parse_u64(val, &u)) {
            gi->title_id = u;
        } else if (strcmp(key, "name") == 0) {
            o2n_strlcpy(gi->name, val, sizeof(gi->name));
        } else if (strcmp(key, "name.zh-Hans") == 0) {
            o2n_strlcpy(gi->name_zh_hans, val, sizeof(gi->name_zh_hans));
        } else if (strcmp(key, "option") == 0) {
            /* option = <name> on|off <label> */
            size_t n = word_len(val);
            char *rest = trim(val + n);
            size_t m = word_len(rest);
            int on = -1;
            if (m == 2 && strncmp(rest, "on", 2) == 0) {
                on = 1;
            } else if (m == 3 && strncmp(rest, "off", 3) == 0) {
                on = 0;
            }
            const char *label = trim(rest + m);
            bool dup = false;
            char name[O2N_OPTION_NAME_MAX];
            o2n_strlcpy(name, val, n < sizeof(name) ? n + 1 : sizeof(name));
            for (uint32_t k = 0; k < gi->option_count; k++) {
                dup |= strlen(gi->option[k].name) == n && strncmp(gi->option[k].name, val, n) == 0;
                /* One member of a group at most is on by default. */
                dup |= on == 1 && gi->option[k].default_on &&
                       o2n_option_same_group(gi->option[k].name, name);
            }
            if (gi->option_count < O2N_OPTION_MAX && option_name_valid(val, n) && on >= 0 &&
                *label && strlen(label) < O2N_OPTION_LABEL_MAX && !dup &&
                strcmp(name, k_fps_high) != 0) {
                O2nOption *o = &gi->option[gi->option_count++];
                memcpy(o->name, val, n);
                o->name[n] = 0;
                o2n_strlcpy(o->label, label, sizeof(o->label));
                o->default_on = on == 1;
            } else if (!gi->option_bad_line) {
                gi->option_bad_line = lineno;
            }
        } else if (strcmp(key, "patch") == 0) {
            /* An @ prefix names a declared option or the built-in @fps_high. */
            uint32_t set = 0;
            bool set_ok = true;
            if (*val == '@') {
                size_t n = word_len(val + 1);
                if (n == sizeof(k_fps_high) - 1 && strncmp(val + 1, k_fps_high, n) == 0) {
                    set = O2N_OPTION_FPS_HIGH + 1u;
                } else {
                    set = option_ref(gi, val + 1, n);
                }
                set_ok = set != 0;
                val = trim(val + 1 + n);
                if (!set_ok && !gi->option_bad_line) {
                    gi->option_bad_line = lineno;
                }
            }
            if (set_ok && gi->patch_count < O2N_PATCH_MAX &&
                o2n_patch_parse(val, &gi->patch[gi->patch_count])) {
                gi->patch[gi->patch_count++].option = (uint8_t)set;
            } else if (gi->patch_bad++ == 0) {
                gi->patch_bad_line = lineno;
            }
        } else if (strcmp(key, "code") == 0) {
            if (!o2n_code_parse(val, &gi->code) && !gi->code_bad_line) {
                gi->code_bad_line = lineno;
            }
        } else if (strcmp(key, "size") == 0) {
            if (!gi->size_old_line) {
                gi->size_old_line = lineno;
            }
        } else if (strcmp(key, "size_step") == 0) {
            if (!parse_scene_step(val, gi) && !gi->scene_bad_line) {
                gi->scene_bad_line = lineno;
            }
        } else if (strcmp(key, "scene_aim") == 0) {
            const char *d = val;
            uint32_t a;
            if (gi->scene_aim || !parse_small(&d, 50, 100, &a) || *d) {
                if (!gi->scene_bad_line) {
                    gi->scene_bad_line = lineno;
                }
            } else {
                gi->scene_aim = (uint8_t)a;
            }
        } else if (strcmp(key, "scene_size") == 0) {
            if (gi->scene_site_count < O2N_SCENE_SITE_MAX &&
                parse_scene_site(val, &gi->scene_site[gi->scene_site_count])) {
                gi->scene_site_count++;
            } else if (!gi->scene_bad_line) {
                gi->scene_bad_line = lineno;
            }
        } else if (strcmp(key, "memory") == 0) {
            if (strcmp(val, "lazy") == 0) {
                gi->memory = O2N_MEMORY_LAZY;
            } else if (strcmp(val, "real") == 0) {
                gi->memory = O2N_MEMORY_REAL;
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (!strcmp(key, "tiled_data")) {
            static const char *const modes[] = {"init", "use"};
            int mode = lookup(val, modes, 2);
            if (mode >= 0) {
                gi->tiled_data_use = mode == 1;
            } else if (!gi->tiled_data_bad_line) {
                gi->tiled_data_bad_line = lineno;
            }
        } else if (!strcmp(key, "gpu_cut") || !strcmp(key, "gpu_barrier_elide")) {
            bool cut = !strcmp(key, "gpu_cut");
            bool enabled = !strcmp(val, cut ? "early" : "on");
            if (!enabled && strcmp(val, "off")) {
                if (!gi->resilience_bad_line) {
                    gi->resilience_bad_line = lineno;
                }
            } else if (cut) {
                gi->gpu_cut = enabled;
            } else {
                gi->gpu_barrier_elide = enabled;
            }
        } else if (!strcmp(key, "gpu_own_compression")) {
            if (parse_u64(val, &u) && u <= 128) {
                gi->gpu_own_compression = (uint8_t)u;
            } else if (!gi->resilience_bad_line) {
                gi->resilience_bad_line = lineno;
            }
        } else if (!strcmp(key, "raw_spill_rate")) {
            if (parse_raw_rate(val, &gi->raw_spill_rate)) {
                gi->raw_spill_rate_set = true;
            } else if (!gi->raw_rate_bad_line) {
                gi->raw_rate_bad_line = lineno;
            }
        } else if (!strcmp(key, "gpu_compression") || !strcmp(key, "gpu_zcull_keep") ||
                   !strcmp(key, "memory_pack_early") || !strcmp(key, "gpu_cold") ||
                   !strcmp(key, "gpu_cold_pools") || !strcmp(key, "gpu_late_textures") ||
                   !strcmp(key, "raw_spill_adaptive") ||
                   !strcmp(key, "live_model") || !strcmp(key, "live_fg_budget") ||
                   !strcmp(key, "gpu_shader_warm") || !strcmp(key, "gpu_point_fold") ||
                   !strcmp(key, "shader_code_giveback")) {
            int on = lookup(val, k_onoff, 2);
            if (on < 0) {
                if (!gi->resilience_bad_line) {
                    gi->resilience_bad_line = lineno;
                }
            } else if (!strcmp(key, "gpu_compression")) {
                gi->gpu_compression = on == 1;
            } else if (!strcmp(key, "gpu_zcull_keep")) {
                gi->gpu_zcull_keep = on == 1;
            } else if (!strcmp(key, "live_model")) {
                gi->live_model = on == 1;
            } else if (!strcmp(key, "live_fg_budget")) {
                gi->live_fg_budget = on == 1;
            } else if (!strcmp(key, "raw_spill_adaptive")) {
                gi->raw_spill_adaptive_set = true;
                gi->raw_spill_adaptive = on == 1;
            } else if (!strcmp(key, "gpu_shader_warm")) {
                gi->gpu_shader_warm = on == 1;
            } else if (!strcmp(key, "gpu_point_fold")) {
                gi->gpu_point_fold = on == 1;
            } else if (!strcmp(key, "gpu_cold")) {
                gi->gpu_cold = on == 1;
            } else if (!strcmp(key, "gpu_cold_pools")) {
                gi->gpu_cold_pools = on == 1;
            } else if (!strcmp(key, "gpu_late_textures")) {
                gi->gpu_late_textures = on == 1;
            } else if (!strcmp(key, "shader_code_giveback")) {
                gi->shader_code_giveback = on == 1;
            } else {
                gi->memory_pack_early = on == 1;
            }
        } else if (!strcmp(key, "memory_pack_card_piece_kib")) {
            if (parse_u64(val, &u) && u <= O2N_CARDQ_PIECE_MAX_KIB && !(u % O2N_CARDQ_PIECE_MIN_KIB)) {
                gi->memory_pack_card_piece_kib = (uint32_t)u;
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (!strcmp(key, "log_write_ms") || !strcmp(key, "log_sync_ms")) {
            const bool write = !strcmp(key, "log_write_ms");
            if (parse_u64(val, &u) && u <= (write ? O2N_LOG_WRITE_MAX_MS : O2N_LOG_SYNC_MAX_MS)) {
                *(write ? &gi->log_write_ms : &gi->log_sync_ms) = (uint32_t)u;
            } else if (!gi->log_bad_line) {
                gi->log_bad_line = lineno;
            }
        } else if (!strcmp(key, "memory_pack_card_layout")) {
            static const char *const layouts[] = {"scatter", "log"};
            const int choice = lookup(val, layouts, 2);
            if (choice >= 0) {
                gi->memory_pack_card_layout = (uint32_t)choice;
            } else if (!gi->resilience_bad_line) {
                gi->resilience_bad_line = lineno;
            }
        } else if (!strcmp(key, "memory_pack_card_read")) {
            /* The runtime currently reads whole blobs. */
            if (strcmp(val, "blob") && !gi->resilience_bad_line) {
                gi->resilience_bad_line = lineno;
            }
        } else if (!strcmp(key, "memory_pack_card_readahead")) {
            if ((!parse_u64(val, &u) || u != 0) && !gi->resilience_bad_line) {
                gi->resilience_bad_line = lineno;
            }
        } else if (!strcmp(key, "memory_pack_card_warm") || !strcmp(key, "memory_pack_card_heap")) {
            const int on = lookup(val, k_onoff, 2);
            if (on >= 0) {
                bool *enabled = !strcmp(key, "memory_pack_card_heap") ? &gi->memory_pack_card_heap
                                                                      : &gi->memory_pack_card_warm;
                *enabled = on == 1;
            } else if (!gi->resilience_bad_line) {
                gi->resilience_bad_line = lineno;
            }
        } else if (!strcmp(key, "memory_pack_burst")) {
            static const char *const modes[] = {
                [O2N_PACK_BURST_OFF] = "off", [O2N_PACK_BURST_ON] = "on",
                [O2N_PACK_BURST_URGENT] = "urgent", [O2N_PACK_BURST_AUTO] = "auto",
            };
            const int mode = lookup(val, modes, sizeof(modes) / sizeof(modes[0]));
            if (mode >= 0) {
                gi->memory_pack_burst = (uint32_t)mode;
            } else if (!gi->resilience_bad_line) {
                gi->resilience_bad_line = lineno;
            }
        } else if (!strcmp(key, "memory_pack_card_mib") || !strcmp(key, "memory_pack_card_below")) {
            bool capacity = !strcmp(key, "memory_pack_card_mib");
            if (parse_u64(val, &u) && u <= (capacity ? 1024u : 512u)) {
                if (capacity) {
                    gi->memory_pack_card_mib = (uint32_t)u;
                } else {
                    gi->memory_pack_card_below = (uint32_t)u;
                }
            } else if (!gi->resilience_bad_line) {
                gi->resilience_bad_line = lineno;
            }
        } else if (strcmp(key, "memory_reserve_mib") == 0) {
            if (parse_u64(val, &u) && u <= 256) {
                gi->memory_reserve_mib = (uint32_t)u;
            } else if (!gi->resilience_bad_line) {
                gi->resilience_bad_line = lineno;
            }
        } else if (strcmp(key, "memory_oom_wait") == 0) {
            if (parse_u64(val, &u) && u <= 120) {
                gi->memory_oom_wait_s = (uint32_t)u;
            } else if (!gi->resilience_bad_line) {
                gi->resilience_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_pool_share_kib") == 0) {
            if (parse_u64(val, &u) && (!u || (u >= 128 && u <= 4096 && !(u & (u - 1))))) {
                gi->gpu_pool_share_kib = (uint32_t)u;
            } else if (!gi->resilience_bad_line) {
                gi->resilience_bad_line = lineno;
            }
        } else if (!strcmp(key, "movie_h264_scale_1080p")) {
            int on = lookup(val, k_onoff, 2);
            if (on < 0 && !gi->resilience_bad_line) {
                gi->resilience_bad_line = lineno;
            }
            gi->movie_h264_scale_1080p = on == 1;
        } else if (!strcmp(key, "audio_output_stream")) {
            int on = lookup(val, k_onoff, 2);
            if (on < 0 && !gi->resilience_bad_line) {
                gi->resilience_bad_line = lineno;
            }
            gi->audio_output_stream = on == 1;
        } else if (!strcmp(key, "push_buffer_rows") || !strcmp(key, "bc5_block_views")) {
            int on = lookup(val, k_onoff, 2);
            if (on < 0 && !gi->resilience_bad_line) {
                gi->resilience_bad_line = lineno;
            }
            if (!strcmp(key, "push_buffer_rows")) {
                gi->push_buffer_rows = on == 1;
            } else {
                gi->bc5_block_views = on == 1;
            }
        } else if (strcmp(key, "tex_bind_convert") == 0) {
            if (!strcmp(val, "on") || !strcmp(val, "true") || !strcmp(val, "1")) {
                gi->tex_bind_convert = true;
            } else if (!strcmp(val, "off") || !strcmp(val, "false") || !strcmp(val, "0")) {
                gi->tex_bind_convert = false;
            } else if (!gi->resilience_bad_line) {
                gi->resilience_bad_line = lineno;
            }
        } else if (strcmp(key, "memory_budget") == 0 || strcmp(key, "memory_budget_shadow") == 0) {
            if (parse_u64(val, &u) && (!u || (u >= 512 && u <= 16384))) {
                if (strcmp(key, "memory_budget") == 0) {
                    gi->memory_budget_mib = (uint32_t)u;
                } else {
                    gi->memory_budget_shadow_mib = (uint32_t)u;
                }
            } else if (!gi->memory_budget_bad_line) {
                gi->memory_budget_bad_line = lineno;
            }
        } else if (strcmp(key, "dyn_ctl") == 0) {
            if (parse_u64(val, &u) && !(u & 7) && u <= UINT32_MAX) {
                gi->dyn_ctl = u;
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "lazy_heap_mib") == 0) {
            if (parse_u64(val, &u) && u >= O2N_LAZY_HEAP_MIB_MIN && u <= O2N_LAZY_HEAP_MIB_MAX &&
                u % 2 == 0) {
                gi->lazy_heap_mib = (uint32_t)u;
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (gone_index(key) >= 0) {
            if (!gi->gone_line) {
                gi->gone_line = lineno;
                gi->gone_key = (uint32_t)gone_index(key);
            }
        } else if (strcmp(key, "diag_hold_frame") == 0 && parse_u64(val, &u) && u <= UINT32_MAX) {
            gi->diag_hold_frame = (uint32_t)u;
            gi->has_hold_frame = true;
        } else if (strcmp(key, "selftest_cache") == 0) {
            gi->disable_selftest_cache = lookup(val, k_onoff, 2) == 0;
        } else if (!strcmp(key, "hide_dlc_settings") || !strcmp(key, "zram_parallel") ||
                   !strcmp(key, "zalias_probe")) {
            /* Retired keys are silently ignored in existing game.ini files. */
        } else if (strcmp(key, "docked_as_handheld") == 0) {
            gi->docked_as_handheld = lookup(val, k_onoff, 2) == 1;
        } else if (strcmp(key, "diag_ui_bisect") == 0) {
            gi->diag_ui_bisect = lookup(val, k_onoff, 2) == 1;
        } else if (strcmp(key, "diag_ui_dst_alpha_bypass") == 0) {
            int mode = lookup(val, k_onoff, 2);
            if (mode >= 0) {
                gi->has_ui_bypass = true;
                gi->diag_ui_dst_alpha_bypass = mode == 1;
            }
        } else if (strcmp(key, "handheld_clocks") == 0) {
            static const char *const k_clk[] = {"retail", "memory_1600", "system"};
            int c = lookup(val, k_clk, 3);
            if (c >= 0) {
                gi->handheld_clocks = (O2nHandheldClocks)c;
                gi->legacy_clock_set = true;
                if (!gi->profile_explicit) {
                    gi->perf_profile = o2n_perf_profiles[c == O2N_CLOCKS_RETAIL ? 1 : 0].id;
                }
            } else if (!gi->clocks_bad_line) {
                gi->clocks_bad_line = lineno;
            }
        } else if (strcmp(key, "performance_profile") == 0) {
            if (parse_u64(val, &u) && u <= UINT32_MAX &&
                o2n_perf_profile_index((uint32_t)u) >= 0) {
                gi->perf_profile = (uint32_t)u;
                gi->profile_explicit = true;
            } else if (!gi->perf_profile_bad_line) {
                gi->perf_profile_bad_line = lineno;
            }
        } else if (strcmp(key, "lazy_chunk_kib") == 0) {
            if (parse_u64(val, &u) && u >= 4 && u <= 2048 && (u & (u - 1)) == 0) {
                gi->lazy_chunk_kib = (uint32_t)u;
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (!strcmp(key, "lazy_alias") || !strcmp(key, "zram_pools")) {
            int on = lookup(val, k_onoff, 2);
            if (on >= 0) {
                bool *field = !strcmp(key, "lazy_alias") ? &gi->lazy_alias : &gi->zram_pools;
                *field = on == 1;
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "vibration") == 0) {
            int v = lookup(val, k_vibration, O2N_ARRAY_SIZE(k_vibration));
            if (v >= 0) {
                gi->vibration = (uint32_t)v;
            } else if (!gi->vibration_bad_line) {
                gi->vibration_bad_line = lineno;
            }
        } else if (strcmp(key, "log_level") == 0) {
            if (strcmp(val, "off") == 0) {
                gi->log_level = O2N_LOG_OFF;
                gi->log_level_set = true;
            } else {
                int v = lookup(val, k_level, 4);
                if (v >= 0) {
                    gi->log_level = v;
                    gi->log_level_set = true;
                } else if (!gi->log_level_bad_line) {
                    gi->log_level_bad_line = lineno;
                }
            }
        } else if (strcmp(key, "console_mode") == 0) {
            int v = lookup(val, k_console, 3);
            if (v >= 0) {
                gi->console_mode = (uint32_t)v;
                gi->console_mode_set = true;
            } else if (!gi->console_mode_bad_line) {
                gi->console_mode_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_event_wake") == 0) {
            int on = lookup(val, k_onoff, 2);
            if (on >= 0) {
                gi->gpu_event_wake = on == 1;
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "memory_hide_runtime") == 0) {
            int on = lookup(val, k_onoff, 2);
            if (on >= 0) {
                gi->memory_hide_runtime = on == 1;
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "lazy_block_free_mib") == 0) {
            if (parse_u64(val, &u) && u <= 4096) {
                gi->lazy_block_free_mib = (uint32_t)u;
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "ram_compression") == 0) {
            int on = lookup(val, k_onoff, 2);
            gi->ram_compression = on == 1;
            if (on < 0 && !gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "memory_wait_wake") == 0) {
            int on = lookup(val, k_onoff, 2);
            gi->memory_wait_wake = on == 1;
            if (on < 0 && !gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "reclaim_urgent_below_mib") == 0) {
            if (parse_u64(val, &u) && u <= 1024) {
                gi->reclaim_urgent_below_mib = (uint32_t)u;
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "shader_memory_compact") == 0) {
            int on = lookup(val, k_onoff, 2);
            gi->shader_memory_compact = on == 1;
            if (on < 0 && !gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "shader_prefetch_mib") == 0) {
            if (parse_u64(val, &u) && u <= 64) {
                gi->shader_prefetch_mib = (uint32_t)u;
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "zram_store_mib") == 0) {
            if (parse_u64(val, &u) && (u == 32 || u == 64)) {
                gi->zram_store_mib = (uint32_t)u;
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "shader_code_ahead") == 0) {
            static const char *const k_ca[] = {"off", "half", "on"};
            int i2 = lookup(val, k_ca, 3);
            if (i2 >= 0) {
                gi->shader_code_ahead = (uint8_t)i2; /* O2N_CODE_AHEAD_* */
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_queue_scratch_kib") == 0) {
            if (parse_u64(val, &u) && (u == 0 || (u >= 8 && u <= 128))) {
                gi->queue_scratch_kib = (uint32_t)u;
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "shader_code_small") == 0) {
            int on = lookup(val, k_onoff, 2);
            if (on >= 0) {
                gi->shader_code_small = on == 1;
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "zram_hot_backoff") == 0) {
            int on = lookup(val, k_onoff, 2);
            gi->zram_hot_backoff = on == 1;
            if (on < 0 && !gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_map_quick") == 0) {
            int on = lookup(val, k_onoff, 2);
            gi->map_quick = on == 1;
            if (on < 0 && !gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_map_buffer_headroom_mib") == 0) {
            if (parse_u64(val, &u) && u <= 1024) {
                gi->buffer_headroom_mib = (uint32_t)u;
            } else if (!gi->buffer_headroom_bad_line) {
                gi->buffer_headroom_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_map_first") == 0) {
            int on = lookup(val, k_onoff, 2);
            gi->map_first = on == 1;
            if (on < 0 && !gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_map_headroom_mib") == 0) {
            if (parse_u64(val, &u) && u <= 1024) {
                gi->map_headroom_mib = (uint32_t)u;
            } else if (!gi->mem_bad_line) {
                gi->mem_bad_line = lineno;
            }
        } else if (strcmp(key, "romfs_hide") == 0) {
            if (gi->romfs_hide_count < O2N_ROMFS_HIDE_MAX && romfs_hide_valid(val)) {
                o2n_strlcpy(gi->romfs_hide[gi->romfs_hide_count++], val, O2N_ROMFS_HIDE_LEN);
            } else if (!gi->romfs_hide_bad_line) {
                gi->romfs_hide_bad_line = lineno;
            }
        } else if (strcmp(key, "exefs_hide") == 0) {
            bool ok = gi->exefs_hide_count < O2N_EXEFS_HIDE_MAX && strlen(val) == 7 &&
                      strncmp(val, "subsdk", 6) == 0 && val[6] >= '0' && val[6] <= '9';
            for (uint32_t i = 0; ok && i < gi->exefs_hide_count; i++) {
                ok = strcmp(gi->exefs_hide[i], val) != 0;
            }
            if (ok) {
                o2n_strlcpy(gi->exefs_hide[gi->exefs_hide_count++], val, sizeof(gi->exefs_hide[0]));
            } else if (!gi->exefs_hide_bad_line) {
                gi->exefs_hide_bad_line = lineno;
            }
        } else if (strcmp(key, "language") == 0) {
            if (language_valid(val)) {
                o2n_strlcpy(gi->language, val, sizeof(gi->language));
            } else if (!gi->language_bad_line) {
                gi->language_bad_line = lineno;
            }
        } else if (strcmp(key, "game_log") == 0) {
            if (gi->game_log_count < O2N_GAME_LOG_MAX &&
                o2n_patch_parse_entry(val, &gi->game_log[gi->game_log_count])) {
                gi->game_log_count++;
            } else if (!gi->game_log_bad_line) {
                gi->game_log_bad_line = lineno;
            }
        } else if (strcmp(key, "record_trace") == 0) {
            if (!parse_record_trace(val, &gi->record_trace) && !gi->record_trace_bad_line) {
                gi->record_trace_bad_line = lineno;
            }
        } else if (strcmp(key, "probe") == 0) {
            if (gi->probe_count < O2N_PROBE_MAX &&
                o2n_patch_parse_entry(val, &gi->probe[gi->probe_count])) {
                gi->probe_count++;
            } else if (!gi->probe_bad_line) {
                gi->probe_bad_line = lineno;
            }
        } else if (strcmp(key, "present_gate") == 0) {
            if (!gi->has_present_gate && present_gate_parse(val, gi)) {
                gi->has_present_gate = true;
            } else if (!gi->present_gate_bad_line) {
                gi->present_gate_bad_line = lineno;
            }
        } else if (strcmp(key, "frame_steps") == 0) {
            if (!gi->has_frame_steps && frame_steps_parse(val, gi)) {
                gi->has_frame_steps = true;
            } else if (!gi->frame_steps_bad_line) {
                gi->frame_steps_bad_line = lineno;
            }
        } else if (strcmp(key, "present_gate_keep") == 0) {
            keep_line = keep_line ? keep_line : lineno;
            if ((!o2n_bisect_add_keys(val, gi->present_gate_keep, &gi->present_gate_keep_n,
                                      O2N_PGATE_KEEP_MAX) ||
                 !*val) &&
                !gi->present_gate_keep_bad_line) {
                gi->present_gate_keep_bad_line = lineno;
            }
        } else if (strcmp(key, "scene_gpu_time") == 0) {
            if (!gi->has_scene_gpu_time && scene_gpu_time_parse(val, gi)) {
                gi->has_scene_gpu_time = true;
            } else if (!gi->scene_gpu_time_bad_line) {
                gi->scene_gpu_time_bad_line = lineno;
            }
        } else if (strcmp(key, "probe_if") == 0) {
            if (gi->probe_if_count < O2N_PROBE_MAX &&
                o2n_peek_parse_cond(val, &gi->probe_if[gi->probe_if_count])) {
                gi->probe_if_count++;
            } else if (!gi->probe_if_bad_line) {
                gi->probe_if_bad_line = lineno;
            }
        } else if (strcmp(key, "probe_values") == 0) {
            if (gi->probe_values_count < O2N_PROBE_MAX &&
                o2n_peek_parse_value(val, &gi->probe_values[gi->probe_values_count])) {
                gi->probe_values_count++;
            } else if (!gi->probe_values_bad_line) {
                gi->probe_values_bad_line = lineno;
            }
        } else if (strcmp(key, "stall_samples") == 0) {
            char *end;
            unsigned long a = strtoul(val, &end, 10);
            unsigned long b = end != val && (*end == ' ' || *end == '\t') ? strtoul(end, &end, 10)
                                                                         : 0;
            while (*end == ' ' || *end == '\t') {
                end++;
            }
            if (*end == 0 && a >= 5 && a < b && b <= 3600 && val[0] >= '0' && val[0] <= '9') {
                gi->stall_sample_s[0] = (uint32_t)a;
                gi->stall_sample_s[1] = (uint32_t)b;
            } else if (!gi->stall_samples_bad_line) {
                gi->stall_samples_bad_line = lineno;
            }
        } else if (strcmp(key, "nvn_discard_pool") == 0) {
            char *end;
            unsigned long v = strtoul(val, &end, 10);
            while (*end == ' ' || *end == '\t') {
                end++;
            }
            if (*end == 0 && val[0] >= '1' && val[0] <= '9' && v >= 1 && v <= 7) {
                gi->nvn_discard_pool = (uint32_t)v;
            } else if (!gi->nvn_discard_bad_line) {
                gi->nvn_discard_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_barrier_l2") == 0) {
            static const char *const k_l2[] = {"off", "on", "alternate"};
            int i2 = lookup(val, k_l2, 3);
            if (i2 >= 0) {
                gi->barrier_l2 = (uint32_t)i2;
            } else if (!gi->barrier_l2_bad_line) {
                gi->barrier_l2_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_bind_cache") == 0) {
            static const char *const k_bc[] = {"off", "on", "alternate"};
            int i2 = lookup(val, k_bc, 3);
            if (i2 >= 0) {
                gi->bind_cache = (uint32_t)i2;
            } else if (!gi->bind_cache_bad_line) {
                gi->bind_cache_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_gs_fold") == 0) {
            static const char *const k_gf[] = {"off", "on", "alternate"};
            int i2 = lookup(val, k_gf, 3);
            if (i2 >= 0) {
                gi->gs_fold = (uint32_t)i2;
            } else if (!gi->gs_fold_bad_line) {
                gi->gs_fold_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_subtiling") == 0) {
            if (strcmp(val, "shader") == 0) {
                gi->subtiling = 0;
            } else if (strncmp(val, "0x", 2) == 0 && parse_u64(val, &u) && u && u <= UINT32_MAX) {
                gi->subtiling = (uint32_t)u;
            } else if (!gi->subtiling_bad_line) {
                gi->subtiling_bad_line = lineno;
            }
        } else if (strcmp(key, "lock_spin") == 0) {
            static const char *const k_ls[] = {"off", "on", "alternate"};
            int i2 = lookup(val, k_ls, 3);
            if (i2 >= 0) {
                gi->lock_spin = (uint32_t)i2;
            } else if (!gi->lock_spin_bad_line) {
                gi->lock_spin_bad_line = lineno;
            }
        } else if (strcmp(key, "far_cores") == 0) {
            static const char *const k_far[] = {"pinned", "free", "alternate"};
            int i2 = lookup(val, k_far, 3);
            if (i2 >= 0) {
                gi->far_cores = (uint32_t)i2;
            } else if (!gi->far_cores_bad_line) {
                gi->far_cores_bad_line = lineno;
            }
        } else if (strcmp(key, "yield_sleep") == 0) {
            static const char *const k_ys[] = {"always", "spinning", "alternate"};
            int i2 = lookup(val, k_ys, 3);
            if (i2 >= 0) {
                gi->yield_sleep = (uint32_t)i2;
            } else if (!gi->yield_sleep_bad_line) {
                gi->yield_sleep_bad_line = lineno;
            }
        } else if (strcmp(key, "nvn_command_ask") == 0) {
            static const char *const k_na[] = {"driver", "remember", "spill", "alternate"};
            int i2 = lookup(val, k_na, 4);
            if (i2 >= 0) {
                gi->nvn_command_ask = (uint32_t)i2;
            } else if (!gi->nvn_command_ask_bad_line) {
                gi->nvn_command_ask_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_swapchain_images") == 0) {
            static const char *const k_sci[] = {"game", "2", "3", "4"};
            int i2 = lookup(val, k_sci, 4);
            if (i2 >= 0) {
                gi->swapchain_images = i2 ? (uint32_t)i2 + 1u : 0u;
            } else if (!gi->swapchain_images_bad_line) {
                gi->swapchain_images_bad_line = lineno;
            }
        } else if (strcmp(key, "present_pacing") == 0) {
            static const char *const k_pp[] = {"off", "on"};
            int i2 = lookup(val, k_pp, 2);
            if (i2 >= 0) {
                gi->present_pacing = i2 == 1;
            } else if (!gi->present_pacing_bad_line) {
                gi->present_pacing_bad_line = lineno;
            }
        } else if (strcmp(key, "nvn_command_min") == 0) {
            static const char *const k_nm[] = {"512", "1024", "2048", "4096", "8192", "16384"};
            int i2 = lookup(val, k_nm, 6);
            if (i2 >= 0) {
                gi->nvn_command_min = 512u << i2;
            } else if (!gi->nvn_command_min_bad_line) {
                gi->nvn_command_min_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_clear_skip") == 0) {
            static const char *const k_cs[] = {"on", "off", "alternate"};
            int i2 = lookup(val, k_cs, 3);
            if (i2 >= 0) {
                gi->clear_skip = (uint32_t)i2;
            } else if (!gi->clear_skip_bad_line) {
                gi->clear_skip_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_async_submit") == 0) {
            static const char *const k_as[] = {"on", "off"};
            int i2 = lookup(val, k_as, 2);
            if (i2 >= 0) {
                gi->async_submit_off = (uint32_t)i2;
            } else if (!gi->async_submit_bad_line) {
                gi->async_submit_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_sync_ahead") == 0) {
            static const char *const k_sa[] = {"off", "on", "alternate"};
            int i2 = lookup(val, k_sa, 3);
            if (i2 >= 0) {
                gi->sync_ahead = (uint32_t)i2;
            } else if (!gi->sync_ahead_bad_line) {
                gi->sync_ahead_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_frame_ahead") == 0) {
            static const char *const k_fa[] = {"off", "on", "alternate"};
            int i2 = lookup(val, k_fa, 3);
            if (i2 >= 0) {
                gi->frame_ahead = (uint32_t)i2;
            } else if (!gi->frame_ahead_bad_line) {
                gi->frame_ahead_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_render_condition") == 0) {
            static const char *const k_rc[] = {"on", "off", "alternate"};
            int i2 = lookup(val, k_rc, 3);
            if (i2 >= 0) {
                gi->render_cond = (uint32_t)i2;
            } else if (!gi->render_cond_bad_line) {
                gi->render_cond_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_tiled_cache") == 0) {
            static const char *const k_tc[] = {"off", "on", "alternate", "mrt"};
            int i2 = lookup(val, k_tc, O2N_ARRAY_SIZE(k_tc));
            if (!strcmp(val, "1") || !strcmp(val, "true")) {
                i2 = O2N_TILED_CACHE_ON;
            } else if (!strcmp(val, "0") || !strcmp(val, "false")) {
                i2 = O2N_TILED_CACHE_OFF;
            }
            if (i2 >= 0) {
                gi->tiled_cache = (uint32_t)i2;
            } else if (!gi->tiled_cache_bad_line) {
                gi->tiled_cache_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_cached_pools") == 0) {
            static const char *const k_cp[] = {"uncached", "cached"};
            int i2 = lookup(val, k_cp, 2);
            if (i2 >= 0) {
                gi->cached_pools = (uint32_t)i2;
            } else if (!gi->cached_pools_bad_line) {
                gi->cached_pools_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_uncached_pools") == 0) {
            static const char *const k_up[] = {"uncached", "cached"};
            int i2 = lookup(val, k_up, 2);
            if (i2 >= 0) {
                gi->uncached_pools = (uint32_t)i2;
            } else if (!gi->uncached_pools_bad_line) {
                gi->uncached_pools_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_ordered_dither") == 0) {
            static const char *const k_di[] = {"keep", "flat"};
            int i2 = lookup(val, k_di, 2);
            if (i2 >= 0) {
                gi->dither = (uint32_t)i2;
            } else if (!gi->dither_bad_line) {
                gi->dither_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_timestamps") == 0) {
            static const char *const k_ts[] = {"ns", "raw"};
            int i2 = lookup(val, k_ts, 2);
            if (i2 >= 0) {
                gi->timestamps = (uint32_t)i2;
            } else if (!gi->timestamps_bad_line) {
                gi->timestamps_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_bisect") == 0) {
            if (!o2n_bisect_add_keys(val, gi->bisect, &gi->bisect_n, O2N_BISECT_MAX) &&
                !gi->bisect_bad_line) {
                gi->bisect_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_marks") == 0) {
            static const char *const k_mk[] = {"off", "on"};
            int i2 = lookup(val, k_mk, 2);
            if (i2 >= 0) {
                gi->marks = (uint32_t)i2;
            } else if (!gi->marks_bad_line) {
                gi->marks_bad_line = lineno;
            }
        } else if (strcmp(key, "fourth_core") == 0) {
            int i2 = lookup(val, k_fourth_core, 3);
            if (i2 >= 0) {
                gi->fourth_core = (uint32_t)i2;
            } else if (!gi->fourth_core_bad_line) {
                gi->fourth_core_bad_line = lineno;
            }
        } else if (strcmp(key, "frame_generation") == 0) {
            int i2 = lookup(val, k_frame_gen, 3);
            if (i2 >= 0) {
                gi->frame_generation = (uint32_t)i2;
                gi->frame_generation_offered = true;
            } else if (!gi->frame_generation_bad_line) {
                gi->frame_generation_bad_line = lineno;
            }
        } else if (strcmp(key, "frame_generation_flow") == 0) {
            char *end = NULL;
            unsigned long v = strtoul(val, &end, 10);
            if (end && end != val && !*end && v >= 25 && v <= 100) {
                gi->frame_generation_flow = (uint32_t)v;
            } else if (!gi->frame_generation_flow_bad_line) {
                gi->frame_generation_flow_bad_line = lineno;
            }
        } else if (strcmp(key, "frame_generation_target") == 0) {
            if (strcmp(val, "60") == 0 || strcmp(val, "45") == 0 || strcmp(val, "30") == 0) {
                gi->frame_generation_target = val[0] == '6' ? 60u : val[0] == '4' ? 45u : 30u;
            } else if (strcmp(val, "auto") == 0) {
                gi->frame_generation_target = O2N_FG_TARGET_AUTO;
            } else if (!gi->frame_generation_target_bad_line) {
                gi->frame_generation_target_bad_line = lineno;
            }
        } else if (strcmp(key, "frame_generation_ahead") == 0) {
            static const char *const k_fga[] = {"off", "on", "alternate"};
            int i2 = lookup(val, k_fga, 3);
            if (i2 >= 0) {
                gi->frame_generation_ahead = (uint32_t)i2;
            } else if (!gi->frame_generation_ahead_bad_line) {
                gi->frame_generation_ahead_bad_line = lineno;
            }
        } else if (strcmp(key, "frame_generation_delay") == 0) {
            static const char *const k_fgd[] = {"off", "on"};
            int i2 = lookup(val, k_fgd, 2);
            if (i2 >= 0) {
                gi->frame_generation_delay = i2 == 1;
            } else if (!gi->frame_generation_delay_bad_line) {
                gi->frame_generation_delay_bad_line = lineno;
            }
        } else if (strcmp(key, "frame_generation_pace") == 0) {
            static const char *const k_fgp[] = {"off", "on", "alternate"};
            int i2 = lookup(val, k_fgp, 3);
            if (i2 >= 0) {
                gi->frame_generation_pace = (uint32_t)i2;
            } else if (!gi->frame_generation_pace_bad_line) {
                gi->frame_generation_pace_bad_line = lineno;
            }
        } else if (strcmp(key, "frame_generation_ui") == 0) {
            static const char *const k_fgu[] = {"off", "on", "alternate"};
            int i2 = lookup(val, k_fgu, 3);
            if (i2 >= 0) {
                gi->frame_generation_ui = (uint32_t)i2;
            } else if (!gi->frame_generation_ui_bad_line) {
                gi->frame_generation_ui_bad_line = lineno;
            }
        } else if (strcmp(key, "frame_generation_ui_shader") == 0) {
            uint64_t k = 0;
            const char *e;
            if (gi->frame_generation_ui_shader_count < O2N_FG_UI_SHADERS &&
                parse_key16(val, &k, &e) && *e == 0) {
                gi->frame_generation_ui_shader[gi->frame_generation_ui_shader_count++] = k;
            } else if (!gi->frame_generation_ui_shader_bad_line) {
                gi->frame_generation_ui_shader_bad_line = lineno;
            }
        } else if (strcmp(key, "frame_generation_ui_draw") == 0) {
            uint64_t k = 0;
            const char *e;
            if (gi->frame_generation_ui_draw_count < O2N_FG_UI_DRAWS &&
                parse_key16(val, &k, &e) && *e == 0) {
                gi->frame_generation_ui_draw[gi->frame_generation_ui_draw_count++] = k;
            } else if (!gi->frame_generation_ui_draw_bad_line) {
                gi->frame_generation_ui_draw_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_passthrough_test") == 0) {
            static const char *const k_pt[] = {"off", "on"};
            int i2 = lookup(val, k_pt, 2);
            if (i2 >= 0) {
                gi->passthrough_test = (uint32_t)i2;
            } else if (!gi->passthrough_test_bad_line) {
                gi->passthrough_test_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_present_wait") == 0) {
            static const char *const k_pw[] = {"service", "game", "display", "alternate"};
            int i2 = lookup(val, k_pw, 4);
            if (i2 >= 0) {
                gi->present_wait = (uint32_t)i2;
            } else if (!gi->present_wait_bad_line) {
                gi->present_wait_bad_line = lineno;
            }
        } else if (strcmp(key, "picture_pack") == 0) {
            static const char *const k_pp[] = {"off", "on"};
            int i2 = lookup(val, k_pp, 2);
            if (i2 >= 0) {
                gi->picture_pack = (uint32_t)i2;
            } else if (!gi->picture_pack_bad_line) {
                gi->picture_pack_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_readback") == 0) {
            static const char *const k_rb[] = {"off", "on"};
            int i2 = lookup(val, k_rb, 2);
            if (i2 >= 0) {
                gi->readback = (uint32_t)i2;
            } else if (!gi->readback_bad_line) {
                gi->readback_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_copy_check") == 0) {
            static const char *const k_cc[] = {"off", "on"};
            int i2 = lookup(val, k_cc, 2);
            if (i2 >= 0) {
                gi->copy_check = (uint32_t)i2;
            } else if (!gi->copy_check_bad_line) {
                gi->copy_check_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_frame_wait") == 0) {
            static const char *const k_fw[] = {"off", "count", "on"};
            int i2 = lookup(val, k_fw, 3);
            if (i2 >= 0) {
                gi->frame_wait = (uint32_t)i2;
            } else if (!gi->frame_wait_bad_line) {
                gi->frame_wait_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_block_reuse") == 0) {
            static const char *const k_br[] = {"off", "on"};
            int i2 = lookup(val, k_br, 2);
            if (i2 >= 0) {
                gi->block_reuse = (uint32_t)i2;
            } else if (!gi->block_reuse_bad_line) {
                gi->block_reuse_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_serialize") == 0) {
            static const char *const k_ser[] = {"off", "lists", "calls", "queues", "kick", "own"};
            int i2 = lookup(val, k_ser, 6);
            if (i2 >= 0) {
                gi->serialize = (uint32_t)i2;
            } else if (!gi->serialize_bad_line) {
                gi->serialize_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_zcull") == 0) {
            static const char *const k_zc[] = {"all", "main", "off"};
            int i2 = lookup(val, k_zc, 3);
            if (i2 >= 0) {
                gi->zcull = (uint32_t)i2;
            } else if (!gi->zcull_bad_line) {
                gi->zcull_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_target_barrier") == 0) {
            static const char *const k_tb[] = {"on", "off", "alternate", "smart"};
            int i2 = lookup(val, k_tb, 4);
            if (i2 >= 0) {
                gi->target_barrier = (uint32_t)i2;
            } else if (!gi->target_barrier_bad_line) {
                gi->target_barrier_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_l2_wait") == 0) {
            static const char *const k_l2w[] = {"off", "barriers", "lists"};
            int i2 = lookup(val, k_l2w, 3);
            if (i2 >= 0) {
                gi->l2_wait = i2 == 2 ? 3u : (uint32_t)i2;
            } else if (!gi->l2_wait_bad_line) {
                gi->l2_wait_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_event_release") == 0) {
            static const char *const k_release[] = {"native", "ordered"};
            int i2 = lookup(val, k_release, 2);
            if (i2 >= 0) {
                gi->ordered_event_release = (uint32_t)i2;
            } else if (!gi->event_release_bad_line) {
                gi->event_release_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_list_split") == 0) {
            static const char *const k_ls[] = {"on", "off"};
            int i2 = lookup(val, k_ls, 2);
            if (i2 >= 0) {
                gi->list_split_off = (uint32_t)i2;
            } else if (!gi->list_split_bad_line) {
                gi->list_split_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_dry_fence") == 0) {
            static const char *const k_df[] = {"on", "off"};
            int i2 = lookup(val, k_df, 2);
            if (i2 >= 0) {
                gi->dry_fence_off = (uint32_t)i2;
            } else if (!gi->dry_fence_bad_line) {
                gi->dry_fence_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_channel_entries") == 0) {
            static const char *const k_ce[] = {"2048", "4096", "8192", "16384", "32768"};
            int i2 = lookup(val, k_ce, 5);
            if (i2 >= 0) {
                gi->channel_entries = 2048u << i2;
            } else if (!gi->channel_entries_bad_line) {
                gi->channel_entries_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_queue_memory") == 0) {
            static const char *const k_qm[] = {"fixed", "x2", "x4", "x8", "x16"};
            int i2 = lookup(val, k_qm, 5);
            if (i2 >= 0) {
                gi->queue_memory_times = i2 ? 1u << i2 : 0;
            } else if (!gi->queue_memory_bad_line) {
                gi->queue_memory_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_ring_spill") == 0) {
            static const char *const k_spill[] = {"off", "on"};
            int i2 = lookup(val, k_spill, 2);
            if (i2 >= 0) {
                gi->ring_spill = i2 != 0;
            } else if (!gi->ring_spill_bad_line) {
                gi->ring_spill_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_replay_keep") == 0) {
            static const char *const k_rk[] = {"on", "off", "alternate"};
            int i2 = lookup(val, k_rk, 3);
            if (i2 >= 0) {
                gi->replay_keep = (uint32_t)i2;
            } else if (!gi->replay_keep_bad_line) {
                gi->replay_keep_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_replay_rare") == 0) {
            static const char *const k_rr[] = {"on", "off"};
            int i2 = lookup(val, k_rr, 2);
            if (i2 >= 0) {
                gi->replay_rare_off = (uint32_t)i2;
            } else if (!gi->replay_rare_bad_line) {
                gi->replay_rare_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_mapped_buffers") == 0) {
            static const char *const k_mb[] = {"off", "on"};
            int i2 = lookup(val, k_mb, 2);
            if (i2 >= 0) {
                gi->mapped_buffers_on = (uint32_t)i2;
                gi->mapped_buffers_set = 1;
            } else if (!gi->mapped_buffers_bad_line) {
                gi->mapped_buffers_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_kick_split") == 0) {
            static const char *const k_ks[] = {"off", "on"};
            int i2 = lookup(val, k_ks, 2);
            if (i2 >= 0) {
                gi->kick_split_on = (uint32_t)i2;
            } else if (!gi->kick_split_bad_line) {
                gi->kick_split_bad_line = lineno;
            }
        } else if (!strcmp(key, "shader_2pass") || !strcmp(key, "shader_split") ||
                   !strcmp(key, "gpu_2pass_blur") || !strcmp(key, "gpu_unseen") ||
                   !strcmp(key, "gpu_quad_clear") || !strcmp(key, "gpu_present_direct") ||
                   !strcmp(key, "quad_clear_zero") || !strcmp(key, "unseen_cover_ps")) {
            if (!shader_replay_parse(gi, key, val) && !gi->shader_replay_bad_line) {
                gi->shader_replay_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_half_rate_shader") == 0) {
            uint64_t shader;
            const char *end;
            if (gi->half_rate_n < O2N_HALF_RATE_MAX && parse_key16(val, &shader, &end) &&
                !*end && shader) {
                gi->half_rate_shader[gi->half_rate_n++] = shader;
            } else if (!gi->half_rate_bad_line) {
                gi->half_rate_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_skip") == 0) {
            if (!o2n_bisect_add_keys(val, gi->skip, &gi->skip_n, 64) && !gi->skip_bad_line) {
                gi->skip_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_bisect_ms") == 0) {
            char *end = NULL;
            unsigned long v = strtoul(val, &end, 10);
            if (end && end != val && !*end && v >= 100 && v <= 60000) {
                gi->bisect_ms = (uint32_t)v;
            } else if (!gi->bisect_bad_line) {
                gi->bisect_bad_line = lineno;
            }
        } else if (strcmp(key, "dynamic") == 0) {
            int on = lookup(val, k_onoff, 2);
            if (on >= 0) {
                gi->dynamic_off = on == 0;
            } else if (!gi->dynamic_bad_line) {
                gi->dynamic_bad_line = lineno;
            }
        } else if (strcmp(key, "texture_size") == 0) {
            uint32_t ts = 0;
            if (parse_texture_size(val, &ts)) {
                gi->texture_size = ts;
            } else if (!gi->texture_size_bad_line) {
                gi->texture_size_bad_line = lineno;
            }
        } else if (strcmp(key, "render") == 0) {
            uint16_t w = 0, h = 0;
            if (parse_wxh(val, &w, &h)) {
                gi->render_w = w;
                gi->render_h = h;
            } else if (!gi->render_bad_line) {
                gi->render_bad_line = lineno;
            }
        } else if (strcmp(key, "dynamic_floor") == 0) {
            uint16_t w = 0, h = 0;
            if (parse_wxh(val, &w, &h)) {
                gi->floor_w = w;
                gi->floor_h = h;
            } else if (!gi->floor_bad_line) {
                gi->floor_bad_line = lineno;
            }
        } else if (strcmp(key, "gpu_max_anisotropy") == 0) {
            /* [@<option>] 1|2|4|8|16: with an option, only while it is on. */
            static const char *const k_aniso[] = {"1", "2", "4", "8", "16"};
            uint32_t k = 0;
            bool ref_ok = true;
            if (*val == '@') {
                size_t n = word_len(val + 1);
                k = option_ref(gi, val + 1, n);
                ref_ok = k != 0;
                val = trim(val + 1 + n);
            }
            int i2 = ref_ok ? lookup(val, k_aniso, 5) : -1;
            if (i2 >= 0 && k) {
                gi->max_aniso_opt[k - 1] = (uint8_t)(1u << i2);
            } else if (i2 >= 0) {
                gi->max_aniso = 1u << i2;
            } else if (!gi->max_aniso_bad_line) {
                gi->max_aniso_bad_line = lineno;
            }
        } else if (strcmp(key, "note") == 0) {
            /* note = <option> <text>, once per option declared above. */
            size_t n = word_len(val);
            uint32_t k = option_ref(gi, val, n);
            const char *text = trim(val + n);
            if (k && *text && strlen(text) < O2N_OPTION_NOTE_MAX && !gi->option[k - 1].note[0]) {
                o2n_strlcpy(gi->option[k - 1].note, text, O2N_OPTION_NOTE_MAX);
            } else if (!gi->option_bad_line) {
                gi->option_bad_line = lineno;
            }
        } else if (strcmp(key, "upscale") == 0) {
            /* upscale = <group> [<value>], once: a group with a member
               declared above, and "<group>:<value>" declared above. */
            size_t n = word_len(val);
            bool known = false;
            for (uint32_t k = 0; k < gi->option_count; k++) {
                size_t g = o2n_option_group_len(gi->option[k].name);
                known |= g && g == n && strncmp(gi->option[k].name, val, n) == 0;
            }
            const char *pv = val + n;
            while (*pv == ' ' || *pv == '\t') {
                pv++;
            }
            size_t m = word_len(pv);
            char plain[O2N_OPTION_NAME_MAX] = "";
            bool plain_ok = true;
            if (m) {
                plain_ok = n + 1 + m < O2N_OPTION_NAME_MAX && !pv[m];
                if (plain_ok) {
                    o2n_snprintf(plain, sizeof(plain), "%.*s:%.*s", (int)n, val, (int)m, pv);
                    plain_ok = option_ref(gi, plain, strlen(plain)) != 0;
                }
            }
            if (known && (m ? plain_ok : !val[n]) && !gi->upscale_group[0]) {
                memcpy(gi->upscale_group, val, n);
                gi->upscale_group[n] = 0;
                memcpy(gi->upscale_plain, plain, sizeof(plain));
            } else if (!gi->option_bad_line) {
                gi->option_bad_line = lineno;
            }
        } else if (strcmp(key, "scene_upscale") == 0) {
            /* scene_upscale = on | window, once. */
            bool win = strcmp(val, "window") == 0;
            if ((win || strcmp(val, "on") == 0) && !gi->scene_upscale) {
                gi->scene_upscale = true;
                gi->window_copy = win;
            } else if (!gi->option_bad_line) {
                gi->option_bad_line = lineno;
            }
        } else if (strcmp(key, "upscale_always") == 0) {
            /* upscale_always = on, once. */
            if (strcmp(val, "on") == 0 && !gi->upscale_always) {
                gi->upscale_always = true;
            } else if (!gi->option_bad_line) {
                gi->option_bad_line = lineno;
            }
        } else if (strcmp(key, "temporary_storage") == 0) {
            if (parse_u64(val, &u) && u % 0x4000 == 0 && u <= (1ull << 32)) {
                gi->temporary_storage = u;
            } else if (!gi->temporary_storage_bad_line) {
                gi->temporary_storage_bad_line = lineno;
            }
        } else if (strcmp(key, "scene_fxaa") == 0 || strcmp(key, "scene_smaa") == 0 ||
                   strcmp(key, "scene_fxaa_console") == 0 || strcmp(key, "scene_smaa_fast") == 0) {
            O2nAaMode aa = O2N_AA_FXAA;
            if (strcmp(key, "scene_smaa") == 0) {
                aa = O2N_AA_SMAA;
            } else if (strcmp(key, "scene_smaa_fast") == 0) {
                aa = O2N_AA_SMAA_FAST;
            } else if (strcmp(key, "scene_fxaa_console") == 0) {
                aa = O2N_AA_FXAA_CONSOLE;
            }
            uint32_t k = 0;
            bool ref_ok = true;
            if (*val == '@') {
                size_t n = word_len(val + 1);
                k = option_ref(gi, val + 1, n);
                ref_ok = k != 0;
                val = trim(val + 1 + n);
            }
            if (ref_ok && strcmp(val, "on") == 0 && !gi->scene_aa[aa]) {
                gi->scene_aa[aa] = true;
                gi->scene_aa_opt[aa] = k;
            } else if (!gi->scene_aa_bad_line) {
                gi->scene_aa_bad_line = lineno;
            }
        } else if (strcmp(key, "caller_priority") == 0) {
            static const char *const k_pr[] = {"current", "own"};
            int i2 = lookup(val, k_pr, 2);
            if (i2 >= 0) {
                gi->caller_prio_own = (uint32_t)i2;
            } else if (!gi->caller_prio_bad_line) {
                gi->caller_prio_bad_line = lineno;
            }
        } else if (strcmp(key, "spin_sleep") == 0) {
            static const char *const k_sl[] = {"off", "on"};
            int i2 = lookup(val, k_sl, 2);
            if (i2 >= 0) {
                gi->spin_sleep = (uint32_t)i2;
            } else if (!gi->spin_sleep_bad_line) {
                gi->spin_sleep_bad_line = lineno;
            }
        } else if (!strcmp(key, "page_cache") || !strcmp(key, "collect_calm")) {
            if (!o2n_parse_mem_calm(gi, !strcmp(key, "page_cache"), val) && !gi->mem_calm_bad_line) {
                gi->mem_calm_bad_line = lineno;
            }
        } else if (!strcmp(key, "fast_unlock") || !strcmp(key, "fast_unpack") ||
                   !strcmp(key, "fast_unpack_format")) {
            bool format = !strcmp(key, "fast_unpack_format");
            O2nPatch *dst = format ? &gi->fast_unpack_format :
                            !strcmp(key, "fast_unlock") ? &gi->fast_unlock : &gi->fast_unpack;
            O2nPatch p;
            const char *note = p.note;
            if (!dst->module[0] && o2n_patch_parse_entry(val, &p) && !strcmp(p.module, "main") &&
                !(p.offset & 3) && (format ? parse_small(&note, 0, 999, &gi->fast_format_id) && !*note :
                                   !p.note[0] && p.old_word == 0xd503237f)) {
                *dst = p;
            } else if (!gi->fast_bad_line) {
                gi->fast_bad_line = lineno;
            }
        } else if (strcmp(key, "heap_free") == 0) {
            O2nPatch p;
            const bool first = !gi->has_heap_free && !gi->heap_free_off;
            if (first && strcmp(val, "off") == 0) {
                gi->heap_free_off = true;
            } else if (first && o2n_patch_parse_entry(val, &p) && !o2n_patch_is_nro(p.module)) {
                gi->heap_free = p;
                gi->has_heap_free = true;
            } else if (!gi->heap_free_bad_line) {
                gi->heap_free_bad_line = lineno;
            }
        } else if (strcmp(key, "shader_skip") == 0) {
            if (!parse_shader_skip(gi, val) && !gi->shader_replay_bad_line) {
                gi->shader_replay_bad_line = lineno;
            }
        } else if (strcmp(key, "shader_swap") == 0) {
            if (gi->shader_swap_count < O2N_SHADER_SWAP_MAX &&
                parse_shader_swap(gi, val, &gi->shader_swap[gi->shader_swap_count])) {
                gi->shader_swap_count++;
            } else if (!gi->shader_swap_bad_line) {
                gi->shader_swap_bad_line = lineno;
            }
        } else if (strcmp(key, "shader_depth_off") == 0) {
            if (gi->shader_depth_off_count < O2N_SHADER_DEPTH_OFF_MAX &&
                parse_shader_depth_off(gi, val,
                                       &gi->shader_depth_off[gi->shader_depth_off_count])) {
                gi->shader_depth_off_count++;
            } else if (!gi->shader_depth_off_bad_line) {
                gi->shader_depth_off_bad_line = lineno;
            }
        } else if (strcmp(key, "stall_dump") == 0) {
            if (gi->stall_dump_count < O2N_PEEK_MAX &&
                o2n_peek_parse(val, &gi->stall_dump[gi->stall_dump_count])) {
                gi->stall_dump_count++;
            } else if (!gi->stall_dump_bad_line) {
                gi->stall_dump_bad_line = lineno;
            }
        }
    }
    fclose(f);
    if (gi->present_gate_keep_n && !gi->has_present_gate && !gi->present_gate_keep_bad_line) {
        gi->present_gate_keep_bad_line = keep_line; /* keys for a gate that is not there */
    }
    return gi->title_id != 0;
}

bool o2n_option_choice_gone(const O2nGameInfo *gi, const O2nConfig *cfg, const char *name)
{
    for (uint32_t i = 0; cfg && i < cfg->option_count; i++) {
        const char *c = cfg->option_name[i];
        if (cfg->option_on[i] && o2n_option_same_group(c, name) &&
            !option_ref(gi, c, strlen(c))) {
            return true;
        }
    }
    return false;
}

bool o2n_option_on(const O2nGameInfo *gi, const O2nConfig *cfg, uint32_t k, bool *chosen)
{
    if (chosen) {
        *chosen = false;
    }
    if (!gi) {
        return false;
    }
    if (k == O2N_OPTION_FPS_HIGH) {
        return cfg && (cfg->fps_limit == 0 || cfg->fps_limit > 30);
    }
    if (k >= gi->option_count) {
        return false;
    }
    const char *name = gi->option[k].name;
    size_t ug = strlen(gi->upscale_group);
    if (ug && o2n_option_group_len(name) == ug && strncmp(name, gi->upscale_group, ug) == 0) {
        /* The upscale group follows the upscaling setting; with none, the
           plain member (or no member) is on. */
        if (chosen) {
            *chosen = cfg && cfg->upscaling[0];
        }
        int m = o2n_upscaling_member(gi, cfg);
        if (m < 0 && gi->upscale_plain[0]) {
            m = (int)option_ref(gi, gi->upscale_plain, strlen(gi->upscale_plain)) - 1;
        }
        return m == (int)k;
    }
    if (o2n_option_group_len(name)) {
        /* A group: the player's choice for any member decides the group (the
           first member chosen on, in game.ini order; none: the game's own
           code); without one, or with one the game no longer has, the
           member that is on by default. */
        bool decided = false, gone = o2n_option_choice_gone(gi, cfg, name);
        int on = -1;
        for (uint32_t m = 0; !gone && m < gi->option_count; m++) {
            if (m != k && !o2n_option_same_group(gi->option[m].name, name)) {
                continue;
            }
            for (uint32_t i = 0; cfg && i < cfg->option_count; i++) {
                if (strcmp(cfg->option_name[i], gi->option[m].name) == 0) {
                    decided = true;
                    if (cfg->option_on[i] && on < 0) {
                        on = (int)m;
                    }
                }
            }
        }
        if (decided) {
            if (chosen) {
                *chosen = true;
            }
            return on == (int)k;
        }
        return gi->option[k].default_on;
    }
    for (uint32_t i = 0; cfg && i < cfg->option_count; i++) {
        if (strcmp(cfg->option_name[i], name) == 0) {
            if (chosen) {
                *chosen = true;
            }
            return cfg->option_on[i];
        }
    }
    return gi->option[k].default_on;
}

/* The render sizes on offer before the size_step grid picks from them. */
static const O2nSize k_render_sizes[O2N_RENDER_SIZE_MAX] = {
    {1280, 720}, {1152, 648}, {1024, 576}, {960, 540}, {864, 486}, {768, 432},
    {704, 396},  {640, 360},  {576, 324},  {512, 288}, {448, 252}, {416, 234},
};

uint32_t o2n_render_sizes(const O2nGameInfo *gi, O2nSize *out, uint32_t cap)
{
    uint32_t sw = gi->scene_step_w, sh = gi->scene_step_h, n = 0;
    for (uint32_t i = 0; i < O2N_RENDER_SIZE_MAX && n < cap; i++) {
        uint32_t dw = O2N_OUTPUT_WIDTH - k_render_sizes[i].w;
        uint32_t dh = O2N_OUTPUT_HEIGHT - k_render_sizes[i].h;
        if (i == 0 || (sw && sh && dw % sw == 0 && dh % sh == 0 && dw / sw == dh / sh)) {
            out[n++] = k_render_sizes[i];
        }
    }
    return n;
}

uint32_t o2n_render_size_index(const O2nGameInfo *gi, uint32_t w, uint32_t h)
{
    O2nSize list[O2N_RENDER_SIZE_MAX];
    uint32_t n = o2n_render_sizes(gi, list, O2N_RENDER_SIZE_MAX);
    for (uint32_t i = 0; i < n; i++) {
        if (list[i].w <= w && list[i].h <= h) {
            return i;
        }
    }
    return n - 1;
}

int o2n_upscaling_member(const O2nGameInfo *gi, const O2nConfig *cfg)
{
    if (!cfg || !cfg->upscaling[0] || !gi->upscale_group[0]) {
        return -1;
    }
    char name[2 * O2N_OPTION_NAME_MAX];
    o2n_snprintf(name, sizeof(name), "%s:%s", gi->upscale_group, cfg->upscaling);
    return (int)option_ref(gi, name, strlen(name)) - 1;
}

uint32_t o2n_present_upscale(const O2nGameInfo *gi, const O2nConfig *cfg)
{
    if (!cfg || gi->upscale_group[0]) {
        return O2N_UP_NONE;
    }
    return o2n_up_from_name(cfg->upscaling);
}

uint32_t o2n_scene_upscale(const O2nGameInfo *gi, const O2nConfig *cfg)
{
    if (!gi->scene_upscale || o2n_upscaling_member(gi, cfg) < 0) {
        return O2N_UP_NONE;
    }
    return o2n_up_from_name(cfg->upscaling);
}

O2nAaMode o2n_scene_aa(const O2nGameInfo *gi, const O2nConfig *cfg)
{
    static const O2nAaMode priority[] = {O2N_AA_SMAA, O2N_AA_SMAA_FAST,
                                         O2N_AA_FXAA, O2N_AA_FXAA_CONSOLE};
    for (uint32_t i = 0; i < sizeof(priority) / sizeof(priority[0]); i++) {
        O2nAaMode aa = priority[i];
        uint32_t k = gi->scene_aa_opt[aa];
        if (gi->scene_aa[aa] && (!k || o2n_option_on(gi, cfg, k - 1, NULL))) {
            return (O2nAaMode)aa;
        }
    }
    return O2N_AA_NONE;
}

bool o2n_scene_fxaa(const O2nGameInfo *gi, const O2nConfig *cfg)
{
    return o2n_scene_aa(gi, cfg) == O2N_AA_FXAA;
}

bool o2n_scene_dynamic(const O2nGameInfo *gi)
{
    if (gi->has_scene_gpu_time) {
        return true;
    }
    for (uint32_t i = 0; i < gi->scene_site_count; i++) {
        if (gi->scene_site[i].mode == O2N_SCENE_DYN || gi->scene_site[i].ranks ||
            gi->scene_site[i].mode == O2N_SCENE_LIVE) {
            return true;
        }
    }
    return false;
}

bool o2n_scene_live(const O2nGameInfo *gi)
{
    for (uint32_t i = 0; i < gi->scene_site_count; i++) {
        if (gi->scene_site[i].mode == O2N_SCENE_LIVE) {
            return true;
        }
    }
    return false;
}

bool o2n_scene_framegen(const O2nGameInfo *gi)
{
    for (uint32_t i = 0; i < gi->scene_site_count; i++) {
        if (gi->scene_site[i].mode == O2N_SCENE_FRAMEGEN) {
            return true;
        }
    }
    return false;
}

bool o2n_scene_interval(const O2nGameInfo *gi)
{
    for (uint32_t i = 0; i < gi->scene_site_count; i++) {
        if (gi->scene_site[i].mode == O2N_SCENE_INTERVAL) {
            return true;
        }
    }
    return false;
}

bool o2n_scene_limit(const O2nGameInfo *gi)
{
    for (uint32_t i = 0; i < gi->scene_site_count; i++) {
        if (gi->scene_site[i].mode == O2N_SCENE_LIMIT) {
            return true;
        }
    }
    return false;
}

static uint64_t g_live_addr, g_framegen_addr;

void o2n_scene_set_live_addr(uint64_t addr)
{
    g_live_addr = addr;
}

void o2n_scene_set_framegen_addr(uint64_t addr)
{
    g_framegen_addr = addr;
}

bool o2n_scene_choice(const O2nGameInfo *gi, const O2nConfig *cfg, O2nSceneChoice *choice)
{
    memset(choice, 0, sizeof(*choice));
    if (!gi->scene_site_count) {
        return false;
    }
    O2nConfig def;
    if (!cfg) {
        o2n_config_defaults(&def);
        o2n_config_game_defaults(&def, gi);
        cfg = &def;
    }
    O2nSize list[O2N_RENDER_SIZE_MAX];
    uint32_t n = o2n_render_sizes(gi, list, O2N_RENDER_SIZE_MAX);
    uint32_t ri = o2n_render_size_index(gi, cfg->render_w, cfg->render_h);
    choice->on = true;
    choice->rw = list[ri].w;
    choice->rh = list[ri].h;
    /* An upscaler upscales the scene to the full picture; without one the
       picture is the render size, which the runtime stretches to the
       screen. The game's buffers are made for the picture. A game that
       always upscales (upscale_always) draws the whole picture at the
       render size, its scene below that. */
    choice->upscaler = o2n_upscaling_member(gi, cfg) >= 0;
    bool full = choice->upscaler && !gi->upscale_always;
    choice->pw = full ? list[0].w : choice->rw;
    choice->ph = full ? list[0].h : choice->rh;
    choice->cap = gi->scene_step_w ? (uint16_t)((choice->pw - choice->rw) / gi->scene_step_w) : 0;
    choice->steps = choice->cap;
    choice->fw = choice->rw;
    choice->fh = choice->rh;
    /* Dynamic resolution needs a frame rate to aim for (the fps limit) and
       a floor below the render size. */
    choice->fps = (uint16_t)cfg->fps_limit;
    choice->aim = gi->scene_aim ? gi->scene_aim : 100;
    choice->fps_budget = (float)choice->fps * 100.0f / (float)choice->aim;
    uint32_t fi = o2n_render_size_index(gi, cfg->floor_w, cfg->floor_h);
    if (fi == 0 && n > 1) {
        fi = 1; /* the floor is never the largest size */
    }
    if (cfg->dynamic && choice->fps && fi > ri && o2n_scene_dynamic(gi)) {
        choice->dyn = true;
        choice->fw = list[fi].w;
        choice->fh = list[fi].h;
        choice->steps = (uint16_t)((choice->pw - choice->fw) / gi->scene_step_w);
    }
    return true;
}

int o2n_patch_plan(const O2nGameInfo *gi, const O2nConfig *cfg, O2nSceneChoice *choice,
                   O2nPatch *out, uint32_t cap, uint32_t *scene_words, char *err, size_t errsz)
{
    memset(choice, 0, sizeof(*choice));
    *scene_words = 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < gi->patch_count; i++) {
        const O2nPatch *p = &gi->patch[i];
        if (p->option && !o2n_option_on(gi, cfg, p->option - 1u, NULL)) {
            continue;
        }
        if (n >= cap) {
            o2n_snprintf(err, errsz, "patch %s+0x%x: no room for it (%u words)", p->module,
                         p->offset, cap);
            return -1;
        }
        out[n++] = *p;
    }
    int ns = o2n_scene_patches(gi, cfg, choice, out + n, cap - n, err, errsz);
    if (ns < 0) {
        return -1;
    }
    n += (uint32_t)ns;
    *scene_words = (uint32_t)ns;
    const O2nPatch *hooks[] = {&gi->fast_unlock, &gi->fast_unpack, &gi->fast_unpack_format,
                               &gi->page_cache, &gi->page_flush, &gi->gc_enter, &gi->gc_try};
    const char *names[] = {"fast_unlock", "fast_unpack", "fast_unpack_format",
                           "page_cache", "page_flush", "gc_enter", "gc_try"};
    for (uint32_t i = 0; i < n; i++) {
        const O2nPatch *p = &out[i];
        for (size_t h = 0; h < O2N_ARRAY_SIZE(hooks); h++) {
            if (hooks[h]->module[0] && hooks[h]->offset == p->offset &&
                !strcmp(hooks[h]->module, p->module)) {
                const char *option = !p->option ? "unconditional" :
                    p->option - 1u == O2N_OPTION_FPS_HIGH ? "fps_high" :
                    gi->option[p->option - 1u].name;
                o2n_snprintf(err, errsz, "%s+0x%x: patch '%s' overlaps %s",
                             p->module, p->offset, option, names[h]);
                return -1;
            }
        }
        for (uint32_t j = i + 1; j < n; j++) {
            if (out[i].offset == out[j].offset && strcmp(out[i].module, out[j].module) == 0) {
                o2n_snprintf(err, errsz, "%s+0x%x is patched twice (by '%s' and '%s')",
                             out[i].module, out[i].offset, out[i].note, out[j].note);
                return -1;
            }
        }
    }
    return (int)n;
}

int o2n_scene_patches(const O2nGameInfo *gi, const O2nConfig *cfg, O2nSceneChoice *choice,
                      O2nPatch *out, uint32_t cap, char *err, size_t errsz)
{
    if (!o2n_scene_choice(gi, cfg, choice)) {
        return 0;
    }
    uint32_t n = 0;
    for (uint32_t i = 0; i < gi->scene_site_count; i++) {
        const O2nSceneSite *st = &gi->scene_site[i];
        if ((st->mode == O2N_SCENE_DYN || st->mode == O2N_SCENE_FPS ||
             st->mode == O2N_SCENE_FLOOR) &&
            !choice->dyn) {
            continue; /* the game's own word while the size is fixed */
        }
        if (n >= cap) {
            o2n_snprintf(err, errsz, "scene_size %s+0x%x: no room for it (%u word(s) left)",
                         st->site.module, st->site.offset, cap);
            return -1;
        }
        O2nPatch p = st->site;
        p.option = 0;
        if (st->mode == O2N_SCENE_LIVE || st->mode == O2N_SCENE_FRAMEGEN) {
            /* The address of the live scene size or of frame generation's
               GPU time, half by half. */
            const uint64_t at = st->mode == O2N_SCENE_LIVE ? g_live_addr : g_framegen_addr;
            p.new_word = (uint32_t)(at >> (st->half ? 32 : 0));
            out[n++] = p;
            continue;
        }
        if (st->mode == O2N_SCENE_FLOOR) {
            /* The floor as a fraction of the render size, the most the
               game's controller grows the scene to. Without an upscaler the
               picture is the render size; with one, the game scales its
               controller's sizes by the render size over the picture
               (scene_size lines), so the floor keeps its own size. */
            float f = (float)choice->fw / (float)choice->rw;
            uint32_t bits;
            memcpy(&bits, &f, 4);
            uint32_t v = st->half ? bits >> 16 : bits & 0xffffu;
            p.new_word = (p.new_word & ~(0xffffu << 5)) | (v << 5);
            out[n++] = p;
            continue;
        }
        if (st->mode != O2N_SCENE_FIXED && st->mode != O2N_SCENE_DYN) {
            uint32_t v, steps = choice->steps, cap = choice->cap;
            if (st->mode == O2N_SCENE_FPS) {
                v = choice->fps;
            } else if (st->mode == O2N_SCENE_DISPLAY) {
                bool hd = cfg && cfg->docked_output == 1080;
                v = st->height ? (hd ? O2N_OUTPUT_DOCKED_HEIGHT : O2N_OUTPUT_HEIGHT)
                               : (hd ? O2N_OUTPUT_DOCKED_WIDTH : O2N_OUTPUT_WIDTH);
            } else if (st->mode == O2N_SCENE_INTERVAL) {
                v = choice->fps ? (60u + choice->fps - 1u) / choice->fps : 1u;
            } else if (st->mode == O2N_SCENE_LIMIT) {
                v = choice->fps ? choice->fps : 60u;
            } else {
                /* Handheld and docked sites both take the picture. */
                v = st->height ? choice->ph : choice->pw;
            }
            if (st->ranks) {
                /* From the render size (the cap), rank/ranks of the way down
                   to the floor, rounded to whole steps. */
                uint32_t k = cap + (2 * (steps - cap) * st->rank + st->ranks) / (2u * st->ranks);
                v -= k * (st->height ? gi->scene_step_h : gi->scene_step_w);
            }
            if (st->as_float && p.new_word == 0) {
                float f = st->mode == O2N_SCENE_FPS ? choice->fps_budget : (float)v;
                memcpy(&p.new_word, &f, 4);
                out[n++] = p;
                continue;
            }
            if (p.new_word == 0) {
                p.new_word = v;
                out[n++] = p;
                continue;
            }
            if (st->as_float) {
                float f = (float)v;
                uint32_t bits;
                memcpy(&bits, &f, 4);
                if (st->mode == O2N_SCENE_FPS) {
                    /* A movz holds the float's high 16 bits: the budget
                       rounds toward 0, a frame rate a little lower (with
                       scene_aim 90 at 30 fps: 33.25, 90.2% of a frame). */
                    f = choice->fps_budget;
                    memcpy(&bits, &f, 4);
                    bits &= ~0xffffu;
                }
                if (bits & 0xffff) {
                    o2n_snprintf(err, errsz,
                                 "scene_size %s+0x%x: %u.0 is not a float one movz can load "
                                 "(its low 16 bits are not 0)",
                                 st->site.module, st->site.offset, v);
                    return -1;
                }
                v = bits >> 16;
            }
            p.new_word = (p.new_word & ~(0xffffu << 5)) | (v << 5);
        }
        out[n++] = p;
    }
    return (int)n;
}
