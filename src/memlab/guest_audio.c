#include "guest_audio.h"

#include <malloc.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

extern void o2n_lab_metric(const char *event, unsigned id, uint64_t bytes, uint32_t rc);

#define MIB (1024u * 1024u)
#define AUDIO_BUFFER_BYTES 0x2000u
#define AUDIO_BUFFER_COUNT 4u
#define SOURCE_BYTES (250u * MIB)

static const unsigned budgets[] = {250, 192, 160, 128};
static AudioDriver driver;
static AudioDriverWaveBuf waves[AUDIO_BUFFER_COUNT];
static Thread worker;
static uint8_t *source;
static uint8_t *audio_mem;
static atomic_bool running;
static atomic_uint budget_bytes;
static atomic_uint worker_error;
static atomic_uint drops;
static atomic_ullong streamed;
static bool renderer_open, driver_open, thread_created, thread_started;
static unsigned last_budget = 4;
static uint32_t reported_error, reported_drops;

static void audio_worker(void *arg)
{
    size_t cursor = 0;
    (void)arg;
    while (atomic_load(&running)) {
        Result rc = audrvUpdate(&driver);
        if (R_FAILED(rc)) {
            atomic_store(&worker_error, rc);
            break;
        }
        atomic_store(&drops, audrvVoiceGetVoiceDropsCount(&driver, 0));
        for (unsigned i = 0; i < AUDIO_BUFFER_COUNT; ++i) {
            if (waves[i].state != AudioDriverWaveBufState_Free &&
                waves[i].state != AudioDriverWaveBufState_Done)
                continue;
            size_t budget = atomic_load(&budget_bytes);
            if (cursor + AUDIO_BUFFER_BYTES > budget)
                cursor = 0;
            memcpy(audio_mem + i * AUDIO_BUFFER_BYTES, source + cursor, AUDIO_BUFFER_BYTES);
            armDCacheFlush(audio_mem + i * AUDIO_BUFFER_BYTES, AUDIO_BUFFER_BYTES);
            /* Visit distant parts of the selected range during short runs. */
            cursor = (cursor + 127u * AUDIO_BUFFER_BYTES) % budget;
            atomic_fetch_add(&streamed, AUDIO_BUFFER_BYTES);
            if (!audrvVoiceAddWaveBuf(&driver, 0, &waves[i])) {
                atomic_store(&worker_error, UINT32_MAX);
                atomic_store(&running, false);
                break;
            }
        }
        svcSleepThread(5000000);
    }
    atomic_store(&running, false);
}

void o2n_lab_audio_stop(void)
{
    atomic_store(&running, false);
    if (thread_started) {
        threadWaitForExit(&worker);
        thread_started = false;
        uint32_t error = atomic_load(&worker_error);
        uint32_t count = atomic_load(&drops);
        if (error && error != reported_error)
            o2n_lab_metric("audio_worker_error", 0, atomic_load(&streamed), error);
        if (count != reported_drops)
            o2n_lab_metric("audio_voice_drops", 0, atomic_load(&streamed), count);
    }
    if (thread_created) {
        threadClose(&worker);
        thread_created = false;
    }
    if (renderer_open)
        audrenStopAudioRenderer();
    if (driver_open) {
        audrvClose(&driver);
        driver_open = false;
    }
    if (renderer_open) {
        audrenExit();
        renderer_open = false;
    }
    free(audio_mem);
    free(source);
    audio_mem = NULL;
    source = NULL;
}

