/*
 * Frame generation's view of the display (nvn_fg.c): which refreshes
 * showed the picture before again, and why.
 *
 * The display shows a new picture only at a refresh, and only one that was
 * sent (dkQueuePresentImage) and whose GPU work is done by then; a picture
 * stays up at least its swap interval (hold: 1 at 60 frames a second, 2 at
 * 30). The runtime sees refresh times where a swapchain image comes free
 * (the display took the next picture there): o2n_fgd_edge puts the refresh
 * grid there, one refresh apart (O2N_FGD_PERIOD_NS). For each picture, in
 * the order they were sent, o2n_fgd_picture models the refresh it went up
 * at: the first one on the grid at or after both its sent and done times
 * and the earliest refresh the picture before allows. Refreshes between
 * the two beyond the hold showed the picture before again (a repeat), and
 * the late picture says why: sent after the refresh it was due at (the
 * game's frame or the runtime's stage came late), or sent in time and not
 * done on the GPU.
 *
 * All times are nanoseconds on the CPU clock. The grid is where the
 * runtime saw images come free, a little after the refresh itself, so a
 * picture done within that little of a refresh counts as in time.
 *
 * Portable: it builds on the PC as is. Service thread only.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* One refresh at 60 Hz. */
#define O2N_FGD_PERIOD_NS 16666667ull

/* A present's first pictures by their margin: the time from their work
   done to the refresh they were due at (late: they went up after it),
   below 2, 4 and 8 ms, below a refresh (16.7 ms), and a refresh or more.
   The due refresh is on the grid, a little after the refresh itself, so
   margins read a little long. */
enum {
    O2N_FGD_M_LATE,
    O2N_FGD_M_2,
    O2N_FGD_M_4,
    O2N_FGD_M_8,
    O2N_FGD_M_17,
    O2N_FGD_M_MORE,
    O2N_FGD_MARGINS
};

/* What a picture is, for the repeats it comes late for. */
enum {
    O2N_FGD_FIRST, /* a present's first picture: its first made frame, or the game's own alone */
    O2N_FGD_MADE,  /* a later made frame */
    O2N_FGD_OWN,   /* the game's own frame after made ones */
    O2N_FGD_KINDS
};

/* Why a late picture came late (by_cause). */
enum {
    O2N_FGD_C_SENT, /* sent after its due refresh */
    O2N_FGD_C_GPU,  /* sent in time and not done on the GPU */
    O2N_FGD_CAUSES
};

/* A present's first picture sent in time and not done on the GPU, by
   what came last of the GPU's end of the game's frame it needs, the time
   frame generation started on that frame (its list passed the wait for
   it; both from o2n_fgd_input) and the picture's own send. When that
   came less than O2N_FGD_INPUT_NS before its due refresh, or after: */
enum {
    O2N_FGD_I_NONE,  /* no input times, or a start before the frame's end */
    O2N_FGD_I_AFTER, /* the game's frame done after the due refresh */
    O2N_FGD_I_TIGHT, /* ... less than O2N_FGD_INPUT_NS before it */
    O2N_FGD_I_START, /* the frame in time; frame generation started on it late */
    O2N_FGD_I_SENT,  /* started in time; the picture's list sent late (the
                        service thread) */
    O2N_FGD_I_WORK,  /* all O2N_FGD_INPUT_NS or more before it: the work was slow */
    O2N_FGD_I_FAR,   /* all O2N_FGD_FAR_NS or more before it: more than the work's own
                        time, so other GPU work came first */
    O2N_FGD_INPUTS
};

/* About a push and a generate on the GPU (4.1 ms in Performance at the
   default GPU clock). */
#define O2N_FGD_INPUT_NS 4000000ull
/* More than a push, a generate and a UI mask's compare take on the GPU
   (about 6.5 ms in Performance at the default GPU clock). */
#define O2N_FGD_FAR_NS 8000000ull

typedef struct {
    uint64_t grid;  /* a refresh time; 0: none seen yet */
    uint64_t flip;  /* the refresh the last picture went up at; 0: none since a break */
    uint32_t hold;  /* its swap interval */
    /* The next picture's input times (o2n_fgd_input); 0: not known. */
    uint64_t in_game, in_start;
    /* The last picture's time from sent and done to the refresh it was due
       at (below 0: after it), when it had one. */
    int64_t margin;
    bool margin_known;
    /* Counts (o2n_fgd_take clears them). */
    uint64_t edges;     /* refresh times seen */
    uint64_t pictures;  /* pictures modelled */
    uint64_t blind;     /* pictures sent before any refresh time was seen */
    uint64_t repeats;   /* refreshes that showed the picture before again */
    uint64_t sent_late; /* of those, the next picture was sent late */
    uint64_t gpu_late;  /* of those, it was sent in time and not done on the GPU */
    uint64_t by_kind[O2N_FGD_KINDS]; /* repeats by the late picture's kind */
    uint64_t by_cause[O2N_FGD_KINDS][O2N_FGD_CAUSES]; /* the same, by why it came late */
    uint64_t first_margin[O2N_FGD_MARGINS]; /* first pictures with a due refresh, by margin */
    /* Repeats of first pictures sent in time and not done, by their input
       at the due refresh (O2N_FGD_I_*). */
    uint64_t first_input[O2N_FGD_INPUTS];
} O2nFgDisplay;

/* A refresh time: an image came free at t (within a millisecond). */
void o2n_fgd_edge(O2nFgDisplay *d, uint64_t t);

/* The next picture starts again: the generator restarted, or a picture
   went to the screen another way. The refresh grid stays. */
void o2n_fgd_break(O2nFgDisplay *d);

/* The next picture's input, for a first picture: the GPU's end of the
   game's frame it needs and the time frame generation started on that
   frame (0: not known). o2n_fgd_picture uses them and clears them. */
void o2n_fgd_input(O2nFgDisplay *d, uint64_t game, uint64_t start);

/* A picture, in the order they were sent: sent at sent, its GPU work done
   at done, up at least hold refreshes (0 counts as 1). */
void o2n_fgd_picture(O2nFgDisplay *d, uint64_t sent, uint64_t done, uint32_t hold,
                     uint32_t kind);

/* The counts since the last take, then cleared; the grid and the chain stay. */
void o2n_fgd_take(O2nFgDisplay *d, O2nFgDisplay *out);
