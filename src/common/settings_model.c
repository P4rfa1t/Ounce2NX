#include "o2n/settings_model.h"

#include <string.h>

#include "o2n/pgate.h"
#include "o2n/upscale.h"
#include "o2n/util.h"

static const uint8_t raw_spill_rates[] = {0, 1, 2, 4, 8};

uint32_t o2n_raw_spill_choice(const O2nConfig *cfg)
{
    if (cfg->raw_spill_rate_set) {
        for (uint32_t i = 0; i < O2N_ARRAY_SIZE(raw_spill_rates); i++) {
            if (cfg->raw_spill_rate == raw_spill_rates[i]) {
                return i + 1;
            }
        }
    }
    return 0;
}

void o2n_raw_spill_set(O2nConfig *cfg, uint32_t choice)
{
    if (choice > O2N_ARRAY_SIZE(raw_spill_rates)) {
        return;
    }
    /* An explicit choice replaces the old switch on disk. Keep the in-memory
       state consistent with a reload if Default is chosen next. */
    if (choice || cfg->raw_spill_rate_set) {
        cfg->raw_spill_adaptive = true;
    }
    cfg->raw_spill_rate_set = choice != 0;
    cfg->raw_spill_rate = choice ? raw_spill_rates[choice - 1] : 0;
}

bool o2n_raw_spill_save(const char *path, uint32_t choice)
{
    O2nConfig cfg, def;
    if (choice > O2N_ARRAY_SIZE(raw_spill_rates) || !o2n_config_load(&cfg, path)) {
        return false;
    }
    if (o2n_raw_spill_choice(&cfg) == choice) {
        return true;
    }
    o2n_raw_spill_set(&cfg, choice);
    o2n_config_defaults(&def);
    return o2n_config_save_changed(&cfg, &def, path);
}

/* Whether option k changes anything itself: a patch, a shader swap, a
   shader_depth_off line, a gpu_max_anisotropy line or a scene AA line of
   its own. */
static bool option_has_effect(const O2nGameInfo *gi, uint32_t k)
{
    if (gi->max_aniso_opt[k]) {
        return true;
    }
    for (uint32_t aa = O2N_AA_FXAA; aa < O2N_AA_COUNT; aa++) {
        if (gi->scene_aa[aa] && gi->scene_aa_opt[aa] == k + 1) {
            return true;
        }
    }
    for (uint32_t i = 0; i < gi->patch_count; i++) {
        if (gi->patch[i].option == k + 1) {
            return true;
        }
    }
    for (uint32_t i = 0; i < gi->shader_swap_count; i++) {
        if (gi->shader_swap[i].option == k + 1) {
            return true;
        }
    }
    for (uint32_t i = 0; i < gi->shader_depth_off_count; i++) {
        if (gi->shader_depth_off[i].option == k + 1) {
            return true;
        }
    }
    return false;
}

/* Whether option k is a member of gi's upscale group. */
static bool in_upscale_group(const O2nGameInfo *gi, uint32_t k)
{
    size_t g = strlen(gi->upscale_group);
    return g && o2n_option_group_len(gi->option[k].name) == g &&
           strncmp(gi->option[k].name, gi->upscale_group, g) == 0;
}

uint32_t o2n_option_rows(const O2nGameInfo *gi, O2nOptionRow *rows, uint32_t cap)
{
    uint32_t n = 0;
    for (uint32_t k = 0; k < gi->option_count; k++) {
        bool seen = false;
        for (uint32_t m = 0; m < k; m++) {
            seen |= o2n_option_same_group(gi->option[m].name, gi->option[k].name);
        }
        if (seen || n >= cap || in_upscale_group(gi, k)) {
            continue;
        }
        O2nOptionRow *r = &rows[n++];
        memset(r, 0, sizeof(*r));
        r->none_member = -1;
        r->group = o2n_option_group_len(gi->option[k].name) != 0;
        for (uint32_t m = k; m < gi->option_count; m++) {
            if (m != k && !(r->group && o2n_option_same_group(gi->option[m].name,
                                                               gi->option[k].name))) {
                continue;
            }
            if (r->group && r->none_member < 0 && !option_has_effect(gi, m)) {
                r->none_member = (int)m;
                continue;
            }
            r->member[r->count++] = (uint8_t)m;
        }
        if (!r->count) { /* nothing but the game's own code: an ordinary member */
            r->member[r->count++] = (uint8_t)r->none_member;
            r->none_member = -1;
        }
    }
    return n;
}

/* The value part of a group member's label "<title>: <value>", or NULL. */
static const char *label_value(const O2nOption *o)
{
    const char *p = strstr(o->label, ": ");
    return p && p != o->label && p[2] ? p + 2 : NULL;
}

