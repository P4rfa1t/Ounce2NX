#pragma once

/*
 * NVN command buffers, recorded by the runtime (src/runtime/nvn.c).
 *
 * The game records on its own threads. Each NVN command becomes a record in
 * the game's command memory: {u32 op, u32 size}, then the payload, padded to
 * 8 bytes. The GPU never reads these records. At submit, the graphics
 * service thread replays them into deko3d.
 *
 * As in NVN, command memory holds only commands. What strings a recording
 * together lives in the game's control memory, as 8-byte entries:
 *   0                          end of the list
 *   1 << 62 | len/8 << 44 | addr/8    a piece of records (addr, len bytes)
 *   2 << 62 | addr/8           the list goes on at addr (control memory ran out)
 * The command handle is the address of the first entry.
 *
 * Counts follow NVN, because games position their memory rings with them:
 * GetCommandMemoryUsed counts the record bytes since the last
 * AddCommandMemory; GetControlMemoryUsed counts the entries written into the
 * last AddControlMemory block. Records and entries in spill blocks (below)
 * count in neither: they are not in the game's memory.
 *
 * Spill blocks (nvn_command_ask = spill): a command buffer that the game
 * finalizes and sets up again for each round of recordings goes on in
 * blocks of the runtime's own memory when its command or control memory
 * runs out, instead of calling the game's memory callback (which may take a
 * game-wide lock for each block and again to free it). Finalize gives the
 * blocks back: a game that finalizes its command buffers this way no longer
 * uses their recordings then (it frees or reuses their memory at that point
 * too). An object's first round, and a round begun with Initialize without
 * a Finalize before it, use the game's callback.
 *
 * The record lives in place, inside the game's NVNcommandBuffer. It is
 * portable and runs on game threads (no libc).
 */

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define O2N_NVN_CMD_MAGIC 0x434E5632u /* "2VNC" */
#define O2N_NVN_CMD_DONE 0x464E5632u  /* "2VNF": finalized */

/* NVNcommandBufferMemoryEvent */
#define O2N_NVN_OUT_OF_COMMAND_MEMORY 0
#define O2N_NVN_OUT_OF_CONTROL_MEMORY 1

#define O2N_NVN_CTL_PIECE 1ull
#define O2N_NVN_CTL_LINK 2ull
#define O2N_NVN_PIECE_MAX (((1ull << 18) - 1) * 8)
#define O2N_NVN_REC_MAX 0x10000u /* largest record, header included */

/* The payload of a record written with o2n_nvn_cmd_put_bind. */
#define O2N_NVN_BIND_PAYLOAD 24u

typedef void (*O2nNvnMemCb)(void *cmdbuf, int event, size_t min_size, void *data);

typedef struct {
    uint32_t magic;      /* 0x00 O2N_NVN_CMD_MAGIC; O2N_NVN_CMD_DONE after Finalize */
    uint16_t recording : 1;
    uint16_t spill_ok : 1;   /* Finalize preceded this round */
    uint16_t spill_cmd : 1;  /* current command memory is a spill block */
    uint16_t spill_ctl : 1;  /* current control memory is a spill block */
    uint16_t cb_off : 2;     /* bit (1 << event): game disabled this callback */
    uint16_t spill_used : 9;
    uint16_t has_deferred : 1;
    uint16_t cb_depth;      /* 0x06 inside the game's memory callback */
    uint8_t *cur;        /* 0x08 write position in the current command memory */
    uint64_t game10;     /* 0x10 left to the game: SDK code inlined into games writes here
                            (seen on NVN1 titles); the runtime never uses it */
    uint8_t *end;        /* 0x18 */
    uint8_t *piece;      /* 0x20 first record of the open piece (NULL: none) */
    O2nNvnMemCb cb;      /* 0x28 */
    void *cb_data;       /* 0x30 */
    void *dev;           /* 0x38 */
    uint64_t cmd_used;   /* 0x40 */
    uint32_t cmd_size;   /* 0x48 */
    uint32_t ctl_size;   /* 0x4C */
    uint8_t *ctl;        /* 0x50 write position in the current control memory */
    uint8_t *ctl_end;    /* 0x58 */
    uint64_t ctl_used;   /* 0x60 */
    void *spill;         /* 0x68 the spill blocks taken, newest first (O2nNvnSpill) */
    uint64_t *handle;    /* 0x70 the recording's first entry (NULL: none yet) */
    uint64_t pending;    /* 0x78 a closed piece not yet written into control memory */
    int64_t copy_row;    /* 0x80 SetCopyRowStride: command buffer state */
    int64_t copy_image;  /* 0x88 SetCopyImageStride */
    uint32_t drops;      /* 0x90 records dropped for lack of memory */
    uint16_t cb_skipped; /* 0x94 skipped callbacks, saturates at UINT16_MAX */
    uint16_t binds;      /* 0x96 last two bind keys, newest in the low byte */
    /* 0x98 record bytes of this round's earlier command memory blocks (a
       round: from Initialize to the next) */
    uint32_t round;
    /* 0x9C what the round before wrote, kept by Initialize when the object
       was set up before, until the first command memory ask of this round
       (g_o2n_nvn_cmd_remember) */
    uint32_t last_round;
} O2nNvnCmd;

