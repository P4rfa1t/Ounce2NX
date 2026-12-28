#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nvn_diagnostics.h"

int main(void)
{
    uint32_t info[8] = {0x105, 0xab, 0x12345678, 2, 0x45, 6, 7, 8};
    char line[512];
    uint64_t addr = 0;
    o2n_nvn_diag_channel(line, sizeof(line), "queue 1", 1, 2, 3, 4, 5, 1, info);
    assert(strcmp(line, "NVN: queue 1: the GPU channel failed: notification 0x1 (status 0x2, info32 3, info16 4), error 0x5 type 1 info 00000105 000000ab 12345678 00000002 00000045 00000006 00000007 00000008") == 0);
    assert(o2n_nvn_diag_error(line, sizeof(line), "queue 1", 1, info, &addr));
    assert(addr == UINT64_C(0xab12345678));
    assert(strstr(line, "unit texture 0, privilege"));
    assert(strstr(line, "), write at 0xab12345678:"));
    info[0] = 0xff0f;
    info[3] = 0;
    assert(o2n_nvn_diag_error(line, sizeof(line), "q", 1, info, NULL));
    assert(strstr(line, "unit ?, poisoned"));
    assert(strstr(line, "), read at 0x"));
    info[0] = 0x123;
    info[1] = 0x1234;
    info[3] = 0x9876;
    assert(o2n_nvn_diag_error(line, sizeof(line), "q", 2, info, NULL));
    assert(strcmp(line, "NVN: q: GPU method error (irq 0x00000123): [0045:48d] = 0x00009876") == 0);
    assert(o2n_nvn_diag_error(line, sizeof(line), "q", 4, info, NULL));
    assert(strcmp(line, "NVN: q: GPU timeout (a command or shader ran too long)") == 0);
    assert(!o2n_nvn_diag_error(line, sizeof(line), "q", 3, info, NULL));
    return 0;
}
