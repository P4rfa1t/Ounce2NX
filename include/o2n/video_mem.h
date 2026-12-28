#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Virtual reservation only. Each live allocation has its own physical map. */
#define O2N_VIDEO_SIDE_SIZE (256ULL << 20)

/* Called at boot before the decoder workers or game threads can run. */
bool o2n_video_mem_init(uint64_t base);

/* CPU-only video buffers. A spin lock and raw SVCs make these safe on game
   threads. Allocations are 64 KiB aligned. Free returns false for a pointer
   outside the range so decoder workers can also use their newlib heap. */
void *o2n_video_mem_alloc(size_t size);
bool o2n_video_mem_free(void *p);
/* H.264 output buffers only. Successful put transfers ownership to the
   cache. Take returns a live allocation; sweep evicts expired entries or
   all entries on pressure. Times are monotonic nanoseconds. */
#define O2N_VIDEO_WARM_TTL_NS 12000000000ull
#define O2N_VIDEO_WARM_COUNT 3
#define O2N_VIDEO_WARM_BYTES (9u << 20)
bool o2n_video_mem_warm_put(void *p, uint64_t now);
void *o2n_video_mem_warm_take(size_t size, uint64_t now);
size_t o2n_video_mem_warm_sweep(uint64_t now, bool pressure);
bool o2n_video_mem_warm_pending(void);

void o2n_video_mem_report(const char *who);
