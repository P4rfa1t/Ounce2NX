#include <switch.h>

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/arena.h"
#include "o2n/config.h"
#include "o2n/cpuload.h"
#include "o2n/dumpmode.h"
#include "o2n/gate.h"
#include "o2n/gfx.h"
#include "o2n/iface.h"
#include "o2n/ipc.h"
#include "o2n/log.h"
#include "o2n/nvroom.h"
#include "o2n/sched.h"
#include "o2n/reclaim.h"

/*
 * The graphics service thread: a libnx thread created before game entry. It
 * does the work of the hooks in gfx.c that needs libnx (nvdrv, vi, binder).
 *
 * Two layers, because of a hardware measurement (run 10): libnx's default
 * window (a managed layer created on demand through the runtime's own am
 * session) refused its first buffer after the runtime closed that
 * am session at game entry (libnx BadInput from the buffer queue).
 *  - Boot: the default window, used only before the runtime's am session
 *    closes.
 *  - Game: a managed layer created through the game's own ISelfController
 *    (command 40, CreateManagedDisplayLayer) and opened on the runtime's vi
 *    session with the resource user ID saved at boot. Opened by the first
 *    graphics call that needs the display.
 *
 * nvdrv, nvmap and the fences are held open from boot (libnx reference
 * counts them), so they outlive the runtime's sm session.
 */

#define FB_WIDTH O2N_OUTPUT_WIDTH
#define FB_HEIGHT O2N_OUTPUT_HEIGHT
#define FB_COUNT 2
/* The NVN replay and deko3d run on this thread. It stands in for the
   system's graphics services, which run in other processes, so it runs
   above every game thread (the game uses 28..59); it blocks whenever it has
   no request. At the game's main thread priority (44) and on core 0 only, a
   spinning game thread could starve it. With fourth_core on or service (the
   4th CPU core setting, whose default the profile gives;
   g_o2n_gate.service3) its ideal core is 3, where Horizon runs its system
   services: the game's workers then keep their cores while it replays. The
   kernel moves it to another core that goes idle while a system service
   holds core 3.
   It keeps off one of the cores 0..2: the one with the most work of game
   threads that may use no other core, at first the main thread's. Such a
   thread cannot move away and waits as long as this one is there: a main
   thread that a frame waited for lost up to 4.3 ms of the frame that way.
   Every other thread the kernel moves to a free core. */
#define SERVICE_STACK 0x20000
#define SERVICE_PRIORITY 26
#define SERVICE_PINNED_PRIORITY 24
#define SERVICE_LOOK_NS 2000000000ull /* how often the tied work is measured */

static Framebuffer g_boot_fb;
static Framebuffer g_game_fb;
static bool g_boot_fb_up;
static bool g_game_fb_up;
static Mutex g_boot_win_lock;
static bool g_boot_win_up;
static bool g_win_vi_init;
static NWindow g_game_win;
static ViLayer g_game_layer;
static bool g_game_win_taken; /* the active or parked swapchain owns the producer */
static bool g_display_closed;
static Framebuffer *g_cur; /* where SHOW presents */
static u64 g_aruid;
static Thread g_thread;
static int g_keep_off; /* the core of 0..2 the service thread keeps off */

void __real___nx_win_init(void);
void __real___nx_win_exit(void);

void __wrap___nx_win_init(void)
{
    Result rc = viInitialize(ViServiceType_Application);
    if (R_FAILED(rc)) {
        diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_BadGfxInit));
    }
    g_win_vi_init = true;
}

bool o2n_gfx_ensure_boot_window(void)
{
    mutexLock(&g_boot_win_lock);
    bool ready = g_win_vi_init && serviceIsActive(appletGetServiceSession_SelfController());
    if (ready && !g_boot_win_up) {
        /* libnx opens the window and takes a second reference to VI. */
        __real___nx_win_init();
        g_boot_win_up = true;
    }
    mutexUnlock(&g_boot_win_lock);
    return ready;
}

void __wrap___nx_win_exit(void)
{
    mutexLock(&g_boot_win_lock);
    if (g_boot_win_up) {
        __real___nx_win_exit();
        g_boot_win_up = false;
    }
    if (g_win_vi_init) {
        viExit();
        g_win_vi_init = false;
    }
    mutexUnlock(&g_boot_win_lock);
}

/* One solid frame. Every pixel has the same value, so the buffer's
   block-linear layout does not matter. */
static Result present_solid(Framebuffer *fb, uint32_t rgba)
{
    s32 slot;
    Result rc = nwindowDequeueBuffer(fb->win, &slot, NULL);
    if (R_FAILED(rc)) {
        return rc;
    }
    uint32_t *p = (uint32_t *)((uint8_t *)fb->buf + (size_t)slot * fb->fb_size);
    for (size_t i = 0; i < fb->fb_size / 4; i++) {
        p[i] = rgba;
    }
    armDCacheFlush(p, fb->fb_size);
    return nwindowQueueBuffer(fb->win, slot, NULL);
}

/* Frames of colour rgb (0xRRGGBB) brightening from a quarter to full over ms
   milliseconds: a moving picture shows that every frame reaches the screen. */
static Result show(uint32_t rgb, uint32_t ms)
{
    if (g_display_closed || g_game_win_taken) {
        return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    }
    bool game = g_game_layer.initialized && nwindowIsValid(&g_game_win);
    if (!game && !o2n_gfx_ensure_boot_window()) {
        return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    }
    Framebuffer *fb = game ? &g_game_fb : &g_boot_fb;
    bool *up = game ? &g_game_fb_up : &g_boot_fb_up;
    const char *layer = game ? "game" : "boot";
    if (!*up) {
        NWindow *win = game ? &g_game_win : nwindowGetDefault();
        if (!nwindowIsValid(win)) {
            return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
        }
        Result rc = framebufferCreate(fb, win, FB_WIDTH, FB_HEIGHT, PIXEL_FORMAT_RGBA_8888,
                                      FB_COUNT);
        if (R_FAILED(rc)) {
            O2N_ERR("gfx: framebuffer on the %s layer: 0x%x", layer, rc);
            return rc;
        }
        *up = true;
    }
    g_cur = fb;
    u64 start = armGetSystemTick();
    u32 frames = 0;
    Result rc = 0;
    for (;;) {
        u64 el = armTicksToNs(armGetSystemTick() - start) / 1000000ULL;
        u32 level = el >= ms ? 256 : 64 + (u32)(192 * el / ms);
        u32 r = ((rgb >> 16) & 0xFF) * level >> 8;
        u32 g = ((rgb >> 8) & 0xFF) * level >> 8;
        u32 b = (rgb & 0xFF) * level >> 8;
        rc = present_solid(g_cur, 0xFF000000u | (b << 16) | (g << 8) | r);
        if (R_FAILED(rc)) {
            break;
        }
        frames++;
        __atomic_add_fetch(&g_o2n_gfx.frames, 1, __ATOMIC_RELAXED);
        if (el >= ms) {
            break;
        }
    }
    O2N_INFO("gfx: colour %06x on the %s layer: %u frames in %lu ms, result 0x%x", rgb, layer, frames,
             (unsigned long)(armTicksToNs(armGetSystemTick() - start) / 1000000ULL), rc);
    return rc;
}

