/* GPU workload runs on the same thread and queue as the console renderer. */
extern void o2n_lab_metric(const char *event, unsigned id, uint64_t bytes, uint32_t rc);

#define LAB_GPU_PAGE 65536u
#define LAB_GPU_MAX_POOLS 1700u
#define LAB_GPU_RESERVE (40ull << 20)
#define LAB_TARGET (1u << 20)
#define LAB_CODE (512u << 10)
#define LAB_WORK (LAB_TARGET + LAB_CODE + LAB_GPU_PAGE)
static uint32_t preview[256 * 256] __attribute__((aligned(4096)));
static unsigned preview_size;

static void overlay_city(void)
{
    for (unsigned y = 0; y < preview_size; y++)
        memcpy(pixels + (y + 32) * W + W - 288, preview + y * preview_size, preview_size * 4);
}

static struct {
    void (*submit)(NvnQueue *, int, const uint64_t *);
    bool (*cmd_init)(O2nNvnCmd *, void *);
    void (*cmd_fini)(O2nNvnCmd *);
    void (*cmd_mem)(O2nNvnCmd *, const NvnPool *, int64_t, size_t);
    void (*ctl_mem)(O2nNvnCmd *, void *, size_t);
    void (*begin)(O2nNvnCmd *);
    uint64_t (*end)(O2nNvnCmd *);
    void (*targets)(O2nNvnCmd *, int, const NvnTex *const *, const NvnView *const *,
                    const NvnTex *, const NvnView *);
    void (*scissor)(O2nNvnCmd *, int, int, int, int);
    void (*clear)(O2nNvnCmd *, int, const float *, int);
    void (*read)(const NvnTex *, const NvnView *, const NvnCopyRegion *, void *);
    bool (*program_init)(NvnProg *, void *);
    void (*program_fini)(NvnProg *);
    bool (*shaders)(NvnProg *, int, const NvnShaderData *);
    void (*viewport)(O2nNvnCmd *, int, int, int, int);
    void (*bind)(O2nNvnCmd *, const NvnProg *, int);
    void (*draw_arrays)(O2nNvnCmd *, int, int, int);
    NvnProg prog;
    bool program_open;
    unsigned ctl[18];
    uint8_t *arena;
    NvnPool work;
    void *work_mem;
    void *control;
    struct { NvnPool pool; void *mem; } slots[LAB_GPU_MAX_POOLS];
    unsigned live, cursor, created, clears, checks;
    bool active, work_open;
} lab_gpu;

void o2n_lab_gpu_stop(void)
{
    if (lab_gpu.active) QueueFinish(&queue);
    preview_size = 0;
    if (lab_gpu.program_open) lab_gpu.program_fini(&lab_gpu.prog);
    for (unsigned i = 0; i < LAB_GPU_MAX_POOLS; i++) {
        if (lab_gpu.slots[i].mem) {
            MemoryPoolFinalize(&lab_gpu.slots[i].pool);
            lab_gpu.live--;
            lab_gpu.slots[i].mem = NULL;
        }
    }
    if (lab_gpu.work_open) MemoryPoolFinalize(&lab_gpu.work);
    free(lab_gpu.arena);
    free(lab_gpu.work_mem);
    free(lab_gpu.control);
    if (lab_gpu.active)
        o2n_lab_metric("gpu_stop", lab_gpu.clears, lab_gpu.checks, lab_gpu.live);
    memset(&lab_gpu, 0, sizeof(lab_gpu));
}

