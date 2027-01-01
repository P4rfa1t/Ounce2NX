/* This module is linked into the guest only. O2N resolves the single exported
 * bootstrap function at load time, exactly as for a game's graphics imports. */
#include <switch.h>
#include <malloc.h>
#include <string.h>
#include "guest.h"
#include "o2n/nvn_cmd.h"

/* A second libnx VI window would contend with the runtime's managed layer. */
void __wrap___nx_win_init(void) {}
void __wrap___nx_win_exit(void) {}

__attribute__((noipa, visibility("default"))) void *nvnBootstrapLoader(const char *name)
{
    (void)name;
    return NULL;
}

#define W 1280
#define H 720
#define FUNCTIONS(X) \
    X(void, DeviceBuilderSetDefaults, NvnDevBuilder *) \
    X(bool, DeviceInitialize, NvnDev *, const NvnDevBuilder *) \
    X(void, DeviceFinalize, NvnDev *) \
    X(void, QueueBuilderSetDefaults, NvnQueueBuilder *) \
    X(bool, QueueInitialize, NvnQueue *, const NvnQueueBuilder *) \
    X(void, QueueFinish, NvnQueue *) \
    X(void, QueueFinalize, NvnQueue *) \
    X(void, QueuePresentTexture, NvnQueue *, NvnWin *, int) \
    X(bool, MemoryPoolInitialize, NvnPool *, const NvnPoolBuilder *) \
    X(uint64_t, MemoryPoolGetBufferAddress, const NvnPool *) \
    X(void, MemoryPoolFinalize, NvnPool *) \
    X(void, TextureBuilderSetDefaults, NvnTexBuilder *) \
    X(size_t, TextureBuilderGetStorageSize, const NvnTexBuilder *) \
    X(size_t, TextureBuilderGetStorageAlignment, const NvnTexBuilder *) \
    X(bool, TextureInitialize, NvnTex *, const NvnTexBuilder *) \
    X(void, TextureWriteTexels, const NvnTex *, const NvnView *, const NvnCopyRegion *, const void *) \
    X(void, TextureFinalize, NvnTex *) \
    X(bool, WindowInitialize, NvnWin *, const NvnWinBuilder *) \
    X(int, WindowAcquireTexture, NvnWin *, NvnSync *, int *) \
    X(void, WindowFinalize, NvnWin *) \
    X(bool, SyncInitialize, NvnSync *, void *) \
    X(int, SyncWait, const NvnSync *, uint64_t) \
    X(void, SyncFinalize, NvnSync *)
#define DECLARE(type, name, ...) static type (*name)(__VA_ARGS__);
FUNCTIONS(DECLARE)

static NvnDev dev;
static NvnQueue queue;
static NvnPool pool;
static NvnWin win;
static NvnSync sync_obj;
static NvnTex textures[2];
static void *storage;
static uint32_t pixels[W * H] __attribute__((aligned(4096)));
static bool ready;
static unsigned frames;

bool o2n_lab_video_ready(void) { return ready; }
unsigned o2n_lab_frames(void) { return frames; }

bool o2n_lab_pool_open(NvnPool *p, void *addr, size_t size)
{
    NvnPoolBuilder b = {.dev = &dev, .mem = addr, .size = size,
                        .flags = NVN_POOL_CPU_CACHED | NVN_POOL_GPU_CACHED};
    if (!MemoryPoolInitialize(p, &b)) return false;
    if (MemoryPoolGetBufferAddress(p)) return true;
    MemoryPoolFinalize(p);
    return false;
}

void o2n_lab_pool_close(NvnPool *p) { MemoryPoolFinalize(p); }

