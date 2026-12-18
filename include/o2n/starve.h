#ifndef O2N_STARVE_H
#define O2N_STARVE_H

#include <stdbool.h>
#include <stdint.h>

/* Starvation on a console core that two game cores share, while frames
   come: the decisions of the starvation relief (src/runtime/stall.c), apart
   so that host tests reach them. The relief reads the game threads' CPU
   times and pauses threads; this says when and which.

   The console runs the threads a game pins to its cores 3 and up on the
   ones below (gate.c folds them), and Horizon never time-slices threads of
   one priority. A thread that spins there keeps the core from a thread of
   the other game core for as long as it spins, and the frames need not stop
   meanwhile: a loading screen goes on while the thread that loads waits for
   the starved one. So the relief looks at the game's threads regularly
   (o2n_starve_look). A thread that kept a shared core for
   O2N_STARVE_HOLD_LOOKS looks in a row, three quarters of the time or more,
   is paused once as a test (o2n_starve_decide); if a thread of another game
   core that may run there, and that ran almost nothing in the last look,
   runs much of that pause, it was ready and starved (o2n_starve_tested).
   The relief then pauses the threads that keep those cores again and again
   (o2n_starve_pause, o2n_starve_paused) until they keep them no longer or
   the starved threads leave the pauses unused. A core that only one game
   core uses is left alone: the game shares it there as on the console. */

#define O2N_STARVE_MAX 128u
/* Looks in a row a thread keeps a shared core before a test pause. */
#define O2N_STARVE_HOLD_LOOKS 20u
/* Looks before the next test after one no starved thread used; doubles
   after each such test, up to O2N_STARVE_BACKOFF_MAX. */
#define O2N_STARVE_BACKOFF_LOOKS 20u
#define O2N_STARVE_BACKOFF_MAX (16u * O2N_STARVE_BACKOFF_LOOKS)
/* Pauses in a row the starved threads leave unused before the relief ends. */
#define O2N_STARVE_IDLE_PAUSES 3u
/* Pauses the starved threads use before the pause doubles. */
#define O2N_STARVE_GROW_AFTER 3u

/* o2n_starve_look and o2n_starve_paused */
enum {
    O2N_STARVE_NONE,
    O2N_STARVE_DECIDE, /* fill in mask and game, then call o2n_starve_decide */
    O2N_STARVE_TEST,   /* pause hog[0..nhog) once; read cand's CPU times around it */
    O2N_STARVE_FREED,  /* the relief ended: its threads keep their cores no longer */
    O2N_STARVE_UNUSED, /* the relief ended: the starved threads left its pauses unused */
};

typedef struct {
    uint64_t key;  /* the same thread from look to look (the caller's handle) */
    uint64_t cpu;  /* its CPU time so far, in ticks; UINT64_MAX: not known */
    uint64_t mask; /* the console cores it may run on (o2n_starve_decide) */
    int32_t game;  /* the game core it asked for; -1: more than one (o2n_starve_decide) */
} O2nStarveThread;

typedef struct {
    /* The threads of the last look, in its order. */
    uint64_t key[O2N_STARVE_MAX], cpu[O2N_STARVE_MAX];
    uint32_t held[O2N_STARVE_MAX]; /* looks in a row it kept its core */
    bool low[O2N_STARVE_MAX];      /* ran almost nothing in the last look */
    uint32_t n;
    uint32_t wait, backoff; /* looks before the next test may come; the next wait */
    bool on;                /* the relief pauses hog[] */
    uint32_t run, idle;     /* pauses the starved threads used; left unused in a row */
    /* A test or the relief: the threads it pauses, the shared cores they
       kept, the ones that may be starved there (a test) and the ones that
       ran in the test pause (the relief). */
    uint64_t hog[O2N_STARVE_MAX], cand[O2N_STARVE_MAX], victim[O2N_STARVE_MAX];
    uint32_t nhog, ncand, nvictim;
    uint64_t cores;
} O2nStarve;

void o2n_starve_init(O2nStarve *s);
/* A look at the game's threads t[0..n), `span` ticks after the last one (0:
   the first, which only notes the CPU times); `paused` of them the relief
   kept the threads paused. Returns O2N_STARVE_NONE, O2N_STARVE_DECIDE or
   O2N_STARVE_FREED. */
uint32_t o2n_starve_look(O2nStarve *s, const O2nStarveThread *t, uint32_t n, uint64_t span,
                         uint64_t paused);
/* After O2N_STARVE_DECIDE, with the same t[] and its mask and game filled
   in: O2N_STARVE_TEST, or O2N_STARVE_NONE. */
uint32_t o2n_starve_decide(O2nStarve *s, const O2nStarveThread *t, uint32_t n);
/* After the test pause of `pause` ticks: gain[i] is the CPU time cand[i] got
   in it (UINT64_MAX: not known). True: starved threads ran (victim[]), and
   the relief is on. */
bool o2n_starve_tested(O2nStarve *s, const uint64_t *gain, uint64_t pause);
/* The relief's next pause: base, doubling every O2N_STARVE_GROW_AFTER pauses
   the starved threads used, up to max. */
uint64_t o2n_starve_pause(const O2nStarve *s, uint64_t base, uint64_t max);
/* After a relief pause of `pause` ticks in which the starved threads got
   `used` ticks: O2N_STARVE_NONE, or O2N_STARVE_UNUSED when the relief ends. */
uint32_t o2n_starve_paused(O2nStarve *s, uint64_t used, uint64_t pause);

#endif