uint32_t o2n_option_row_choices(const O2nOptionRow *row)
{
    return row->group ? row->count + 1 : 2;
}

int o2n_option_row_choice(const O2nGameInfo *gi, const O2nConfig *cfg, const O2nOptionRow *row)
{
    if (!row->group) {
        return o2n_option_on(gi, cfg, row->member[0], NULL) ? 1 : 0;
    }
    for (uint32_t i = 0; i < row->count; i++) {
        if (o2n_option_on(gi, cfg, row->member[i], NULL)) {
            return (int)i + 1;
        }
    }
    return 0;
}

bool o2n_option_row_set(const O2nGameInfo *gi, O2nConfig *cfg, const O2nOptionRow *row, int choice)
{
    if (!row->group) {
        return o2n_config_set_option(cfg, gi->option[row->member[0]].name, choice != 0);
    }
    /* Every member is written, so the choice also holds against a member
       that is on by default (choice 0 then means none). */
    for (uint32_t i = 0; i < row->count; i++) {
        if (!o2n_config_set_option(cfg, gi->option[row->member[i]].name, (int)i + 1 == choice)) {
            return false;
        }
    }
    if (row->none_member >= 0 &&
        !o2n_config_set_option(cfg, gi->option[row->none_member].name, choice == 0)) {
        return false;
    }
    return true;
}

void o2n_option_row_title(const O2nGameInfo *gi, const O2nOptionRow *row, char *out, size_t outsz)
{
    const O2nOption *first = &gi->option[row->member[0]];
    if (!row->group) {
        o2n_strlcpy(out, first->label[0] ? first->label : first->name, outsz);
        return;
    }
    const char *v = label_value(first);
    if (v) {
        o2n_snprintf(out, outsz, "%.*s", (int)(v - 2 - first->label), first->label);
        return;
    }
    size_t g = o2n_option_group_len(first->name);
    o2n_snprintf(out, outsz, "%.*s", (int)g, first->name);
}

void o2n_option_row_value(const O2nGameInfo *gi, const O2nConfig *cfg, const O2nOptionRow *row,
                          int choice, char *out, size_t outsz)
{
    (void)cfg;
    if (!row->group) {
        o2n_strlcpy(out, choice ? "On" : "Off", outsz);
        return;
    }
    if (choice <= 0 || (uint32_t)choice > row->count) {
        if (row->none_member >= 0) {
            const O2nOption *o = &gi->option[row->none_member];
            const char *v = label_value(o);
            o2n_strlcpy(out, v ? v : o->name + o2n_option_group_len(o->name) + 1, outsz);
        } else {
            o2n_strlcpy(out, "Default", outsz);
        }
        return;
    }
    uint32_t k = row->member[choice - 1];
    if (label_value(&gi->option[k])) {
        o2n_strlcpy(out, label_value(&gi->option[k]), outsz);
    } else {
        const char *name = gi->option[k].name;
        o2n_strlcpy(out, name + o2n_option_group_len(name) + 1, outsz);
    }
}

void o2n_option_row_note(const O2nGameInfo *gi, const O2nConfig *cfg, const O2nOptionRow *row,
                         char *out, size_t outsz)
{
    out[0] = 0;
    int c = o2n_option_row_choice(gi, cfg, row);
    const O2nOption *chosen = !row->group           ? &gi->option[row->member[0]]
                              : c > 0               ? &gi->option[row->member[c - 1]]
                              : row->none_member >= 0 ? &gi->option[row->none_member]
                                                      : NULL;
    if (chosen && chosen->note[0]) {
        o2n_strlcpy(out, chosen->note, outsz);
        return;
    }
    if (!row->group) {
        return; /* the title is the option's label */
    }
    if (c <= 0) {
        if (chosen && !label_value(chosen)) {
            o2n_strlcpy(out, chosen->label, outsz);
        }
        return;
    }
    /* A "<title>: <value>" label is already the row's title and value. */
    if (!label_value(chosen)) {
        o2n_strlcpy(out, chosen->label, outsz);
    }
}

bool o2n_graphics_rows(const O2nGameInfo *gi)
{
    return gi->scene_site_count != 0;
}

uint32_t o2n_render_choice(const O2nGameInfo *gi, const O2nConfig *cfg)
{
    return o2n_render_size_index(gi, cfg->render_w, cfg->render_h);
}

static O2nSize render_size(const O2nGameInfo *gi, uint32_t index)
{
    O2nSize list[O2N_RENDER_SIZE_MAX];
    uint32_t n = o2n_render_sizes(gi, list, O2N_RENDER_SIZE_MAX);
    return list[index < n ? index : n - 1];
}