/* Memory callbacks not called, in all command buffers, because the game had
   turned them off (nvnCommandBufferSet{Command,Control}MemoryCallbackEnabled). */
extern uint32_t g_o2n_nvn_cb_skipped;

static_assert(offsetof(O2nNvnCmd, game10) == 0x10, "game-owned bytes");
static_assert(offsetof(O2nNvnCmd, cb_depth) == 0x06 && offsetof(O2nNvnCmd, spill) == 0x68 &&
              offsetof(O2nNvnCmd, cb_skipped) == 0x94 && offsetof(O2nNvnCmd, round) == 0x98,
              "layout");

/* A spill block: this header, then O2N_NVN_SPILL_DATA bytes of records or
   control entries. owner: the command buffer that took it (the list's
   pointer lives in the game's memory, so it is checked before use). */
typedef struct O2nNvnSpill {
    struct O2nNvnSpill *next;
    O2nNvnCmd *owner;
} O2nNvnSpill;
#define O2N_NVN_SPILL_BLOCK 1024u /* bytes of a block, its header included */
#define O2N_NVN_SPILL_DATA (O2N_NVN_SPILL_BLOCK - (uint32_t)sizeof(O2nNvnSpill))
#define O2N_NVN_SPILL_MAX 256u /* blocks one command buffer holds at a time */
/* The game's NVNcommandBuffer: 0xA0 bytes in the NVN headers. */
_Static_assert(sizeof(O2nNvnCmd) <= 0xA0, "NVNcommandBuffer");

/* For the frame pacing report, all command buffers together: the game's
   memory callbacks the recorder made, by event (O2N_NVN_OUT_OF_COMMAND_MEMORY,
   O2N_NVN_OUT_OF_CONTROL_MEMORY), the clock ticks spent in them (all threads
   added up; the longest one in ticks_max until the reader takes it), the
   recordings ended and the record bytes written. One atomic add per
   callback and per recording, none per record. A game may take a game-wide
   lock in its command memory callback, so time spent there holds up every
   thread that records. bytes counts a block's records
   when the game gives the next block (AddCommandMemory), so it runs one
   block behind. */
typedef struct {
    uint64_t calls[2];
    uint64_t ticks, ticks_max;
    uint64_t recordings, bytes;
    /* With g_o2n_nvn_cmd_remember: first asks of a round raised to what the
       round before wrote, and the bytes asked in them. */
    uint64_t raised, raised_bytes;
    /* With g_o2n_nvn_cmd_spill: spill blocks taken, the record bytes
       written into them (counted when the recorder leaves a block), and
       asks for a block that got none (the game's callback ran instead). */
    uint64_t spills, spill_bytes, spill_fails;
    /* Handles the game passed to CallCommands or CopyCommands that could
       not be called or copied, and of them those of 0 (a recording the game
       had not ended yet, or never began). */
    uint64_t call_fails, call_zero;
} O2nNvnCbStats;
extern O2nNvnCbStats g_o2n_nvn_cb_stats;

