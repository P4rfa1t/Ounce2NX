#include <switch.h>
#include <errno.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "movie_priv.h"
#include "movie_avc.h"
#include "vpx_glue.h"
#include "o2n/arena.h"
#include "o2n/commit.h"
#include "o2n/loader.h"
#include "o2n/log.h"
#include "o2n/yuv.h"

#include "vpx/vp8dx.h"
#include "vpx/vpx_decoder.h"
#include "vpx_util/vpx_thread.h"

_Static_assert(MV_INCAP_H264 <= O2N_AVC_PACKET_MAX, "movie input exceeds the AVC packet limit");

/*
 * The movie decoder's worker (see movie_priv.h): a libnx thread that takes
 * queued packets, decodes VP8/VP9 with libvpx and AVC with libavcodec
 * into the decoder's NV12 slots, and carries out resets.
 *
 * libvpx's own threads (row-based multithreading and the loop filter) come
 * from vpx_get_worker_interface, defined here instead of libvpx's
 * vpx_thread.c: libnx threads spread over the application's three cores.
 * Its large allocations (reference frames through the frame buffer
 * callbacks, and every vpx_malloc of 256 KiB or more) come from the GPU
 * arena, so the runtime's 64 MiB newlib heap keeps room.
 */

/* Room to spare for libvpx (nxnative gives its decoder thread 1 MiB). From
   the newlib heap. */
#define WORKER_STACK (1u << 20)
#define VPX_STACK (512u << 10)
#define WORKER_PRIO 0x2C /* the game's default thread priority */
#define WORKER_CORES 0x7
#define BIG_VPX_ALLOC (256u << 10)
#define REPORT_PACKETS 300

static Thread g_worker;
static vpx_codec_ctx_t g_vpx[MV_MAX_DEC];
static bool g_vpx_on[MV_MAX_DEC];
static O2nAvc *g_avc[MV_MAX_DEC];

/* --- vpx_malloc's heap: big blocks from the GPU arena -------------------------- */

/* What a movie leaves of the runtime heap: shader loads and the rest of the
   runtime take from it while the movie plays. */
#define HEAP_SPARE (4ull << 20)

void *o2n_vpx_heap_alloc(size_t n)
{
    const struct mallinfo mi = mallinfo();
    return (uint64_t)mi.uordblks + n + HEAP_SPARE <= O2N_LAUNCHER_HEAP ? malloc(n) : NULL;
}

/* vpx_mem.c is built with malloc / free renamed to these. */
void *o2n_vpx_malloc(size_t n);
void o2n_vpx_free(void *p);

void *o2n_vpx_malloc(size_t n)
{
    if (n >= BIG_VPX_ALLOC) {
        void *p = o2n_gpu_arena_alloc(64, n);
        if (p) {
            return p;
        }
        return o2n_vpx_heap_alloc(n);
    }
    return malloc(n);
}

