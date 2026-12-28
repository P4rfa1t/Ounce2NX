#pragma once

/*
 * The bookkeeping of nn::movie's Decoder protocol (movie::Decoder wraps
 * Android's MediaCodec), shared by the runtime's decoder (src/runtime/
 * movie.c). No locks, no clock, no codec: the caller
 * holds its decoder lock, passes the time and acts on what each call
 * returns.
 *
 * Inputs: the client acquires a free input index, fills the buffer and
 * sends it; packets wait in arrival order. The decoder thread takes the
 * head packet whenever an output slot is free, decodes it and completes it:
 * the input index is free again and, with a picture (or the end-of-stream
 * flag), the slot joins the ready queue. The client acquires a ready
 * output, reads it and releases it.
 *
 * The rules come from nxnative's decoder (dm/host/hle_movie.c), where each
 * was found in a game:
 *  - no input index after an end-of-stream packet until Flush or Stop;
 *  - an input the client held across a flush is withheld for
 *    O2N_MV_STALE_NS, unless the client sends it;
 *  - one output notification in flight: the next is raised when the
 *    client acquires the previous output;
 *  - in native-texture mode the slot is returned to the decoder by
 *    GetOutputBuffer (o2n_mv_rendered), unless the client releases what it
 *    rendered itself.
 */

#include <stdbool.h>
#include <stdint.h>

#define O2N_MV_NIN 4
#define O2N_MV_NOUT 16

/* nn::movie result codes */
#define O2N_MV_NO_IMPL 0x1000
#define O2N_MV_BAD_ARG 0x100b
#define O2N_MV_NO_OUTPUT 0x100e
#define O2N_MV_NO_INPUT 0x1011

#define O2N_MV_FLAG_EOS 4u /* MediaCodec BUFFER_FLAG_END_OF_STREAM */
#define O2N_MV_STALE_NS 250000000ull

/* Client events, in DecoderEvents order. */
enum { O2N_MV_EV_INPUT, O2N_MV_EV_OUTPUT, O2N_MV_EV_FORMAT, O2N_MV_EV_ERROR };

typedef struct {
    int32_t in, off, size;
    uint32_t flags;
    int64_t pts;
} O2nMvPacket;

typedef struct {
    uint8_t used; /* decoding into it, ready, or held by the client */
    uint8_t pic;  /* holds a picture (an end-of-stream output may not) */
    uint8_t cli;  /* acquired by the client and not released */
    uint8_t rnd;  /* written into the client's texture (texture mode) */
    uint32_t flags;
    int64_t pts;
} O2nMvOut;

typedef struct {
    uint32_t in_cap; /* bytes per input buffer */
    int32_t nout;
    uint32_t decode_mask; /* indices available for decoding, independent of SDK indices */
    bool started, in_eos, tex_rel, out_signaled;
    int32_t infree[O2N_MV_NIN], ninfree;
    bool inown[O2N_MV_NIN];       /* acquired by the client, not sent yet */
    uint64_t instale[O2N_MV_NIN]; /* held across a flush: when, else 0 */
    O2nMvOut out[O2N_MV_NOUT];
    int32_t outq[O2N_MV_NOUT], noutq;
    O2nMvPacket pend[O2N_MV_NIN];
    int32_t npend;
    int32_t held, held_max; /* outputs the client holds now, at most */
} O2nMvCore;

void o2n_mv_init(O2nMvCore *c, uint32_t in_cap, int nout);

/* Start: the caller raises "input available" a little later (the SDK does
   it from its codec thread). */
void o2n_mv_start(O2nMvCore *c);

/* 0 with an index, or O2N_MV_NO_INPUT. *wake: when only withheld inputs
   are free, the time to raise "input available" again, else 0. */
uint32_t o2n_mv_acquire_input(O2nMvCore *c, uint64_t now, int32_t *idx, int32_t *left,
                              uint64_t *wake);

/* What o2n_mv_send did, besides its result. */
#define O2N_MV_SENT_QUEUED 1u /* a packet waits: wake the decoder thread */
#define O2N_MV_SENT_FIRST 2u  /* the stream's first packet: raise "format changed" */

uint32_t o2n_mv_send(O2nMvCore *c, int32_t i, int32_t off, int32_t size, int64_t pts,
                     uint32_t flags, uint32_t *what);

/* Decoder thread: the head packet and a free slot (marked used), when both
   exist. An end-of-stream packet without real data comes back with size 0. */
bool o2n_mv_take(O2nMvCore *c, O2nMvPacket *pk, int32_t *slot);

/* Restrict future takes to backed slots only when at least two exist.
   Keep growth possible with one buffer; ready and acquired slots retain
   their indices and backing. Move the reservation to a free backed slot. */
bool o2n_mv_reuse_output(O2nMvCore *c, const uint32_t *cap, uint32_t need,
                         int32_t *slot);

/* Decoder thread: a taken packet is done; got: the slot holds a picture.
   Returns the events to raise now, as 1 << O2N_MV_EV_*. */
uint32_t o2n_mv_done(O2nMvCore *c, const O2nMvPacket *pk, int32_t slot, bool got);

/* 0 with a ready output, or O2N_MV_NO_OUTPUT. *next: raise "output
   available" again (more are ready). */
uint32_t o2n_mv_acquire_output(O2nMvCore *c, int32_t *idx, int64_t *pts, uint32_t *flags,
                               int32_t *left, bool *next);

/* Texture mode, in GetOutputBuffer(i): earlier rendered slots go back to
   the decoder; returns how many. */
int o2n_mv_rendered(O2nMvCore *c, int32_t i);

/* ReleaseOutputBufferIndex: true when the client held i. */
bool o2n_mv_release(O2nMvCore *c, int32_t i);

/* Flush / Stop / Reset: every input free again (held ones withheld), the
   queues empty, the slots free. close: the codec is closed too, so no slot
   keeps its picture. No packet may be in the decoder's hands. */
void o2n_mv_reset(O2nMvCore *c, uint64_t now, bool close);

/* True while packets wait (the decoder thread has work if a slot frees). */
bool o2n_mv_pending(const O2nMvCore *c);

/* --- deferred events ---------------------------------------------------------- */

#define O2N_MV_DEFER_MAX 64

typedef struct {
    struct {
        uint32_t dec;
        int32_t ev;
        uint64_t due;
    } q[O2N_MV_DEFER_MAX];
    int32_t n;
} O2nMvDefer;

/* Queue event ev of decoder dec (a caller's key, not 0) for time due. An
   input notification is a level: one pending is enough. Output
   notifications are one per picture and always queue. false when full. */
bool o2n_mv_defer_add(O2nMvDefer *d, uint32_t dec, int32_t ev, uint64_t due);
void o2n_mv_defer_drop(O2nMvDefer *d, uint32_t dec);
/* Takes the first entry due by now: true with *dec / *ev. Else *next is the
   earliest due time, or 0 when the queue is empty. */
bool o2n_mv_defer_next(O2nMvDefer *d, uint64_t now, uint32_t *dec, int32_t *ev,
                       uint64_t *next);
