#include <switch.h>

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/arena.h"
#include "o2n/config.h"
#include "o2n/gate.h"
#include "o2n/gfx.h"
#include "o2n/iface.h"
#include "o2n/ipc.h"
#include "o2n/log.h"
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
   above every game thread (the game uses 28..59) and may use all three
   cores; it blocks whenever it has no request. At the game's main thread
   priority (44) and on core 0 only, a spinning game thread could starve it.
   Ideal core 2: the game's main thread is on core 0. With fourth_core on or
   service (the 4th CPU core setting, whose default the profile gives;
   g_o2n_gate.service3) its ideal core is 3, where Horizon runs its system
   services. "on" allows migration to idle cores. "service" pins replay
   to core 3 at the NPDM priority ceiling and blocks on the work bell. */
#define SERVICE_STACK 0x20000
#define SERVICE_PRIORITY 26
#define SERVICE_PINNED_PRIORITY 24
#define SERVICE_CORE 2
#define SERVICE_CORE_MASK 0x7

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
                "system still has the old NSP's cached data (settings app: System, Home screen "
                "icons, then reboot)",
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
   runtime's window. Once NVN presents on it, it stays open: a game that
   closes its NVN window and makes another (SDL's GPU device does at start)
   gets the same layer's window again, whose buffers the swapchain's
   destruction released. A second layer for the applet is refused (vi). */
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
        o2n_nvn_ts_serve(); /* after the bell: an ask that rings it is seen next round */
        uint64_t a[2];
        uint32_t seq;
        uint32_t op = o2n_gfx_peek(a, &seq);
        if (op != O2N_GFX_OP_NONE && o2n_nvn_request_ready()) {
            o2n_gfx_serve_done(serve(op, a));
        } else if (op != O2N_GFX_OP_NONE && o2n_nvn_serve_early()) {
            /* answered */
        } else if (o2n_nvn_post_step()) {
            /* one queued call ran */
        } else if (op != O2N_GFX_OP_NONE) {
            o2n_gfx_serve_done(serve(op, a)); /* the queue ran dry meanwhile */
        } else if (o2n_nvn_presents_pending()) {
            (void)o2n_gfx_wait_bell(bell, pinned ? NVN_PP_SLICE_NS / 2 : NVN_PP_SLICE_NS);
            continue;
        } else {
            bool ranges = o2n_nvn_range_reclaim_tick();
            if (!o2n_gfx_wait_bell(bell, overlay || ranges ? NVN_IDLE_NS : UINT64_MAX) && overlay) {
                o2n_nvn_idle();
            }
            continue;
        }
        o2n_nvn_range_reclaim_tick();
        if (overlay) {
            o2n_nvn_idle(); /* a busy service thread must not hide a stall */
        }
    }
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

uint32_t o2n_nv_status(uint32_t sizes[4], uint32_t *nv_error)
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

void o2n_nv_status_text(char *buf, size_t cap)
{
    uint32_t sz[4], err;
    uint32_t rc = o2n_nv_status(sz, &err);
    if (rc) {
        snprintf(buf, cap, "nvdrv GetStatus failed: 0x%x", rc);
        return;
    }
    snprintf(buf, cap, "%u MiB, GetStatus %u/%u/%u/%u KiB%s", __nx_nv_transfermem_size >> 20,
             sz[0] >> 10, sz[1] >> 10, sz[2] >> 10, sz[3] >> 10,
             err == O2N_NV_OUT_OF_MEMORY ? ", OUT OF MEMORY (0x1000)" : "");
}

bool o2n_nv_out_of_memory(const char *what)
{
    uint32_t sz[4], err;
    if (o2n_nv_status(sz, &err) != 0 || err != O2N_NV_OUT_OF_MEMORY) {
        return false;
    }
    int expected = 0;
    static int stopped;
    if (__atomic_compare_exchange_n(&stopped, &expected, 1, false, __ATOMIC_ACQ_REL,
                                    __ATOMIC_ACQUIRE)) {
        O2N_ERR("gfx: the GPU driver's memory for this process (%u MiB) is used up (GetStatus "
                "0x1000, %u/%u/%u/%u KiB) after %s; the Switch 1 SDK stops a game here, and so "
                "does the runtime, before the GPU driver stops the whole system",
                __nx_nv_transfermem_size >> 20, sz[0] >> 10, sz[1] >> 10, sz[2] >> 10,
                sz[3] >> 10, what);
        o2n_gate_stop_what(O2N_STOP_GPU_MEMORY, err, sz[0], 0, "GPU driver memory used up");
    }
    return true;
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
        char st[96];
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
    int core = g_o2n_gate.service3 ? 3 : SERVICE_CORE;
    bool pinned = g_o2n_gate.service3 && !g_o2n_gate.core3;
    int priority = pinned ? SERVICE_PINNED_PRIORITY : SERVICE_PRIORITY;
    uint32_t mask = pinned ? 8 : g_o2n_gate.service3 ? 0xF : SERVICE_CORE_MASK;
    rc = threadCreate(&g_thread, service_main, NULL, NULL, SERVICE_STACK, priority, core);
    if (R_FAILED(rc) && pinned) {
        priority = SERVICE_PRIORITY;
        rc = threadCreate(&g_thread, service_main, NULL, NULL, SERVICE_STACK, priority, core);
    }
    if (R_FAILED(rc) && g_o2n_gate.service3) {
        /* fourth_core: the kernel did not take core 3 (the process's mask
           allows it); the thread goes where it goes without the setting. */
        O2N_ERR("gfx: service thread on core 3: 0x%x; it runs on core %d (fourth_core has no "
                "effect)",
                rc, SERVICE_CORE);
        g_o2n_gate.service3 = false;
        core = SERVICE_CORE;
        mask = SERVICE_CORE_MASK;
        rc = threadCreate(&g_thread, service_main, NULL, NULL, SERVICE_STACK, SERVICE_PRIORITY,
                          core);
    }
    if (R_SUCCEEDED(rc)) {
        /* -3: keep the ideal core when setting affinity. */
        Result mrc = svcSetThreadCoreMask(g_thread.handle, -3, mask);
        if (R_FAILED(mrc)) {
            O2N_ERR("gfx: service thread core mask 0x%x: 0x%x; it stays on core %d", mask, mrc,
                    core);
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
    O2N_INFO("gfx: service thread up (aruid 0x%lx, priority %d, cores 0x%x, ideal core %d)",
             (unsigned long)g_aruid, priority, mask, core);
    return true;
}