static unsigned long uptime_ms(void)
{
    return (unsigned long)(armTicksToNs(armGetSystemTick()) / 1000000ULL);
}

/* With NVN on the window: how often the service looks for a game stall. */
#define NVN_IDLE_NS 250000000ull
/* How often an idle service thread looks for a free swapchain image while
   a present waits for one (o2n_nvn_presents_pending); new work wakes it at
   once. */
#define NVN_PP_SLICE_NS 250000ull

/* Video recording (video_capture = on): what the SDK does at startup for a
   title whose NACP has VideoCapture 1. The buffer set aside at boot goes to
   am as transfer memory without permissions (IApplicationFunctions 66, its
   size as a u64), the runtime's handle is closed (am keeps its own), then
   recording is turned on (67). On the game's own IApplicationFunctions,
   before its layer is created, as a game does it: am accepts both commands
   on the runtime's am session at boot, but recording then captures nothing
   once that session has closed at game entry. libnx's
   appletInitializeGamePlayRecording is not used: it takes the buffer from
   the newlib heap and works on the runtime's session. */
static void record_start(void)
{
    static bool done;
    if (done || !g_o2n_gfx.record_buf) {
        return;
    }
    done = true;
    uint32_t handle, object;
    if (!o2n_ipc_find_object(O2N_IF_AM_APP_FUNCS, &handle, &object)) {
        O2N_ERR("video_capture: the game holds no IApplicationFunctions; recording is off");
        return;
    }
    Service fn = {.session = handle, .own_handle = 0, .object_id = object,
                  .pointer_buffer_size = 0};
    Handle h = 0;
    Result rc = svcCreateTransferMemory(&h, (void *)(uintptr_t)g_o2n_gfx.record_buf,
                                        O2N_VIDEO_CAPTURE_BYTES, Perm_None);
    if (R_FAILED(rc)) {
        O2N_ERR("video_capture: transfer memory for the recording buffer: 0x%x; recording is off",
                rc);
        return;
    }
    u64 size = O2N_VIDEO_CAPTURE_BYTES;
    rc = serviceDispatchIn(&fn, 66, size, .in_num_handles = 1, .in_handles = {h});
    svcCloseHandle(h);
    if (R_FAILED(rc)) {
        O2N_ERR("video_capture: am refused the recording buffer (InitializeGamePlayRecording on "
                "the game's object %u: 0x%x); recording is off. Likely causes: the installed NSP "
                "was packed before VideoCapture was enabled (rebuild and reinstall it), or the "
                "system still has the old NSP's cached data (settings app: System, Refresh HOME "
                "menu icons, then reboot)",
                object, rc);
        return;
    }
    u32 on = 1;
    rc = serviceDispatchIn(&fn, 67, on);
    if (R_FAILED(rc)) {
        O2N_ERR("video_capture: SetGamePlayRecordingState(1): 0x%x; recording is off", rc);
        return;
    }
    O2N_INFO("video_capture: am has the recording buffer and recording is on (the game's "
             "IApplicationFunctions, object %u); hold Capture to save a clip",
             object);
}

/* The game's layer: am creates it for the game's applet, vi opens it for the
   runtime's window. It stays open: a game that closes its NVN window and
   makes another (SDL's GPU device does at start) gets the same layer's
   window again, whose buffers the swapchain's destruction released. A second
   layer for the applet is refused (vi), so what fails after the open must
   not lose the window. */
