/*
 * Frame generation's UI masks (frame_generation_ui, o2n/config.h): which
 * dispatches and draws finish the picture, so that it is copied before the
 * game draws its UI over it (nvn_dk.c ui_after_dispatch and ui_after_draw,
 * nvn_fg.c o2n_fg_ui_clean).
 *
 * Portable: it builds on the PC as is.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Whether a draw with scissor x, y, w, h can reach every pixel of its
   target of tw x th. One that cannot leaves the picture unfinished: a game
   that renders smaller than its window can draw the scene into a corner of
   it and stretch that over the whole window later. */
static inline bool o2n_fg_ui_whole(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t tw,
                                   uint32_t th)
{
    return !x && !y && w >= tw && h >= th;
}

/* What just wrote a picture. */
typedef enum O2nFgUiBy {
    /* A dispatch of a frame_generation_ui_shader: its image 0. */
    O2N_FG_UI_DISPATCH,
    /* A draw with a frame_generation_ui_shader: its colour target. */
    O2N_FG_UI_FINISH,
    /* A draw with a frame_generation_ui_draw: its colour target. */
    O2N_FG_UI_LAYER,
} O2nFgUiBy;

/* A picture: its size, its DkImageFormat (0: none that can be copied) and
   whether it is a window texture. */
typedef struct O2nFgUiPicture {
    uint32_t w, h, format;
    bool window;
} O2nFgUiPicture;

/* The copies so far. */
typedef struct O2nFgUiCopies {
    uint32_t frame_w, frame_h; /* the generator's frames */
    uint32_t w, h, format;     /* the copies (format 0: not made yet) */
    bool fresh;                /* this frame has one */
    bool same;                 /* that one is of the picture asked about */
    bool over;                 /* another draw went onto its picture since */
} O2nFgUiCopies;

/* Whether picture p, just written by a dispatch or by a draw over all of it
   (o2n_fg_ui_whole), is copied as this frame's picture before the UI.

   A dispatch always is: the line in game.ini says that its image 0 is the
   finished scene.

   A finishing draw is when its target has the size of the generator's
   frames, whatever was copied before. A game that upscales draws with the
   same pixel shader into a smaller target before the upscale, and leaves
   the upscale out at its full size, where the draw then writes the picture
   itself. The size alone tells the two apart, so both hold in one run whose
   scene size changes. A target of that size whose format is not the copies'
   is let through: o2n_fg_ui_clean says so in the log.

   A layer's draw is only into the copies' size and format (a UI part drawn
   on a small target is left alone). Without copies yet it makes them from a
   window texture only: another target could give them a format the picture
   does not have. In a frame with a copy already, only of the same picture
   with nothing else drawn onto it since: a full-screen layer over the scene
   joins the scene, while a copy after any other draw could hold UI. */
static inline bool o2n_fg_ui_copied(O2nFgUiBy by, const O2nFgUiPicture *p, const O2nFgUiCopies *c)
{
    switch (by) {
    case O2N_FG_UI_DISPATCH:
        return true;
    case O2N_FG_UI_FINISH:
        return p->w == c->frame_w && p->h == c->frame_h;
    case O2N_FG_UI_LAYER:
        break;
    }
    if (!p->format) {
        return false;
    }
    if (c->format ? p->format != c->format || p->w != c->w || p->h != c->h
                  : !p->window || p->w != c->frame_w || p->h != c->frame_h) {
        return false;
    }
    return !c->fresh || (c->same && !c->over);
}
