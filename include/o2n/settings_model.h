#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/config.h"

/* Raw SD spill: 0 inherits, 1 explicitly selects auto, then 1/2/4/8 MiB/s. */
uint32_t o2n_raw_spill_choice(const O2nConfig *cfg);
void o2n_raw_spill_set(O2nConfig *cfg, uint32_t choice);
/* For editors that change only this row. Reload before saving unrelated keys. */
bool o2n_raw_spill_save(const char *path, uint32_t choice);

/*
 * What the settings app shows for a game's options (game.ini), without the
 * drawing: one row per option, or per group of options ("<group>:<value>",
 * one choice). The app draws the rows; these functions read and change the
 * player's settings (O2nConfig). Host-tested.
 */

typedef struct {
    uint8_t member[O2N_OPTION_MAX]; /* option indexes: the group's members in
                                       game.ini order, or the option itself */
    uint32_t count;
    bool group;
    /* A group member with no patches or shader swaps of its own (the first
       such, as an option index), or -1: it is the game's own code, so it
       names choice 0 instead of being a choice of its own ("Game's own" in
       place of "Default"). Not in member[]. */
    int none_member;
} O2nOptionRow;

/* The rows of gi's options, in game.ini order of each row's first member.
   The upscale group has no row here: it is the Upscaling row below. */
uint32_t o2n_option_rows(const O2nGameInfo *gi, O2nOptionRow *rows, uint32_t cap);

/* Choices of a row: a group has its members plus "none" (choice 0: the
   game's own code); a single option has off (0) and on (1). */
uint32_t o2n_option_row_choices(const O2nOptionRow *row);
int o2n_option_row_choice(const O2nGameInfo *gi, const O2nConfig *cfg, const O2nOptionRow *row);
/* Sets the choice. False when settings.ini has no room for another option
   choice (O2N_OPTION_MAX); cfg may then be partly changed. */
bool o2n_option_row_set(const O2nGameInfo *gi, O2nConfig *cfg, const O2nOptionRow *row, int choice);

/* The row's title: the option's label, or for a group the part of its
   first member's label before ": " ("Far detail: Finer" gives "Far
   detail") or else the group name. */
void o2n_option_row_title(const O2nGameInfo *gi, const O2nOptionRow *row, char *out, size_t outsz);
/* A choice's short text: the part of the member's label after ": " or
   else the value after ':' in its name, "Off", "On", or for choice 0 of a
   group the none member's value, else "Default". */
void o2n_option_row_value(const O2nGameInfo *gi, const O2nConfig *cfg, const O2nOptionRow *row,
                          int choice, char *out, size_t outsz);
/* A short sentence about the current choice: the chosen option's note
   line, else the chosen member's label where it is not already the title
   and value. */
void o2n_option_row_note(const O2nGameInfo *gi, const O2nConfig *cfg, const O2nOptionRow *row,
                         char *out, size_t outsz);

/*
 * The Graphics rows of a game with scene_size sites (o2n_scene_choice):
 * Render resolution, Upscaling, FPS limit (o2n_fps_choice_*), Dynamic
 * resolution (O2nConfig dynamic, off or on) and Lowest resolution. Each
 * note is a few words for the app's help line. An inactive row's choice
 * does nothing now, and its note says why.
 */
/* Whether gi has these rows: it has scene_size sites. */
bool o2n_graphics_rows(const O2nGameInfo *gi);
/* Render resolution: the choices are o2n_render_sizes ("<w>x<h>"); the
   choice is the size the render setting snaps to. */
uint32_t o2n_render_choice(const O2nGameInfo *gi, const O2nConfig *cfg);
void o2n_render_set(const O2nGameInfo *gi, O2nConfig *cfg, uint32_t choice);
void o2n_size_text(const O2nGameInfo *gi, uint32_t index, char *out, size_t outsz);
void o2n_render_note(const O2nGameInfo *gi, const O2nConfig *cfg, char *out, size_t outsz);
/* Upscaling: choice 0 is None, then the upscale group's members in
   game.ini order, each named by the part of its label after ": " or else
   the value after ':'. Inactive with an upscaler while nothing is drawn
   below the picture (the full render size, no dynamic resolution). */
