#include <switch.h>
#include <errno.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "movie_priv.h"
#include "movie_avc.h"
#include "o2n/movie_speed.h"
#include <libavcodec/avcodec.h>
#include "vpx_glue.h"
#include "o2n/arena.h"
#include "o2n/log.h"
#include "o2n/mem_wait.h"
#include "o2n/reclaim.h"
#include "o2n/video_mem.h"
#include "o2n/yuv.h"

#include "vpx/vp8dx.h"
#include "vpx/vpx_decoder.h"
#include "vpx_util/vpx_thread.h"

/*
 * The movie decoder's worker (see movie_priv.h): a libnx thread that takes
 * queued packets, decodes VP8/VP9 with libvpx and AVC with libavcodec
 * into the decoder's NV12 slots, and carries out resets.
 *
 * libvpx's own threads (row-based multithreading and the loop filter) come
 * from vpx_get_worker_interface, defined here instead of libvpx's
 * vpx_thread.c: libnx threads spread over the application's three cores.
 * Its large allocations (reference frames through the frame buffer
 * callbacks, and every vpx_malloc of 256 KiB or more) prefer independently
 * mapped video memory.
 */

/* Room to spare for libvpx (nxnative gives its decoder thread 1 MiB). From
   the newlib heap. */
#define WORKER_STACK (1u << 20)
#define VPX_STACK (512u << 10)
#define WORKER_PRIO 0x2C /* the game's default thread priority */
#define WORKER_CORES 0x7
#define BIG_VPX_ALLOC (256u << 10)
#define REPORT_PACKETS 300
#define AVC_OUTPUT_WAIT 2
#define VIDEO_PRESSURE_BYTES (32ull << 20)
#define VIDEO_POLL_NS 10000000ll
#define AVC_GROW_RETRY_NS 100000000ull
#define AVC_GROW_LIMIT_NS 5000000000ull

static Thread g_worker;
static bool g_h264_scale_1080p;
static vpx_codec_ctx_t g_vpx[MV_MAX_DEC];
static bool g_vpx_on[MV_MAX_DEC];
static O2nAvc *g_avc[MV_MAX_DEC];

typedef struct {
    O2nMvPacket pk;
    O2nAvcPicture pic;
    int32_t slot;
    uint32_t epoch;
    uint64_t wait_since, next_grow;
    bool retry, pending;
} O2nAvcOutput;

static O2nAvcOutput g_output[MV_MAX_DEC];
static bool g_avc_first_packet[MV_MAX_DEC];
static uint64_t g_video_urgent_seen;

static bool video_free_bytes(uint64_t *left)
{
    uint64_t used = 0, total = 0;
    if (svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0) ||
        svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0) ||
        !total || used > total) {
        return false;
    }
    *left = total - used;
    return true;
}

static bool video_pressure(void)
{
    uint64_t left;
    return (__atomic_load_n(&g_o2n_commit.oom_want, __ATOMIC_ACQUIRE) & O2N_WAIT_PRESSURE) ||
           (video_free_bytes(&left) && left < VIDEO_PRESSURE_BYTES);
}

static void warm_maintenance(void)
{
    uint64_t urgent = o2n_reclaim_urgent_passes();
    if (o2n_video_mem_warm_pending()) {
        o2n_video_mem_warm_sweep(o2n_movie_now(),
                                 urgent != g_video_urgent_seen || video_pressure());
    }
    g_video_urgent_seen = urgent;
}

static void avc_reclaim(void)
{
    uint64_t left;
    if (video_free_bytes(&left) && left < VIDEO_PRESSURE_BYTES) {
        o2n_video_mem_warm_sweep(0, true);
        if (video_free_bytes(&left) && left < VIDEO_PRESSURE_BYTES) {
            bool busy;
            o2n_reclaim_emergency(VIDEO_PRESSURE_BYTES - left,
                                  armGetSystemTick() + armNsToTicks(23000000), &busy);
        }
    }
}

/* --- shared worker allocation ------------------------------------------------ */

/* vpx_mem.c is built with malloc / free renamed to these. */
void *o2n_vpx_malloc(size_t n);

void *o2n_vpx_alloc_buffer(size_t n)
{
    void *p = o2n_video_mem_alloc(n);
    return p ? p : malloc(n);
}

void *o2n_vpx_malloc(size_t n)
{
    return n >= BIG_VPX_ALLOC ? o2n_vpx_alloc_buffer(n) : malloc(n);
}

void o2n_vpx_free(void *p)
{
    if (p && !o2n_video_mem_free(p)) {
        free(p);
    }
}

/* newlib declares sysconf, devkitA64's libc does not define it; libvpx's VP8
   decoder asks it for the processor count. An application has three cores. */
long sysconf(int name)
{
    if (name == _SC_NPROCESSORS_ONLN || name == _SC_NPROCESSORS_CONF) {
        return 3;
    }
    errno = EINVAL;
    return -1;
}

/* --- frame buffers (vpx_glue.h) ------------------------------------------------------ */

