#pragma once

#include <stddef.h>
#include <stdint.h>

/* Format the channel's re-readable notification and error information. */
void o2n_nvn_diag_channel(char *out, size_t size, const char *who,
                          uint32_t notification_result, uint32_t status,
                          uint32_t info32, uint32_t info16, uint32_t error_result,
                          uint32_t type, const uint32_t info[8]);

/* Format a decoded page fault, method error, or timeout. Returns zero for
   an unrecognized type. A page fault's address is returned through addr. */
int o2n_nvn_diag_error(char *out, size_t size, const char *who,
                       uint32_t type, const uint32_t info[8], uint64_t *addr);
