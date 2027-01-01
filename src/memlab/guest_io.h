#pragma once
#include <stdbool.h>
#include <stdint.h>

uint64_t o2n_lab_io_bytes(unsigned lane);

bool o2n_lab_io_start(void);
bool o2n_lab_io_step(unsigned sec);
bool o2n_lab_io_stop(void);