static O2nVpxFbSet g_fb[MV_MAX_DEC];

int o2n_vpx_get_fb(void *priv, size_t min, vpx_codec_frame_buffer_t *fb)
{
    O2nVpxFbSet *set = priv;
    O2nVpxFb *pool = set->fb;
    o2n_spin_lock(&set->lk);
    O2nVpxFb *e = NULL;
    for (int i = 0; i < O2N_VPX_FB_MAX && !e; i++) {
        if (pool[i].p && !pool[i].used && pool[i].size >= min) {
            e = &pool[i];
        }
    }
    if (!e) {
        /* An empty entry, else a free one too small (made again). */
        for (int i = 0; i < O2N_VPX_FB_MAX && !e; i++) {
            if (!pool[i].p && !pool[i].used) {
                e = &pool[i];
            }
        }
        uint8_t *old = NULL;
        for (int i = 0; i < O2N_VPX_FB_MAX && !e; i++) {
            if (!pool[i].used) {
                e = &pool[i];
                set->bytes -= e->size;
                old = e->p;
                e->p = NULL;
                e->size = 0;
            }
        }
        if (e) {
            /* Reserve the entry while allocation and clearing run without the lock. */
            e->used = true;
            o2n_spin_unlock(&set->lk);
            o2n_vpx_free(old);
            uint8_t *p = o2n_vpx_alloc_buffer(min);
            if (p) {
                memset(p, 0, min);
            }
            o2n_spin_lock(&set->lk);
            e->p = p;
            e->size = p ? min : 0;
            set->bytes += e->size;
            if (!p) {
                e->used = false;
            }
        }
    }
    bool ok = e && e->p;
    if (ok) {
        e->used = true;
        fb->data = e->p;
        fb->size = e->size;
        fb->priv = e;
    }
    size_t total = set->bytes;
    o2n_spin_unlock(&set->lk);
    if (!ok) {
        O2N_ERR("%s: decoder %u: no frame buffer of %lu bytes (%lu MiB in frame buffers)",
                set->who, set->k, (unsigned long)min, (unsigned long)(total >> 20));
        return -1;
    }
    return 0;
}

int o2n_vpx_release_fb(void *priv, vpx_codec_frame_buffer_t *fb)
{
    O2nVpxFbSet *set = priv;
    O2nVpxFb *e = fb->priv;
    if (e) {
        o2n_spin_lock(&set->lk);
        e->used = false;
        o2n_spin_unlock(&set->lk);
    }
    return 0;
}

void o2n_vpx_fb_unuse(O2nVpxFbSet *s)
{
    o2n_spin_lock(&s->lk);
    for (int i = 0; i < O2N_VPX_FB_MAX; i++) {
        s->fb[i].used = false;
    }
    o2n_spin_unlock(&s->lk);
}

void o2n_vpx_fb_free_all(O2nVpxFbSet *s)
{
    uint8_t *mem[O2N_VPX_FB_MAX];
    o2n_spin_lock(&s->lk);
    for (int i = 0; i < O2N_VPX_FB_MAX; i++) {
        mem[i] = s->fb[i].p;
        s->fb[i] = (O2nVpxFb){0};
    }
    s->bytes = 0;
    o2n_spin_unlock(&s->lk);
    for (int i = 0; i < O2N_VPX_FB_MAX; i++) {
        o2n_vpx_free(mem[i]);
    }
}

uint32_t o2n_vpx_fb_count(const O2nVpxFbSet *s)
{
    uint32_t n = 0;
    for (int i = 0; i < O2N_VPX_FB_MAX; i++) {
        n += s->fb[i].p != NULL;
    }
    return n;
}

/* --- libvpx's threads ------------------------------------------------------------------ */

struct VPxWorkerImpl {
    Thread t;
    Mutex m;
    CondVar c;
};

static uint32_t g_vt_next;

static void vt_execute(VPxWorker *w)
{
    if (w->hook) {
        w->had_error |= !w->hook(w->data1, w->data2);
    }
}

static void vt_loop(void *arg)
{
    VPxWorker *w = arg;
    struct VPxWorkerImpl *im = w->impl_;
    mutexLock(&im->m);
    for (;;) {
        while (w->status_ == VPX_WORKER_STATUS_OK) {
            condvarWait(&im->c, &im->m);
        }
        if (w->status_ != VPX_WORKER_STATUS_WORKING) {
            break; /* NOT_OK: end */
        }
        /* While WORKING the owner waits for OK and changes nothing. */
        mutexUnlock(&im->m);
        vt_execute(w);
        mutexLock(&im->m);
        w->status_ = VPX_WORKER_STATUS_OK;
        condvarWakeAll(&im->c);
    }
    mutexUnlock(&im->m);
}

