#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "o2n/util.h"

/* IEEE-754 wire bits. IPC runs on game threads with general registers only. */
typedef struct {
    uint32_t low, low_hz, high, high_hz;
} O2nVibValue;

typedef struct {
    uint32_t session, object, device;
    uint64_t aruid, updated;
    uint64_t generation, active_since, same_since;
    O2nVibValue last_val, attack_val;
    uint8_t mode, env_stage;
    bool muted;
} O2nVibMotor;

static inline O2nVibValue o2n_vib_zero(void)
{
    return (O2nVibValue){0, 0x43200000, 0, 0x43a00000}; /* 160 and 320 Hz */
}

static inline bool o2n_vib_active(O2nVibValue v)
{
    return ((v.low | v.high) & 0x7fffffff) != 0;
}

enum { O2N_VIB_ON, O2N_VIB_HALF, O2N_VIB_LOW, O2N_VIB_SOFT, O2N_VIB_OFF };
enum { O2N_VIB_ATTACK, O2N_VIB_SUSTAIN, O2N_VIB_RELEASED };

static inline uint32_t o2n_vib_scale_amp(uint32_t bits, uint32_t mode)
{
    if (mode > O2N_VIB_LOW || bits >= 0x7f800000u || (bits >> 23) <= mode) {
        return 0;
    }
    return bits - (mode << 23);
}

static inline O2nVibValue o2n_vib_scale(O2nVibValue v, uint32_t mode)
{
    v.low = o2n_vib_scale_amp(v.low, mode);
    v.high = o2n_vib_scale_amp(v.high, mode);
    return v;
}

/* Round a sanitized binary32 amplitude to Q10. The hidden bit is bit 23,
   so the right shift is 23 + 127 - 10 - exponent. */
static inline uint32_t o2n_vib_q10(uint32_t bits)
{
    uint32_t exp = bits >> 23;
    if (exp < 116 || exp > 127) {
        return 0;
    }
    uint32_t shift = 140 - exp;
    uint32_t mantissa = (bits & 0x7fffffu) | 0x800000u;
    return (mantissa + (1u << (shift - 1))) >> shift;
}

/* Normalize a nonnegative Q10 value no greater than unity. */
static inline uint32_t o2n_vib_from_q10(uint32_t q)
{
    if (!q) {
        return 0;
    }
    unsigned top = 31u - (unsigned)__builtin_clz(q);
    return ((117u + top) << 23) | ((q << (23 - top)) & 0x7fffffu);
}

static inline uint32_t o2n_vib_curve(uint32_t bits)
{
    uint32_t x = o2n_vib_q10(bits);
    /* Continuous segments with slopes 20/25, 10/25 and 7/25.
       Round once after applying the offsets at the two knees. */
    uint32_t y = x <= 256 ? 20 * x : x <= 512 ? 10 * x + 2560 : 7 * x + 4096;
    return o2n_vib_from_q10((y + 12) / 25);
}

static inline void o2n_vib_fit_soft(O2nVibValue *v)
{
    bool low_only = !v->high;
    v->low = o2n_vib_curve(v->low);
    v->high = o2n_vib_curve(v->high);
    if (v->low && v->low_hz >= 0x43070000u && v->low_hz <= 0x433e0000u) {
        v->low_hz = 0x42d20000u; /* 135-190 Hz to 105 Hz */
    }
    if (v->low && low_only) {
        v->high = o2n_vib_scale_amp(v->low, O2N_VIB_LOW);
        v->high_hz = 0x43750000u; /* 245 Hz */
    } else if (v->high && v->high_hz >= 0x43070000u && v->high_hz <= 0x433e0000u) {
        v->high_hz = 0x43750000u;
    }
}

/* Compare sanitized input before scaling. A synthetic zero must never
   release the latch. Only a game zero ends a muted run. */
