#define O2N_LAB_GUEST 1
#include "../src/memlab/payload.h"
#include <assert.h>
#include <string.h>

int main(void)
{
    const unsigned times[] = {120, 3600, 600, 600, 600, 300, 300, 300, 600, 600, 300, 300, 900, 7200};
    for (unsigned round = 0; round < 4; round++) {
        unsigned seconds[LAB_SOAK] = {0};
        for (unsigned t = 0; t < 1800; t++) {
            unsigned sec = round * 1800 + t;
            unsigned work = o2n_lab_workload(LAB_SOAK, sec);
            assert(work < LAB_SOAK);
            assert(work == o2n_lab_workload(LAB_SOAK, t - t % 120));
            seconds[work]++;
            assert(o2n_lab_workload(work, sec) == work);
        }
        for (unsigned i = 0; i < LAB_SOAK; i++) assert(seconds[i] == (i == LAB_GAME ? 360u : 120u));
    }
    _Static_assert(sizeof(times) / sizeof(*times) == LAB_MODE_COUNT, "menu");
    for (unsigned mode = 0; mode < LAB_MODE_COUNT; mode++) {
        assert(o2n_lab_seconds(mode) == times[mode]);
        unsigned zone_a = 0, zone_b = 0, overlap = 0, edge = 0, recovery = 0;
        for (unsigned sec = 0; sec < times[mode]; sec++) {
            unsigned workload = o2n_lab_workload(mode, sec);
            unsigned local = mode == LAB_SOAK ? sec % LAB_LEG_SECONDS : sec;
            O2nLabLoad s = o2n_lab_load(local, workload, 12345);
            if (workload == LAB_RAW) assert(o2n_lab_density(local, workload) == 100);
            if (workload == LAB_HOT) assert(o2n_lab_density(local, workload) == 35);
            assert(s.name && !strchr(s.name, ','));
            assert(!s.left_mib || (s.left_mib >= 16 && s.left_mib <= 1100));
            assert(o2n_lab_density(sec, mode) <= 100);
            if (mode == LAB_RAW) assert(o2n_lab_density(sec, mode) == 100);
            zone_a += !strcmp(s.name, "Zone A");
            zone_b += !strcmp(s.name, "Zone B");
            overlap += !strcmp(s.name, "Zone overlap");
            edge += s.left_mib == 16;
            recovery += s.left_mib == 768;
        }
        if (mode == LAB_GAME || mode == LAB_MAPS || mode == LAB_SOAK) assert(zone_a && zone_b && overlap);
        if (mode == LAB_SOAK) assert(edge && recovery);
        if (mode == LAB_EDGE) assert(edge == 180 && recovery == 120);
    }
    for (unsigned percent = 0; percent <= 100; percent++) {
        uint32_t page[1024] = {0};
        page[0] = 12345;
        page[1023] = ~12345u;
        o2n_lab_fill(page, 12345, percent);
        assert(page[0] == 12345 && page[1023] == ~12345u);
        assert(o2n_lab_verify(page, 12345, percent, 0));
        page[2] = 42;
        assert(!o2n_lab_verify(page, 12345, percent, 0));
        assert(o2n_lab_verify(page, 12345, percent, 42));
        if (percent) {
            page[2 + 1020 * percent / 100] ^= 1;
            assert(!o2n_lab_verify(page, 12345, percent, 42));
        }
    }
    return 0;
}