static void vt_change(VPxWorker *w, VPxWorkerStatus st)
{
    struct VPxWorkerImpl *im = w->impl_;
    if (!im) {
        return;
    }
    mutexLock(&im->m);
    if (w->status_ >= VPX_WORKER_STATUS_OK) {
        while (w->status_ != VPX_WORKER_STATUS_OK) {
            condvarWait(&im->c, &im->m);
        }
        if (st != VPX_WORKER_STATUS_OK) {
            w->status_ = st;
            condvarWakeAll(&im->c);
        }
    }
    mutexUnlock(&im->m);
}

static void vt_init(VPxWorker *w)
{
    memset(w, 0, sizeof(*w));
    w->status_ = VPX_WORKER_STATUS_NOT_OK;
}

static int vt_sync(VPxWorker *w)
{
    vt_change(w, VPX_WORKER_STATUS_OK);
    return !w->had_error;
}

static int vt_reset(VPxWorker *w)
{
    w->had_error = 0;
    if (w->status_ >= VPX_WORKER_STATUS_OK) {
        return w->status_ > VPX_WORKER_STATUS_OK ? vt_sync(w) : 1;
    }
    struct VPxWorkerImpl *im = calloc(1, sizeof(*im));
    if (!im) {
        return 0;
    }
    mutexInit(&im->m);
    condvarInit(&im->c);
    w->impl_ = im;
    int core = (int)(g_vt_next++ % 3);
    Result rc = threadCreate(&im->t, vt_loop, w, NULL, VPX_STACK, WORKER_PRIO, core);
    if (R_SUCCEEDED(rc)) {
        svcSetThreadCoreMask(im->t.handle, -3, WORKER_CORES); /* keep the ideal core */
        w->status_ = VPX_WORKER_STATUS_OK; /* before it runs: it waits while OK */
        rc = threadStart(&im->t);
        if (R_FAILED(rc)) {
            threadClose(&im->t);
        }
    }
    if (R_FAILED(rc)) {
        O2N_ERR("movie: libvpx thread: 0x%x", rc);
        w->status_ = VPX_WORKER_STATUS_NOT_OK;
        w->impl_ = NULL;
        free(im);
        return 0;
    }
    return 1;
}

static void vt_launch(VPxWorker *w)
{
    vt_change(w, VPX_WORKER_STATUS_WORKING);
}

static void vt_end(VPxWorker *w)
{
    struct VPxWorkerImpl *im = w->impl_;
    if (im) {
        vt_change(w, VPX_WORKER_STATUS_NOT_OK);
        threadWaitForExit(&im->t);
        threadClose(&im->t);
        free(im);
        w->impl_ = NULL;
    }
    w->status_ = VPX_WORKER_STATUS_NOT_OK;
}

static VPxWorkerInterface g_wi = {vt_init, vt_reset, vt_sync, vt_launch, vt_execute, vt_end};

int vpx_set_worker_interface(const VPxWorkerInterface *wi)
{
    if (!wi || !wi->init || !wi->reset || !wi->sync || !wi->launch || !wi->execute ||
        !wi->end) {
        return 0;
    }
    g_wi = *wi;
    return 1;
}

const VPxWorkerInterface *vpx_get_worker_interface(void)
{
    return &g_wi;
}

/* --- decoding ---------------------------------------------------------------------------- */

static uint64_t now_ns(void)
{
    return armTicksToNs(armGetSystemTick());
}

static void codec_close(uint32_t k)
{
    if (g_vpx_on[k]) {
        vpx_codec_destroy(&g_vpx[k]);
        g_vpx_on[k] = false;
    }
    /* No codec, so no frame buffer is in use; they are kept for the next. */
    o2n_vpx_fb_unuse(&g_fb[k]);
}

static bool codec_open(O2nMovieDec *d, uint32_t k, int w, int h)
{
    const char *name = d->type == MV_TYPE_VP8 ? "VP8" : "VP9";
    struct mallinfo m0 = mallinfo();
    vpx_codec_dec_cfg_t cfg = {.threads = O2N_VPX_THREADS, .w = (unsigned)w, .h = (unsigned)h};
    vpx_codec_iface_t *iface = d->type == MV_TYPE_VP8 ? vpx_codec_vp8_dx() : vpx_codec_vp9_dx();
    vpx_codec_err_t e = vpx_codec_dec_init(&g_vpx[k], iface, &cfg, 0);
    if (e) {
        O2N_ERR("movie: decoder %u: libvpx cannot make a %s decoder: %s", k, name,
                vpx_codec_err_to_string(e));
        return false;
    }
    if (d->type == MV_TYPE_VP9) {
        g_fb[k].who = "movie";
        g_fb[k].k = k;
        e = vpx_codec_set_frame_buffer_functions(&g_vpx[k], o2n_vpx_get_fb, o2n_vpx_release_fb,
                                                 &g_fb[k]);
        if (e) {
            O2N_ERR("movie: decoder %u: libvpx frame buffer callbacks: %s; its own allocation "
                    "is used",
                    k, vpx_codec_err_to_string(e));
        }
        vpx_codec_control(&g_vpx[k], VP9D_SET_ROW_MT, 1);
        vpx_codec_control(&g_vpx[k], VP9D_SET_LOOP_FILTER_OPT, 1);
    }
    g_vpx_on[k] = true;
    struct mallinfo m1 = mallinfo();
    O2N_INFO("movie: decoder %u: libvpx %s, %s decoder, %d threads; newlib heap in use %lu -> "
             "%lu KiB",
             k, vpx_codec_version_str(), name, O2N_VPX_THREADS, (unsigned long)(m0.uordblks >> 10),
             (unsigned long)(m1.uordblks >> 10));
    return true;
}

