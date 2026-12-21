#include "o2n/movie_speed.h"
#include "o2n/vibration.h"

#include <assert.h>
#include <stdio.h>

static void test_movie(void)
{
    O2nMovieSpeed s = {0};
    o2n_movie_sample(&s, 18000000);
    assert(s.level == O2N_MV_SPEED_NORMAL);
    o2n_movie_sample(&s, 18000001);
    assert(s.level == O2N_MV_SPEED_FAST);
    for (int i = 0; i < 59; i++) {
        o2n_movie_sample(&s, 13999999);
    }
    assert(s.level == O2N_MV_SPEED_FAST && s.cheap == 59);
    o2n_movie_sample(&s, 16000000);
    assert(s.level == O2N_MV_SPEED_FAST && !s.cheap);
    for (int i = 0; i < 60; i++) {
        o2n_movie_sample(&s, 13999999);
    }
    assert(s.level == O2N_MV_SPEED_NORMAL && !s.cheap);
    o2n_movie_sample(&s, 30000000);
    assert(s.level == O2N_MV_SPEED_TURBO);
    o2n_movie_sample(&s, 10000000);
    assert(s.level == O2N_MV_SPEED_TURBO && s.cheap == 1);
    o2n_movie_speed_reset(&s);
    assert(s.level == O2N_MV_SPEED_NORMAL && !s.cheap && !s.slow);
}

static void test_bits(void)
{
    O2nVibValue v = {0x3f000000, 0x42200000, 0x3f800000, 0x44a00000};
    assert(!o2n_vib_sanitize(&v) && o2n_vib_active(v));
    const uint32_t invalid[] = {0x7fc00001, 0x7f800000, 0xff800000, 0xbf800000, 0x80000000};
    for (unsigned i = 0; i < O2N_ARRAY_SIZE(invalid); i++) {
        uint32_t b = invalid[i];
        v = (O2nVibValue){b, b, b, b};
        assert(o2n_vib_sanitize(&v));
        assert(!v.low && !v.high && !o2n_vib_active(v));
        assert(v.low_hz == 0x43200000 && v.high_hz == 0x43a00000);
        assert(!o2n_vib_sanitize(&v));
    }
    v = (O2nVibValue){0x3f800001, 0x421fffff, 0x7f7fffff, 0x44a00001};
    assert(o2n_vib_sanitize(&v));
    assert(v.low == 0x3f800000 && v.high == v.low);
    assert(v.low_hz == 0x43200000 && v.high_hz == 0x43a00000);
}

static void test_stops(unsigned cmd)
{
    O2nVibTable t = {0};
    O2nVibMotor m = {.session = 7, .aruid = UINT64_C(0x1020304050607080), .updated = 50};
    O2nVibValue v = o2n_vib_zero();
    v.high = 1;
    assert(!o2n_vib_due(&m, 949, 1) && o2n_vib_due(&m, 950, 1));
    assert(o2n_vib_due(&m, 51, 2) && o2n_vib_due(&m, 51, 3));
    for (unsigned i = 0; i < 8; i++) {
        m.device = i;
        m.object = i & 1;
        assert(o2n_vib_record(&t, m, v));
    }
    assert(o2n_vib_record(&t, m, v));
    m.session = 8;
    assert(!o2n_vib_record(&t, m, v));
    m.session = 7;
    assert(o2n_vib_record(&t, m, o2n_vib_zero()));
    m.session = 8;
    assert(o2n_vib_record(&t, m, v));
    unsigned stops = 0;
    assert(cmd == 2 || o2n_vib_fallback(cmd));
    for (unsigned i = 0; i < 8; i++) {
        O2nVibMotor motor = t.motors[i];
        if (!o2n_vib_matches(&motor, 7, 0)) {
            assert(motor.session == 8);
            continue;
        }
        assert(o2n_vib_matches(&motor, 7, 1) == (motor.object == 1));
        uint8_t msg[256] = {0};
        o2n_vib_request(msg, &motor, o2n_vib_zero());
        assert(o2n_rd32(msg + 8) == 1);
        assert(o2n_rd32(msg + 4) == (motor.object ? 0x80000014u : 0x80000010u));
        if (motor.object) {
            assert(msg[32] == 1 && msg[34] == 48 && o2n_rd32(msg + 36) == motor.object);
        }
        uint8_t *p = msg + (motor.object ? 48 : 32);
        assert(o2n_rd32(p) == 0x49434653 && o2n_rd32(p + 8) == 201);
        assert(o2n_rd32(p + 16) == motor.device && o2n_rd64(p + 40) == m.aruid);
        assert(!o2n_rd32(p + 20) && o2n_rd32(p + 24) == 0x43200000);
        assert(!o2n_rd32(p + 28) && o2n_rd32(p + 32) == 0x43a00000);
        assert(o2n_vib_record(&t, motor, o2n_vib_zero()));
        assert(!t.motors[i].session);
        stops++;
    }
    assert(stops == 7);
}