void o2n_render_set(const O2nGameInfo *gi, O2nConfig *cfg, uint32_t choice)
{
    O2nSize s = render_size(gi, choice);
    cfg->render_w = s.w;
    cfg->render_h = s.h;
    cfg->render_set = true;
}

void o2n_size_text(const O2nGameInfo *gi, uint32_t index, char *out, size_t outsz)
{
    O2nSize s = render_size(gi, index);
    o2n_snprintf(out, outsz, "%ux%u", s.w, s.h);
}

/* A game without an upscale group of its own: the Upscaling row offers the
   runtime's present upscalers (o2n/upscale.h), which scale the whole
   picture. */
static bool runtime_upscalers(const O2nGameInfo *gi)
{
    return !gi->upscale_group[0];
}

void o2n_render_note(const O2nGameInfo *gi, const O2nConfig *cfg, char *out, size_t outsz)
{
    O2nSceneChoice sc;
    o2n_scene_choice(gi, cfg, &sc);
    if (sc.rw == O2N_OUTPUT_WIDTH && sc.rh == O2N_OUTPUT_HEIGHT) {
        o2n_strlcpy(out, "Lower is faster and blurrier", outsz);
    } else if (sc.pw != sc.rw) {
        o2n_strlcpy(out, "Text stays sharp", outsz);
    } else {
        o2n_strlcpy(out, "Text gets blurrier too", outsz);
    }
}

/* The upscale group's members, in game.ini order; returns the count. */
static uint32_t upscale_members(const O2nGameInfo *gi, uint32_t *out)
{
    uint32_t n = 0;
    for (uint32_t k = 0; k < gi->option_count; k++) {
        if (in_upscale_group(gi, k)) {
            out[n++] = k;
        }
    }
    return n;
}

uint32_t o2n_upscale_choices(const O2nGameInfo *gi)
{
    if (runtime_upscalers(gi)) {
        return O2N_UP_COUNT;
    }
    uint32_t m[O2N_OPTION_MAX];
    return 1 + upscale_members(gi, m);
}

uint32_t o2n_upscale_choice(const O2nGameInfo *gi, const O2nConfig *cfg)
{
    if (runtime_upscalers(gi)) {
        return o2n_present_upscale(gi, cfg);
    }
    uint32_t m[O2N_OPTION_MAX];
    uint32_t n = upscale_members(gi, m);
    int k = o2n_upscaling_member(gi, cfg);
    for (uint32_t i = 0; i < n; i++) {
        if ((int)m[i] == k) {
            return i + 1;
        }
    }
    return 0;
}

void o2n_upscale_set(const O2nGameInfo *gi, O2nConfig *cfg, uint32_t choice)
{
    uint32_t m[O2N_OPTION_MAX];
    uint32_t n = upscale_members(gi, m);
    cfg->upscaling[0] = 0;
    cfg->upscaling_set = true;
    if (runtime_upscalers(gi)) {
        o2n_strlcpy(cfg->upscaling, o2n_up_name(choice), sizeof(cfg->upscaling));
        return;
    }
    if (choice >= 1 && choice <= n) {
        const char *name = gi->option[m[choice - 1]].name;
        o2n_strlcpy(cfg->upscaling, name + o2n_option_group_len(name) + 1,
                    sizeof(cfg->upscaling));
    }
}

void o2n_upscale_value(const O2nGameInfo *gi, uint32_t choice, char *out, size_t outsz)
{
    if (runtime_upscalers(gi)) {
        o2n_strlcpy(out, o2n_up_label(choice), outsz);
        return;
    }
    uint32_t m[O2N_OPTION_MAX];
    uint32_t n = upscale_members(gi, m);
    if (choice < 1 || choice > n) {
        o2n_strlcpy(out, "None", outsz);
        return;
    }
    const O2nOption *o = &gi->option[m[choice - 1]];
    const char *v = label_value(o);
    o2n_strlcpy(out, v ? v : o->name + o2n_option_group_len(o->name) + 1, outsz);
}

bool o2n_upscale_inactive(const O2nGameInfo *gi, const O2nConfig *cfg)
{
    O2nSceneChoice sc;
    o2n_scene_choice(gi, cfg, &sc);
    if (runtime_upscalers(gi)) {
        /* The picture is the render size: at full size nothing to scale. */
        return o2n_present_upscale(gi, cfg) != O2N_UP_NONE && sc.rw == O2N_OUTPUT_WIDTH &&
               sc.rh == O2N_OUTPUT_HEIGHT;
    }
    /* At full size an upscaler has nothing to do, unless the game always
       upscales. */
    return sc.upscaler && !sc.cap && !sc.dyn && !gi->upscale_always;
}