bool o2n_lab_audio_start(void)
{
    AudioRendererConfig config = {
        .output_rate = AudioRendererOutputRate_48kHz,
        .num_voices = 1, .num_effects = 0, .num_sinks = 1,
        .num_mix_objs = 1, .num_mix_buffers = 2,
    };
    const u8 channels[] = {0, 1};
    Result rc = 0;
    uint32_t random = 0x8b8b8b8bu;
    if (source || renderer_open || thread_created)
        return false;
    last_budget = 4;
    reported_error = reported_drops = 0;
    atomic_store(&worker_error, 0);
    atomic_store(&drops, 0);
    atomic_store(&streamed, 0);
    atomic_store(&budget_bytes, SOURCE_BYTES);
    source = malloc(SOURCE_BYTES);
    audio_mem = memalign(AUDREN_MEMPOOL_ALIGNMENT, AUDIO_BUFFER_COUNT * AUDIO_BUFFER_BYTES);
    if (!source || !audio_mem) {
        o2n_lab_metric("audio_alloc_error", 0, SOURCE_BYTES, 0);
        goto fail;
    }
    /* Quiet deterministic broadband noise; no copyrighted source material. */
    for (size_t i = 0; i < SOURCE_BYTES / sizeof(int16_t); ++i) {
        random ^= random << 13;
        random ^= random >> 17;
        random ^= random << 5;
        ((int16_t *)source)[i] = (int16_t)((int)(random & 511u) - 256);
    }
    memset(audio_mem, 0, AUDIO_BUFFER_COUNT * AUDIO_BUFFER_BYTES);
    rc = audrenInitialize(&config);
    if (R_FAILED(rc)) goto fail;
    renderer_open = true;
    rc = audrvCreate(&driver, &config, 2);
    if (R_FAILED(rc)) goto fail;
    driver_open = true;
    int pool = audrvMemPoolAdd(&driver, audio_mem, AUDIO_BUFFER_COUNT * AUDIO_BUFFER_BYTES);
    if (pool < 0 || !audrvMemPoolAttach(&driver, pool) ||
        !audrvVoiceInit(&driver, 0, 1, PcmFormat_Int16, 48000) ||
        audrvDeviceSinkAdd(&driver, AUDREN_DEFAULT_DEVICE_NAME, 2, channels) < 0) {
        rc = UINT32_MAX;
        goto fail;
    }
    audrvVoiceSetDestinationMix(&driver, 0, AUDREN_FINAL_MIX_ID);
    audrvVoiceSetMixFactor(&driver, 0, 1.0f, 0, 0);
    audrvVoiceSetMixFactor(&driver, 0, 1.0f, 0, 1);
    for (unsigned i = 0; i < AUDIO_BUFFER_COUNT; ++i) {
        memset(&waves[i], 0, sizeof(waves[i]));
        waves[i].data_raw = audio_mem + i * AUDIO_BUFFER_BYTES;
        waves[i].size = AUDIO_BUFFER_BYTES;
        waves[i].end_sample_offset = AUDIO_BUFFER_BYTES / sizeof(int16_t);
    }
    audrvVoiceStart(&driver, 0);
    rc = audrvUpdate(&driver);
    if (R_FAILED(rc)) goto fail;
    rc = audrenStartAudioRenderer();
    if (R_FAILED(rc)) goto fail;
    atomic_store(&running, true);
    rc = threadCreate(&worker, audio_worker, NULL, NULL, 0x10000, 0x2c, -2);
    if (R_FAILED(rc)) goto fail;
    thread_created = true;
    rc = threadStart(&worker);
    if (R_FAILED(rc)) goto fail;
    thread_started = true;
    o2n_lab_metric("audio_start", 0, SOURCE_BYTES, 0);
    return true;
fail:
    o2n_lab_metric("audio_start_error", 0, 0, rc);
    o2n_lab_audio_stop();
    return false;
}

uint64_t o2n_lab_audio_bytes(void)
{
    return atomic_load(&streamed);
}

bool o2n_lab_audio_step(unsigned sec)
{
    if (!thread_started) return false;
    unsigned index = (sec / 30u) % 4u;
    unsigned bytes = budgets[index] * MIB;
    atomic_store(&budget_bytes, bytes);
    if (index != last_budget) {
        o2n_lab_metric("audio_budget", index, bytes, 0);
        last_budget = index;
    }
    uint32_t error = atomic_load(&worker_error);
    uint32_t count = atomic_load(&drops);
    if (error && error != reported_error) {
        o2n_lab_metric("audio_worker_error", 0, atomic_load(&streamed), error);
        reported_error = error;
    }
    if (count != reported_drops) {
        o2n_lab_metric("audio_voice_drops", 0, atomic_load(&streamed), count);
        reported_drops = count;
    }
    o2n_lab_metric("audio_streamed", index, atomic_load(&streamed), 0);
    return atomic_load(&running) && !error;
}