void o2n_vpx_free(void *p)
{
    if (o2n_gpu_arena_owns(p)) {
        o2n_gpu_arena_free(p);
    } else {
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
static O2nSpin g_fb_lk = O2N_SPIN_INIT;

/* Why take_fb gave no buffer: all are in use, or no memory for one. */
#define FB_NO_ENTRY (-1)
#define FB_NO_MEMORY (-2)
#define FB_WAITS 200u /* of O2N_COMMIT_OOM_WAIT_NS */

static int take_fb(void *priv, size_t min, vpx_codec_frame_buffer_t *fb)
{
    O2nVpxFbSet *set = priv;
    O2nVpxFb *pool = set->fb;
    o2n_spin_lock(&g_fb_lk);
    O2nVpxFb *e = NULL;
    for (int i = 0; i < O2N_VPX_FB_MAX && !e; i++) {
        if (pool[i].p && !pool[i].used && pool[i].size >= min) {
            e = &pool[i];
        }
    }
    if (!e) {
        /* An empty entry, else a free one too small (made again). */
        for (int i = 0; i < O2N_VPX_FB_MAX && !e; i++) {
            if (!pool[i].p) {
                e = &pool[i];
            }
        }
        for (int i = 0; i < O2N_VPX_FB_MAX && !e; i++) {
            if (!pool[i].used) {
                e = &pool[i];
                set->bytes -= e->size;
                o2n_gpu_arena_free(e->p);
                e->p = NULL;
            }
        }
        if (e) {
            /* libvpx: the callback zeroes what it allocates. */
            e->p = o2n_gpu_arena_alloc(64, min);
            e->size = e->p ? min : 0;
            if (e->p) {
                memset(e->p, 0, min);
                set->bytes += min;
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
    o2n_spin_unlock(&g_fb_lk);
    return ok ? 0 : e ? FB_NO_MEMORY : FB_NO_ENTRY;
}

int o2n_vpx_get_fb(void *priv, size_t min, vpx_codec_frame_buffer_t *fb)
{
    /* One picture that fails costs all up to the next key frame, so the
       decoder waits for memory as a game thread does, for a second at most. */
    O2nOomWaits w = {0};
    int rc = take_fb(priv, min, fb);
    while (rc == FB_NO_MEMORY && g_o2n_commit.enabled && w.waits < FB_WAITS &&
           o2n_commit_oom_more(&g_o2n_commit, &w)) {
        rc = take_fb(priv, min, fb);
    }
    if (rc) {
        const O2nVpxFbSet *set = priv;
        O2N_ERR("%s: decoder %u: no frame buffer of %lu bytes (%lu MiB in frame buffers, %u "
                "waits for memory)",
                set->who, set->k, (unsigned long)min, (unsigned long)(set->bytes >> 20), w.waits);
        return -1;
    }
    return 0;
}

int o2n_vpx_release_fb(void *priv, vpx_codec_frame_buffer_t *fb)
{
    (void)priv;
    O2nVpxFb *e = fb->priv;
    if (e) {
        o2n_spin_lock(&g_fb_lk);
        e->used = false;
        o2n_spin_unlock(&g_fb_lk);
    }
    return 0;
}

void o2n_vpx_fb_unuse(O2nVpxFbSet *s)
{
    o2n_spin_lock(&g_fb_lk);
    for (int i = 0; i < O2N_VPX_FB_MAX; i++) {
        s->fb[i].used = false;
    }
    o2n_spin_unlock(&g_fb_lk);
}

void o2n_vpx_fb_free_all(O2nVpxFbSet *s)
{
    o2n_spin_lock(&g_fb_lk);
    for (int i = 0; i < O2N_VPX_FB_MAX; i++) {
        o2n_gpu_arena_free(s->fb[i].p);
        s->fb[i] = (O2nVpxFb){0};
    }
    s->bytes = 0;
    o2n_spin_unlock(&g_fb_lk);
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
        o2n_gpu_arena_free(d->frm[s]);
        d->frm[s] = o2n_gpu_arena_alloc(0x1000, need);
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
static int decode_avc(O2nMovieDec *d, uint32_t k, O2nMvPacket *pk, int s,
                      O2nAvcPicture *pic, bool *retry)
{
    uint64_t t0 = now_ns();
    O2nAvc *a = g_avc[k];
    if (!a) {
        a = g_avc[k] = o2n_avc_open(d->avc_config, d->avc_size);
        if (!a) {
            return -1;
        }
        O2N_INFO("movie: decoder %u: H.264 opened, %lu bytes of configuration", k,
                 (unsigned long)d->avc_size);
    }
    int got = 0;
    /* Consume pending output before switching FFmpeg to drain mode. */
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
        if (rc == -EAGAIN) {
            *retry = true;
        } else if (rc < 0) {
            return rc;
        }
    }
    if (!got) {
        got = o2n_avc_receive(a, pic);
    }
    if (*retry && got <= 0) {
        *retry = false;
        return got ? got : -EAGAIN;
    }
    uint64_t t1 = now_ns();
    d->dec_n++;
    d->dec_ns += t1 - t0;
    if (t1 - t0 > d->dec_max) {
        d->dec_max = t1 - t0;
    }
    if (got <= 0) {
        return got;
    }
    o2n_spin_lock(&d->lk);
    bool changed = d->fmt_sent && (d->w != pic->w || d->h != pic->h);
    o2n_spin_unlock(&d->lk);
    if (changed) {
        /* Never reinterpret an already held client slot at a new size. */
        return -2;
    }
    uint32_t need = (uint32_t)o2n_nv12_size(pic->w, pic->h);
    if (d->frm_cap[s] < need) {
        o2n_vpx_free(d->frm[s]);
        d->frm[s] = o2n_avc_arena_alloc(need);
        if (!d->frm[s]) {
            d->frm[s] = o2n_vpx_heap_alloc(need);
        }
        d->frm_cap[s] = d->frm[s] ? need : 0;
    }
    if (!d->frm[s]) {
        return -3;
    }
    o2n_avc_copy(a, d->frm[s]);
    pk->pts = pic->pts;
    d->cvt_ns += now_ns() - t1;
    if (d->dec_n == 1 || d->dec_n % REPORT_PACKETS == 0) {
        O2N_INFO("movie: decoder %u: H.264 %dx%d NV12, pts %ld us, mean decode %lu us",
                 k, pic->w, pic->h, (long)pic->pts, (unsigned long)(d->dec_ns / d->dec_n / 1000));
    }
    return 1;
}

/* Takes and decodes one packet of d; false when it has none to decode. */
static bool pump_one(O2nMovieDec *d, uint32_t k)
{
    O2nMvPacket pk;
    int32_t s;
    o2n_spin_lock(&d->lk);
    bool avc = d->key && d->type == MV_TYPE_H264;
    uint32_t epoch = d->epoch;
    bool ok = d->key && (!avc || (epoch & 1)) &&
              !__atomic_load_n(&d->req, __ATOMIC_ACQUIRE) &&
              o2n_mv_take(&d->c, &pk, &s);
    if (ok && avc) {
        d->avc_in = pk.in;
    }
    int w = d->w > 0 ? d->w : 1920, h = d->h > 0 ? d->h : 1080;
    o2n_spin_unlock(&d->lk);
    if (!ok) {
        return false;
    }
    O2nAvcPicture pic;
    bool format = false, retry = false;
    O2nMvPacket original = pk;
    int64_t eos_pts = pk.pts;
    int got = avc ? decode_avc(d, k, &pk, s, &pic, &retry)
                  : pk.size > 0 && decode(d, k, d->in[pk.in] + pk.off, pk.size, s, w, h);
    o2n_spin_lock(&d->lk);
    if (avc) {
        d->avc_in = -1;
        if (epoch != d->epoch) {
            o2n_spin_unlock(&d->lk);
            return true; /* The pending control request will reset the queues. */
        }
        if (got > 0 && !d->fmt_sent) {
            d->w = pic.w;
            d->h = pic.h;
            d->bt709 = pic.bt709;
            d->full = pic.full;
            d->fmt_sent = format = true;
        }
    }
    bool report_error = got < 0 &&
        !__atomic_exchange_n(&d->avc_error, O2N_MV_BAD_ARG, __ATOMIC_ACQ_REL);
    /* EOS closes the input queue, so the consumed slot can be reused to
       send NULL once (-1), then receive delayed pictures (-2) under the
       normal output backpressure. Only the empty final output gets EOS. */
    bool requeued = retry && o2n_movie_retry(d, epoch, &original);
    if (requeued) {
        /* The input stays pending. The output gets the decoded picture's PTS. */
        pk.in = -2;
        pk.flags &= ~O2N_MV_FLAG_EOS;
    } else if (avc && (pk.flags & O2N_MV_FLAG_EOS) && got >= 0 && (pk.size || got)) {
        d->c.pend[d->c.npend++] = (O2nMvPacket){
            .in = pk.size ? -1 : -2, .flags = O2N_MV_FLAG_EOS, .pts = eos_pts};
        pk.flags &= ~O2N_MV_FLAG_EOS;
    }
    uint32_t ev = o2n_mv_done(&d->c, &pk, s, got > 0);
    o2n_spin_unlock(&d->lk);
    uint64_t now = o2n_movie_now();
    if (report_error) {
        O2N_ERR("movie: decoder %u: H.264 error %d, packet %d bytes", k, got, pk.size);
        o2n_movie_post(d, epoch, O2N_MV_EV_ERROR, now);
    }
    if (format) {
        o2n_movie_post(d, epoch, O2N_MV_EV_FORMAT, now);
    }
    if (!requeued && (ev & (1u << O2N_MV_EV_INPUT))) {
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
        if (req == MV_REQ_FLUSH) {
            o2n_avc_flush(g_avc[k]);
            o2n_spin_lock(&d->lk);
            d->fmt_sent = d->fmt_delivered;
            if (!d->fmt_sent) {
                for (int i = 0; i < d->c.nout; i++) {
                    d->c.out[i].pic = 0;
                }
            }
            o2n_spin_unlock(&d->lk);
        } else {
            o2n_avc_close(&g_avc[k]);
            o2n_spin_lock(&d->lk);
            uint8_t *config = d->avc_config;
            d->avc_config = NULL;
            d->avc_size = 0;
            d->fmt_sent = d->fmt_delivered = false;
            d->w = d->h = 0;
            o2n_spin_unlock(&d->lk);
            o2n_gpu_arena_free(config);
        }
        __atomic_store_n(&d->avc_error, 0, __ATOMIC_RELEASE);
    }
    if (req == MV_REQ_FLUSH || req == MV_REQ_CLOSE) {
        o2n_spin_lock(&d->lk);
        o2n_mv_reset(&d->c, o2n_movie_now(), req == MV_REQ_CLOSE);
        o2n_spin_unlock(&d->lk);
        if (req == MV_REQ_CLOSE) {
            codec_close(k);
            if (d->type == MV_TYPE_H264) {
                for (int i = 0; i < d->c.nout; i++) {
                    o2n_vpx_free(d->frm[i]);
                    d->frm[i] = NULL;
                    d->frm_cap[i] = 0;
                }
                o2n_gpu_arena_free(d->rgba);
                d->rgba = NULL;
                d->rgba_cap = 0;
                o2n_gpu_arena_trim();
            }
        }
        return;
    }
    if (req == MV_REQ_FREE) {
        codec_close(k);
        uint32_t nfb = o2n_vpx_fb_count(&g_fb[k]);
        size_t fbb = g_fb[k].bytes;
        o2n_vpx_fb_free_all(&g_fb[k]);
        size_t slots = 0;
        for (int i = 0; i < O2N_MV_NOUT; i++) {
            slots += d->frm_cap[i];
            o2n_vpx_free(d->frm[i]);
            d->frm[i] = NULL;
            d->frm_cap[i] = 0;
        }
        for (int i = 0; i < O2N_MV_NIN; i++) {
            o2n_gpu_arena_free(d->in[i]); /* the destructor clears the pointers */
        }
        o2n_gpu_arena_free(d->rgba);
        d->rgba = NULL;
        d->rgba_cap = 0;
        O2N_INFO("movie: decoder %u: freed %u frame buffers (%lu MiB), %lu MiB of output slots",
                 k, nfb, (unsigned long)(fbb >> 20), (unsigned long)(slots >> 20));
        o2n_gpu_arena_trim(); /* the arena's free end goes back to the system */
    }
}

static void worker_main(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t seq = __atomic_load_n(&g_o2n_movie.work, __ATOMIC_ACQUIRE);
        bool did = false;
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
            svcWaitForAddress(&g_o2n_movie.work, ArbitrationType_WaitIfEqual, (s32)seq, -1);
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

bool o2n_movie_start(void)
{
    return o2n_movie_worker_start();
}
