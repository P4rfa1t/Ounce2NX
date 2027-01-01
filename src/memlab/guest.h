#pragma once
#include "o2n/nvn_abi.h"

bool o2n_lab_video_ready(void);
unsigned o2n_lab_frames(void);
bool o2n_lab_pool_open(NvnPool *pool, void *addr, size_t size);
void o2n_lab_pool_close(NvnPool *pool);
bool o2n_lab_gpu_start(void);
bool o2n_lab_gpu_step(unsigned sec, bool new_second, uint64_t free_bytes);
void o2n_lab_gpu_stop(void);