/* One packet into slot s: true when a picture came out. */
static bool decode(O2nMovieDec *d, uint32_t k, const uint8_t *p, int32_t n, int32_t s, int w,
                   int h)
{
    const char *name = d->type == MV_TYPE_VP8 ? "VP8" : "VP9";
    if (!g_vpx_on[k] && !codec_open(d, k, w, h)) {
        return false;
    }
    uint64_t t0 = now_ns();
    if (vpx_codec_decode(&g_vpx[k], p, (unsigned)n, NULL, 0)) {
        if (!(d->once & (1u << 16))) {
            d->once |= 1u << 16;
            const char *det = vpx_codec_error_detail(&g_vpx[k]);
            O2N_ERR("movie: decoder %u: %s decode error (first case, %d bytes): %s %s", k, name,
                    n, vpx_codec_error(&g_vpx[k]), det ? det : "");
        }
        return false;
    }
    vpx_codec_iter_t it = NULL;
    vpx_image_t *im, *last = NULL;
    while ((im = vpx_codec_get_frame(&g_vpx[k], &it))) {
        last = im;
    }
    uint64_t t1 = now_ns();
    d->dec_n++;
    d->dec_ns += t1 - t0;
    if (t1 - t0 > d->dec_max) {
        d->dec_max = t1 - t0;
    }
    if (!last) {
        return false; /* a hidden frame */
    }
    if (last->fmt != VPX_IMG_FMT_I420) {
        if (!(d->once & (1u << 17))) {
            d->once |= 1u << 17;
            O2N_ERR("movie: decoder %u: %s picture format 0x%x is not 8-bit 4:2:0; no picture",
                    k, name, last->fmt);
        }
        return false;
    }
    if (((int)last->d_w != w || (int)last->d_h != h) && !(d->once & (1u << 18))) {
        d->once |= 1u << 18;
        O2N_ERR("movie: decoder %u: %s picture %u x %u does not match the output %d x %d "
                "(first case): cropped / padded",
                k, name, last->d_w, last->d_h, w, h);
    }
    d->bt709 = last->cs == VPX_CS_BT_709 || (last->cs == VPX_CS_UNKNOWN && h >= 720);
    d->full = last->range == VPX_CR_FULL_RANGE;
    uint32_t need = (uint32_t)o2n_nv12_size(w, h);
    if (d->frm_cap[s] < need) {
        o2n_vpx_free(d->frm[s]);
        d->frm[s] = o2n_vpx_alloc_buffer(need);
        d->frm_cap[s] = d->frm[s] ? need : 0;
    }
    if (!d->frm[s]) {
        if (!(d->once & (1u << 19))) {
            d->once |= 1u << 19;
            O2N_ERR("movie: decoder %u: no memory for a %d x %d picture (slot %d)", k, w, h, s);
        }
        return false;
    }
    o2n_i420_to_nv12(last->planes[0], last->stride[0], last->planes[1], last->stride[1],
                     last->planes[2], last->stride[2], (int)last->d_w, (int)last->d_h,
                     d->frm[s], w, h);
    uint64_t t2 = now_ns();
    d->cvt_ns += t2 - t1;
    if (d->dec_n % REPORT_PACKETS == 0) {
        uint64_t dn = d->dec_n;
        O2N_INFO("movie: decoder %u: %lu packets: libvpx %lu.%02lu ms a packet (longest %lu "
                 "ms), to NV12 %lu.%02lu ms; %u frame buffers, %lu MiB",
                 k, (unsigned long)dn, (unsigned long)(d->dec_ns / dn / 1000000),
                 (unsigned long)(d->dec_ns / dn / 10000 % 100),
                 (unsigned long)(d->dec_max / 1000000), (unsigned long)(d->cvt_ns / dn / 1000000),
                 (unsigned long)(d->cvt_ns / dn / 10000 % 100), o2n_vpx_fb_count(&g_fb[k]),
                 (unsigned long)(g_fb[k].bytes >> 20));
    }
    return true;
}

/* One access unit per SDK packet. A delayed frame carries the original
   presentation timestamp, independent of the input that released it. */
static O2nMovieSpeed g_speed[MV_MAX_DEC];
static _Thread_local unsigned g_speed_packet; /* Isolated from the nn::codec worker. */

/* Apply the policy at the public codec API boundary, keeping the portable
   decoder opaque. The pinned library has no thread backend. */