/* game.ini nvn_command_ask = remember (set at boot). A game that sets up the
   same command buffer again for each round of recordings (Initialize on the
   object it used before, after Finalize or not) and gives command memory in
   blocks that grow from small sizes takes its GPU memory allocator's lock
   for each block and again to free it. With
   this set, the first command memory ask of a round asks for what the round
   before wrote (at most O2N_NVN_REMEMBER_MAX), so one block holds it. Off:
   asks are the Switch 2 driver's. */
extern bool g_o2n_nvn_cmd_remember;
#define O2N_NVN_REMEMBER_MAX (1u << 20)
/* game.ini nvn_command_min (set at boot): the least command memory the
   recorder asks a game's memory callback for, in bytes; the device answers
   the same for COMMAND_BUFFER_MIN_COMMAND_SIZE (o2n_nvn_set_command_min).
   O2N_NVN_CMD_MIN_DEFAULT, the Switch 2 driver's, until set. */
extern uint32_t g_o2n_nvn_cmd_min;
#define O2N_NVN_CMD_MIN_DEFAULT 512u
/* game.ini nvn_command_ask = spill (set at boot): spill blocks (above).
   The game's callback still runs in a round that may take none, for a
   record larger than a block, past O2N_NVN_SPILL_MAX blocks and when no
   block can be had. */
extern bool g_o2n_nvn_cmd_spill;
/* nvn_command_ask = alternate: the runtime flips g_o2n_nvn_cmd_spill with
   every frame pacing summary; blocks taken stay until Finalize. */
extern bool g_o2n_nvn_cmd_spill_alt;
/* game.ini gpu_replay_keep = off: o2n_nvn_cmd_put_bind goes over no record.
   alternate flips it with every frame pacing summary, while other threads
   record. */
extern bool g_o2n_nvn_cmd_apart;
/* The runtime's memory for spill blocks: alloc gives O2N_NVN_SPILL_BLOCK
   bytes aligned to 16, or NULL; free gives one back; owns (may be unset)
   tells whether p is memory alloc hands out. Any thread, game threads
   included. alloc unset: no spill blocks. */
extern void *(*g_o2n_nvn_spill_alloc)(void);
extern void (*g_o2n_nvn_spill_free)(void *p);
extern bool (*g_o2n_nvn_spill_owns)(const void *p);
/* The clock for ticks (the runtime sets it); none: callbacks are not timed. */
extern uint64_t (*g_o2n_nvn_cb_clock)(void);

void o2n_nvn_cmd_init(O2nNvnCmd *c, void *dev);
/* nvnCommandBufferFinalize: gives the spill blocks back; the object then
   reads O2N_NVN_CMD_DONE (a later Initialize knows it was set up before). */
void o2n_nvn_cmd_fini(O2nNvnCmd *c);
void o2n_nvn_cmd_set_callback(O2nNvnCmd *c, O2nNvnMemCb cb);
void o2n_nvn_cmd_set_callback_data(O2nNvnCmd *c, void *data);
/* The game turns the callback for event (O2N_NVN_OUT_OF_*_MEMORY) on or off.
   Off, the recorder never calls it for that event: as in NVN, the game keeps
   the memory topped up itself, and a record that does not fit is dropped. */
void o2n_nvn_cmd_set_callback_enabled(O2nNvnCmd *c, int event, bool on);
/* mem is the CPU address of the command memory (pool storage + offset). */
void o2n_nvn_cmd_add_command(O2nNvnCmd *c, void *mem, size_t size);
void o2n_nvn_cmd_add_control(O2nNvnCmd *c, void *mem, size_t size);
void o2n_nvn_cmd_begin(O2nNvnCmd *c);
/* The handle, or 0 when there was no control memory for the end entry. */
uint64_t o2n_nvn_cmd_end(O2nNvnCmd *c);

/* Optional deferred flag in a leading control link. An untagged list
   must be checked normally. No extra piece pointers are stored. */