uint32_t o2n_upscale_choices(const O2nGameInfo *gi);
uint32_t o2n_upscale_choice(const O2nGameInfo *gi, const O2nConfig *cfg);
void o2n_upscale_set(const O2nGameInfo *gi, O2nConfig *cfg, uint32_t choice);
void o2n_upscale_value(const O2nGameInfo *gi, uint32_t choice, char *out, size_t outsz);
void o2n_upscale_note(const O2nGameInfo *gi, const O2nConfig *cfg, char *out, size_t outsz);
bool o2n_upscale_inactive(const O2nGameInfo *gi, const O2nConfig *cfg);
/* Dynamic resolution: inactive when on without an fps limit or without a
   floor below the render resolution. */
void o2n_dynamic_note(const O2nGameInfo *gi, const O2nConfig *cfg, char *out, size_t outsz);
bool o2n_dynamic_inactive(const O2nGameInfo *gi, const O2nConfig *cfg);
/* Lowest resolution: the render sizes below the largest, so choice c is
   render size c + 1 (o2n_size_text). Inactive unless dynamic resolution
   is in effect (off included). */
uint32_t o2n_floor_choices(const O2nGameInfo *gi);
uint32_t o2n_floor_choice(const O2nGameInfo *gi, const O2nConfig *cfg);
void o2n_floor_set(const O2nGameInfo *gi, O2nConfig *cfg, uint32_t choice);
void o2n_floor_note(const O2nGameInfo *gi, const O2nConfig *cfg, char *out, size_t outsz);
bool o2n_floor_inactive(const O2nGameInfo *gi, const O2nConfig *cfg);
/* Whether gi has the Dynamic resolution and Lowest resolution rows: the
   Graphics rows, a size below the largest, and a way to change the scene
   size while the game runs (o2n_scene_dynamic). */
bool o2n_dynamic_rows(const O2nGameInfo *gi);
/* Texture size (O2nConfig texture_size), for every game: choice 0 is Full,
   then o2n_texture_sizes ("2048", ...). A limit draws textures with mip
   levels at most that many pixels on a side. */
uint32_t o2n_texture_choices(void);
uint32_t o2n_texture_choice(const O2nConfig *cfg);
void o2n_texture_set(O2nConfig *cfg, uint32_t choice);
void o2n_texture_value(uint32_t choice, char *out, size_t outsz);
void o2n_texture_note(const O2nConfig *cfg, char *out, size_t outsz);

/*
 * The last run in a few words, from what the runtime wrote about it
 * (last-summary.txt, o2n_summary_write).
 *
 * words: what the System page shows after the game's name: how long it ran
 * and its frame rate when the summary has them ("41 min, 28.6 fps"), or how
 * it ended ("crashed", "did not start"); "" for a run that was only closed,
 * which looks the same as one that hung.
 * reason: more about an end that was not the player's ("Data abort at
 * main+0x1776e48 (code 0x101, 0x13f3997e48)"), or "".
 */
void o2n_run_words(const char *summary, char *words, size_t wordssz, char *reason,
                   size_t reasonsz);
/* The summary is of a run that got going and then stopped by itself: a
   crash, no memory left, or the same error again and again. */
bool o2n_run_failed(const char *summary);
/* The network pack on the card (O2N_FG_PACK_PATH) as far as its header
   tells: head holds the file's first len bytes (len 0: no file), size is
   its full size, and abi the pack version this build accepts (32 bytes;
   NULL when the build does not know it: then any version passes). The
   boot checks the whole pack (limitlessNX). */
#define O2N_FG_PACK_HEAD 128u
typedef enum {
    O2N_FG_PACK_MISSING,
    O2N_FG_PACK_BAD,   /* not a pack, not the size its header says, or over O2N_FG_PACK_MAX */
    O2N_FG_PACK_OTHER, /* another pack format or converter version */
    O2N_FG_PACK_OK,
} O2nFgPack;
O2nFgPack o2n_fg_pack_state(const uint8_t *head, size_t len, uint64_t size, const uint8_t *abi);

/* Frame generation (O2nConfig frame_generation, O2nFrameGen): a row for a
   game whose game.ini offers it (o2n_framegen_row), with the choices Off,
   Quality and Performance in that order. Inactive without a game.ini or
   without a usable network pack (pack, o2n_fg_pack_state): the boot then
   keeps it off. On, it brings gpu_present_wait = game for its run where
   game.ini does not name it. */