void o2n_upscale_note(const O2nGameInfo *gi, const O2nConfig *cfg, char *out, size_t outsz)
{
    int k = o2n_upscaling_member(gi, cfg);
    O2nSceneChoice sc;
    o2n_scene_choice(gi, cfg, &sc);
    bool full = sc.rw == O2N_OUTPUT_WIDTH && sc.rh == O2N_OUTPUT_HEIGHT;
    bool runtime = runtime_upscalers(gi);
    uint32_t rt = runtime ? o2n_present_upscale(gi, cfg) : O2N_UP_NONE;
    /* At the full size nothing is left to scale, but for a game's own
       upscaler that always runs or that a lowered scene goes through. The
       runtime's upscalers scale the picture, which dynamic resolution
       leaves at the full size. */
    if (full && (runtime || o2n_upscale_inactive(gi, cfg) ||
                 (k < 0 && !sc.dyn && !gi->upscale_always))) {
        o2n_snprintf(out, outsz, "Only used below %ux%u", O2N_OUTPUT_WIDTH, O2N_OUTPUT_HEIGHT);
    } else if (rt == O2N_UP_SHARP) {
        o2n_strlcpy(out, "Lighter than FSR 1", outsz);
    } else if (rt == O2N_UP_FSR1) {
        o2n_strlcpy(out, "Sharpest, heaviest", outsz);
    } else if (k < 0) {
        o2n_strlcpy(out, "Stretches the picture", outsz);
    } else if (gi->option[k].note[0]) {
        o2n_strlcpy(out, gi->option[k].note, outsz);
    } else {
        /* With upscale_always the text is drawn at the render size too. */
        o2n_strlcpy(out, gi->upscale_always ? "" : "Text stays sharp", outsz);
    }
}

/* Why dynamic resolution, turned on, does nothing: NULL when it works or
   is off. */
enum { IDLE_NONE = 0, IDLE_FPS, IDLE_SMALLEST, IDLE_FLOOR };
static int dynamic_idle(const O2nGameInfo *gi, const O2nConfig *cfg, O2nSceneChoice *sc)
{
    o2n_scene_choice(gi, cfg, sc);
    if (!cfg->dynamic || sc->dyn) {
        return IDLE_NONE;
    }
    if (!cfg->fps_limit) {
        return IDLE_FPS;
    }
    return o2n_render_choice(gi, cfg) == o2n_floor_choices(gi) ? IDLE_SMALLEST : IDLE_FLOOR;
}

/* The reason both rows give for an idle dynamic resolution, other than
   the fps limit. */
static void idle_size_note(int idle, const O2nSceneChoice *sc, bool dynamic_row, char *out,
                           size_t outsz)
{
    if (idle == IDLE_SMALLEST) {
        o2n_strlcpy(out, "Render resolution is already the lowest", outsz);
    } else if (dynamic_row) {
        o2n_snprintf(out, outsz, "Lowest resolution must be below %ux%u", sc->rw, sc->rh);
    } else {
        o2n_strlcpy(out, "Must be below the render resolution", outsz);
    }
}

void o2n_dynamic_note(const O2nGameInfo *gi, const O2nConfig *cfg, char *out, size_t outsz)
{
    O2nSceneChoice sc;
    int idle = dynamic_idle(gi, cfg, &sc);
    if (!cfg->dynamic) {
        o2n_strlcpy(out, "Lowers the resolution to hold the FPS limit", outsz);
    } else if (idle == IDLE_FPS) {
        o2n_strlcpy(out, "Needs an FPS limit", outsz);
    } else if (idle) {
        idle_size_note(idle, &sc, true, out, outsz);
    } else {
        o2n_snprintf(out, outsz, "Down to %ux%u to hold %u fps", sc.fw, sc.fh,
                     sc.fps);
    }
}

bool o2n_dynamic_inactive(const O2nGameInfo *gi, const O2nConfig *cfg)
{
    O2nSceneChoice sc;
    return dynamic_idle(gi, cfg, &sc) != IDLE_NONE;
}

bool o2n_framegen_row(const O2nGameInfo *gi)
{
    return gi && gi->frame_generation_offered;
}

static uint32_t pack_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* The header limitlessNX's converter writes (128 bytes): "LNXNPACK", u32
   format (1), header size (128), entry size (80), count, table offset,
   total size, then the pack version (32 bytes). As limitlessNX's own
   check reads them; the boot also refuses a file over O2N_FG_PACK_MAX. */
