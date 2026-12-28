#include "nvn_diagnostics.h"

#include <stdio.h>

void o2n_nvn_diag_channel(char *out, size_t size, const char *who,
                          uint32_t notification_result, uint32_t status,
                          uint32_t info32, uint32_t info16, uint32_t error_result,
                          uint32_t type, const uint32_t info[8])
{
    snprintf(out, size, "NVN: %s: the GPU channel failed: notification 0x%x (status 0x%x, info32 %u, info16 "
             "%u), error 0x%x type %u info %08x %08x %08x %08x %08x %08x %08x %08x",
             who, notification_result, status, info32, info16, error_result, type,
             info[0], info[1], info[2], info[3], info[4], info[5], info[6], info[7]);
}

int o2n_nvn_diag_error(char *out, size_t size, const char *who,
                       uint32_t type, const uint32_t info[8], uint64_t *addr)
{
    static const char *const types[16] = {
        "no page directory entry", "page directory size", "no page table entry",
        "past the address space", "unbound instance", "privilege", "read-only page",
        "write-only page", "pitch mask", "work creation", "bad aperture", "compression",
        "page kind not supported", "region", "dual page tables", "poisoned"};
    static const char *const units[] = {
        "L1 0", "texture 0", "PE 0", "L1 1", "texture 1", "PE 1", "L1 2", "texture 2", "PE 2",
        "L1 3", "texture 3", "PE 3", "raster", "constant cache", "GPC control", "PROP 0",
        "PROP 1", "PROP 2", "PROP 3"};
    if (type == 1) {
        uint32_t client = (info[0] >> 8) & 0xffu;
        uint64_t address = (uint64_t)(info[1] & 0xffu) << 32 | info[2];
        if (addr) {
            *addr = address;
        }
        snprintf(out, size, "NVN: %s: GPU page fault (info 0x%08x: unit %s, %s), %s at 0x%llx:",
                 who, info[0], client < sizeof(units) / sizeof(units[0]) ? units[client] : "?",
                 types[info[0] & 0xfu], info[3] == 2 ? "write" : "read", (unsigned long long)address);
    } else if (type == 2) {
        snprintf(out, size, "NVN: %s: GPU method error (irq 0x%08x): [%04x:%03x] = 0x%08x",
                 who, info[0], info[4], (info[1] & 0xffffu) / 4, info[3]);
    } else if (type == 4) {
        snprintf(out, size, "NVN: %s: GPU timeout (a command or shader ran too long)", who);
    } else {
        return 0;
    }
    return 1;
}
