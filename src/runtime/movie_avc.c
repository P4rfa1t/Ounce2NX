/* FFmpeg runs on the movie and video decoder workers. Never call it on an SDK thread. */
#include "movie_avc.h"
#include "o2n/yuv.h"

#include <libavcodec/avcodec.h>
#include <libavutil/intreadwrite.h>
#include <string.h>

#ifdef __SWITCH__
#include "o2n/video_mem.h"
#include <malloc.h>

/* Only libavutil's mem.o calls these. Preserve its alignment on realloc.
   No large allocation can spill from the video reservation onto newlib. */
typedef struct {
    void *base;
    size_t size;
} AvcBlock;

void *o2n_avc_align(size_t align, size_t n)
{
    if (align < 64) {
        align = 64;
    }
    if (align > 4096 || n > O2N_VIDEO_SIDE_SIZE - align) {
        return NULL;
    }
    void *base = n >= 65536 ? o2n_video_mem_alloc(n + align) : memalign(align, n + align);
    if (!base) {
        return NULL;
    }
    AvcBlock *end = (AvcBlock *)((uint8_t *)base + align);
    end[-1] = (AvcBlock){base, n};
    return end;
}

void o2n_avc_free(void *p)
{
    if (p) {
        AvcBlock b = ((AvcBlock *)p)[-1];
        if (b.size >= 65536) {
            o2n_video_mem_free(b.base);
        } else {
            free(b.base);
        }
    }
}

void *o2n_avc_realloc(void *p, size_t n)
{
    void *q = o2n_avc_align(64, n);
    if (q && p) {
        size_t old = ((AvcBlock *)p)[-1].size;
        memcpy(q, p, old < n ? old : n);
        o2n_avc_free(p);
    }
    return q;
}
#endif

struct O2nAvc {
    AVCodecContext *ctx;
    AVFrame *frame;
    AVPacket *pkt;
    unsigned length_bytes;
};

static bool annex(const uint8_t *p, size_t n)
{
    return n >= 3 && (AV_RB24(p) == 1 || (n >= 4 && AV_RB32(p) == 1));
}

/* Convert one AVCDecoderConfigurationRecord to padded Annex B extradata.
   The optional High profile extension follows the PPS list. */
static bool config(O2nAvc *a, const uint8_t *p, size_t n)
{
    if (!p || n < 3 || n > (1u << 20)) {
        return false;
    }
    uint8_t *out = av_mallocz(n + 512 + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!out) {
        return false;
    }
    a->ctx->extradata = out;
    if (annex(p, n)) {
        memcpy(out, p, n);
        a->ctx->extradata_size = (int)n;
        return true;
    }
    if (n < 7 || p[0] != 1) {
        return false;
    }
    a->length_bytes = (p[4] & 3) + 1;
    size_t pos = 5, used = 0;
    for (int group = 0; group < 2; group++) {
        if (pos >= n) {
            return false;
        }
        unsigned count = p[pos++] & (group ? 255 : 31);
        for (unsigned i = 0; i < count; i++) {
            if (n - pos < 2) {
                return false;
            }
            unsigned size = AV_RB16(p + pos);
            pos += 2;
            if (!size || size > n - pos || used + 4 + size > n + 512) {
                return false;
            }
            AV_WB32(out + used, 1);
            memcpy(out + used + 4, p + pos, size);
            used += 4 + size;
            pos += size;
        }
    }
    a->ctx->extradata_size = (int)used;
    return used != 0;
}

void o2n_avc_close(O2nAvc **avc)
{
    O2nAvc *a = *avc;
    if (a) {
        avcodec_free_context(&a->ctx);
        av_frame_free(&a->frame);
        av_packet_free(&a->pkt);
        av_freep(avc);
    }
}

static O2nAvc *open_decoder(const uint8_t *data, size_t len, int delay)
{
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    O2nAvc *a = av_mallocz(sizeof(*a));
    if (!a || !codec || !(a->ctx = avcodec_alloc_context3(codec)) ||
        !(a->frame = av_frame_alloc()) || !(a->pkt = av_packet_alloc()) ||
        (len && !config(a, data, len))) {
        o2n_avc_close(&a);
        return NULL;
    }
    a->ctx->max_pixels = 4096 * 2304;
    a->ctx->thread_count = 1;
    a->ctx->has_b_frames = delay;
    a->ctx->pkt_timebase = (AVRational){1, 1000000};
    if (avcodec_open2(a->ctx, codec, NULL) < 0) {
        o2n_avc_close(&a);
    }
    return a;
}