O2nFgPack o2n_fg_pack_state(const uint8_t *head, size_t len, uint64_t size, const uint8_t *abi)
{
    if (!head || len == 0) {
        return O2N_FG_PACK_MISSING;
    }
    if (len < O2N_FG_PACK_HEAD || memcmp(head, "LNXNPACK", 8) != 0) {
        return O2N_FG_PACK_BAD;
    }
    if (pack_u32(head + 8) != 1u || pack_u32(head + 12) != 128u || pack_u32(head + 16) != 80u ||
        (abi && memcmp(head + 32, abi, 32) != 0)) {
        return O2N_FG_PACK_OTHER;
    }
    return pack_u32(head + 28) == size && size <= O2N_FG_PACK_MAX ? O2N_FG_PACK_OK
                                                                  : O2N_FG_PACK_BAD;
}

bool o2n_framegen_inactive(const O2nGameInfo *gi, const O2nConfig *cfg, O2nFgPack pack)
{
    return cfg->frame_generation != O2N_FG_OFF && (!gi || pack != O2N_FG_PACK_OK);
}

void o2n_framegen_note(const O2nGameInfo *gi, const O2nConfig *cfg, O2nFgPack pack, char *out,
                       size_t outsz)
{
    (void)gi; /* the row is there only with a game.ini (o2n_framegen_row) */
    bool on = cfg->frame_generation != O2N_FG_OFF;
    if (on && pack == O2N_FG_PACK_MISSING) {
        o2n_strlcpy(out, "Do the Frame generation step on the PC first", outsz);
    } else if (on && pack == O2N_FG_PACK_OTHER) {
        o2n_strlcpy(out, "Do the Frame generation step on the PC again", outsz);
    } else if (on && pack != O2N_FG_PACK_OK) {
        o2n_strlcpy(out, "Its file is damaged: copy the game again", outsz);
    } else if (cfg->frame_generation == O2N_FG_QUALITY) {
        o2n_strlcpy(out, "Adds frames: finer motion, more GPU time", outsz);
    } else if (cfg->frame_generation == O2N_FG_PERFORMANCE) {
        o2n_strlcpy(out, "Adds frames: less GPU time than Quality", outsz);
    } else if (cfg->frame_generation_target == 45) {
        o2n_strlcpy(out, "Adds frames: 30, 20 or 15 fps shown at 45", outsz);
    } else if (cfg->frame_generation_target == 30) {
        o2n_strlcpy(out, "Adds frames: 20 or 15 fps shown at 30", outsz);
    } else if (cfg->frame_generation_target == O2N_FG_TARGET_AUTO) {
        o2n_strlcpy(out, "Adds frames: 30 fps at 60, 20 or 15 at 30", outsz);
    } else {
        o2n_strlcpy(out, "Adds frames: 30 or 20 fps shown at 60", outsz);
    }
}

uint32_t o2n_fg_target_choice(const O2nConfig *cfg)
{
    return cfg->frame_generation_target == 45                   ? 1u
           : cfg->frame_generation_target == 30                   ? 2u
           : cfg->frame_generation_target == O2N_FG_TARGET_AUTO ? 3u
                                                                : 0u;
}

void o2n_fg_target_set(O2nConfig *cfg, uint32_t choice)
{
    cfg->frame_generation_target = choice == 1   ? 45u
                                   : choice == 2 ? 30u
                                   : choice == 3 ? O2N_FG_TARGET_AUTO
                                                 : 60u;
    cfg->frame_generation_target_set = true;
}

bool o2n_fg_target_inactive(const O2nGameInfo *gi, const O2nConfig *cfg, O2nFgPack pack)
{
    return cfg->frame_generation == O2N_FG_OFF || o2n_framegen_inactive(gi, cfg, pack);
}

void o2n_fg_target_note(const O2nGameInfo *gi, const O2nConfig *cfg, O2nFgPack pack, char *out,
                        size_t outsz)
{
    if (cfg->frame_generation == O2N_FG_OFF) {
        o2n_strlcpy(out, "Frame generation is off", outsz);
    } else if (o2n_framegen_inactive(gi, cfg, pack)) {
        o2n_strlcpy(out, "Frame generation stays off", outsz);
    } else if (cfg->frame_generation_target == 45) {
        o2n_strlcpy(out, o2n_scene_limit(gi) ? "Frame rates below 45 fps shown at 45"
                                             : "30, 20 or 15 fps shown at 45", outsz);
    } else if (cfg->frame_generation_target == 30) {
        /* A game that can run at any rate keeps every one above 20 (fg_k). */
        o2n_strlcpy(out, o2n_scene_limit(gi) ? "20 fps shown at 30, other rates unchanged"
                                             : "20 or 15 fps shown at 30, less GPU time",
                    outsz);
    } else if (cfg->frame_generation_target == O2N_FG_TARGET_AUTO) {
        o2n_strlcpy(out, "30 fps shown at 60, 20 or 15 at 30", outsz);
    } else if (o2n_scene_limit(gi)) {
        o2n_strlcpy(out, "Any frame rate shown at 60", outsz);
    } else {
        o2n_strlcpy(out, "30, 20 or 15 fps shown at 60", outsz);
    }
}

