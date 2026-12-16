#include <switch.h>
#include <string.h>

#include "output.h"

/* Only the libnx service thread touches the session and submitted buffers. */
static AudioOutBuffer g_buffers[O2N_OUTPUT_BUFFERS];
static int16_t g_pcm[O2N_OUTPUT_BUFFERS][2 * O2N_OUTPUT_FRAMES] __attribute__((aligned(4096)));
static O2nOutputQueue g_queue;

static Result reap(void)
{
    while (g_queue.queued) {
        AudioOutBuffer *tag = NULL;
        u32 count = 0;
        Result rc = audoutGetReleasedAudioOutBuffer(&tag, &count);
        if (rc || !count) {
            return rc;
        }
        int i = 0;
        while (i < O2N_OUTPUT_BUFFERS && &g_buffers[i] != tag) {
            i++;
        }
        if (i == O2N_OUTPUT_BUFFERS || !g_queue.frames[i]) {
            return 0xa99;
        }
        o2n_output_release(&g_queue, i);
    }
    return 0;
}

uint32_t o2n_output_service(void *ctx)
{
    O2nOutputRequest *r = ctx;
    Result rc;
    switch (r->op) {
    case O2N_OUT_OPEN:
        rc = audoutInitialize();
        if (rc) {
            return rc;
        }
        /* IAudioOut::RegisterBufferEvent returns another readable handle.
           The guest SDK owns this copy. libnx keeps its own event. */
        rc = serviceDispatch(audoutGetServiceSession_AudioOut(), 4,
                             .out_handle_attrs = {SfOutHandleAttr_HipcCopy},
                             .out_handles = &r->event);
        if (rc) {
            audoutExit();
            return rc;
        }
        g_queue = (O2nOutputQueue){.capacity = r->capacity};
        break;
    case O2N_OUT_START:
        return audoutStartAudioOut();
    case O2N_OUT_STOP:
        return audoutStopAudioOut();
    case O2N_OUT_CLOSE:
        audoutExit();
        return 0;
    case O2N_OUT_PURGE: {
        bool flushed;
        rc = audoutFlushAudioOutBuffers(&flushed);
        if (rc) {
            return rc;
        }
        break;
    }
    case O2N_OUT_QUERY:
    case O2N_OUT_WRITE:
        break;
    }
    rc = reap();
    if (rc) {
        return rc;
    }
    if (r->op == O2N_OUT_WRITE) {
        int i = o2n_output_slot(&g_queue);
        if (i < 0 || !r->count || r->count > O2N_OUTPUT_FRAMES ||
            r->count > o2n_output_free(&g_queue)) {
            return 0xa99;
        }
        size_t bytes = r->count * 4;
        memcpy(g_pcm[i], r->samples, bytes);
        armDCacheFlush(g_pcm[i], bytes);
        g_buffers[i] = (AudioOutBuffer){.buffer = g_pcm[i], .buffer_size = sizeof(g_pcm[i]),
                                        .data_size = bytes};
        rc = audoutAppendAudioOutBuffer(&g_buffers[i]);
        if (rc) {
            return rc;
        }
        g_queue.frames[i] = r->count;
        g_queue.queued += r->count;
    }
    r->free_frames = o2n_output_free(&g_queue);
    return 0;
}