int __real_avcodec_send_packet(AVCodecContext *ctx, const AVPacket *pkt);
int __wrap_avcodec_send_packet(AVCodecContext *ctx, const AVPacket *pkt)
{
    if (ctx->codec_id == AV_CODEC_ID_H264 && pkt) {
        if (g_speed_packet != O2N_MV_SPEED_NORMAL) {
            ctx->flags2 |= AV_CODEC_FLAG2_FAST;
        } else {
            ctx->flags2 &= ~AV_CODEC_FLAG2_FAST;
        }
        ctx->skip_loop_filter = g_speed_packet == O2N_MV_SPEED_TURBO ? AVDISCARD_ALL :
                                g_speed_packet == O2N_MV_SPEED_FAST ? AVDISCARD_NONREF :
                                                                      AVDISCARD_DEFAULT;
    }
    return __real_avcodec_send_packet(ctx, pkt);
}

static void open_avc(O2nMovieDec *d, uint32_t k)
{
    uint64_t start = now_ns();
    avc_reclaim();
    o2n_movie_speed_reset(&g_speed[k]);
    g_avc[k] = o2n_avc_open(d->avc_config, d->avc_size);
    if (g_avc[k]) {
        g_avc_first_packet[k] = true;
        O2N_INFO("movie: decoder %u: H.264 opened in %lu us, %lu config bytes, single worker",
                 k, (unsigned long)((now_ns() - start) / 1000), (unsigned long)d->avc_size);
    }
}

static int decode_avc(O2nMovieDec *d, uint32_t k, O2nMvPacket *pk,
                      O2nAvcPicture *pic, bool *retry)
{
    if (!g_avc[k]) {
        open_avc(d, k);
        if (!g_avc[k]) {
            return -1;
        }
    }
    O2nAvc *a = g_avc[k];
    if (g_avc_first_packet[k]) {
        /* Opening may have consumed the remaining headroom. */
        avc_reclaim();
        g_avc_first_packet[k] = false;
    }
    uint64_t t0 = now_ns();
    g_speed_packet = g_speed[k].level;
    int got = 0;
    /* Some FFmpeg versions accept NULL while an output is waiting; drain it
       first so switching to EOF cannot discard an already buffered packet. */
    if (pk->in != -2 && !pk->size && (pk->flags & O2N_MV_FLAG_EOS)) {
        got = o2n_avc_receive(a, pic);
        if (got < 0) {
            return got;
        }
        *retry = got > 0;
    }
    if (pk->in != -2 && !*retry) {
        if (!pk->size && !(pk->flags & O2N_MV_FLAG_EOS)) {
            return 0;
        }
        const uint8_t *src = pk->size ? d->in[pk->in] + pk->off : NULL;
        int rc = o2n_avc_send(a, src, pk->size, pk->pts);
        if (rc == AVERROR(EAGAIN)) {
            *retry = true;
        } else if (rc < 0) {
            return rc;
        }
    }
    if (!got) {
        got = o2n_avc_receive(a, pic);
    }
    if (*retry && got == 0) {
        return AVERROR(EAGAIN); /* The codec must make progress after send EAGAIN. */
    }
    uint64_t t1 = now_ns();
    d->dec_n++;
    d->dec_ns += t1 - t0;
    if (t1 - t0 > d->dec_max) {
        d->dec_max = t1 - t0;
    }
    if (pk->in != -2 && pk->size > 0 && got >= 0) {
        o2n_movie_sample(&g_speed[k], t1 - t0);
        if (g_speed_packet != g_speed[k].level) {
            static const char *const names[] = {"normal", "fast", "turbo"};
            O2N_INFO("movie: decoder %u: H.264 speed %s after %lu us", k,
                     names[g_speed[k].level], (unsigned long)((t1 - t0) / 1000));
        }
    }
    return got;
}

/* The codec retains its AVFrame until copy_scaled. When all backed slots
   are busy, retain that frame and input packet across worker rounds. */