uint32_t o2n_floor_choices(const O2nGameInfo *gi)
{
    O2nSize list[O2N_RENDER_SIZE_MAX];
    return o2n_render_sizes(gi, list, O2N_RENDER_SIZE_MAX) - 1;
}

uint32_t o2n_floor_choice(const O2nGameInfo *gi, const O2nConfig *cfg)
{
    uint32_t i = o2n_render_size_index(gi, cfg->floor_w, cfg->floor_h);
    return i ? i - 1 : 0; /* the floor is never the largest size */
}

void o2n_floor_set(const O2nGameInfo *gi, O2nConfig *cfg, uint32_t choice)
{
    O2nSize s = render_size(gi, choice + 1);
    cfg->floor_w = s.w;
    cfg->floor_h = s.h;
    cfg->floor_set = true;
}

bool o2n_floor_inactive(const O2nGameInfo *gi, const O2nConfig *cfg)
{
    O2nSceneChoice sc;
    o2n_scene_choice(gi, cfg, &sc);
    return !sc.dyn;
}

void o2n_floor_note(const O2nGameInfo *gi, const O2nConfig *cfg, char *out, size_t outsz)
{
    O2nSceneChoice sc;
    int idle = dynamic_idle(gi, cfg, &sc);
    if (!cfg->dynamic) {
        o2n_strlcpy(out, "Dynamic resolution is off", outsz);
    } else if (idle == IDLE_FPS) {
        o2n_strlcpy(out, "Needs an FPS limit", outsz);
    } else if (idle) {
        idle_size_note(idle, &sc, false, out, outsz);
    } else {
        out[0] = 0;
    }
}

bool o2n_dynamic_rows(const O2nGameInfo *gi)
{
    return o2n_graphics_rows(gi) && o2n_floor_choices(gi) > 0 && o2n_scene_dynamic(gi);
}

void o2n_config_prune_options(O2nConfig *cfg, const O2nGameInfo *gi)
{
    bool gone[O2N_OPTION_MAX];
    for (uint32_t i = 0; i < cfg->option_count; i++) {
        gone[i] = o2n_option_choice_gone(gi, cfg, cfg->option_name[i]);
    }
    uint32_t keep = 0;
    for (uint32_t i = 0; i < cfg->option_count; i++) {
        bool known = false;
        for (uint32_t k = 0; k < gi->option_count; k++) {
            known |= strcmp(cfg->option_name[i], gi->option[k].name) == 0 &&
                     !in_upscale_group(gi, k);
        }
        if (known && !gone[i]) {
            if (keep != i) {
                memmove(cfg->option_name[keep], cfg->option_name[i], O2N_OPTION_NAME_MAX);
            }
            cfg->option_on[keep++] = cfg->option_on[i];
        }
    }
    cfg->option_count = keep;
}

/* A game whose frames are shown for whole refreshes each: with a present
   gate, with frame steps alone, or with its own frame rate steps
   (scene_size interval: 60, 30, as the gated games' max2). Not one that can
   run at any limit (scene_size limit). */
static bool by_refresh(const O2nGameInfo *gi)
{
    return gi && (gi->has_present_gate || gi->has_frame_steps ||
                  (o2n_scene_interval(gi) && !o2n_scene_limit(gi)));
}

/* For such a game: the largest k whose rate is a choice (the gate's most,
   without a gate the most steps, else 2). */
static uint32_t gate_k_top(const O2nGameInfo *gi)
{
    uint32_t k = gi->has_present_gate  ? o2n_pgate_k_max(gi->present_gate_kmax)
                 : gi->has_frame_steps ? o2n_pgate_k_max(gi->frame_steps_kmax)
                                       : 2u;
    while (k > 1 && 60u / k < O2N_FPS_LIMIT_MIN) {
        k--;
    }
    return k;
}

uint32_t o2n_fps_choice_count(const O2nGameInfo *gi)
{
    if (by_refresh(gi)) {
        return gate_k_top(gi) + 1;
    }
    return O2N_FPS_LIMIT_MAX - O2N_FPS_LIMIT_MIN + 2;
}

uint32_t o2n_fps_choice_value(const O2nGameInfo *gi, uint32_t index)
{
    if (!index || index >= o2n_fps_choice_count(gi)) {
        return 0;
    }
    if (by_refresh(gi)) {
        return 60u / (gate_k_top(gi) + 1u - index); /* slowest first */
    }
    return O2N_FPS_LIMIT_MIN + index - 1;
}