O2nAvc *o2n_avc_open(const uint8_t *data, size_t len)
{
    return open_decoder(data, len, 0);
}

O2nAvc *o2n_avc_open_vdec(const uint8_t *data, size_t len)
{
    /* The packet API supplies no demuxer delay hint. Without space for
       the initial B-frame pair the decoder can discard the first late
       picture before learning the reorder depth. EOS drains this delay. */
    return open_decoder(data, len, 2);
}

void o2n_avc_flush(O2nAvc *a)
{
    if (a) {
        av_frame_unref(a->frame);
        avcodec_flush_buffers(a->ctx);
    }
}

/* Validate all length fields before allocating. A four-byte length of
   0x000001xx can also look like a three-byte start code. */
static size_t unpack(const uint8_t *p, size_t n, unsigned bytes, uint8_t *dst)
{
    size_t used = 0;
    while (n >= bytes) {
        uint32_t size = 0;
        for (unsigned j = 0; j < bytes; j++) {
            size = size * 256 + *p++;
        }
        n -= bytes;
        if (!size || size > n || (*p & 0x80) || !(*p & 31)) {
            return 0;
        }
        if (dst) {
            AV_WB32(dst + used, 1);
            memcpy(dst + used + 4, p, size);
        }
        used += 4 + size;
        p += size;
        n -= size;
    }
    return n ? 0 : used;
}

int o2n_avc_send(O2nAvc *a, const uint8_t *p, size_t n, int64_t pts)
{
    if (!n) {
        return avcodec_send_packet(a->ctx, NULL);
    }
    if (!p || n > O2N_AVC_PACKET_MAX) {
        return AVERROR_INVALIDDATA;
    }
    unsigned bytes = a->length_bytes ? a->length_bytes : 4;
    size_t size = unpack(p, n, bytes, NULL);
    if (!size && !annex(p, n)) {
        return AVERROR_INVALIDDATA;
    }
    int ret = av_new_packet(a->pkt, (int)(size ? size : n));
    if (ret < 0) {
        return ret;
    }
    if (size) {
        unpack(p, n, bytes, a->pkt->data);
    } else {
        memcpy(a->pkt->data, p, n);
    }
    a->pkt->pts = pts;
    ret = avcodec_send_packet(a->ctx, a->pkt);
    av_packet_unref(a->pkt);
    return ret;
}

int o2n_avc_receive(O2nAvc *a, O2nAvcPicture *pic)
{
    AVFrame *f = a->frame;
    int ret = avcodec_receive_frame(a->ctx, f);
    if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
        return 0;
    }
    if (ret < 0) {
        return ret;
    }
    if ((f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) ||
        f->width <= 0 || f->height <= 0 ||
        ((f->width | f->height) & 1) || f->width > 4096 || f->height > 2304) {
        return AVERROR_INVALIDDATA;
    }
    *pic = (O2nAvcPicture){f->width, f->height, f->colorspace == AVCOL_SPC_BT709 ||
        (f->colorspace == AVCOL_SPC_UNSPECIFIED && f->height >= 720),
        f->color_range == AVCOL_RANGE_JPEG, f->pts};
    return 1;
}

bool o2n_avc_copy_scaled(O2nAvc *a, uint8_t *dst, int w, int h)
{
    if (!a || !a->frame) {
        return false;
    }
    AVFrame *f = a->frame;
    bool ok = o2n_i420_to_nv12_scaled(f->data[0], f->linesize[0], f->data[1], f->linesize[1],
                                      f->data[2], f->linesize[2], f->width, f->height, dst, w, h);
    av_frame_unref(f);
    return ok;
}

void o2n_avc_copy(O2nAvc *a, uint8_t *dst)
{
    AVFrame *f = a->frame;
    o2n_i420_to_nv12(f->data[0], f->linesize[0], f->data[1], f->linesize[1],
                     f->data[2], f->linesize[2], f->width, f->height, dst, f->width, f->height);
    av_frame_unref(f);
}