static int finish_avc(O2nMovieDec *d, uint32_t k, O2nAvcOutput *output,
                      O2nMvPacket *pk, bool *format)
{
    uint64_t t1 = now_ns();
    O2nAvcPicture pic = output->pic;
    int32_t s = output->slot;
    uint32_t epoch = output->epoch;
    o2n_spin_lock(&d->lk);
    if (epoch != d->epoch || !(epoch & 1) ||
        __atomic_load_n(&d->req, __ATOMIC_ACQUIRE)) {
        o2n_spin_unlock(&d->lk);
        return 0;
    }
    bool scale = d->cfg_w > 0 && d->cfg_h > 0 && (d->cfg_w > pic.w || d->cfg_h > pic.h);
    int out_w = scale ? d->cfg_w : pic.w, out_h = scale ? d->cfg_h : pic.h;
    /* Criware can configure from the SPS while the game keeps the original texture. */
    if (g_h264_scale_1080p && pic.w == 1280 && out_w <= 1280) {
        if (pic.h == 720 && out_h <= 720) {
            out_w = 1920;
            out_h = 1088;
        } else if (pic.h == 640 && out_h <= 640) {
            out_w = 2048;
            out_h = 1024;
        }
    }
    bool first_format = !d->fmt_sent;
    bool changed = !first_format && (d->w != out_w || d->h != out_h);
    o2n_spin_unlock(&d->lk);
    if (changed) {
        /* Never reinterpret an already held client slot at a new size. */
        return -2;
    }
    uint32_t need = (uint32_t)o2n_nv12_size(out_w, out_h);
    if (d->frm_cap[s] < need) {
        /* After the first failed growth, do not repeatedly map empty slots
           while backed slots are queued or held by the client. */
        unsigned backed = 0;
        if (output->pending) {
            o2n_spin_lock(&d->lk);
            bool reused = o2n_mv_reuse_output(&d->c, d->frm_cap, need, &s);
            for (int i = 0; i < d->c.nout; i++) {
                backed += d->frm_cap[i] >= need;
            }
            o2n_spin_unlock(&d->lk);
            if (reused) {
                output->slot = s;
            } else if (backed > 1) {
                return AVC_OUTPUT_WAIT;
            } else if (backed == 1) {
                /* The sole backed slot may be held until a subsequent frame.
                   Retry growth at a bounded rate, then report an error. */
                if (t1 - output->wait_since >= AVC_GROW_LIMIT_NS) {
                    return -3;
                }
                if (t1 < output->next_grow) {
                    return AVC_OUTPUT_WAIT;
                }
                output->next_grow = t1 + AVC_GROW_RETRY_NS;
            }
            if (reused) {
                backed = 2; /* use the selected donor without allocating */
            }
        }
        if (backed < 2) {
            o2n_vpx_free(d->frm[s]);
            d->frm[s] = NULL;
            d->frm_cap[s] = 0;
            warm_maintenance();
            d->frm[s] = o2n_video_mem_warm_take(need, now_ns());
            if (!d->frm[s]) {
                d->frm[s] = o2n_vpx_alloc_buffer(need);
            }
            d->frm_cap[s] = d->frm[s] ? need : 0;
        }
        if (!d->frm[s]) {
            o2n_spin_lock(&d->lk);
            uint32_t old_mask = d->c.decode_mask;
            bool reused = o2n_mv_reuse_output(&d->c, d->frm_cap, need, &s);
            uint32_t mask = d->c.decode_mask;
            /* A format change across Flush can leave smaller buffers.
               Retire unused ones before trying growth again. Queued and
               acquired pictures must retain their storage. */
            uint8_t *retired[O2N_MV_NOUT] = {0};
            bool any = false;
            for (int i = 0; i < d->c.nout; i++) {
                any |= d->frm[i] != NULL;
                if (!reused && !d->c.out[i].used && d->frm_cap[i] < need) {
                    retired[i] = d->frm[i];
                    d->frm[i] = NULL;
                    d->frm_cap[i] = 0;
                    d->c.out[i].pic = 0;
                }
            }
            o2n_spin_unlock(&d->lk);
            for (int i = 0; i < d->c.nout; i++) {
                o2n_vpx_free(retired[i]);
            }
            if (mask != old_mask) {
                O2N_INFO("movie: decoder %u: H.264 output memory pressure, %u backed slots",
                         k, (unsigned)__builtin_popcount(mask));
            }
            if (!reused) {
                if (!any) {
                    return -3; /* map/reclaim and launcher heap both failed */
                }
                return AVC_OUTPUT_WAIT;
            }
        }
        output->slot = s;
    }
    if (!o2n_avc_copy_scaled(g_avc[k], d->frm[s], out_w, out_h)) {
        return -4;
    }
    *format = first_format;
    if (first_format) {
        o2n_spin_lock(&d->lk);
        if (epoch != d->epoch || !(epoch & 1)) {
            o2n_spin_unlock(&d->lk);
            *format = false;
            return 0;
        }
        d->w = out_w;
        d->h = out_h;
        d->fmt_sent = true;
        d->bt709 = pic.bt709;
        d->full = pic.full;
        o2n_spin_unlock(&d->lk);
    }
    pk->pts = pic.pts;
    d->cvt_ns += now_ns() - t1;
    if (*format || d->dec_n % REPORT_PACKETS == 0) {
        O2N_INFO("movie: decoder %u: H.264 %dx%d -> %dx%d NV12, pts %ld us, mean decode %lu us",
                 k, pic.w, pic.h, out_w, out_h, (long)pic.pts,
                 (unsigned long)(d->dec_ns / d->dec_n / 1000));
    }
    return 1;
}