#define O2N_NVN_DEFER_LINK_TAG 0x2a300u
uint64_t o2n_nvn_cmd_tag_deferred(O2nNvnCmd *c, uint64_t handle);
bool o2n_nvn_cmd_has_deferred(uint64_t handle);
/* Room for a record of op with payload bytes; returns the payload (8-byte
   aligned) or NULL (not recording, or no memory: counted in drops). */
void *o2n_nvn_cmd_put(O2nNvnCmd *c, uint32_t op, uint32_t payload);
/* Room for a bind record of O2N_NVN_BIND_PAYLOAD bytes that only sets what
   the commands after it read at one slot. key (not 0) names op and slot: two
   records with one key set the same thing. When the last record has that
   key, or the one before a last one that is such a bind too, that record's
   payload is returned in place of a new record's (not with
   g_o2n_nvn_cmd_apart): no command can have read what it set. The caller
   writes the whole payload. A game that sets up each object's constants and
   draws only the objects in view binds the same two slots many times
   between two draws. */
void *o2n_nvn_cmd_put_bind(O2nNvnCmd *c, uint32_t op, uint8_t key);
/* nvnCommandBufferCallCommands: the recording at handle runs here. Its
   pieces join this recording's control list (its command memory must stay
   as it is until the list is submitted, as in NVN). Returns false when the
   list at handle is bad or control memory ran out (drops counts it). */
bool o2n_nvn_cmd_call(O2nNvnCmd *c, uint64_t handle);
/* nvnCommandBufferCopyCommands: the recording's records are copied into
   this recording's command memory (its own memory may be reused after).
   A run of head_op records starts a new piece, as o2n_nvn_cmd_split. */
bool o2n_nvn_cmd_copy(O2nNvnCmd *c, uint64_t handle, uint32_t head_op);
/* The next record starts a new piece. */
void o2n_nvn_cmd_split(O2nNvnCmd *c);
/* Bytes left in the current command and control memory. */
size_t o2n_nvn_cmd_command_free(const O2nNvnCmd *c);
size_t o2n_nvn_cmd_control_free(const O2nNvnCmd *c);

typedef void (*O2nNvnRecFn)(void *ctx, uint32_t op, const void *payload, uint32_t size);

typedef struct {
    uint32_t records;
    uint32_t pieces;
    uint32_t links;
    int bad;            /* 0, or why the walk stopped: 1 bad entry, 2 bad record, 3 too long */
    uint64_t bad_at;    /* address of the bad entry or record */
} O2nNvnWalk;

/* How far ahead of each record the walk prefetches the command memory. */
#define O2N_NVN_WALK_AHEAD 256u

/* Calls fn for each record of the list at handle, in order. */
void o2n_nvn_cmd_walk(uint64_t handle, O2nNvnRecFn fn, void *ctx, O2nNvnWalk *out);
/* The pieces of the list at handle (its links followed; 0 for handle 0),
   -1 when an entry is neither a piece, a link nor the end, or -2 after max
   entries (too long). */
int32_t o2n_nvn_cmd_pieces(uint64_t handle, uint32_t max);
/* Writes the first n pieces of the list at handle to out, then an end entry
   (n + 1 entries): a list without links whose walk gives the same records.
   NVN lets a game reuse control memory once its submit returns; the records
   stay in command memory. */
void o2n_nvn_cmd_flatten(uint64_t handle, uint64_t *out, int32_t n);

#define O2N_NVN_CTL_ADDR_MASK ((1ull << 44) - 1)
#define O2N_NVN_CTL_LEN_MASK ((1ull << 18) - 1)
/* Entries in one list before the walk gives up (a cycle in bad memory). */
#define O2N_NVN_WALK_MAX_ENTRIES (1u << 22)

/* o2n_nvn_cmd_walk inlined into its caller: with fn a static function the
   compiler inlines too, a record costs no call (the service thread's replay,
   nvn_dk.c replay_list). */