bool o2n_lab_gpu_start(void)
{
    if (lab_gpu.active) return true;
    if (!ready) return false;
    void *(*get)(const void *, const char *) = nvnBootstrapLoader("nvnDeviceGetProcAddress");
    if (!get) return false;
#define LAB_BIND(field, name) do { if (!(lab_gpu.field = get(NULL, "nvn" name))) goto fail; } while (0)
    LAB_BIND(submit, "QueueSubmitCommands");
    LAB_BIND(cmd_init, "CommandBufferInitialize");
    LAB_BIND(cmd_fini, "CommandBufferFinalize");
    LAB_BIND(cmd_mem, "CommandBufferAddCommandMemory");
    LAB_BIND(ctl_mem, "CommandBufferAddControlMemory");
    LAB_BIND(begin, "CommandBufferBeginRecording");
    LAB_BIND(end, "CommandBufferEndRecording");
    LAB_BIND(targets, "CommandBufferSetRenderTargets");
    LAB_BIND(scissor, "CommandBufferSetScissor");
    LAB_BIND(clear, "CommandBufferClearColor");
    LAB_BIND(read, "TextureReadTexels");
    LAB_BIND(program_init, "ProgramInitialize");
    LAB_BIND(program_fini, "ProgramFinalize");
    LAB_BIND(shaders, "ProgramSetShaders");
    LAB_BIND(viewport, "CommandBufferSetViewport");
    LAB_BIND(bind, "CommandBufferBindProgram");
    LAB_BIND(draw_arrays, "CommandBufferDrawArrays");
#undef LAB_BIND
    lab_gpu.arena = memalign(LAB_GPU_PAGE, LAB_GPU_MAX_POOLS * LAB_GPU_PAGE);
    if (!lab_gpu.arena) goto fail;
    lab_gpu.work_mem = memalign(LAB_GPU_PAGE, LAB_WORK);
    lab_gpu.control = memalign(8, LAB_GPU_PAGE);
    if (!lab_gpu.work_mem || !lab_gpu.control) goto fail;
    memset(lab_gpu.work_mem, 0, LAB_WORK);
    if (!o2n_lab_pool_open(&lab_gpu.work, lab_gpu.work_mem, LAB_WORK)) goto fail;
    lab_gpu.work_open = true;
    if (!lab_gpu.program_init(&lab_gpu.prog, &dev)) goto fail;
    lab_gpu.program_open = true;
    lab_gpu.ctl[0] = 0x98761234;
    lab_gpu.ctl[1] = 0xc9;
    lab_gpu.ctl[12] = sizeof(lab_gpu.ctl);
    lab_gpu.ctl[16] = lab_gpu.ctl[17] = 256;
    for (unsigned i = 0; i < 2048; i++) {
        uint32_t *code = (uint32_t *)((uint8_t *)lab_gpu.work_mem + LAB_TARGET + i * 256);
        code[0] = 0x3342414c;
        code[1] = i;
    }
    lab_gpu.active = true;
    o2n_lab_metric("gpu_start", 0, LAB_WORK, 0);
    return true;
fail:
    o2n_lab_metric("gpu_start_fail", 0, 0, 1);
    o2n_lab_gpu_stop();
    return false;
}