static inline void o2n_vib_track(O2nVibMotor *m, O2nVibValue v, uint64_t now)
{
    m->env_stage = O2N_VIB_ATTACK;
    O2nVibValue prev = m->last_val;
    if (!o2n_vib_active(v)) {
        m->env_stage = O2N_VIB_RELEASED;
        m->muted = false;
        m->last_val = v;
        return;
    }
    if (!o2n_vib_active(prev)) {
        m->active_since = now;
    }
    if (prev.low != v.low || prev.high != v.high ||
        prev.low_hz != v.low_hz || prev.high_hz != v.high_hz) {
        m->same_since = now;
    }
    m->last_val = v;
    if ((now >= m->same_since && now - m->same_since >= 2500) ||
        (now >= m->active_since && now - m->active_since >= 6000)) {
        m->muted = true;
    }
}

static inline O2nVibValue o2n_vib_filter(O2nVibMotor *m, O2nVibValue v, uint64_t now,
                                         uint32_t mode)
{
    o2n_vib_track(m, v, now);
    if (m->muted || mode == O2N_VIB_OFF) {
        return o2n_vib_zero();
    }
    if (mode == O2N_VIB_SOFT) {
        o2n_vib_fit_soft(&v);
        return v;
    }
    return mode == O2N_VIB_ON ? v : o2n_vib_scale(v, mode);
}

static inline uint32_t o2n_vib_amp(uint32_t bits)
{
    if ((bits & 0x80000000u) || (bits & 0x7f800000u) == 0x7f800000u) {
        return 0;
    }
    return bits > 0x3f800000u ? 0x3f800000u : bits;
}

static inline uint32_t o2n_vib_hz(uint32_t bits, uint32_t fallback)
{
    /* Unsigned ordering also excludes negative values, infinities and NaNs. */
    return bits >= 0x42200000u && bits <= 0x44a00000u ? bits : fallback;
}

static inline bool o2n_vib_sanitize(O2nVibValue *v)
{
    O2nVibValue raw = *v;
    v->low = o2n_vib_amp(raw.low);
    v->high = o2n_vib_amp(raw.high);
    v->low_hz = o2n_vib_hz(raw.low_hz, 0x43200000u);
    v->high_hz = o2n_vib_hz(raw.high_hz, 0x43a00000u);
    return raw.low != v->low || raw.high != v->high ||
           raw.low_hz != v->low_hz || raw.high_hz != v->high_hz;
}

enum { O2N_VIB_MAX = 8, O2N_VIB_SINGLE = 201, O2N_VIB_BATCH = 206 };

static inline void o2n_vib_request(uint8_t *msg, const O2nVibMotor *m, O2nVibValue v)
{
    /* Caller supplies a cleared 0x100-byte HIPC command area. */
    o2n_wr32(msg, 4);
    o2n_wr32(msg + 4, 0x80000000u | (m->object ? 20u : 16u));
    o2n_wr32(msg + 8, 1); /* send PID */
    uint8_t *p = msg + 32;
    if (m->object) {
        p[0] = 1;
        p[2] = 48;
        o2n_wr32(p + 4, m->object);
        p += 16;
    }
    o2n_wr32(p, 0x49434653u /* SFCI */);
    o2n_wr32(p + 8, O2N_VIB_SINGLE);
    o2n_wr32(p + 16, m->device);
    o2n_wr32(p + 20, v.low);
    o2n_wr32(p + 24, v.low_hz);
    o2n_wr32(p + 28, v.high);
    o2n_wr32(p + 32, v.high_hz);
    o2n_wr64(p + 40, m->aruid);
}

static inline bool o2n_vib_fallback(unsigned cmd)
{
    return cmd == 213 || cmd == 214;
}

/* Only accept exact Nx layouts, including CMIF alignment space. In
   particular, the real 200 (GetVibrationDeviceInfo) must pass untouched. */