uint32_t o2n_fps_choice_index(const O2nGameInfo *gi, uint32_t fps_limit)
{
    if (fps_limit < O2N_FPS_LIMIT_MIN || fps_limit > O2N_FPS_LIMIT_MAX) {
        return 0;
    }
    if (by_refresh(gi)) {
        uint32_t top = gate_k_top(gi);
        uint32_t k = o2n_pgate_k_min(fps_limit, top);
        return top + 1u - k;
    }
    return fps_limit - O2N_FPS_LIMIT_MIN + 1;
}

static const uint32_t k_retry_steps[] = {0, 20, 50, 100, 300, 1000};
#define RETRY_STEPS (sizeof(k_retry_steps) / sizeof(k_retry_steps[0]))

uint32_t o2n_retry_choice_count(void)
{
    return RETRY_STEPS;
}

uint32_t o2n_retry_choice_value(uint32_t index)
{
    return index < RETRY_STEPS ? k_retry_steps[index] : 0;
}

uint32_t o2n_retry_choice_index(uint32_t retry_stop)
{
    uint32_t i = 0;
    while (i + 1 < RETRY_STEPS && k_retry_steps[i] < retry_stop) {
        i++;
    }
    return i;
}

uint32_t o2n_texture_choices(void)
{
    return 1 + O2N_TEXTURE_SIZE_COUNT;
}

uint32_t o2n_texture_choice(const O2nConfig *cfg)
{
    if (!cfg->texture_size) {
        return 0;
    }
    /* The largest listed size not above the setting (the smallest for one
       below them all). */
    for (uint32_t i = 0; i < O2N_TEXTURE_SIZE_COUNT; i++) {
        if (o2n_texture_sizes[i] <= cfg->texture_size) {
            return i + 1;
        }
    }
    return O2N_TEXTURE_SIZE_COUNT;
}

void o2n_texture_set(O2nConfig *cfg, uint32_t choice)
{
    cfg->texture_size = choice && choice <= O2N_TEXTURE_SIZE_COUNT
                            ? o2n_texture_sizes[choice - 1]
                            : 0;
    cfg->texture_size_set = true;
}

void o2n_texture_value(uint32_t choice, char *out, size_t outsz)
{
    if (!choice || choice > O2N_TEXTURE_SIZE_COUNT) {
        o2n_strlcpy(out, "Full", outsz);
    } else {
        o2n_snprintf(out, outsz, "%u", o2n_texture_sizes[choice - 1]);
    }
}

void o2n_texture_note(const O2nConfig *cfg, char *out, size_t outsz)
{
    o2n_strlcpy(out,
                cfg->texture_size ? "Less memory, blurrier textures" : "",
                outsz);
}

/* What the runtime's summaries start with, and the words for them. */
static const struct {
    const char *start;
    const char *words;
    bool reason; /* the rest of the summary says why */
    bool failed; /* o2n_run_failed */
} RUN_ENDS[] = {
    {"Game entered but", "", false, false}, /* closed from the HOME menu, or hung */
    {"Game ran and stopped: exit", "", false, false},
    {"Game ran and stopped: returned", "", false, false},
    {"Game ran and stopped: out of memory", "ran out of memory", true, true},
    {"Game ran and stopped: GPU driver out of memory", "ran out of memory", true, true},
    {"Game ran and stopped: retry loop", "stopped after repeated errors", true, true},
    {"Game ran and stopped: ", "crashed", true, true},
    {"Module dump done: ", "saved its modules", true, false},
    {"Boot failed: ", "did not start", true, false},
    {"Could not start", "did not start", false, false},
    {"Lazy memory ready", "did not start", false, false},
    {"Self-test failed", "failed the self-test", false, false},
    {"Self-test passed", "passed the self-test", false, false},
    {"Map test passed", "loaded without errors", false, false},
    {"Stopped in the ", "did not start", true, false},
    {"The Ounce2NX runtime itself crashed", "crashed", false, true},
};

bool o2n_run_failed(const char *summary)
{
    for (size_t k = 0; k < O2N_ARRAY_SIZE(RUN_ENDS); k++) {
        if (strncmp(summary, RUN_ENDS[k].start, strlen(RUN_ENDS[k].start)) == 0) {
            return RUN_ENDS[k].failed;
        }
    }
    return false;
}

