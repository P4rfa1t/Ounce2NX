#include <switch.h>
#include <stdlib.h>
#include <string.h>

#include "live.h"

/* Minimal client for Atmosphère's public dmnt:cht IPC interface. */
static Service dmnt;

typedef struct {
    u64 pid, program_id;
    struct { u64 base, size; } main, heap, alias, address_space;
    u8 build_id[32];
} CheatProcess;

static Result dmntchtInitialize(void)
{
    if (serviceIsActive(&dmnt)) {
        return 0;
    }
    Result rc = smInitialize();
    if (R_SUCCEEDED(rc)) {
        rc = smGetService(&dmnt, "dmnt:cht");
        smExit();
    }
    return rc;
}

static Result dmntchtHasCheatProcess(bool *has)
{
    u8 reply = 0;
    Result rc = serviceDispatchOut(&dmnt, 65000, reply);
    *has = R_SUCCEEDED(rc) && reply != 0;
    return rc;
}

static Result dmntchtForceOpenCheatProcess(void)
{
    return serviceDispatch(&dmnt, 65003);
}

static Result dmntchtQueryCheatProcessMemory(MemoryInfo *info, u64 address)
{
    return serviceDispatchInOut(&dmnt, 65104, address, *info);
}

static Result dmntchtReadCheatProcessMemory(u64 address, void *data, size_t size)
{
    const struct { u64 address, size; } request = {address, size};
    return serviceDispatchIn(&dmnt, 65102, request,
        .buffer_attrs = {.attr0 = SfBufferAttr_HipcMapAlias | SfBufferAttr_Out},
        .buffers = {{data, size}});
}

static Result dmntchtWriteCheatProcessMemory(u64 address, const void *data, size_t size)
{
    const struct { u64 address, size; } request = {address, size};
    return serviceDispatchIn(&dmnt, 65103, request,
        .buffer_attrs = {.attr0 = SfBufferAttr_HipcMapAlias | SfBufferAttr_In},
        .buffers = {{data, size}});
}

static int current_process(CheatProcess *process)
{
    bool has = false;
    if (R_FAILED(dmntchtInitialize()) || R_FAILED(dmntchtHasCheatProcess(&has)) ||
        (!has && R_FAILED(dmntchtForceOpenCheatProcess())) ||
        R_FAILED(serviceDispatchOut(&dmnt, 65002, *process)) || !process->pid) {
        return 0;
    }
    if (R_FAILED(pmdmntInitialize())) {
        /* Overlays can exhaust pmdmnt sessions. Use the dmnt:cht PID then. */
        return 1;
    }
    u64 application = 0;
    Result rc = pmdmntGetApplicationProcessId(&application);
    pmdmntExit();
    return R_SUCCEEDED(rc) && application == process->pid;
}

void o2n_cheats_live_reset(O2nCheatLive *live)
{
    if (live) {
        free(live->buffer);
        memset(live, 0, sizeof(*live));
    }
}

void o2n_cheats_live_close(void)
{
    serviceClose(&dmnt);
}

static u64 mapping_end(const MemoryInfo *info, u64 address)
{
    if (info->addr > address || info->size > UINT64_MAX - info->addr) {
        return 0;
    }
    u64 end = info->addr + info->size;
    return end > address ? end : 0;
}

static int mapping_is_rw(const MemoryInfo *info)
{
    /* dmnt returns kernel mapping info. Heap and svcMapMemory aliases are
       valid candidates regardless of their memory type. */
    return (info->perm & Perm_Rw) == Perm_Rw;
}

static int read_control(O2nCheatLive *live, const O2nCheatProfile *profile,
                        u64 address, u64 end)
{
    unsigned char data[O2N_CHEATS_CONTROL_HEADER + 4 * O2N_CHEATS_SLOTS];
    if ((address & 3) || end <= address || end - address < O2N_CHEATS_CONTROL_HEADER) {
        return 0;
    }
    size_t size = end - address < sizeof(data) ? (size_t)(end - address) : sizeof(data);
    if (R_FAILED(dmntchtReadCheatProcessMemory(address, data, size))) {
        return 0;
    }
    size = o2n_cheats_match_control(profile, data, size);
    if (!size) {
        return 0;
    }
    live->address = address;
    live->size = size;
    memcpy(live->values, data + O2N_CHEATS_CONTROL_HEADER, size - O2N_CHEATS_CONTROL_HEADER);
    return 1;
}

static int refresh_control(O2nCheatLive *live, const O2nCheatProfile *profile)
{
    MemoryInfo info;
    return live->size && R_SUCCEEDED(dmntchtQueryCheatProcessMemory(&info, live->address)) &&
           mapping_is_rw(&info) &&
           read_control(live, profile, live->address, mapping_end(&info, live->address));
}

enum {
    TAIL_PAGE = 4096, TAIL_QUERIES_PER_STEP = 64,
    CHUNK = 256 * 1024, OVERLAP = O2N_CHEATS_MAGIC - 1, QUERIES_PER_STEP = 48
};