bool o2n_framegen_row(const O2nGameInfo *gi);
void o2n_framegen_note(const O2nGameInfo *gi, const O2nConfig *cfg, O2nFgPack pack, char *out,
                       size_t outsz);
bool o2n_framegen_inactive(const O2nGameInfo *gi, const O2nConfig *cfg, O2nFgPack pack);
/* Frame generation target (O2nConfig frame_generation_target), a row
   wherever the Frame generation row is (o2n_framegen_row): choice 0 is
   60 fps, 1 is 45 fps, 2 is 30 fps, 3 is Auto (O2N_FG_TARGET_AUTO). Inactive (warning
   colour) while frame generation is off or cannot run
   (o2n_framegen_inactive), as Lowest resolution is while dynamic resolution
   is off. */
uint32_t o2n_fg_target_choice(const O2nConfig *cfg);
void o2n_fg_target_set(O2nConfig *cfg, uint32_t choice);
void o2n_fg_target_note(const O2nGameInfo *gi, const O2nConfig *cfg, O2nFgPack pack, char *out,
                        size_t outsz);
bool o2n_fg_target_inactive(const O2nGameInfo *gi, const O2nConfig *cfg, O2nFgPack pack);

/* Drops choices for options the game no longer declares, with a chosen
   group member those for the rest of its group (o2n_option_choice_gone),
   and for the upscale group (the upscaling setting decides it). Only call
   it with a game.ini that loaded, so a missing file loses nothing. */
void o2n_config_prune_options(O2nConfig *cfg, const O2nGameInfo *gi);

/* fps_limit choices: 0 = off, then O2N_FPS_LIMIT_MIN .. O2N_FPS_LIMIT_MAX.
   A game with a present gate (gi->has_present_gate) shows 60 / k frames a
   second, k from 1 to its present_gate_kmax: its choices are off and those
   rates from O2N_FPS_LIMIT_MIN up (k up to 2: off, 30, 60), and a limit
   between them is the rate it gives (40: 30). The same for a game with
   frame steps and no gate (gi->has_frame_steps, k up to its
   frame_steps_kmax), and for one with a scene_size interval line (60 and 30),
   unless it also has a limit line: that game takes every limit. gi may be
   NULL. */
uint32_t o2n_fps_choice_count(const O2nGameInfo *gi);
uint32_t o2n_fps_choice_value(const O2nGameInfo *gi, uint32_t index);
uint32_t o2n_fps_choice_index(const O2nGameInfo *gi, uint32_t fps_limit);

/* retry_stop choices: 0 = off, then fixed counts. A value between steps
   maps to the next step up. */
uint32_t o2n_retry_choice_count(void);
uint32_t o2n_retry_choice_value(uint32_t index);
uint32_t o2n_retry_choice_index(uint32_t retry_stop);

/*
 * The Language row: the languages a Switch 2 game knows, in the order of
 * nn::settings::Language (switchbrew, Settings services: Language and
 * LanguageCode; pl and th are Switch 2 only). A choice shows as
 * "<name> (<code>)", the enum's name with spaces, such as "American English
 * (en-US)". The first choice is the console's language ("Console: <name>
 * (<code>)"): O2nConfig language empty, the console's answer passes.
 */
typedef struct {
    const char *code; /* LanguageCode */
    const char *name; /* Language, with spaces */
} O2nLanguage;
#define O2N_LANGUAGE_COUNT 20u
extern const O2nLanguage o2n_languages[O2N_LANGUAGE_COUNT];
/* The choices: the console's, then o2n_languages, then cfg's language when
   it is none of them (a code written by hand). */
uint32_t o2n_language_choices(const O2nConfig *cfg);
/* 0 (the console's) with cfg's language empty, else its choice. */
uint32_t o2n_language_choice(const O2nConfig *cfg);
/* console: the console's language code, for choice 0; empty or unknown
   shows as it is. */
void o2n_language_value(const O2nConfig *cfg, const char *console, uint32_t choice, char *out,
                        size_t outsz);
/* Choice 0 keeps the language empty (language = console in the file), the
   others their code. */
void o2n_language_set(O2nConfig *cfg, uint32_t choice);
