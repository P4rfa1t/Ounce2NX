#include <assert.h>
#include <stddef.h>

#include "nvn_kickoff.h"
#include "nvn_query_log.h"
#include "o2n/nvn_ops.h"

typedef struct {
    uint32_t offset, count, flags;
    bool last;
} Chunk;

typedef struct {
    Chunk calls[32];
    uint32_t results[32];
    size_t num_calls;
} Submission;

static size_t waits;

static uint32_t submit(void *ctx, uint32_t offset, uint32_t count, uint32_t flags, bool last)
{
    Submission *s = ctx;
    size_t call = s->num_calls++;
    assert(call < sizeof(s->calls) / sizeof(s->calls[0]));
    s->calls[call] = (Chunk){offset, count, flags, last};
    return s->results[call];
}

static void wait(void)
{
    waits++;
}

static void check(Chunk chunk, uint32_t offset, uint32_t count, uint32_t flags, bool last)
{
    assert(chunk.offset == offset);
    assert(chunk.count == count);
    assert(chunk.flags == flags);
    assert(chunk.last == last);
}

static void chunk_flags(void)
{
    static const uint32_t sizes[] = {0, 1, 255, 256, 257, 512, 796};
    static const uint32_t base_flags[] = {0x04, 0x14, 0x104};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        for (size_t b = 0; b < sizeof(base_flags) / sizeof(base_flags[0]); b++) {
            for (uint32_t fences = 0; fences < 4; fences++) {
                uint32_t size = sizes[i], base = base_flags[b], flags = base | fences;
                Submission s = {0};
                uint32_t submitted;
                assert(!o2n_kickoff_submit(size, flags, submit, wait, &s, &submitted));
                assert(submitted == size);
                assert(!waits);
                if (size <= 256) {
                    assert(s.num_calls == 1);
                    check(s.calls[0], 0, size, flags, true);
                    continue;
                }
                size_t last = (size - 1) / 256;
                assert(s.num_calls == last + 1);
                uint32_t first = base | (fences & 1u);
                if (fences & 1u) {
                    first &= ~0x100u;
                }
                check(s.calls[0], 0, 256, first, false);
                for (size_t j = 1; j < last; j++) {
                    check(s.calls[j], j * 256, 256, base, false);
                }
                check(s.calls[last], last * 256, size - last * 256, base | (fences & 2u), true);
            }
        }
    }
}

static void retry(void)
{
    uint32_t submitted;
    Submission recovered = {.results = {0xd5c, 0, 0xd5c, 0, 0xd5c, 0}};
    assert(!o2n_kickoff_submit(513, 0x17, submit, wait, &recovered, &submitted));
    assert(recovered.num_calls == 6 && waits == 3 && submitted == 513);
    for (size_t i = 0; i < 6; i += 2) {
        Chunk c = recovered.calls[i];
        check(recovered.calls[i + 1], c.offset, c.count, c.flags, c.last);
    }

    waits = 0;
    Submission exhausted = {0};
    for (size_t i = 0; i < 18; i++) {
        exhausted.results[i] = 0xd5c;
    }
    exhausted.results[1] = 0;
    assert(o2n_kickoff_submit(768, 0x104, submit, wait, &exhausted, &submitted) == 0xd5c);
    assert(exhausted.num_calls == 18 && waits == 16 && submitted == 256);
    check(exhausted.calls[17], 256, 256, 0x104, false);

    waits = 0;
    Submission failed = {.results = {0, 0x1234}};
    assert(o2n_kickoff_submit(768, 0x106, submit, wait, &failed, &submitted) == 0x1234);
    assert(failed.num_calls == 2 && !waits && submitted == 256);
}

int main(void)
{
    assert(OP_EVENT == 50);
    O2nQueryLog log = {0};
    unsigned lines = 0;
    for (unsigned i = 0; i < 157033; i++) {
        lines += o2n_query_note(&log, 256) != 0;
    }
    assert(lines == 39 && log.calls == 157033);
    assert(o2n_query_note(&log, 0) == 157034);
    assert(!o2n_query_note(&log, 0));
    assert(o2n_query_note(&log, -1) == 157036);
    chunk_flags();
    retry();
    return 0;
}
