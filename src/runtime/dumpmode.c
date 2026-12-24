#include "o2n/dumpmode.h"

#include <string.h>
#include <switch.h>

#include "o2n/config.h"
#include "o2n/gate.h"
#include "o2n/gfx.h"
#include "o2n/log.h"
#include "o2n/nro.h"
#include "o2n/nso.h"
#include "o2n/util.h"

/* The NRRs the game holds and the modules seen, as ro.c told them: ro.c
   runs on the graphics service thread, the screen is drawn there too, and
   the supervisor reads it on the launcher's main thread. */
static struct {
    bool on;
    char game[64];
    uint64_t t0;   /* game entry */
    uint64_t last; /* the last module */
    struct {
        uint64_t addr;
        uint32_t count;
    } nrr[O2N_RO_MAX_NRR];
    uint8_t ids[O2N_RO_MAX_NRO][32];
    uint32_t nids;
    uint32_t saved, failed;
    uint64_t bytes;
    uint32_t nlist;
    O2nDumpModule list[O2N_DUMP_LIST];
    int phase; /* o2n_dump_close_wanted: 0 not done, 1 done and waiting for no button, 2 armed */
    bool shown; /* the screen last showed it done, with "Press any button" */
} g_dm;
static Mutex g_dm_lock;

void o2n_dump_mode_set(const char *game)
{
    g_dm.on = true;
    o2n_strlcpy(g_dm.game, game ? game : "", sizeof(g_dm.game));
}

bool o2n_dump_mode(void)
{
    return g_dm.on;
}

void o2n_dump_mode_begin(void)
{
    g_dm.t0 = armGetSystemTick();
    O2N_INFO("module dump: this title is the module dump: the runtime shows the modules the "
             "game saves in place of its picture, and ends the game at a button once done");
}

void o2n_dump_note_nrr(uint64_t addr, uint32_t count, bool add)
{
    if (!g_dm.on) {
        return;
    }
    mutexLock(&g_dm_lock);
    int free_slot = -1;
    for (int k = 0; k < O2N_RO_MAX_NRR; k++) {
        if (g_dm.nrr[k].addr == addr && g_dm.nrr[k].count) {
            g_dm.nrr[k].count = 0;
        }
        if (!g_dm.nrr[k].count && free_slot < 0) {
            free_slot = k;
        }
    }
    if (add && count && free_slot >= 0) {
        g_dm.nrr[free_slot].addr = addr;
        g_dm.nrr[free_slot].count = count;
    }
    mutexUnlock(&g_dm_lock);
}

void o2n_dump_note_module(const uint8_t build_id[32], uint64_t size, int how)
{
    if (!g_dm.on) {
        return;
    }
    mutexLock(&g_dm_lock);
    bool seen = false;
    for (uint32_t i = 0; i < g_dm.nids && !seen; i++) {
        seen = memcmp(g_dm.ids[i], build_id, 32) == 0;
    }
    if (how == O2N_DUMP_FAILED) {
        g_dm.failed++;
    } else if (!seen) {
        if (g_dm.nids < O2N_RO_MAX_NRO) {
            memcpy(g_dm.ids[g_dm.nids++], build_id, 32);
        }
        g_dm.saved++;
        g_dm.bytes += size;
        g_dm.last = armGetSystemTick();
        if (g_dm.nlist < O2N_DUMP_LIST) {
            O2nDumpModule *m = &g_dm.list[g_dm.nlist++];
            char hex[33];
            o2n_build_id_hex(build_id, hex);
            o2n_strlcpy(m->id, hex, sizeof(m->id));
            m->size = size;
            m->had = how == O2N_DUMP_HAD;
        }
    }
    mutexUnlock(&g_dm_lock);
}

static uint32_t seconds_since(uint64_t tick, uint64_t now)
{
    return tick && now > tick ? (uint32_t)(armTicksToNs(now - tick) / 1000000000ull) : 0;
}