static bool init(PrintConsole *con)
{
    (void)con;
    void *(*get)(const void *, const char *) = nvnBootstrapLoader("nvnDeviceGetProcAddress");
    if (!get) return false;
#define BIND(type, name, ...) if (!(name = get(NULL, "nvn" #name))) return false;
    FUNCTIONS(BIND)
    NvnDevBuilder db = {0};
    DeviceBuilderSetDefaults(&db);
    if (!DeviceInitialize(&dev, &db)) return false;
    NvnQueueBuilder qb = {0};
    QueueBuilderSetDefaults(&qb);
    qb.dev = &dev;
    if (!QueueInitialize(&queue, &qb) || !SyncInitialize(&sync_obj, &dev)) return false;
    NvnTexBuilder b = {.dev = &dev};
    TextureBuilderSetDefaults(&b);
    b.width = W;
    b.height = H;
    b.flags = NVN_TEX_DISPLAY;
    b.format = NVN_FORMAT_RGBA8;
    size_t size = TextureBuilderGetStorageSize(&b), align = TextureBuilderGetStorageAlignment(&b);
    if (!size || size > (12u << 20) || !align || align > (1u << 20) || (align & (align - 1))) return false;
    if (align < 65536) align = 65536;
    size = (size + align - 1) & ~(align - 1);
    storage = memalign(align, 2 * size);
    if (!storage) return false;
    memset(storage, 0, 2 * size);
    if (!o2n_lab_pool_open(&pool, storage, 2 * size)) return false;
    b.pool = &pool;
    NvnWinBuilder wb = {.dev = &dev, .ntex = 2, .interval = 1};
    for (unsigned i = 0; i < 2; i++) {
        b.off = i * size;
        if (!TextureInitialize(&textures[i], &b)) return false;
        wb.tex[i] = &textures[i];
    }
    ready = WindowInitialize(&win, &wb);
    return ready;
}

static void draw(PrintConsole *con, int x, int y, int c)
{
    if ((unsigned)x >= W / 16 || (unsigned)y >= H / 16 || (unsigned)c >= 256) return;
    const uint16_t *glyph = (const uint16_t *)con->font.gfx + c * 16;
    for (int row = 0; row < 16; row++) {
        /* The guest uses NVN's lower-left origin. libnx counts scanlines
         * from the top, including the individual rows within a glyph. */
        unsigned line = H - 1 - (y * 16 + row);
        uint32_t *p = pixels + line * W + x * 16;
        for (int col = 0; col < 16; col++)
            p[col] = glyph[row] & (0x8000u >> col) ? (y < 3 ? 0xffcce274u : 0xfff5f2e6u) : 0xff29190du;
    }
}

static void scroll(PrintConsole *con)
{
    (void)con;
    /* Logical up moves toward higher addresses in the upload image. */
    memmove(pixels + W * 16, pixels, (H - 16) * W * sizeof(*pixels));
    for (unsigned i = 0; i < W * 16; i++) pixels[i] = 0xff29190du;
}

static void overlay_city(void);

static void present(PrintConsole *con)
{
    (void)con;
    if (!ready) return;
    int idx = -1;
    if (WindowAcquireTexture(&win, &sync_obj, &idx) || (unsigned)idx >= 2 ||
        (unsigned)SyncWait(&sync_obj, 2000000000ull) > NVN_SYNC_CONDITION_SATISFIED) {
        ready = false;
        return;
    }
    const NvnCopyRegion region = {0, 0, 0, W, H, 1};
    overlay_city();
    TextureWriteTexels(&textures[idx], NULL, &region, pixels);
    QueuePresentTexture(&queue, &win, idx);
    frames++;
}

static void shutdown_video(PrintConsole *con)
{
    (void)con;
    if (!ready) return;
    o2n_lab_gpu_stop();
    QueueFinish(&queue);
    WindowFinalize(&win);
    SyncFinalize(&sync_obj);
    for (unsigned i = 0; i < 2; i++) TextureFinalize(&textures[i]);
    MemoryPoolFinalize(&pool);
    QueueFinalize(&queue);
    DeviceFinalize(&dev);
    free(storage);
    ready = false;
}

#include "guest_gpu.inc"

ConsoleRenderer *getDefaultConsoleRenderer(void)
{
    static ConsoleRenderer renderer = {init, shutdown_video, draw, scroll, present};
    return &renderer;
}