static inline __attribute__((always_inline)) void
o2n_nvn_cmd_walk_inline(uint64_t handle, O2nNvnRecFn fn, void *ctx, O2nNvnWalk *out)
{
    O2nNvnWalk w = {0};
    const uint64_t *e = (const uint64_t *)(uintptr_t)handle;
    uint32_t steps = 0;
    while (e && ((uintptr_t)e & 7) == 0) {
        if (++steps > O2N_NVN_WALK_MAX_ENTRIES) {
            w.bad = 3;
            w.bad_at = (uint64_t)(uintptr_t)e;
            break;
        }
        uint64_t v = *e;
        if (v == 0) {
            break;
        }
        uint64_t kind = v >> 62;
        const uint8_t *addr = (const uint8_t *)(uintptr_t)((v & O2N_NVN_CTL_ADDR_MASK) << 3);
        if (!addr) {
            w.bad = 1;
            w.bad_at = (uint64_t)(uintptr_t)e;
            break;
        }
        if (kind == O2N_NVN_CTL_LINK) {
            w.links++;
            e = (const uint64_t *)addr;
            continue;
        }
        if (kind != O2N_NVN_CTL_PIECE) {
            w.bad = 1;
            w.bad_at = (uint64_t)(uintptr_t)e;
            break;
        }
        uint64_t len = ((v >> 44) & O2N_NVN_CTL_LEN_MASK) << 3;
        w.pieces++;
        const uint8_t *p = addr, *end = addr + len;
        while (p < end) {
            const uint32_t *h = (const uint32_t *)p;
            /* The records ahead, while this one is replayed. A prefetch
               never faults, past the piece's end included. */
            __builtin_prefetch(p + O2N_NVN_WALK_AHEAD);
            uint32_t size = h[1];
            if (size < 8 || (size & 7) || size > (uint64_t)(end - p) || size > O2N_NVN_REC_MAX) {
                w.bad = 2;
                w.bad_at = (uint64_t)(uintptr_t)p;
                break;
            }
            w.records++;
            if (fn) {
                fn(ctx, h[0], h + 2, size - 8);
            }
            p += size;
        }
        if (w.bad) {
            break;
        }
        e++;
    }
    if (out) {
        *out = w;
    }
}

/* o2n_nvn_cmd_walk_inline through a window: the records are copied into win
   (winsize bytes, a multiple of 8) and passed from there. Pieces that fit
   are copied several at once, one behind the other: the loads of the next
   ones then run beside the first one's, where a list of many small pieces
   copied one at a time waits for memory at each. A longer piece is copied a
   stretch at a time. A record never straddles the window (the next copy
   starts at it); one larger than the window is passed where it is. win
   NULL: every record is passed where it is, as o2n_nvn_cmd_walk_inline does.
   stretch (may be NULL) is called before the records of each stretch or
   piece with the game's address of the first one: they lie there one after
   the other.
   run (may be NULL) is offered the records from each one passed to fn on,
   that one first: it handles as many as it likes, adds their number to
   *records and returns where the next one starts (p: none); that one goes to
   fn. Each must end by end, the end of the piece. The pieces from next up to
   last lie behind it in the window, one after the other: at end run may go on
   with the first of them, which begins there, up to that one's end. It then
   does itself what stretch does, and returns the piece after the last one it
   began (next: none).
   Meant for command memory the CPU does not cache (nvn_dk.c replay_walk).
   The walk stops at the same bad entries and records as
   o2n_nvn_cmd_walk_inline, with the same bad_at (the game's address). */
typedef struct {
    const uint8_t *src; /* the game's address */
    const uint8_t *end; /* its end in the window */
} O2nNvnPiece;
typedef struct {
    const uint8_t *p;
    const O2nNvnPiece *next;
} O2nNvnAt;
typedef O2nNvnAt (*O2nNvnRunFn)(void *ctx, const uint8_t *p, const uint8_t *end,
                                const O2nNvnPiece *next, const O2nNvnPiece *last,
                                uint32_t *records);
typedef void (*O2nNvnStretchFn)(void *ctx, const uint8_t *at);

/* The most pieces copied at once, and the most bytes: enough for the CPU to
   have as many loads under way as it can, little of its cache. */
#define O2N_NVN_WALK_PIECES 32u
#define O2N_NVN_WALK_TOGETHER 4096u