static inline unsigned o2n_vib_command(unsigned cmd, unsigned words, unsigned pointers,
                                       bool pid, bool domain)
{
    unsigned extra = domain ? 4 : 0;
    if ((cmd == 200 || cmd == 201) && words == 16 + extra && !pointers && pid) {
        return O2N_VIB_SINGLE;
    }
    if ((cmd == 201 || cmd == 206) && words == 10 + extra && pointers == 2 && !pid) {
        return O2N_VIB_BATCH;
    }
    return 0;
}

typedef struct {
    O2nVibMotor motors[O2N_VIB_MAX];
    uint64_t sequence, active, zero, latches, max_ms;
} O2nVibTable;

static inline O2nVibMotor *o2n_vib_slot(O2nVibTable *t, O2nVibMotor m)
{
    O2nVibMotor *slot = NULL;
    for (unsigned i = 0; i < O2N_VIB_MAX; i++) {
        O2nVibMotor *p = &t->motors[i];
        if (p->session == m.session && p->object == m.object && p->device == m.device) {
            slot = p;
            break;
        }
        if (!p->session) {
            slot = p;
        }
    }
    return slot;
}

static inline void o2n_vib_release(O2nVibMotor *m)
{
    *m = (O2nVibMotor){.env_stage = O2N_VIB_RELEASED};
}

/* Account acknowledged game input separately from the fitted attack in m.
   Caller holds the table lock. */
static inline bool o2n_vib_record(O2nVibTable *t, O2nVibMotor m, O2nVibValue v)
{
    O2nVibMotor *slot = o2n_vib_slot(t, m);
    if (o2n_vib_active(v)) {
        t->active++;
    } else {
        t->zero++;
    }
    if (!slot) {
        return !o2n_vib_active(v);
    }
    if (slot->session && !slot->muted && m.updated >= slot->active_since &&
        m.updated - slot->active_since > t->max_ms) {
        t->max_ms = m.updated - slot->active_since;
    }
    if (!o2n_vib_active(v)) {
        o2n_vib_release(slot);
    } else {
        if (slot->session) {
            m.active_since = slot->active_since;
            m.same_since = slot->same_since;
            m.last_val = slot->last_val;
            m.muted = slot->muted;
        }
        bool muted = m.muted;
        o2n_vib_track(&m, v, m.updated);
        t->latches += m.muted && !muted;
        m.generation = ++t->sequence;
        *slot = m;
    }
    return true;
}

static inline bool o2n_vib_due(const O2nVibMotor *m, uint64_t now, int focus)
{
    unsigned cutoff = m->mode == O2N_VIB_SOFT ? 650 : 900;
    return focus == 2 || focus == 3 || (now >= m->updated && now - m->updated >= cutoff);
}

/* Synthetic sends leave both game timestamps and the latch input intact. */
static inline bool o2n_vib_decay_due(const O2nVibMotor *m, uint64_t now)
{
    if (m->muted || m->env_stage != O2N_VIB_ATTACK || now < m->updated ||
        o2n_vib_due(m, now, 0)) {
        return false;
    }
    if (m->mode == O2N_VIB_SOFT) {
        return now - m->updated >= 90 && o2n_vib_active(m->attack_val);
    }
    return m->mode == O2N_VIB_ON && now - m->updated >= 400 &&
           (m->last_val.low > 0x3f000000u || m->last_val.high > 0x3f000000u);
}

/* Reserve the single sustain send under the table lock. */
static inline bool o2n_vib_sustain(O2nVibMotor *m, uint64_t now, O2nVibValue *out)
{
    if (!o2n_vib_decay_due(m, now)) {
        return false;
    }
    m->env_stage = O2N_VIB_SUSTAIN;
    *out = o2n_vib_scale(m->attack_val, O2N_VIB_HALF);
    return true;
}

/* A zero session selects all sessions, a zero object the entire session. */
static inline bool o2n_vib_matches(const O2nVibMotor *m, uint32_t session, uint32_t object)
{
    return m->session && (!session || m->session == session) && (!object || m->object == object);
}