static void test_filter(void)
{
    O2nVibMotor m = {0};
    O2nVibValue v = o2n_vib_zero();
    v.low = 0x3f800000;
    v.high = 0x3f000000;
    O2nVibValue low = o2n_vib_filter(&m, v, 0, O2N_VIB_LOW);
    assert(low.low == 0x3e800000 && low.high == 0x3e000000);
    assert(low.low_hz == v.low_hz && low.high_hz == v.high_hz);
    assert(!o2n_vib_scale_amp(0x017fffff, O2N_VIB_LOW));
    assert(o2n_vib_scale_amp(0x01800001, O2N_VIB_LOW) == 0x00800001);
    assert(!o2n_vib_decay_due(&m, 399));
    assert(o2n_vib_decay_due(&m, 400));
    for (unsigned mode = O2N_VIB_HALF; mode <= O2N_VIB_OFF; mode++) {
        O2nVibMotor scaled = m;
        scaled.mode = mode;
        assert(!o2n_vib_decay_due(&scaled, 400));
    }
    assert(!o2n_vib_decay_due(&m, 900));
    O2nVibMotor threshold = m;
    threshold.last_val.low = 0x3f000000;
    assert(!o2n_vib_decay_due(&threshold, 400));
    threshold.last_val.high++;
    threshold.updated = 300;
    assert(!o2n_vib_decay_due(&threshold, 699));
    assert(o2n_vib_decay_due(&threshold, 700));
    assert(!o2n_vib_due(&threshold, 1199, 1) && o2n_vib_due(&threshold, 1200, 1));
    m.env_stage = O2N_VIB_SUSTAIN;
    assert(!o2n_vib_decay_due(&m, 899));
    assert(o2n_vib_due(&m, 900, 1));
    O2nVibValue half = o2n_vib_filter(&m, v, 0, O2N_VIB_HALF);
    assert(m.env_stage == O2N_VIB_ATTACK);
    uint8_t msg[256] = {0};
    o2n_vib_request(msg, &m, half);
    assert(o2n_rd32(msg + 40) == 201 && o2n_rd32(msg + 52) == half.low);
    assert(o2n_rd32(msg + 60) == half.high);
    assert(half.low == 0x3f000000 && half.high == 0x3e800000 && half.low_hz == v.low_hz);
    assert(!o2n_vib_scale_amp(0xffffff, O2N_VIB_HALF) && !o2n_vib_scale_amp(1, O2N_VIB_HALF));
    assert(o2n_vib_scale_amp(0x1000000, O2N_VIB_HALF) == 0x800000);
    assert(!o2n_vib_scale_amp(0xbf800000, O2N_VIB_HALF) && !o2n_vib_scale_amp(0x7f800000, O2N_VIB_HALF));
    assert(o2n_vib_active(o2n_vib_filter(&m, v, 2499, O2N_VIB_ON)));
    assert(!o2n_vib_active(o2n_vib_filter(&m, v, 2500, O2N_VIB_ON)) && m.muted);
    v.low--;
    assert(!o2n_vib_active(o2n_vib_filter(&m, v, 2600, O2N_VIB_ON)));
    o2n_vib_filter(&m, o2n_vib_zero(), 2700, O2N_VIB_ON);
    assert(!m.muted);
    for (unsigned i = 0; i <= 6; i++) {
        v.high_hz++;
        O2nVibValue out = o2n_vib_filter(&m, v, 3000 + 1000 * i, O2N_VIB_ON);
        assert(o2n_vib_active(out) == (i < 6));
    }
    m = (O2nVibMotor){.session = 1};
    assert(!o2n_vib_active(o2n_vib_filter(&m, v, 0, O2N_VIB_OFF)));
    O2nVibTable t = {0};
    for (unsigned i = 0; i <= 4; i++) {
        m.updated = i * 1000;
        assert(o2n_vib_record(&t, m, v));
    }
    assert(t.active == 5 && t.latches == 1 && t.max_ms == 3000);
    assert(o2n_vib_record(&t, m, o2n_vib_zero()) && t.zero == 1);
}