/* Copies n bytes, a multiple of 8, of a piece. Most are a few records long:
   for those a call would cost more than the copy. */
static inline __attribute__((always_inline)) void o2n_nvn_cmd_take(uint8_t *to,
                                                                   const uint8_t *from, size_t n)
{
    typedef uint64_t Pair __attribute__((vector_size(16), aligned(8), may_alias));
    if (n > 128) {
        __builtin_memcpy(to, from, n);
        return;
    }
    const uint8_t *const end = from + (n & ~(size_t)31);
    while (from != end) {
        const Pair a = ((const Pair *)(const void *)from)[0];
        const Pair b = ((const Pair *)(const void *)from)[1];
        ((Pair *)(void *)to)[0] = a;
        ((Pair *)(void *)to)[1] = b;
        from += 32;
        to += 32;
    }
    if (n & 16) {
        *(Pair *)(void *)to = *(const Pair *)(const void *)from;
        from += 16;
        to += 16;
    }
    if (n & 8) {
        __builtin_memcpy(to, from, 8);
    }
}

static inline __attribute__((always_inline)) void
o2n_nvn_cmd_walk_runs_inline(uint64_t handle, O2nNvnRecFn fn, O2nNvnRunFn run,
                             O2nNvnStretchFn stretch, void *ctx, uint8_t *win, size_t winsize,
                             intptr_t *delta, O2nNvnWalk *out)
{
    intptr_t ignored;
    if (!delta) {
        delta = &ignored;
    }
    if (winsize < 8 || (winsize & 7)) {
        win = NULL;
    }
    O2nNvnWalk w = {0};
    const uint64_t *e = (const uint64_t *)(uintptr_t)handle;
    uint32_t steps = 0;
    /* At most the largest record's size at a time, so that a record that ends
       inside is not too large either. */
    const size_t most = win && winsize < O2N_NVN_REC_MAX ? winsize : O2N_NVN_REC_MAX;
    const size_t together =
        !win ? 0 : most < O2N_NVN_WALK_TOGETHER ? most : O2N_NVN_WALK_TOGETHER;
    /* The pieces in the window: the next one to walk, and their end. */
    O2nNvnPiece got[O2N_NVN_WALK_PIECES];
    const O2nNvnPiece *next = got, *last = got;
    /* The next record, and the end of the piece or stretch it is in. */
    const uint8_t *p = win, *wend = win;
    /* A piece that does not share the window: what is left of it from src on,
       and where that lies now. src == end: none. */
    const uint8_t *src = NULL, *end = NULL, *base = NULL;
    for (;;) {
        if (p >= wend) {
            if (next != last) {
                w.pieces++;
                if (stretch && next->end != wend) {
                    stretch(ctx, next->src);
                }
                wend = next++->end; /* it begins at p */
                continue;
            }
            if (src != end) {
                src += p - base;
                const size_t n = (size_t)(end - src) < most ? (size_t)(end - src) : most;
                if (n) {
                    base = src;
                    if (win) {
                        __builtin_memcpy(win, src, n);
                        base = win;
                    }
                    p = base;
                    wend = base + n;
                    if (stretch) {
                        stretch(ctx, src);
                    }
                    continue;
                }
            }
            /* The next entries, as many as are pieces that fit; the first
               that is not waits until those before it are walked. */
            if (!e || ((uintptr_t)e & 7) != 0) {
                break;
            }
            uint32_t have = 0;
            size_t used = 0;
            while (win && have < O2N_NVN_WALK_PIECES && steps < O2N_NVN_WALK_MAX_ENTRIES) {
                const uint64_t v = *e;
                const size_t len = (size_t)((v >> 44) & O2N_NVN_CTL_LEN_MASK) << 3;
                if (v >> 62 != O2N_NVN_CTL_PIECE || len > together - used) {
                    break;
                }
                const uint8_t *addr =
                    (const uint8_t *)(uintptr_t)((v & O2N_NVN_CTL_ADDR_MASK) << 3);
                if (!addr) {
                    break;
                }
                o2n_nvn_cmd_take(win + used, addr, len);
                used += len;
                got[have].src = addr;
                got[have++].end = win + used;
                steps++;
                e++;
            }
            next = got;
            last = got + have;
            p = wend = win;
            if (have) {
                continue;
            }
            if (++steps > O2N_NVN_WALK_MAX_ENTRIES) {
                w.bad = 3;
                w.bad_at = (uint64_t)(uintptr_t)e;
                break;
            }
            const uint64_t v = *e;
            const uint8_t *addr = (const uint8_t *)(uintptr_t)((v & O2N_NVN_CTL_ADDR_MASK) << 3);
            if (v == 0) {
                break;
            }
            if (!addr) {
                w.bad = 1;
                w.bad_at = (uint64_t)(uintptr_t)e;
                break;
            }
            if (v >> 62 == O2N_NVN_CTL_LINK) {
                w.links++;
                e = (const uint64_t *)addr;
                continue;
            }
            if (v >> 62 != O2N_NVN_CTL_PIECE) {
                w.bad = 1;
                w.bad_at = (uint64_t)(uintptr_t)e;
                break;
            }
            e++;
            w.pieces++;
            src = base = p = wend = addr;
            end = addr + ((size_t)((v >> 44) & O2N_NVN_CTL_LEN_MASK) << 3);
            continue;
        }
        if (run) {
            const O2nNvnAt a = run(ctx, p, wend, next, last, &w.records);
            p = a.p;
            if (a.next != next) {
                w.pieces += (uint32_t)(a.next - next);
                next = a.next;
                wend = next[-1].end;
            }
            if (p >= wend) {
                continue;
            }
        }
        /* The piece and its records are multiples of 8: a header always
           fits. */
        __builtin_prefetch(p + O2N_NVN_WALK_AHEAD); /* see o2n_nvn_cmd_walk_inline */
        const uint32_t *h = (const uint32_t *)(const void *)p;
        const uint32_t size = h[1];
        const void *pl = h + 2;
        /* A record that ends inside the window also ends inside the piece, so
           only a record past the window's end needs the game's address for
           the piece's end. One test for a size of 0, one that is no multiple
           of 8 (its low bits come out on top) and one past the window. */
        if (__builtin_expect((uint32_t)((size >> 3 | size << 29) - 1u) >=
                                 (uint32_t)((size_t)(wend - p) >> 3),
                             0)) {
            const uint8_t *at; /* the game's address */
            size_t rest;       /* of the piece */
            if (src != end) {
                at = src + (p - base);
                rest = (size_t)(end - at);
            } else { /* all of the piece is in the window */
                at = next[-1].src + (p - (next - got > 1 ? next[-2].end : win));
                rest = (size_t)(wend - p);
            }
            if (size < 8 || (size & 7) || size > rest || size > O2N_NVN_REC_MAX) {
                w.bad = 2;
                w.bad_at = (uint64_t)(uintptr_t)at;
                break;
            }
            if (p != base) {
                wend = p; /* it goes on past the window: copy from it */
                continue;
            }
            pl = at + 8; /* larger than the window: where it is */
        }
        w.records++;
        if (fn) {
            /* A deferred record can outlive this copy. Keep the offset to
               its original payload even when a run crossed pieces. */
            const uint8_t *original = p;
            if (src != end) {
                original = src + (p - base);
            } else {
                original = next[-1].src + (p - (next - got > 1 ? next[-2].end : win));
            }
            *delta = (intptr_t)((uintptr_t)(original + 8) - (uintptr_t)pl);
            fn(ctx, h[0], pl, size - 8); /* one call: fn is inlined once */
        }
        p += size;
    }
    *delta = 0;
    if (out) {
        *out = w;
    }
}

static inline __attribute__((always_inline)) void
o2n_nvn_cmd_walk_win_inline(uint64_t handle, O2nNvnRecFn fn, void *ctx, uint8_t *win,
                            size_t winsize, intptr_t *delta, O2nNvnWalk *out)
{
    o2n_nvn_cmd_walk_runs_inline(handle, fn, NULL, NULL, ctx, win, winsize, delta, out);
}