/* Takes and decodes one packet of d; false when it has none to decode. */
static bool pump_one(O2nMovieDec *d, uint32_t k)
{
    O2nAvcOutput *output = &g_output[k];
    O2nMvPacket pk;
    int32_t s;
    o2n_spin_lock(&d->lk);
    uint32_t epoch = d->epoch;
    bool active = d->key && (epoch & 1) && !__atomic_load_n(&d->req, __ATOMIC_ACQUIRE);
    bool resume = output->pending && output->epoch == epoch;
    bool ok = active && d->in[0] && (resume || o2n_mv_take(&d->c, &pk, &s));
    int w = d->w > 0 ? d->w : 1920, h = d->h > 0 ? d->h : 1080;
    /* Start makes the configuration immutable until a worker reset.
       Overlap open with the deferred input event and client demux. */
    bool warm = !ok && active && d->c.started && d->type == MV_TYPE_H264 && !g_avc[k];
    o2n_spin_unlock(&d->lk);
    if (!ok) {
        if (warm) {
            open_avc(d, k);
        }
        return false;
    }
    bool format = false, retry = false;
    bool avc = d->type == MV_TYPE_H264;
    int got;
    if (avc) {
        if (!resume) {
            *output = (O2nAvcOutput){.pk = pk, .slot = s, .epoch = epoch};
            got = decode_avc(d, k, &pk, &output->pic, &output->retry);
        } else {
            pk = output->pk;
            got = 1;
        }
        if (got > 0) {
            got = finish_avc(d, k, output, &pk, &format);
        }
        if (got == AVC_OUTPUT_WAIT) {
            if (!output->pending) {
                output->wait_since = now_ns();
                output->next_grow = output->wait_since + AVC_GROW_RETRY_NS;
            }
            output->pending = true;
            return false;
        }
        output->pending = false;
        retry = output->retry;
        s = output->slot;
    } else {
        got = pk.size > 0 && decode(d, k, d->in[pk.in] + pk.off, pk.size, s, w, h);
    }
    O2nMvPacket original = avc ? output->pk : pk;
    int64_t eos_pts = original.pts;
    if (got < 0 && !__atomic_exchange_n(&d->avc_error, O2N_MV_BAD_ARG, __ATOMIC_ACQ_REL)) {
        O2N_ERR("movie: decoder %u: H.264 error %d, packet %d bytes", k, got, pk.size);
        o2n_movie_post(d, epoch, O2N_MV_EV_ERROR, o2n_movie_now());
    }
    o2n_spin_lock(&d->lk);
    if (epoch != d->epoch || !(epoch & 1)) {
        o2n_spin_unlock(&d->lk);
        return false; /* the pending reset owns all queues and reservations */
    }
    /* EOS closes the input queue, so the consumed slot can be reused to
       send NULL once (-1), then receive delayed pictures (-2) under the
       normal output backpressure. Only the empty final output gets EOS. */
    bool requeued = retry && got > 0 && o2n_movie_retry(d, epoch, &original);
    if (requeued) {
        pk.in = -2; /* The original input remains owned by the pending packet. */
        pk.flags &= ~O2N_MV_FLAG_EOS;
    } else if (avc && (pk.flags & O2N_MV_FLAG_EOS) && got >= 0 && (pk.size || got)) {
        d->c.pend[d->c.npend++] = (O2nMvPacket){
            .in = pk.size ? -1 : -2, .flags = O2N_MV_FLAG_EOS, .pts = eos_pts};
        pk.flags &= ~O2N_MV_FLAG_EOS;
    }
    uint32_t ev = o2n_mv_done(&d->c, &pk, s, got > 0);
    if (requeued) {
        ev &= ~(1u << O2N_MV_EV_INPUT);
    }
    o2n_spin_unlock(&d->lk);
    uint64_t now = o2n_movie_now();
    if (format && got > 0) {
        o2n_movie_post(d, epoch, O2N_MV_EV_FORMAT, now);
    }
    if (ev & (1u << O2N_MV_EV_INPUT)) {
        o2n_movie_post(d, epoch, O2N_MV_EV_INPUT, now);
    }
    if (ev & (1u << O2N_MV_EV_OUTPUT)) {
        o2n_movie_post(d, epoch, O2N_MV_EV_OUTPUT, now);
    }
    return true;
}