static void test_soft_curve(void)
{
    assert(!o2n_vib_curve(0) && !o2n_vib_curve(1));
    assert(o2n_vib_curve(0x3e4ccccd) == 0x3e240000); /* 0.2 -> 164/1024 */
    assert(o2n_vib_curve(0x3e800000) == 0x3e4d0000); /* first knee */
    assert(o2n_vib_curve(0x3f000000) == 0x3e998000); /* second knee */
    assert(o2n_vib_curve(0x3f800000) == 0x3ee18000); /* 451/1024 */
    uint32_t previous = 0;
    for (unsigned q = 0; q <= 1024; q++) {
        uint32_t bits = o2n_vib_from_q10(q);
        assert(o2n_vib_q10(bits) == q);
        uint32_t fitted = o2n_vib_curve(bits);
        assert(fitted >= previous && fitted <= bits && fitted <= 0x3ee18000);
        previous = fitted;
    }

    const uint32_t hz[] = {0x4306ffff, 0x43070000, 0x43200000, 0x433e0000, 0x433e0001};
    for (unsigned i = 0; i < O2N_ARRAY_SIZE(hz); i++) {
        O2nVibValue v = {0x3f800000, hz[i], 0, 0x43a00000};
        o2n_vib_fit_soft(&v);
        assert(v.low == 0x3ee18000 && v.low_hz == (i && i < 4 ? 0x42d20000 : hz[i]));
        assert(v.high == 0x3de18000 && v.high_hz == 0x43750000);
    }
    O2nVibValue both = {0x3f800000, 0x43200000, 0x3f000000, 0x43a00000};
    o2n_vib_fit_soft(&both);
    assert(both.high == 0x3e998000 && both.high_hz == 0x43a00000);
    O2nVibValue high = {0, 0x43200000, 0x3f000000, 0x43200000};
    o2n_vib_fit_soft(&high);
    assert(!high.low && high.low_hz == 0x43200000 && high.high_hz == 0x43750000);
}

static void test_soft_envelope(void)
{
    O2nVibTable t = {0};
    O2nVibMotor key = {.session = 1, .device = 2, .mode = O2N_VIB_SOFT, .updated = 100};
    O2nVibValue raw = o2n_vib_zero(), sustain;
    raw.low = 0x3f800000;
    O2nVibMotor preview = key;
    key.attack_val = o2n_vib_filter(&preview, raw, key.updated, key.mode);
    assert(o2n_vib_record(&t, key, raw));
    O2nVibMotor *m = o2n_vib_slot(&t, key);
    assert(m && m->env_stage == O2N_VIB_ATTACK && m->last_val.low == raw.low);
    assert(m->attack_val.low == 0x3ee18000 && m->attack_val.low_hz == 0x42d20000);
    assert(!o2n_vib_sustain(m, 99, &sustain) && !o2n_vib_sustain(m, 189, &sustain));
    assert(o2n_vib_sustain(m, 190, &sustain) && m->env_stage == O2N_VIB_SUSTAIN);
    assert(sustain.low == 0x3e618000 && sustain.high == 0x3d618000);
    assert(sustain.low_hz == 0x42d20000 && sustain.high_hz == 0x43750000);
    assert(!o2n_vib_sustain(m, 190, &sustain) && !o2n_vib_sustain(m, 420, &sustain));
    assert(m->updated == 100 && !o2n_vib_due(m, 749, 1) && o2n_vib_due(m, 750, 1));
    o2n_vib_release(m);
    assert(!m->session && m->env_stage == O2N_VIB_RELEASED && !o2n_vib_active(m->attack_val));

    key.updated = 800;
    assert(o2n_vib_record(&t, key, raw));
    m = o2n_vib_slot(&t, key);
    assert(!o2n_vib_sustain(m, 1450, &sustain)); /* late tick skips sustain */
    assert(o2n_vib_due(m, 1450, 1));
    assert(o2n_vib_record(&t, key, o2n_vib_zero()));
    assert(!m->session && m->env_stage == O2N_VIB_RELEASED);
    for (unsigned i = 0; i <= 5; i++) {
        key.updated = 2000 + 500 * i;
        assert(o2n_vib_record(&t, key, raw));
        m = o2n_vib_slot(&t, key);
        assert(m->same_since == 2000 && m->env_stage == O2N_VIB_ATTACK);
        assert(o2n_vib_sustain(m, key.updated + 90, &sustain) == (i < 5));
    }
    assert(m->muted && t.latches == 1);
    assert(o2n_vib_record(&t, key, o2n_vib_zero()));
    assert(!m->muted && !m->session && !o2n_vib_active(m->last_val));
}

int main(void)
{
    test_soft_curve();
    test_soft_envelope();
    test_filter();
    test_movie();
    test_bits();
    assert(!o2n_vib_command(200, 9, 0, false, false));
    assert(o2n_vib_command(200, 16, 0, true, false) == 201);
    assert(o2n_vib_command(201, 20, 0, true, true) == 201);
    assert(o2n_vib_command(201, 10, 2, false, false) == 206);
    assert(o2n_vib_command(206, 14, 2, false, true) == 206);
    assert(!o2n_vib_fallback(201) && !o2n_vib_fallback(206));
    test_stops(2);
    test_stops(213);
    test_stops(214);
    puts("movie and vibration tests passed");
    return 0;
}