bool o2n_lab_gpu_step(unsigned sec, bool new_second, uint64_t free_bytes)
{
    if (!lab_gpu.active || !ready) return false;
    /* Backing is reserved in one aligned arena. Slot order spreads holes. */
    unsigned goal = sec < 20 ? 100 : sec < 45 ? 500 : sec < 75 ? 1000 : LAB_GPU_MAX_POOLS;
    unsigned batch = lab_gpu.live < goal ? 4 : new_second ? 16 : 0;
    for (unsigned j = 0; j < batch; j++) {
        unsigned slot = (lab_gpu.cursor++ * 73u) % LAB_GPU_MAX_POOLS;
        if (lab_gpu.slots[slot].mem) {
            MemoryPoolFinalize(&lab_gpu.slots[slot].pool);
            lab_gpu.slots[slot].mem = NULL;
            lab_gpu.live--;
        }
        if (free_bytes <= LAB_GPU_RESERVE + LAB_GPU_PAGE) break;
        void *p = lab_gpu.arena + slot * LAB_GPU_PAGE;
        memset(p, slot, LAB_GPU_PAGE);
        if (!o2n_lab_pool_open(&lab_gpu.slots[slot].pool, p, LAB_GPU_PAGE)) {
            o2n_lab_metric("gpu_pool_fail", slot, LAB_GPU_PAGE, 1);
            break;
        }
        free_bytes -= LAB_GPU_PAGE;
        lab_gpu.slots[slot].mem = p;
        lab_gpu.live++;
        lab_gpu.created++;
    }
    unsigned pair = lab_gpu.clears % 1024;
    uint64_t addr = MemoryPoolGetBufferAddress(&lab_gpu.work) + LAB_TARGET + pair * 512;
    NvnShaderData shaders[2] = {{addr, lab_gpu.ctl}, {addr + 256, lab_gpu.ctl}};
    if (!lab_gpu.shaders(&lab_gpu.prog, 2, shaders)) {
        o2n_lab_metric("shader_error", pair, 0, 1);
        return false;
    }
    unsigned size = 64u << ((sec / 5) % 3);
    NvnTexBuilder b = {.dev = &dev};
    TextureBuilderSetDefaults(&b);
    b.width = size;
    b.height = size;
    b.format = NVN_FORMAT_RGBA8;
    b.pool = &lab_gpu.work;
    b.off = 0;
    size_t bytes = TextureBuilderGetStorageSize(&b);
    size_t align = TextureBuilderGetStorageAlignment(&b);
    if (!bytes || bytes > LAB_TARGET || !align || align > LAB_GPU_PAGE) {
        o2n_lab_metric("gpu_texture_fail", sec, bytes, 1);
        return false;
    }
    NvnTex tex = {0};
    if (!TextureInitialize(&tex, &b)) {
        o2n_lab_metric("gpu_texture_fail", sec, bytes, 2);
        return false;
    }
    O2nNvnCmd cmd = {0};
    if (!lab_gpu.cmd_init(&cmd, &dev)) {
        TextureFinalize(&tex);
        o2n_lab_metric("gpu_cmd_fail", sec, 0, 1);
        return false;
    }
    lab_gpu.cmd_mem(&cmd, &lab_gpu.work, LAB_TARGET + LAB_CODE, LAB_GPU_PAGE);
    lab_gpu.ctl_mem(&cmd, lab_gpu.control, LAB_GPU_PAGE);
    lab_gpu.begin(&cmd);
    const NvnTex *targets[] = {&tex};
    const float color[] = {(sec & 1) ? 1.0f : 0.0f, 0.0f, 0.0f, 1.0f};
    lab_gpu.targets(&cmd, 1, targets, NULL, NULL, NULL);
    lab_gpu.scissor(&cmd, 0, 0, size, size);
    lab_gpu.viewport(&cmd, 0, 0, size, size);
    lab_gpu.clear(&cmd, 0, color, 15);
    lab_gpu.bind(&cmd, &lab_gpu.prog, 3);
    lab_gpu.draw_arrays(&cmd, 4, (pair % 64) * 18435, 18435);
    uint64_t handle = lab_gpu.end(&cmd);
    if (handle) lab_gpu.submit(&queue, 1, &handle);
    QueueFinish(&queue);
    const NvnCopyRegion region = {0, 0, 0, size, size, 1};
    unsigned mid = (size + 1) * (size / 2);
    preview[mid] = 0;
    if (handle) lab_gpu.read(&tex, NULL, &region, preview);
    preview_size = size;
    uint32_t pixel = preview[mid];
    bool ok = handle && pixel == 0xff00ff00u;
    lab_gpu.clears++;
    lab_gpu.checks++;
    if (new_second) o2n_lab_metric("gpu_pools", lab_gpu.live, (uint64_t)lab_gpu.created, ok ? 0 : 1);
    o2n_lab_metric("draw_check", pair, size, !ok);
    if (!ok) o2n_lab_metric("gpu_read_fail", sec, pixel, handle ? 1 : 2);
    lab_gpu.cmd_fini(&cmd);
    TextureFinalize(&tex);
    return ok;
}
