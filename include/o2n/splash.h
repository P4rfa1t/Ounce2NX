#pragma once

/*
 * The packed title's start screen (src/game/start_screen.c shows it): a
 * black screen with a line in the middle that says how to open the
 * settings app, a smaller line below it, and a small "Ounce2NX" in the
 * bottom-right corner whose letters jump one after another, in a wave,
 * while the screen is up. After O2N_SPLASH_SECONDS, or a moment after + or
 * - was pressed, it has faded to black.
 *
 * This is the portable part: the layout, the timing, and one frame for a
 * time t drawn into a 1280x720 RGBA8888 buffer. The text is rasterised
 * once, at o2n_splash_init: anti-aliased from a TrueType font (the
 * console's Standard system font, on the PC any .ttf) or, without one,
 * from the 16x16 console font. A frame only blends what init made; it
 * allocates nothing.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/textdraw.h"

#define O2N_SPLASH_W 1280
#define O2N_SPLASH_H 720
#define O2N_SPLASH_SECONDS 5.0
#define O2N_SPLASH_LETTERS 8 /* "Ounce2NX" */

/* The words on the screen. In the first line, \x01 and \x02 are the round
   marks of the + and - buttons. */
#define O2N_SPLASH_HINT "Press \x01 or \x02 to open the settings"
#define O2N_SPLASH_NO_SETTINGS "The settings app is not available"
#define O2N_SPLASH_STARTS "%s starts in a moment"
#define O2N_SPLASH_STARTS_ANY "The game starts in a moment"
#define O2N_SPLASH_LOGO "Ounce2NX"

typedef struct {
    int x, y, w, h; /* where it lies on the screen, at rest */
    uint8_t *a;     /* w * h coverage, 0 to 255 */
} O2nSplashMask;

typedef struct {
    O2nSplashMask hint, line2, letter[O2N_SPLASH_LETTERS];
    O2nSplashMask mark[2]; /* the + and - marks, inside hint */
    float jump;            /* how far a letter jumps, in pixels */
    bool settings;         /* + and - open the settings */
    bool ttf;              /* drawn from a TrueType font */
    double leave;          /* when + or - was pressed (-1: not) */
} O2nSplash;

typedef struct {
    const void *ttf; /* a TrueType font, or NULL */
    size_t ttf_size;
    const O2nFont *bitmap; /* used when there is no TrueType font or it fails */
    const char *game;      /* the game's name, UTF-8; NULL or "" if unknown */
    bool settings;         /* the settings app can be opened */
    /* Other words for the two lines (NULL: the ones above): the module dump
       title's first line. line1 has no button marks. */
    const char *line1, *line2;
} O2nSplashSetup;

/* Lays out and rasterises the screen. Returns 0, or -1 with err set (no
   font at all, out of memory); s is then empty. */
int o2n_splash_init(O2nSplash *s, const O2nSplashSetup *in, char *err, size_t errsz);
void o2n_splash_free(O2nSplash *s);

/* Draws the frame at t seconds since the screen came up into px (1280x720
   RGBA8888, stride in pixels). */
void o2n_splash_draw(const O2nSplash *s, double t, uint32_t *px, uint32_t stride);

/* + or - was pressed at t: the screen fades out from there. */
void o2n_splash_leave(O2nSplash *s, double t);
/* Whether the screen has faded out at t. */
bool o2n_splash_over(const O2nSplash *s, double t);

/* How high letter i (0 to 7) of "Ounce2NX" is at t, from 0 (at rest) to 1
   (the top of its jump). */
float o2n_splash_lift(double t, int i);
/* How visible the whole screen is at t, from 0 to 1. */
float o2n_splash_opacity(const O2nSplash *s, double t);

/* The second line for a game's name: "<name> starts in a moment", or
   O2N_SPLASH_STARTS_ANY without a name or for a name too long. */
void o2n_splash_line2(char *out, size_t outsz, const char *game);