static void do_request(O2nMovieDec *d, uint32_t k, uint32_t req)
{
    if (d->type == MV_TYPE_H264) {
        g_output[k].pending = false;
        o2n_movie_speed_reset(&g_speed[k]);
        if (req == MV_REQ_FLUSH) {
            g_avc_first_packet[k] = true;
            o2n_avc_flush(g_avc[k]);
            /* events_mute drained the notifier and cancelled queued events. */
            o2n_spin_lock(&d->lk);
            d->fmt_sent = d->fmt_delivered;
            o2n_spin_unlock(&d->lk);
        } else {
            o2n_avc_close(&g_avc[k]);
            if (d->avc_config) {
                o2n_video_mem_free(d->avc_config);
                d->avc_config = NULL;
                d->avc_size = 0;
            }
            o2n_spin_lock(&d->lk);
            d->fmt_sent = d->fmt_delivered = false;
            d->w = d->h = 0;
            d->cfg_w = d->cfg_h = 0;
            o2n_spin_unlock(&d->lk);
        }
        __atomic_store_n(&d->avc_error, 0, __ATOMIC_RELEASE);
    }
    if (req != MV_REQ_FREE || d->type == MV_TYPE_H264) {
        o2n_spin_lock(&d->lk);
        o2n_mv_reset(&d->c, o2n_movie_now(), req != MV_REQ_FLUSH);
        o2n_spin_unlock(&d->lk);
    }
    size_t slots = 0;
    if (d->type == MV_TYPE_H264 && req != MV_REQ_FLUSH) {
        /* Close invalidates the old format and all client slots. Only these
           released output allocations may enter the short-lived cache. */
        warm_maintenance();
        bool pressure = video_pressure();
        for (int i = 0; i < O2N_MV_NOUT; i++) {
            slots += d->frm_cap[i];
            if (!pressure && o2n_video_mem_warm_put(d->frm[i], now_ns())) {
                d->frm[i] = NULL;
            }
            o2n_vpx_free(d->frm[i]);
            d->frm[i] = NULL;
            d->frm_cap[i] = 0;
        }
    }
    if (req == MV_REQ_FLUSH || req == MV_REQ_CLOSE) {
        if (req == MV_REQ_CLOSE) {
            codec_close(k);
        }
        return;
    }
    if (req == MV_REQ_FREE) {
        /* Do not pre-warm again while the destructor is retiring this slot. */
        o2n_spin_lock(&d->lk);
        d->c.started = false;
        o2n_spin_unlock(&d->lk);
        codec_close(k);
        uint32_t nfb = o2n_vpx_fb_count(&g_fb[k]);
        size_t fbb = g_fb[k].bytes;
        o2n_vpx_fb_free_all(&g_fb[k]);
        for (int i = 0; i < O2N_MV_NOUT; i++) {
            slots += d->frm_cap[i];
            o2n_vpx_free(d->frm[i]);
            d->frm[i] = NULL;
            d->frm_cap[i] = 0;
        }
        for (int i = 0; i < O2N_MV_NIN; i++) {
            o2n_video_mem_free(d->in[i]); /* the destructor clears the pointers */
        }
        o2n_video_mem_free(d->rgba);
        d->rgba = NULL;
        d->rgba_cap = 0;
        O2N_INFO("movie: decoder %u: freed %u frame buffers (%lu MiB), %lu MiB of output slots",
                 k, nfb, (unsigned long)(fbb >> 20), (unsigned long)(slots >> 20));
        o2n_video_mem_report("movie");
        o2n_gpu_arena_trim_after_video();
    }
}

static void worker_main(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t seq = __atomic_load_n(&g_o2n_movie.work, __ATOMIC_ACQUIRE);
        bool did = false;
        warm_maintenance();
        /* One packet per decoder per round; requests first. */
        for (uint32_t k = 0; k < MV_MAX_DEC; k++) {
            O2nMovieDec *d = &g_o2n_movie.dec[k];
            uint32_t req = __atomic_load_n(&d->req, __ATOMIC_ACQUIRE);
            if (req) {
                do_request(d, k, req);
                __atomic_store_n(&d->req, 0, __ATOMIC_RELEASE);
                svcSignalToAddress(&d->req, SignalType_Signal, 0, -1);
                did = true;
                continue;
            }
            did |= pump_one(d, k);
        }
        if (!did) {
            bool poll = o2n_video_mem_warm_pending();
            for (uint32_t k = 0; k < MV_MAX_DEC; k++) {
                poll |= g_output[k].pending;
            }
            svcWaitForAddress(&g_o2n_movie.work, ArbitrationType_WaitIfEqual, (s32)seq,
                              poll ? VIDEO_POLL_NS : -1);
        }
    }
}

bool o2n_movie_worker_start(void)
{
    uint8_t *scratch = malloc(O2N_YUV_SELFTEST_BYTES);
    size_t bad = scratch ? o2n_yuv_selftest(scratch) : 0;
    free(scratch);
    if (bad) {
        O2N_ERR("movie: picture conversion self-test: the fast path differs at byte %lu",
                (unsigned long)(bad - 1));
    }
    Result rc = threadCreate(&g_worker, worker_main, NULL, NULL, WORKER_STACK, WORKER_PRIO, -2);
    if (R_SUCCEEDED(rc)) {
        svcSetThreadCoreMask(g_worker.handle, -3, WORKER_CORES);
        rc = threadStart(&g_worker);
        if (R_FAILED(rc)) {
            threadClose(&g_worker);
        }
    }
    if (R_FAILED(rc)) {
        O2N_ERR("movie: decoder worker thread: 0x%x; movies cannot play", rc);
        return false;
    }
    __atomic_store_n(&g_o2n_movie.worker_up, true, __ATOMIC_RELEASE);
    O2N_INFO("movie: decoder worker up (priority 0x%x, cores 0x%x, %d libvpx threads); picture "
             "conversion self-test %s",
             WORKER_PRIO, WORKER_CORES, O2N_VPX_THREADS, bad ? "FAILED" : "ok");
    return true;
}

bool o2n_movie_start(bool h264_scale_1080p)
{
    g_h264_scale_1080p = h264_scale_1080p;
    return o2n_movie_worker_start();
}