void o2n_run_words(const char *summary, char *words, size_t wordssz, char *reason,
                   size_t reasonsz)
{
    o2n_strlcpy(words, "", wordssz);
    o2n_strlcpy(reason, "", reasonsz);
    if (strncmp(summary, "Ran ", 4) == 0) {
        /* "Ran 41 min, 28.6 fps average, exit by HOME": the first two parts */
        const char *from = summary + 4, *comma = strchr(from, ',');
        const char *end = comma ? strchr(comma + 1, ',') : NULL;
        size_t n = end ? (size_t)(end - from) : strcspn(from, "\n");
        static const char AVERAGE[] = " average";
        size_t tail = sizeof(AVERAGE) - 1;
        if (n > tail && strncmp(from + n - tail, AVERAGE, tail) == 0) {
            n -= tail;
        }
        o2n_snprintf(words, wordssz, "%.*s", (int)n, from);
        return;
    }
    for (size_t k = 0; k < O2N_ARRAY_SIZE(RUN_ENDS); k++) {
        if (strncmp(summary, RUN_ENDS[k].start, strlen(RUN_ENDS[k].start)) != 0) {
            continue;
        }
        o2n_strlcpy(words, RUN_ENDS[k].words, wordssz);
        if (RUN_ENDS[k].reason) {
            /* Its first sentence, without "<start>: ", and without "crash"
               before the kind of crash. */
            const char *from = strstr(summary, ": ");
            from = from ? from + 2 : summary;
            if (strncmp(from, "crash ", 6) == 0 && strncmp(from, "crash at ", 9) != 0) {
                from += 6;
            }
            const char *end = strstr(from, ". ");
            size_t n = end ? (size_t)(end - from) : strcspn(from, "\n");
            while (n && (from[n - 1] == '.' || from[n - 1] == ' ')) {
                n--;
            }
            o2n_snprintf(reason, reasonsz, "%.*s", (int)n, from);
            if (reasonsz && reason[0] >= 'a' && reason[0] <= 'z') {
                reason[0] = (char)(reason[0] - 'a' + 'A');
            }
        }
        return;
    }
}

const O2nLanguage o2n_languages[O2N_LANGUAGE_COUNT] = {
    {"ja", "Japanese"},
    {"en-US", "American English"},
    {"fr", "French"},
    {"de", "German"},
    {"it", "Italian"},
    {"es", "Spanish"},
    {"zh-CN", "Chinese"},
    {"ko", "Korean"},
    {"nl", "Dutch"},
    {"pt", "Portuguese"},
    {"ru", "Russian"},
    {"zh-TW", "Taiwanese"},
    {"en-GB", "British English"},
    {"fr-CA", "Canadian French"},
    {"es-419", "Latin American Spanish"},
    {"zh-Hans", "Simplified Chinese"},
    {"zh-Hant", "Traditional Chinese"},
    {"pt-BR", "Brazilian Portuguese"},
    {"pl", "Polish"},
    {"th", "Thai"},
};

static int language_index(const char *code)
{
    for (uint32_t i = 0; code && i < O2N_LANGUAGE_COUNT; i++) {
        if (strcmp(o2n_languages[i].code, code) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* cfg's language is a choice of its own: set, and none of o2n_languages. */
static bool language_extra(const O2nConfig *cfg)
{
    return cfg->language[0] && language_index(cfg->language) < 0;
}

/* Choice 0 is the console's, 1..O2N_LANGUAGE_COUNT o2n_languages, then the
   hand-written code. */
uint32_t o2n_language_choices(const O2nConfig *cfg)
{
    return 1u + O2N_LANGUAGE_COUNT + (language_extra(cfg) ? 1u : 0u);
}

uint32_t o2n_language_choice(const O2nConfig *cfg)
{
    if (!cfg->language[0]) {
        return 0;
    }
    if (language_extra(cfg)) {
        return 1u + O2N_LANGUAGE_COUNT;
    }
    return 1u + (uint32_t)language_index(cfg->language);
}

void o2n_language_value(const O2nConfig *cfg, const char *console, uint32_t choice, char *out,
                        size_t outsz)
{
    if (choice == 0) {
        int i = language_index(console);
        if (i >= 0) {
            o2n_snprintf(out, outsz, "Console: %s (%s)", o2n_languages[i].name,
                         o2n_languages[i].code);
        } else if (console && console[0]) {
            o2n_snprintf(out, outsz, "Console (%s)", console);
        } else {
            o2n_strlcpy(out, "Console", outsz);
        }
    } else if (choice <= O2N_LANGUAGE_COUNT) {
        o2n_snprintf(out, outsz, "%s (%s)", o2n_languages[choice - 1].name,
                     o2n_languages[choice - 1].code);
    } else {
        o2n_strlcpy(out, language_extra(cfg) ? cfg->language : "", outsz);
    }
}

void o2n_language_set(O2nConfig *cfg, uint32_t choice)
{
    if (choice == 0) {
        cfg->language[0] = 0;
    } else if (choice <= O2N_LANGUAGE_COUNT) {
        o2n_strlcpy(cfg->language, o2n_languages[choice - 1].code, sizeof(cfg->language));
    }
    cfg->language_set = true;
}