void o2n_dump_view(O2nDumpView *v)
{
    memset(v, 0, sizeof(*v));
    uint64_t now = armGetSystemTick();
    mutexLock(&g_dm_lock);
    o2n_strlcpy(v->game, g_dm.game, sizeof(v->game));
    for (int k = 0; k < O2N_RO_MAX_NRR; k++) {
        v->registered += g_dm.nrr[k].count;
    }
    v->saved = g_dm.saved;
    v->failed = g_dm.failed;
    v->bytes = g_dm.bytes;
    v->nlist = g_dm.nlist;
    memcpy(v->list, g_dm.list, sizeof(v->list));
    v->seconds = seconds_since(g_dm.t0, now);
    v->quiet = seconds_since(g_dm.last, now);
    mutexUnlock(&g_dm_lock);
    o2n_snprintf(v->dir, sizeof(v->dir), "%s/%s", o2n_nvn_game_dir(), O2N_MODULE_DIR);
    uint64_t held;
    v->input = o2n_hid_buttons(&held) > 0;
}

void o2n_dump_note_shown(const O2nDumpView *v)
{
    __atomic_store_n(&g_dm.shown, o2n_dump_done(v) && v->input, __ATOMIC_RELEASE);
}

/* The buttons that count: A, B, X, Y, the sticks pressed in, L, R, ZL, ZR,
   + and -, the d-pad, and SL and SR of a single Joy-Con; not a stick's
   tilt (bits 16 to 23). */
#define ANY_BUTTON 0x0f00ffffull

int o2n_hid_buttons(uint64_t *held)
{
    uint64_t a = __atomic_load_n(&g_o2n_hid_shmem, __ATOMIC_ACQUIRE);
    *held = 0;
    if (!a) {
        return -1;
    }
    _Static_assert(sizeof(HidSharedMemory) == O2N_HID_SHMEM_SIZE, "HID shared memory size");
    const HidSharedMemory *m = (const HidSharedMemory *)(uintptr_t)a;
    int got = -1;
    for (uint32_t p = 0; p <= 8; p++) {
        const HidNpadInternalState *s = &m->npad.entries[p].internal_state;
        const HidNpadCommonLifo *l[5] = {&s->full_key_lifo, &s->handheld_lifo,
                                         &s->joy_dual_lifo, &s->joy_left_lifo,
                                         &s->joy_right_lifo};
        for (uint32_t i = 0; i < 5; i++) {
            /* The newest entry that stayed the same while it was read (its
               sampling number read before and after). */
            const HidNpadCommonStateAtomicStorage *best = NULL;
            uint64_t best_n = 0;
            for (uint32_t k = 0; k < 17; k++) {
                const HidNpadCommonStateAtomicStorage *e = &l[i]->storage[k];
                uint64_t sn = __atomic_load_n(&e->sampling_number, __ATOMIC_ACQUIRE);
                if (sn && sn >= best_n) {
                    best = e;
                    best_n = sn;
                }
            }
            if (!best) {
                continue;
            }
            uint64_t buttons = __atomic_load_n(&best->state.buttons, __ATOMIC_ACQUIRE);
            uint32_t attr = __atomic_load_n(&best->state.attributes, __ATOMIC_ACQUIRE);
            if (__atomic_load_n(&best->sampling_number, __ATOMIC_ACQUIRE) != best_n) {
                continue;
            }
            got = 1;
            if (attr & HidNpadAttribute_IsConnected) {
                *held |= buttons & ANY_BUTTON;
            }
        }
    }
    return got;
}

bool o2n_dump_close_wanted(void)
{
    if (!g_dm.on) {
        return false;
    }
    O2nDumpView v;
    o2n_dump_view(&v);
    /* No button counts before the screen said so: the game can save its
       modules before its first picture. */
    if (!o2n_dump_done(&v) || !__atomic_load_n(&g_dm.shown, __ATOMIC_ACQUIRE)) {
        g_dm.phase = 0;
        return false;
    }
    if (g_dm.phase == 0) {
        g_dm.phase = 1;
        O2N_INFO("module dump: done and shown: %u of %u registered module(s) on the card, %u "
                 "not written; a button ends the game",
                 v.saved, v.registered, v.failed);
    }
    uint64_t held;
    if (o2n_hid_buttons(&held) < 0) {
        return false;
    }
    if (g_dm.phase == 1) {
        if (!held) {
            g_dm.phase = 2;
        }
        return false;
    }
    if (held) {
        O2N_INFO("module dump: button 0x%lx pressed: ending the game", (unsigned long)held);
        return true;
    }
    return false;
}