static Result open_game_layer(void)
{
    if (g_display_closed) {
        return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    }
    if (g_game_layer.initialized) {
        return g_game_layer.igbp_binder_obj_id != UINT32_MAX
                   ? 0
                   : MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    record_start();
    uint32_t handle, object;
    if (!o2n_ipc_find_object(O2N_IF_AM_SELF, &handle, &object)) {
        O2N_ERR("gfx: the game holds no ISelfController yet; no layer");
        return MAKERESULT(Module_Libnx, LibnxError_NotFound);
    }
    Service self = {.session = handle, .own_handle = 0, .object_id = object,
                    .pointer_buffer_size = 0};
    u64 layer_id = 0;
    Result rc = serviceDispatchOut(&self, 40, layer_id);
    O2N_INFO("gfx: CreateManagedDisplayLayer on the game's ISelfController (object %u): 0x%x, "
             "layer %lu",
             object, rc, (unsigned long)layer_id);
    if (R_FAILED(rc)) {
        return rc;
    }

    const struct {
        ViDisplayName display_name;
        u64 layer_id;
        u64 aruid;
    } in = {{"Default"}, layer_id, g_aruid};
    alignas(8) u8 parcel[0x100];
    u64 parcel_size = 0;
    rc = serviceDispatchInOut(viGetSession_IApplicationDisplayService(), 2020, in, parcel_size,
                              .in_send_pid = true,
                              .buffer_attrs = {SfBufferAttr_Out | SfBufferAttr_HipcMapAlias},
                              .buffers = {{parcel, sizeof(parcel)}});
    O2N_INFO("gfx: vi OpenLayer(%lu, aruid 0x%lx): 0x%x, parcel %lu bytes",
             (unsigned long)layer_id, (unsigned long)g_aruid, rc, (unsigned long)parcel_size);
    if (R_FAILED(rc)) {
        return rc;
    }
    g_game_layer.layer_id = layer_id;
    g_game_layer.initialized = true;
    g_game_layer.igbp_binder_obj_id = UINT32_MAX;
    const ParcelHeader *hdr = (const ParcelHeader *)parcel;
    if (parcel_size < sizeof(*hdr) || parcel_size > sizeof(parcel) ||
        hdr->payload_off > parcel_size || hdr->payload_size > parcel_size - hdr->payload_off ||
        hdr->payload_size < 12 || (hdr->payload_off & 3)) {
        O2N_ERR("gfx: OpenLayer returned a bad parcel");
        viCloseLayer(&g_game_layer);
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    const u32 *payload = (const u32 *)(parcel + hdr->payload_off);
    g_game_layer.igbp_binder_obj_id = payload[2];

    rc = viSetLayerScalingMode(&g_game_layer, ViScalingMode_FitToLayer);
    if (g_o2n_gfx.diagnostics || g_o2n_gfx.diag_hold_frame) {
        O2N_INFO("gfx: layer %lu FitToLayer rc=0x%x, visibility/Z managed by AM (unqueried)",
                 (unsigned long)layer_id, rc);
    } else if (R_FAILED(rc)) {
        O2N_INFO("gfx: SetLayerScalingMode: 0x%x (continuing)", rc);
    }
    O2N_INFO("gfx: game layer %lu open (binder %u), uptime %lu ms",
             (unsigned long)layer_id, payload[2], uptime_ms());
    rc = nwindowCreateFromLayer(&g_game_win, &g_game_layer);
    if (R_FAILED(rc)) {
        O2N_ERR("gfx: window on the game layer (binder %u): 0x%x", payload[2], rc);
        viCloseLayer(&g_game_layer);
        return rc;
    }
    /* The guest gets this address as an opaque handle, even between swapchains. */
    __atomic_store_n(&g_o2n_gfx.window, &g_game_win, __ATOMIC_RELEASE);
    return 0;
}

static void reset_game_window_state(void)
{
    if (!nwindowIsValid(&g_game_win)) {
        return;
    }
    Result rc = nwindowReleaseBuffers(&g_game_win);
    if (R_FAILED(rc)) {
        O2N_INFO("gfx: releasing game window buffers: 0x%x", rc);
    }
    /* libnx 4.12.0's nwindowReleaseBuffers clears format to 0 instead of the
       ~0U sentinel nwindowCreate uses to adopt the next buffer's format.
       Never call nwindowClose between swapchains: nwindowClose closes the
       VI layer's binder and makes a later nwindowCreateFromLayer fail with
       LibnxError_BadInput (0x1759). */
    if (!g_game_win.is_connected && g_game_win.slots_configured == 0) {
        g_game_win.format = ~0u;
    }
    nwindowSetTransform(&g_game_win, 0);
    nwindowSetCrop(&g_game_win, 0, 0, 0, 0);
}

/* The game window's buffer event, which libnx waits for before it takes an
   image (nwindowDequeueBuffer): signalled within ns, or none to wait for.
   The event stays signalled for libnx's own wait. */
bool o2n_gfx_image_wait(uint64_t ns)
{
    return !eventActive(&g_game_win.event) ||
           R_VALUE(svcWaitSynchronizationSingle(g_game_win.event.revent, ns)) !=
               KERNELRESULT(TimedOut);
}

void *o2n_gfx_take_window(void)
{
    if (g_game_win_taken || R_FAILED(open_game_layer())) {
        return NULL;
    }
    if (g_game_fb_up) {
        framebufferClose(&g_game_fb);
        g_game_fb_up = false;
        g_cur = NULL;
    }
    if (!nwindowIsValid(&g_game_win)) {
        Result rc = nwindowCreateFromLayer(&g_game_win, &g_game_layer);
        if (R_FAILED(rc)) {
            O2N_INFO("gfx: opening the game layer's native window: 0x%x", rc);
            return NULL;
        }
    }
    reset_game_window_state();
    static bool took_window, told_reopen;
    if (!took_window) {
        O2N_INFO("gfx: NVN took over game layer %lu, uptime %lu ms",
                 (unsigned long)g_game_layer.layer_id, uptime_ms());
        took_window = true;
    } else if (!told_reopen) {
        O2N_INFO("gfx: reused the native window on cached game layer %lu",
                 (unsigned long)g_game_layer.layer_id);
        told_reopen = true;
    }
    g_game_win_taken = true;
    return &g_game_win;
}

uint64_t o2n_gfx_game_layer_id(const void *window)
{
    if (g_display_closed || !g_game_win_taken || !g_game_layer.initialized ||
        window != &g_game_win || !nwindowIsValid(&g_game_win) || !g_game_win.is_connected) {
        return 0;
    }
    return g_game_layer.layer_id;
}

void o2n_gfx_set_window_active(bool active)
{
    __atomic_store_n(&g_o2n_gfx.nvn_window, active, __ATOMIC_RELAXED);
}

void o2n_gfx_release_window(void)
{
    /* The service thread has destroyed the swapchain; keep g_game_win's
       binder alive so a subsequent swapchain can reuse the same NWindow. */
    reset_game_window_state();
    g_game_win_taken = false;
    o2n_gfx_set_window_active(false);
}

static uint32_t close_display(void *arg)
{
    (void)arg;
    g_display_closed = true;
    if (!o2n_nvn_close_windows()) {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    if (g_game_fb_up) {
        framebufferClose(&g_game_fb);
        g_game_fb_up = false;
    }
    if (g_boot_fb_up) {
        framebufferClose(&g_boot_fb);
        g_boot_fb_up = false;
    }
    g_cur = NULL;
    if (g_game_win_taken) {
        o2n_gfx_release_window();
    }
    if (nwindowIsValid(&g_game_win)) {
        nwindowClose(&g_game_win);
    }
    __atomic_store_n(&g_o2n_gfx.window, NULL, __ATOMIC_RELEASE);
    return g_game_layer.initialized ? viCloseLayer(&g_game_layer) : 0;
}

void o2n_gfx_close_display(void)
{
    if (o2n_gfx_service_handle() && !o2n_gfx_stuck()) {
        uint32_t rc = o2n_gfx_run(close_display, NULL, 2000);
        if (rc) {
            O2N_INFO("gfx: display cleanup returned 0x%x", rc);
        }
    }
}

/* The default display libnx's window opened (app/Makefile wraps the open):
   a second open of it fails (vi 0x1272). */
static ViDisplay g_display;
Result __real_viOpenDisplay(const char *name, ViDisplay *d);
Result __wrap_viOpenDisplay(const char *name, ViDisplay *d)
{
    Result rc = __real_viOpenDisplay(name, d);
    if (R_SUCCEEDED(rc) && !g_display.initialized && !strcmp(name, "Default")) {
        g_display = *d;
    }
    return rc;
}

/* The default display's vsync event (vi 5202), got once and kept: the
   readable handle goes to *(uint32_t *)out. Service thread. */
uint32_t o2n_gfx_vsync_handle(void *out)
{
    static Event vsync;
    static Result got = 1;
    if (got != 0) {
        got = g_display.initialized ? 0 : viOpenDefaultDisplay(&g_display);
        if (R_SUCCEEDED(got)) {
            got = viGetDisplayVsyncEvent(&g_display, &vsync);
        }
        O2N_INFO("gfx: vi display %lu vsync event: 0x%x", (unsigned long)g_display.display_id,
                 got);
        if (R_FAILED(got)) {
            Result rc = got;
            got = 1;
            return rc;
        }
    }
    *(uint32_t *)out = vsync.revent;
    return 0;
}

static Result serve(uint32_t op, const uint64_t a[2])
{
    switch (op) {
    case O2N_GFX_OP_SHOW:
        return show((uint32_t)a[0], (uint32_t)a[1]);
    case O2N_GFX_OP_OPEN_LAYER:
        return open_game_layer();
    case O2N_GFX_OP_RUN:
        return ((O2nGfxFn)(uintptr_t)a[0])((void *)(uintptr_t)a[1]);
    default:
        O2N_ERR("gfx: unknown service operation %u", op);
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
}

static bool wait_bell(uint32_t bell, uint64_t ns)
{
    O2nSchedEv *e = __atomic_load_n(&g_o2n_sched_on, __ATOMIC_RELAXED)
                        ? o2n_sched_call(O2N_SCHED_IDLE, NULL, 0, 0)
                        : NULL;
    const bool rang = o2n_gfx_wait_bell(bell, ns);
    o2n_sched_done(e);
    return rang;
}

/* Requests and queued NVN work (o2n/gfx.h): a request is served once the
   work queued before it has run, so it sees every submit, fence and present
   the game made before it, but not later work; only a call whose answer
   that work cannot change goes first (o2n_nvn_serve_early). Queued
   work runs one call at a time, the waiting request looked at again after
   each. */
static void service_main(void *arg)
{
    (void)arg;
    const bool pinned = g_o2n_gate.service3 && !g_o2n_gate.core3;
    for (;;) {
        bool overlay = __atomic_load_n(&g_o2n_gfx.nvn_window, __ATOMIC_RELAXED) &&
                       g_o2n_gfx.overlay;
        uint32_t bell = o2n_gfx_bell();
        uint64_t a[2];
        uint32_t seq;
        uint32_t op = o2n_gfx_peek(a, &seq);
        if (__atomic_load_n(&g_o2n_stop.reason, __ATOMIC_ACQUIRE) == O2N_STOP_GPU_WAIT) {
            if (op != O2N_GFX_OP_NONE) {
                o2n_gfx_serve_done(MAKERESULT(Module_Kernel, KernelError_TimedOut));
            }
            return;
        }
        o2n_nvn_ts_serve(); /* after the bell: an ask that rings it is seen next round */
        if (op != O2N_GFX_OP_NONE && o2n_nvn_request_ready()) {
            o2n_gfx_serve_done(serve(op, a));
        } else if (op != O2N_GFX_OP_NONE && o2n_nvn_serve_early()) {
            /* answered */
        } else if (o2n_nvn_post_step()) {
            /* one queued call ran */
        } else if (op != O2N_GFX_OP_NONE) {
            o2n_gfx_serve_done(serve(op, a)); /* the queue ran dry meanwhile */
        } else if (o2n_nvn_presents_pending() || o2n_fg_watch()) {
            /* A present waits for an image, or a picture of frame
               generation for its GPU work: look again soon. */
            (void)wait_bell(bell, pinned ? NVN_PP_SLICE_NS / 2 : NVN_PP_SLICE_NS);
            continue;
        } else {
            bool ranges = o2n_nvn_range_reclaim_tick();
            if (!ranges && o2n_nvn_late_idle()) {
                continue;
            }
            if (!wait_bell(bell, overlay || ranges ? NVN_IDLE_NS : UINT64_MAX) && overlay) {
                o2n_nvn_idle();
            }
            continue;
        }
        if (__atomic_load_n(&g_o2n_stop.reason, __ATOMIC_ACQUIRE) == O2N_STOP_GPU_WAIT) {
            continue;
        }
        o2n_nvn_range_reclaim_tick();
        if (overlay) {
            o2n_nvn_idle(); /* a busy service thread must not hide a stall */
        }
    }
}

static uint32_t service_mask(void)
{
    if (g_o2n_gate.service3 && !g_o2n_gate.core3) {
        return 8;
    }
    return (g_o2n_gate.service3 ? 0xFu : 0x7u) & ~(1u << g_keep_off);
}

static int service_ideal(void)
{
    return g_o2n_gate.service3 ? 3 : g_keep_off == 2 ? 1 : 2;
}

void o2n_gfx_service_cores(void)
{
    static O2nCpuTable seen;
    static u64 last;
    const u64 now = armGetSystemTick();
    if (service_mask() == 8 || !o2n_gfx_service_handle() ||
        armTicksToNs(now - last) < SERVICE_LOOK_NS) {
        return;
    }
    uint32_t handles[O2N_GATE_MAX_THREADS];
    const uint32_t n = o2n_gate_threads(handles, O2N_GATE_MAX_THREADS);
    uint64_t work[3] = {0, 0, 0};
    o2n_cpu_begin(&seen);
    for (uint32_t i = 0; i < n; i++) {
        u64 tid = 0, cpu = 0, mask = 0;
        s32 ideal = 0;
        if (R_FAILED(svcGetThreadId(&tid, handles[i])) ||
            R_FAILED(svcGetInfo(&cpu, InfoType_ThreadTickCount, handles[i], UINT64_MAX)) ||
            R_FAILED(svcGetThreadCoreMask(&ideal, &mask, handles[i]))) {
            continue;
        }
        const uint64_t d = o2n_cpu_delta(&seen, tid, cpu);
        for (int c = 0; c < 3; c++) {
            work[c] += mask == 1u << c ? d : 0;
        }
    }
    const u64 span = now - last;
    const bool first = !last; /* the threads' whole time so far */
    last = now;
    const int off = first ? g_keep_off : o2n_tied_core(g_keep_off, work, span);
    if (off == g_keep_off) {
        return;
    }
    const int before = g_keep_off;
    g_keep_off = off;
    Result rc = svcSetThreadCoreMask(g_thread.handle, service_ideal(), service_mask());
    O2N_INFO("gfx: service thread off core %d now, not core %d (cores 0x%x, 0x%x): threads tied to "
             "the cores 0, 1 and 2 ran %u, %u and %u%% of the time",
             off, before, service_mask(), rc, (unsigned)(work[0] * 100 / span),
             (unsigned)(work[1] * 100 / span), (unsigned)(work[2] * 100 / span));
}

uint32_t o2n_gfx_service_handle(void)
{
    return __atomic_load_n(&g_o2n_gfx.ready, __ATOMIC_ACQUIRE) ? g_thread.handle : 0;
}

/* The transfer memory nvdrv gets at its Initialize: the GPU driver's memory
   for this process, the buffer a Switch 1 game passes to
   nv::InitializeGraphics (libnx: 8 MiB). The Switch 1 SDK calls it firmware
   memory: when nvdrv's GetStatus answers 0x1000 it stops the game with "Out
   of firmware memory, increase buffer passed to nv::InitializeGraphics".
   8 MiB is too little for games with many GPU memory blocks: new nvmap
   handles then fail with 0x1000 and the GPU driver's own process can stop,
   which takes the whole system down. Prefer the GPU arena for this process-lifetime allocation.
   o2n_nv_status reads what is left. */
#define O2N_NV_TRANSFERMEM (24u << 20)
#define LIBNX_NV_TRANSFERMEM (8u << 20)
u32 __nx_nv_transfermem_size = O2N_NV_TRANSFERMEM;

/* Override libnx's weak nv hook only. The graphics service holds its nv
   reference until exit. Closing the local transfer handle after Initialize
   does not release the driver's pages, so keep the slab allocated too. */
Result __nx_nv_create_tmem(TransferMemory *t, u32 *size, Permission perm)
{
    *size = __nx_nv_transfermem_size;
    void *storage = o2n_gpu_arena_alloc(0x1000, *size);
    if (storage) {
        memset(storage, 0, *size);
        Result rc = tmemCreateFromMemory(t, storage, *size, perm);
        if (R_SUCCEEDED(rc)) {
            O2N_INFO("gfx: nvdrv transfer memory in GPU arena (%u KiB)", *size >> 10);
            return rc;
        }
        o2n_gpu_arena_free(storage);
        o2n_gpu_arena_trim();
        O2N_ERR("gfx: nvdrv arena transfer memory failed 0x%x", rc);
    }
    return tmemCreate(t, *size, perm);
}

uint64_t o2n_gfx_start_heap(uint64_t *tmem, uint64_t *fb)
{
    /* framebufferCreate: rows padded to 64-byte GOBs, the height to blocks
       of 16 GOBs (128 lines), every buffer in one page-aligned block. */
    uint64_t row = ((uint64_t)FB_WIDTH * 4 + 63) & ~(uint64_t)63;
    uint64_t lines = ((uint64_t)FB_HEIGHT + 127) & ~(uint64_t)127;
    *fb = (FB_COUNT * row * lines + 0xFFF) & ~(uint64_t)0xFFF;
    *tmem = __nx_nv_transfermem_size;
    return *tmem + *fb;
}

/* The blocks o2n_gfx_keep_heap took, until libnx asks for their sizes. */
static void *g_kept[2];
static size_t g_kept_size[2];

bool o2n_gfx_keep_heap(void)
{
    uint64_t tmem, fb;
    o2n_gfx_start_heap(&tmem, &fb);
    void *a = memalign(0x1000, tmem);
    void *b = a ? memalign(0x1000, fb) : NULL;
    if (!b) {
        free(a);
        return false;
    }
    g_kept_size[0] = tmem;
    g_kept_size[1] = fb;
    __atomic_store_n(&g_kept[0], a, __ATOMIC_RELEASE);
    __atomic_store_n(&g_kept[1], b, __ATOMIC_RELEASE);
    return true;
}

bool o2n_gfx_heap_kept(void)
{
    return __atomic_load_n(&g_kept[0], __ATOMIC_ACQUIRE) &&
           __atomic_load_n(&g_kept[1], __ATOMIC_ACQUIRE);
}

/* libnx's page-aligned allocations (nvInitialize's transfer memory,
   framebufferCreate's buffers): a kept block of the size asked for, once;
   else the heap, as libnx's own does. */
void *__libnx_aligned_alloc(size_t alignment, size_t size)
{
    size = (size + alignment - 1) & ~(alignment - 1);
    for (int i = 0; i < 2; i++) {
        if (alignment <= 0x1000 && size == g_kept_size[i]) {
            void *p = __atomic_exchange_n(&g_kept[i], NULL, __ATOMIC_ACQ_REL);
            if (p) {
                return p;
            }
        }
    }
    return aligned_alloc(alignment, size);
}

/* A kept block libnx did not ask for (its fallback sizes) goes back. */
static void drop_kept(void)
{
    for (int i = 0; i < 2; i++) {
        free(__atomic_exchange_n(&g_kept[i], NULL, __ATOMIC_ACQ_REL));
    }
}

static O2nNvCache g_nv_cache = O2N_NV_CACHE_INIT;

static uint32_t nv_query(uint32_t sizes[4], uint32_t *nv_error)
{
    /* As the Switch 1 SDK reads it: 0x20 bytes of status, of which
       nv::GetGraphicsMemoryInfo passes on the first four words, then the nv
       error. */
    struct {
        uint32_t sizes[8];
        uint32_t error;
    } out = {0};
    Service *s = nvGetServiceSession();
    Result rc = s && serviceIsActive(s) ? serviceDispatchOut(s, 6, out)
                                        : MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    for (int i = 0; i < 4; i++) {
        sizes[i] = R_SUCCEEDED(rc) ? out.sizes[i] : 0;
    }
    *nv_error = R_SUCCEEDED(rc) ? out.error : 0;
    return rc;
}

/* A diagnostic or mandatory handle read may overlap an optional probe.
   Use its own result, but never let a late reply overwrite another reader. */
static uint32_t nv_status_read(uint32_t sizes[4], uint32_t *err, bool owner)
{
    uint32_t rc = nv_query(sizes, err);
    if (owner) {
        o2n_nv_probe_end(&g_nv_cache, (uint32_t)uptime_ms(), !rc,
                         *err == O2N_NV_OUT_OF_MEMORY ? 0 : sizes[0]);
    }
    return rc;
}

uint32_t o2n_nv_status(uint32_t sizes[4], uint32_t *nv_error)
{
    return nv_status_read(sizes, nv_error, o2n_nv_probe_begin(&g_nv_cache));
}

/* --- nvmap handles and GPU mappings (o2n/nvroom.h) --------------------------
 *
 * app/Makefile wraps libnx's nvMapCreate, nvMapClose, nvAddressSpaceMap,
 * nvAddressSpaceMapFixed and nvAddressSpaceUnmap, for every caller: deko3d's
 * memory blocks, virtual pools and image mappings of the runtime's own
 * (nvn_vpool.c), libnx's framebuffers. Each new handle reads GetStatus
 * first. Both mapping paths share a time- and burst-limited sample. Each
 * request respects its own floor, as nvdrv refuses one when its memory is used up
 * (0x235c, which every caller already takes as a failure), before that
 * memory runs out. Live counts for the log. Any thread. */
Result __real_nvMapCreate(NvMap *m, void *cpu_addr, u32 size, u32 align, NvKind kind,
                          bool is_cpu_cacheable);
void __real_nvMapClose(NvMap *m);
Result __real_nvAddressSpaceMap(NvAddressSpace *a, u32 nvmap_handle, bool is_gpu_cacheable,
                                NvKind kind, iova_t *iova_out);
Result __real_nvAddressSpaceMapFixed(NvAddressSpace *a, u32 nvmap_handle, bool is_gpu_cacheable,
                                     NvKind kind, iova_t iova);
Result __real_nvAddressSpaceUnmap(NvAddressSpace *a, iova_t iova);

static uint32_t g_nv_handles, g_nv_maps;   /* live */
static uint32_t g_nv_handles_peak, g_nv_maps_peak;
static uint32_t g_nv_refused;              /* handles and mappings refused under the floor */

#define NV_REFUSED_RC MAKERESULT(Module_LibnxNvidia, LibnxNvidiaError_SharedMemoryTooSmall)

static void nv_peak(uint32_t *peak, uint32_t n)
{
    uint32_t p = __atomic_load_n(peak, __ATOMIC_RELAXED);
    while (n > p && !__atomic_compare_exchange_n(peak, &p, n, true, __ATOMIC_RELAXED,
                                                 __ATOMIC_RELAXED)) {
    }
}

/* The thread that set what its next handles and mappings are for
   (o2n_nv_for), and that; 0: none (O2N_NV_FOR_ANY). */
static Handle g_nv_for_thread;
static int g_nv_for_what;
static uint32_t g_nv_refused_tex;

int o2n_nv_for(int what)
{
    const Handle me = threadGetCurHandle();
    const int was = __atomic_load_n(&g_nv_for_thread, __ATOMIC_RELAXED) == me ? g_nv_for_what
                                                                              : O2N_NV_FOR_ANY;
    g_nv_for_what = what;
    __atomic_store_n(&g_nv_for_thread, what == O2N_NV_FOR_ANY ? 0 : me, __ATOMIC_RELEASE);
    return was;
}

static int nv_for_now(void)
{
    Handle h = __atomic_load_n(&g_nv_for_thread, __ATOMIC_ACQUIRE);
    return h && h == threadGetCurHandle() ? g_nv_for_what : O2N_NV_FOR_ANY;
}

static int nv_level(int what, bool handle, bool mapping, uint32_t *free_bytes)
{
    O2nNvCache *c = &g_nv_cache;
    uint64_t sample = __atomic_load_n(&c->sample, __ATOMIC_ACQUIRE);
    uint32_t maps = __atomic_load_n(&c->maps, __ATOMIC_RELAXED);
    bool burst = false;
    if (!handle && __atomic_load_n(&c->reading, __ATOMIC_ACQUIRE)) {
        /* A reader resets the burst count before asking the driver. Do not
           treat that reset as new headroom while the old low sample is live. */
        if (o2n_nv_cached_bytes(sample) < O2N_NV_LOW_BYTES ||
            o2n_nv_cached_bytes(sample) == O2N_NV_UNKNOWN) {
            sample |= O2N_NV_STALE;
        }
    } else if (handle || o2n_nv_probe_due(sample, (uint32_t)uptime_ms(), maps, what, mapping, &burst)) {
        bool owner = o2n_nv_probe_begin(c);
        if (owner || handle) {
            if (!handle) {
                __atomic_add_fetch(&c->refreshes, 1, __ATOMIC_RELAXED);
                if (burst) {
                    __atomic_add_fetch(&c->bursts, 1, __ATOMIC_RELAXED);
                }
            }
            uint32_t sz[4], err;
            if (!nv_status_read(sz, &err, owner)) {
                sample = err == O2N_NV_OUT_OF_MEMORY ? 0 : sz[0];
            } else {
                sample = __atomic_load_n(&c->sample, __ATOMIC_ACQUIRE) | O2N_NV_STALE;
            }
        } else {
            /* Do not queue a second IPC or wait behind a paused reader. */
            sample = __atomic_load_n(&c->sample, __ATOMIC_ACQUIRE) | O2N_NV_STALE;
        }
    }
    *free_bytes = o2n_nv_cached_bytes(sample);
    int level = o2n_nv_cached_level(sample, what);
    if ((handle || mapping) && level < O2N_NV_ROOM_REFUSE) {
        __atomic_add_fetch(&c->maps, 1, __ATOMIC_RELAXED);
    }
    return level;
}

bool o2n_nv_room_low(void)
{
    uint32_t bytes;
    return nv_level(O2N_NV_FOR_ANY, false, false, &bytes) >= O2N_NV_ROOM_LOW;
}

static int g_nv_stopped;
static void nv_stop_low(const char *what);

/* Whether a new handle (read: GetStatus now) or mapping may be made. */
static bool nv_room(bool read, const char *why)
{
    const int what = nv_for_now();
    const bool tex = what == O2N_NV_FOR_TEXTURE;
    uint32_t bytes;
    int lv = nv_level(what, read, !read, &bytes);
    if (lv < O2N_NV_ROOM_REFUSE) {
        return true;
    }
    uint32_t n = __atomic_add_fetch(&g_nv_refused, 1, __ATOMIC_RELAXED);
    if (tex) {
        __atomic_add_fetch(&g_nv_refused_tex, 1, __ATOMIC_RELAXED);
    }
    if (n <= 4 || !(n & (n - 1))) {
        O2N_ERR("gfx: %s%s refused: GPU driver last free %ld KiB (-1 unknown), "
                "floor %lu KiB (%u nvmap handles and %u GPU "
                "mappings live; %u refused so far, %u of them for textures); what needs it is "
                "not drawn",
                why, tex ? " for a texture" : what == O2N_NV_FOR_SERVICE ? " for the service" : "",
                bytes == O2N_NV_UNKNOWN ? -1L : (long)(bytes >> 10),
                (unsigned long)(o2n_nv_floor(what) >> 10),
                __atomic_load_n(&g_nv_handles, __ATOMIC_RELAXED),
                __atomic_load_n(&g_nv_maps, __ATOMIC_RELAXED), n,
                __atomic_load_n(&g_nv_refused_tex, __ATOMIC_RELAXED));
    }
    if (lv == O2N_NV_ROOM_STOP) {
        nv_stop_low(why);
    }
    return false;
}

Result __wrap_nvMapCreate(NvMap *m, void *cpu_addr, u32 size, u32 align, NvKind kind,
                          bool is_cpu_cacheable)
{
    if (!m) {
        return NV_REFUSED_RC;
    }
    if (!nv_room(true, "a new nvmap handle")) {
        memset(m, 0, sizeof(*m));
        return NV_REFUSED_RC;
    }
    Result rc = __real_nvMapCreate(m, cpu_addr, size, align, kind, is_cpu_cacheable);
    if (R_SUCCEEDED(rc)) {
        nv_peak(&g_nv_handles_peak, __atomic_add_fetch(&g_nv_handles, 1, __ATOMIC_RELAXED));
    }
    return rc;
}

void __wrap_nvMapClose(NvMap *m)
{
    if (!m) {
        return;
    }
    if (m->has_init) {
        __atomic_sub_fetch(&g_nv_handles, 1, __ATOMIC_RELAXED);
    }
    __real_nvMapClose(m);
}

Result __wrap_nvAddressSpaceMap(NvAddressSpace *a, u32 nvmap_handle, bool is_gpu_cacheable,
                                NvKind kind, iova_t *iova_out)
{
    if (!iova_out) {
        return NV_REFUSED_RC;
    }
    *iova_out = 0;
    if (!a || !nv_room(false, "a new GPU mapping")) {
        return NV_REFUSED_RC;
    }
    Result rc = __real_nvAddressSpaceMap(a, nvmap_handle, is_gpu_cacheable, kind, iova_out);
    if (R_SUCCEEDED(rc)) {
        nv_peak(&g_nv_maps_peak, __atomic_add_fetch(&g_nv_maps, 1, __ATOMIC_RELAXED));
    }
    return rc;
}

Result __wrap_nvAddressSpaceMapFixed(NvAddressSpace *a, u32 nvmap_handle, bool is_gpu_cacheable,
                                     NvKind kind, iova_t iova)
{
    if (!a || !nv_room(false, "a new GPU mapping")) {
        return NV_REFUSED_RC;
    }
    Result rc = __real_nvAddressSpaceMapFixed(a, nvmap_handle, is_gpu_cacheable, kind, iova);
    if (R_SUCCEEDED(rc)) {
        nv_peak(&g_nv_maps_peak, __atomic_add_fetch(&g_nv_maps, 1, __ATOMIC_RELAXED));
    }
    return rc;
}

Result __wrap_nvAddressSpaceUnmap(NvAddressSpace *a, iova_t iova)
{
    Result rc = __real_nvAddressSpaceUnmap(a, iova);
    if (R_SUCCEEDED(rc) && __atomic_load_n(&g_nv_maps, __ATOMIC_RELAXED)) {
        __atomic_sub_fetch(&g_nv_maps, 1, __ATOMIC_RELAXED);
    }
    return rc;
}

void o2n_nv_status_text(char *buf, size_t cap)
{
    uint32_t sz[4], err;
    uint32_t rc = o2n_nv_status(sz, &err);
    if (rc) {
        snprintf(buf, cap, "nvdrv GetStatus failed: 0x%x", rc);
        return;
    }
    snprintf(buf, cap,
             "%u MiB, GetStatus %u/%u/%u/%u KiB%s; %u nvmap handles live (peak %u), %u GPU "
             "mappings live (peak %u), %u refused (%u textures below %u KiB, pools below "
             "%u KiB, service below %u KiB), cache probes %u (burst %u), query failures %u",
             __nx_nv_transfermem_size >> 20, sz[0] >> 10, sz[1] >> 10, sz[2] >> 10, sz[3] >> 10,
             err == O2N_NV_OUT_OF_MEMORY ? ", OUT OF MEMORY (0x1000)" : "",
             __atomic_load_n(&g_nv_handles, __ATOMIC_RELAXED),
             __atomic_load_n(&g_nv_handles_peak, __ATOMIC_RELAXED),
             __atomic_load_n(&g_nv_maps, __ATOMIC_RELAXED),
             __atomic_load_n(&g_nv_maps_peak, __ATOMIC_RELAXED),
             __atomic_load_n(&g_nv_refused, __ATOMIC_RELAXED),
             __atomic_load_n(&g_nv_refused_tex, __ATOMIC_RELAXED), O2N_NV_TEX_FLOOR_BYTES >> 10,
             O2N_NV_FLOOR_BYTES >> 10, O2N_NV_STOP_BYTES >> 10,
             __atomic_load_n(&g_nv_cache.refreshes, __ATOMIC_RELAXED),
             __atomic_load_n(&g_nv_cache.bursts, __ATOMIC_RELAXED),
             __atomic_load_n(&g_nv_cache.failures, __ATOMIC_RELAXED));
}

bool o2n_nv_out_of_memory(const char *what)
{
    if (__atomic_load_n(&g_nv_stopped, __ATOMIC_ACQUIRE)) {
        return true;
    }
    uint32_t sz[4], err;
    if (o2n_nv_status(sz, &err) != 0) {
        return false;
    }
    /* EVT213: nvdrv never set the error word while GetStatus read 0 KiB
       free and every new handle failed; free under O2N_NV_STOP_BYTES counts
       as used up too. */
    if (err != O2N_NV_OUT_OF_MEMORY && sz[0] >= O2N_NV_STOP_BYTES) {
        return false;
    }
    int expected = 0;
    if (__atomic_compare_exchange_n(&g_nv_stopped, &expected, 1, false, __ATOMIC_ACQ_REL,
                                    __ATOMIC_ACQUIRE)) {
        O2N_ERR("gfx: the GPU driver's memory for this process (%u MiB) is used up (GetStatus "
                "error 0x%x, %u/%u/%u/%u KiB; %u nvmap handles and %u GPU mappings live) after "
                "%s; the Switch 1 SDK stops a game here, and so does the runtime, before the "
                "GPU driver stops the whole system",
                __nx_nv_transfermem_size >> 20, err, sz[0] >> 10, sz[1] >> 10, sz[2] >> 10,
                sz[3] >> 10, __atomic_load_n(&g_nv_handles, __ATOMIC_RELAXED),
                __atomic_load_n(&g_nv_maps, __ATOMIC_RELAXED), what);
        o2n_gate_stop_what(O2N_STOP_GPU_MEMORY, err, sz[0], 0, "GPU driver memory used up");
    }
    return true;
}

static void nv_stop_low(const char *what)
{
    (void)o2n_nv_out_of_memory(what);
}

bool o2n_gfx_service_start(void)
{
    g_aruid = appletGetAppletResourceUserId();
    char heap[192];
    o2n_heap_text(heap, sizeof(heap), false);
    O2N_INFO("memory: runtime heap at the graphics start: %s", heap);
    /* References that keep nvdrv, nvmap and the fences open whatever happens
       to the framebuffers. */
    Result rc = nvInitialize();
    if (R_FAILED(rc) && __nx_nv_transfermem_size != LIBNX_NV_TRANSFERMEM) {
        O2N_ERR("gfx: nvdrv with %u MiB of transfer memory: 0x%x; trying libnx's %u MiB (the GPU "
                "driver may run out of it with many memory pools)",
                __nx_nv_transfermem_size >> 20, rc, LIBNX_NV_TRANSFERMEM >> 20);
        __nx_nv_transfermem_size = LIBNX_NV_TRANSFERMEM;
        rc = nvInitialize();
    }
    if (R_SUCCEEDED(rc)) {
        /* The Switch 1 SDK sends SetGraphicsFirmwareMemoryMarginEnabled(1)
           (command 13, 8 bytes in) right after Initialize and the applet
           resource user ID; libnx does not. The runtime sends what a
           Switch 1 game sends. */
        uint64_t on = 1;
        Result mrc = serviceDispatchIn(nvGetServiceSession(), 13, on);
        char st[224];
        o2n_nv_status_text(st, sizeof(st));
        O2N_INFO("gfx: nvdrv up; GPU driver memory %s; firmware memory margin on: 0x%x", st, mrc);
    }
    if (R_SUCCEEDED(rc)) {
        rc = nvMapInit();
    }
    if (R_SUCCEEDED(rc)) {
        rc = nvFenceInit();
    }
    if (R_FAILED(rc)) {
        drop_kept();
        O2N_ERR("gfx: nv services: 0x%x; no graphics", rc);
        return false;
    }
    drop_kept();
    g_keep_off = g_o2n_gate.main_core < 3 ? g_o2n_gate.main_core : 0;
    int priority = service_mask() == 8 ? SERVICE_PINNED_PRIORITY : SERVICE_PRIORITY;
    rc = threadCreate(&g_thread, service_main, NULL, NULL, SERVICE_STACK, priority,
                      service_ideal());
    if (R_FAILED(rc) && priority == SERVICE_PINNED_PRIORITY) {
        priority = SERVICE_PRIORITY;
        rc = threadCreate(&g_thread, service_main, NULL, NULL, SERVICE_STACK, priority,
                          service_ideal());
    }
    if (R_FAILED(rc) && g_o2n_gate.service3) {
        /* fourth_core: the kernel did not take core 3 (the process's mask
           allows it); the thread goes where it goes without the setting. */
        g_o2n_gate.service3 = false;
        O2N_ERR("gfx: service thread on core 3: 0x%x; it runs on core %d (fourth_core has no "
                "effect)",
                rc, service_ideal());
        rc = threadCreate(&g_thread, service_main, NULL, NULL, SERVICE_STACK, SERVICE_PRIORITY,
                          service_ideal());
    }
    if (R_SUCCEEDED(rc)) {
        Result mrc = svcSetThreadCoreMask(g_thread.handle, service_ideal(), service_mask());
        if (R_FAILED(mrc)) {
            O2N_ERR("gfx: service thread core mask 0x%x: 0x%x; it stays on core %d",
                    service_mask(), mrc, service_ideal());
        }
        rc = threadStart(&g_thread);
        if (R_FAILED(rc)) {
            threadClose(&g_thread);
        }
    }
    if (R_FAILED(rc)) {
        O2N_ERR("gfx: service thread: 0x%x; no graphics", rc);
        return false;
    }
    __atomic_store_n(&g_o2n_gfx.ready, true, __ATOMIC_RELEASE);
    O2N_INFO("gfx: aruid 0x%lx; %ux%u framebuffer x%u on the boot layer (%u bytes each), "
             "service thread up (priority %d, cores 0x%x, ideal core %d)",
             (unsigned long)g_aruid, FB_WIDTH, FB_HEIGHT, FB_COUNT, g_boot_fb.fb_size,
             priority, service_mask(), service_ideal());
    return true;
}
