#pragma once

#include <stdlib.h>

#ifdef _WIN32
#include <malloc.h>
#define o2n_aligned_alloc(alignment, size) _aligned_malloc(size, alignment)
#define o2n_aligned_free _aligned_free
#else
#define o2n_aligned_alloc aligned_alloc
#define o2n_aligned_free free
#endif