static int scan_range(O2nCheatLive *live, const O2nCheatProfile *profile,
                      u64 base, size_t length, u64 end)
{
    if (length < O2N_CHEATS_MAGIC ||
        R_FAILED(dmntchtReadCheatProcessMemory(base, live->buffer, length))) {
        return 0;
    }
    const unsigned char *start = live->buffer;
    const unsigned char *limit = start + length - O2N_CHEATS_MAGIC + 1;
    const unsigned char *pos = start;
    while (pos < limit) {
        pos = memchr(pos, profile->magic[0], (size_t)(limit - pos));
        if (!pos) {
            break;
        }
        u64 address = base + (u64)(pos - start);
        if (!(address & 3) && !memcmp(pos, profile->magic, O2N_CHEATS_MAGIC) &&
            read_control(live, profile, address, end)) {
            return 1;
        }
        ++pos;
    }
    return 0;
}

static int scan_tails(O2nCheatLive *live, const O2nCheatProfile *profile)
{
    for (unsigned i = 0; i < TAIL_QUERIES_PER_STEP && live->cursor < live->space_end; ++i) {
        MemoryInfo info;
        if (R_FAILED(dmntchtQueryCheatProcessMemory(&info, live->cursor))) {
            break;
        }
        u64 end = mapping_end(&info, live->cursor);
        if (!end) {
            live->cursor = live->space_end;
            break;
        }
        if (end > live->space_end) {
            end = live->space_end;
        }
        u64 available = end - live->cursor;
        live->cursor = end;
        if (mapping_is_rw(&info)) {
            size_t length = available < TAIL_PAGE ? (size_t)available : TAIL_PAGE;
            if (scan_range(live, profile, end - length, length, end)) {
                return 1;
            }
        }
    }
    return 0;
}

O2nCheatLiveState o2n_cheats_live_step(O2nCheatLive *live, const O2nCheatProfile *profile)
{
    if (!live || !profile || !profile->magic[0]) {
        return O2N_LIVE_UNAVAILABLE;
    }
    CheatProcess process;
    if (!current_process(&process)) {
        o2n_cheats_live_reset(live);
        return O2N_LIVE_UNAVAILABLE;
    }
    if (live->size && live->pid == process.pid && refresh_control(live, profile)) {
        return O2N_LIVE_READY;
    }
    if (live->pid != process.pid || live->size) {
        o2n_cheats_live_reset(live);
        live->pid = process.pid;
        live->cursor = process.address_space.base;
        if (process.address_space.size > UINT64_MAX - live->cursor) {
            live->exhausted = 1;
        } else {
            live->space_end = live->cursor + process.address_space.size;
        }
    }
    if (live->exhausted) {
        return O2N_LIVE_UNAVAILABLE;
    }
    if (!live->buffer) {
        live->buffer = malloc(CHUNK + OVERLAP);
        if (!live->buffer) {
            return O2N_LIVE_UNAVAILABLE;
        }
    }
    if (!live->tails_done) {
        if (scan_tails(live, profile)) {
            free(live->buffer);
            live->buffer = NULL;
            return O2N_LIVE_READY;
        }
        if (live->cursor < live->space_end) {
            return O2N_LIVE_SCANNING;
        }
        live->tails_done = 1;
        live->cursor = process.address_space.base;
    }
    unsigned chunks = 0;
    for (unsigned i = 0; i < QUERIES_PER_STEP && chunks < 16 && live->cursor < live->space_end; ++i) {
        if (live->cursor >= live->mapping_end) {
            MemoryInfo info;
            if (R_FAILED(dmntchtQueryCheatProcessMemory(&info, live->cursor))) {
                break;
            }
            live->mapping_end = mapping_end(&info, live->cursor);
            if (!live->mapping_end) {
                live->cursor = live->space_end;
                break;
            }
            if (live->mapping_end > live->space_end) {
                live->mapping_end = live->space_end;
            }
            if (!mapping_is_rw(&info)) {
                live->cursor = live->mapping_end;
                continue;
            }
        }
        u64 remaining = live->mapping_end - live->cursor;
        size_t length = remaining < CHUNK + OVERLAP ? (size_t)remaining : CHUNK + OVERLAP;
        if (scan_range(live, profile, live->cursor, length, live->mapping_end)) {
            free(live->buffer);
            live->buffer = NULL;
            return O2N_LIVE_READY;
        }
        ++chunks;
        live->cursor += remaining < CHUNK ? remaining : CHUNK;
    }
    if (live->cursor >= live->space_end) {
        free(live->buffer);
        live->buffer = NULL;
        live->exhausted = 1;
        return O2N_LIVE_UNAVAILABLE;
    }
    return O2N_LIVE_SCANNING;
}

int o2n_cheats_live_write(O2nCheatLive *live, const O2nCheatProfile *profile,
                          unsigned entry, unsigned level)
{
    if (!live || !profile || entry >= profile->count || level >= profile->entries[entry].count ||
        !profile->entries[entry].levels[level].has_value || !live->size) {
        return 0;
    }
    CheatProcess process;
    uint64_t address;
    if (!current_process(&process) || process.pid != live->pid ||
        !refresh_control(live, profile) ||
        !o2n_cheats_slot_address(profile, entry, live->address, live->size, &address)) {
        o2n_cheats_live_reset(live);
        return 0;
    }
    uint32_t value = profile->entries[entry].levels[level].slot_value;
    if (R_FAILED(dmntchtWriteCheatProcessMemory(address, &value, sizeof(value))) ||
        !current_process(&process) || process.pid != live->pid ||
        !refresh_control(live, profile)) {
        o2n_cheats_live_reset(live);
        return 0;
    }
    return live->values[profile->entries[entry].slot] == value;
}
