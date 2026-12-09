#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "o2n/log.h"
#include "o2n/nvn_fmt.h"

typedef struct {
    char lines[32][64];
    size_t count;
    int extra_on_first;
} Capture;

static void capture_sink(void *ctx, const char *line, size_t len)
{
    Capture *cap = (Capture *)ctx;
    if (cap->extra_on_first > 0) {
        int n = cap->extra_on_first;
        cap->extra_on_first = 0;
        for (int i = 0; i < n; i++) {
            O2N_INFO("mid %d", i);
        }
    }
    assert(cap->count < 32);
    assert(len < sizeof(cap->lines[0]));
    memcpy(cap->lines[cap->count], line, len);
    cap->lines[cap->count][len] = '\0';
    cap->count++;
}

int main(void)
{
    int32_t v = 0;
    assert(o2n_nvn_device_info(0x85, &v));
    assert(v == 32);

    o2n_log_set_level(O2N_LOG_INFO);
    for (int i = 0; i < 6; i++) {
        O2N_INFO("msg %d", i);
    }

    Capture cap = {.extra_on_first = 3};
    assert(o2n_log_drain(capture_sink, &cap, 0) == 0);

    size_t n1 = o2n_log_drain(capture_sink, &cap, 4);
    assert(n1 == 4);
    assert(cap.count == 4);
    assert(strcmp(cap.lines[0], "I msg 0") == 0);
    assert(strcmp(cap.lines[3], "I msg 3") == 0);

    /* Snapshot semantics: a batch larger than remaining must include the
       later records in order on the next drain without corruption. */
    size_t n2 = o2n_log_drain(capture_sink, &cap, 16);
    assert(n2 == 5);
    assert(cap.count == 9);
    assert(strcmp(cap.lines[4], "I msg 4") == 0);
    assert(strcmp(cap.lines[5], "I msg 5") == 0);
    assert(strcmp(cap.lines[6], "I mid 0") == 0);
    assert(strcmp(cap.lines[8], "I mid 2") == 0);
    assert(o2n_log_drain(capture_sink, &cap, 16) == 0);

    /* Wraparound beyond 8192 slots updates dropped count cleanly. */
    for (int i = 0; i < 9000; i++) {
        O2N_INFO("flood %d", i);
    }
    assert(o2n_log_dropped() == 0);
    Capture drop_cap = {0};
    size_t n3 = o2n_log_drain(capture_sink, &drop_cap, 2);
    assert(n3 == 2);
    assert(o2n_log_dropped() == 9000u - 8192u);
    assert(strstr(drop_cap.lines[0], "I flood 808") != NULL);
    return 0;
}
