#define _POSIX_C_SOURCE 200809L

/* Link with src/common/{config,util,patch,peek,log,upscale,bisect}.c.
   Pass a temporary game.ini path as the sole argument. */
#include <assert.h>
#include <stdio.h>

#ifdef O2N_TEST_THREADS
#include <pthread.h>
#endif

#include "o2n/commit.h"
#include "o2n/config.h"
#include "o2n/giveback.h"
#include "o2n/mem_wait.h"
#include "o2n/reclaim.h"
#include "o2n/rt_heal.h"

#define MIB (1ull << 20)

static O2nGameInfo game;

static void parse(const char *path, const char *lines, uint32_t bad)
{
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fputs("title_id = 1\n", f) >= 0);
    assert(fputs(lines, f) >= 0);
    assert(fclose(f) == 0);
    assert(o2n_game_info_load(&game, path));
    assert(game.resilience_bad_line == bad);
}

static void check_config(const char *path)
{
    parse(path, "", 0);
    assert(!game.audio_output_stream);
    assert(!game.movie_h264_scale_1080p);
    parse(path, "movie_h264_scale_1080p=on\n", 0);
    assert(game.movie_h264_scale_1080p);
    parse(path, "movie_h264_scale_1080p=off\n", 0);
    assert(!game.movie_h264_scale_1080p);
    parse(path, "movie_h264_scale_1080p=maybe\n", 2);
    assert(!game.movie_h264_scale_1080p);
    parse(path, "audio_output_stream=on\n", 0);
    assert(game.audio_output_stream);
    parse(path, "audio_output_stream=maybe\n", 2);
    assert(!game.buffer_headroom_mib && !game.buffer_headroom_bad_line);
    parse(path, "gpu_map_buffer_headroom_mib=1024\ngpu_map_headroom_mib=96\n", 0);
    assert(game.buffer_headroom_mib == 1024 && game.map_headroom_mib == 96);
    parse(path, "gpu_map_buffer_headroom_mib=1025\ngpu_map_buffer_headroom_mib=-1\n", 0);
    assert(game.buffer_headroom_bad_line == 2);
    parse(path, "gpu_map_buffer_headroom_mib=16\ngpu_map_buffer_headroom_mib=0\n", 0);
    assert(!game.buffer_headroom_mib && !game.buffer_headroom_bad_line);
    assert(!game.memory_reserve_mib && !game.memory_oom_wait_s);
    assert(!game.gpu_pool_share_kib && !game.tex_bind_convert);
    parse(path, "memory_reserve_mib=256\nmemory_oom_wait=120\ngpu_pool_share_kib=4096\n"
                "tex_bind_convert=on\nmemory_budget=1024\nmemory_budget_shadow=512\n", 0);
    assert(game.memory_reserve_mib == 256 && game.memory_oom_wait_s == 120);
    assert(game.gpu_pool_share_kib == 4096 && game.tex_bind_convert);
    assert(game.memory_budget_mib == 1024 && game.memory_budget_shadow_mib == 512);
    parse(path, "gpu_pool_share_kib=128\ntex_bind_convert=1\n", 0);
    assert(game.gpu_pool_share_kib == 128 && game.tex_bind_convert);
    parse(path, "memory_reserve_mib=0\nmemory_oom_wait=0\ngpu_pool_share_kib=0\n"
                "tex_bind_convert=off\n", 0);
    assert(!game.memory_reserve_mib && !game.memory_oom_wait_s);
    assert(!game.gpu_pool_share_kib && !game.tex_bind_convert);
    parse(path, "memory_reserve_mib=257\n", 2);
    parse(path, "memory_oom_wait=121\n", 2);
    parse(path, "memory_oom_wait=-1\n", 2);
    parse(path, "gpu_pool_share_kib=64\n", 2);
    parse(path, "gpu_pool_share_kib=384\n", 2);
    parse(path, "gpu_pool_share_kib=8192\n", 2);
    parse(path, "tex_bind_convert=maybe\nmemory_reserve_mib=300\n", 2);
}

static void check_reserve(void)
{
    assert(!o2n_pack_burst(false, 64 * MIB, 384 * MIB));
    assert(!o2n_pack_burst(true, 64 * MIB, 0));
    assert(!o2n_pack_burst(true, 384 * MIB, 384 * MIB));
    assert(o2n_pack_burst(true, 383 * MIB, 384 * MIB));
    assert(!o2n_reserve_urgent(false, 32 * MIB));
    assert(o2n_reserve_urgent(false, 32 * MIB - 1));
    assert(o2n_reserve_urgent(true, 1024 * MIB));
    O2nReserve r = {0};
    const uint64_t mark = 512 * MIB;
    assert(!o2n_reserve_take(&r, 1024 * MIB, mark, 0, 1));
    assert(!o2n_reserve_give(&r, 0));
    r.target = 40 * MIB;
    assert(!o2n_reserve_take(&r, 616 * MIB, mark, 0, 0));
    assert(!o2n_reserve_take(&r, 616 * MIB - 1, mark, 0, 1));
    uint64_t n = o2n_reserve_take(&r, 616 * MIB, mark, 0, 1);
    assert(n == r.target && !r.held);
    o2n_reserve_publish(&r, n, 0);
    assert(!o2n_reserve_take(&r, 616 * MIB, mark, 1, 1));
    assert(o2n_reserve_give(&r, 17 * MIB + 1) == 17 * MIB + 4096);
    n = o2n_reserve_give(&r, 1);
    assert(n == 16 * MIB);
    o2n_reserve_publish(&r, r.held - n, 100);
    assert(!o2n_reserve_take(&r, 592 * MIB, mark, 10099, 1));
    assert(o2n_reserve_take(&r, 592 * MIB, mark, 10100, 1) == n);
    o2n_reserve_publish(&r, r.held - o2n_reserve_give(&r, 0), 10100);
    assert(o2n_reserve_give(&r, UINT64_MAX) == 8 * MIB);
    o2n_reserve_publish(&r, 0, 10101);
    assert(!o2n_reserve_take(&r, 616 * MIB, mark, 20100, 2));
    n = o2n_reserve_take(&r, 616 * MIB, mark, 20101, 2);
    o2n_reserve_publish(&r, n, 20101);
    assert(r.held == r.target && r.acquisitions == 2 && r.releases == 3);
}

static void check_aside(void)
{
    O2nCommit c = {0};
    assert(offsetof(O2nCommit, gave_up) == 0x5c);
    assert(offsetof(O2nCommit, restore_gave_up) == 0x10e0);
    assert(offsetof(O2nCommit, restore_fail_far) == 0x10e8);
    assert(O2N_COMMIT_REPEAT_MAX == 520);
    assert(O2N_COMMIT_RESTORE_MAX > O2N_COMMIT_REPEAT_MAX && O2N_COMMIT_RESTORE_MAX <= 4095);
    assert(O2N_COMMIT_RESTORE_TRIES * O2N_COMMIT_OOM_WAIT_NS == 5000000000ull);
    assert(offsetof(O2nCommit, oom_waits) == 0x868);
    assert(offsetof(O2nCommit, sup_tls) == 0x10b8);
    assert(O2N_COMMIT_ASIDE == 0xfffeu && !o2n_commit_rc_waits(O2N_COMMIT_ASIDE));
    assert(o2n_commit_rc_waits(O2N_COMMIT_RC_LIMIT));
    assert(o2n_commit_rc_waits(O2N_COMMIT_RC_NOMEM));
    o2n_commit_wait_setup(&c, 0, 7);
    assert(o2n_commit_tries(&c, 8) == O2N_COMMIT_OOM_TRIES);
    assert(!o2n_commit_aside_wait_ns(&c, 0));
    assert(!o2n_commit_aside_terminal_rc(&c, O2N_COMMIT_ASIDE_PINNED, O2N_COMMIT_RC_LIMIT));
    assert(!o2n_commit_aside_terminal_rc(&c, O2N_COMMIT_ASIDE, O2N_COMMIT_RC_NOMEM));

    o2n_commit_wait_setup(&c, 120, 7);
    assert(o2n_commit_tries(&c, 8) == 24000);
    assert(o2n_commit_tries(&c, 7) == O2N_COMMIT_OOM_TRIES);
    assert(o2n_commit_aside_terminal_rc(&c, O2N_COMMIT_ASIDE_PINNED, O2N_COMMIT_RC_LIMIT) ==
           O2N_COMMIT_RC_LIMIT);
    assert(!o2n_commit_aside_terminal_rc(&c, O2N_COMMIT_ASIDE_PINNED, 0));
    assert(!o2n_commit_aside_terminal_rc(&c, O2N_COMMIT_ASIDE_REPEAT, O2N_COMMIT_RC_LIMIT));
    assert(!o2n_commit_aside_terminal_rc(&c, O2N_COMMIT_ASIDE_PROBE, O2N_COMMIT_RC_LIMIT));
    const uint64_t deadline = 120000000000ull;
    assert(o2n_commit_aside_wait_ns(&c, 0) == O2N_COMMIT_OOM_WAIT_NS);
    assert(o2n_commit_aside_wait_ns(&c, deadline - 1500000) == 1500000);
    assert(!o2n_commit_aside_wait_ns(&c, deadline));
    assert(!o2n_commit_aside_wait_ns(&c, deadline + 1));
}

#ifdef O2N_TEST_THREADS
typedef struct {
    O2nCommit commit;
    pthread_barrier_t step;
} AsideInterleave;

static void *exhaust_aside(void *arg)
{
    AsideInterleave *test = arg;
    const uint64_t deadline = 1000000000ull;
    assert(!o2n_commit_aside_wait_ns(&test->commit, deadline));
    uint32_t failure = o2n_commit_aside_terminal_rc(&test->commit, O2N_COMMIT_ASIDE,
                                                   O2N_COMMIT_RC_LIMIT);
    pthread_barrier_wait(&test->step);
    pthread_barrier_wait(&test->step);
    /* The original slot still reports the original error after the peer
       maps successfully, and cannot spend another budget on this fault. */
    assert(failure == O2N_COMMIT_RC_LIMIT);
    assert(!o2n_commit_aside_wait_ns(&test->commit, deadline));
    return NULL;
}

static void check_aside_interleave(void)
{
    AsideInterleave test = {0};
    pthread_t fault;
    o2n_commit_wait_setup(&test.commit, 1, 7);
    assert(!pthread_barrier_init(&test.step, NULL, 2));
    assert(!pthread_create(&fault, NULL, exhaust_aside, &test));
    pthread_barrier_wait(&test.step);
    /* A separate fault starts after the first one has exhausted its wait. */
    assert(o2n_commit_aside_wait_ns(&test.commit, 0) == O2N_COMMIT_OOM_WAIT_NS);
    assert(!o2n_commit_aside_terminal_rc(&test.commit, O2N_COMMIT_ASIDE, 0));
    pthread_barrier_wait(&test.step);
    assert(!pthread_join(fault, NULL));
    assert(!pthread_barrier_destroy(&test.step));
}
#endif

static void check_phys_retry(void)
{
    O2nCommit c = {0};
    o2n_commit_wait_setup(&c, 30, 7);
    const uint64_t need = 4096, deadline = 30000000000ull;
    uint64_t available = 15 * MIB, elapsed = 0;
    uint32_t rounds = 0, pending = 0;
    while (!o2n_gb_phys_fits(available, need)) {
        if (!o2n_commit_phys_retry(&c, 8, true, elapsed, rounds, rounds)) {
            break;
        }
        o2n_wait_post(&pending, O2N_WAIT_MAP);
        assert(o2n_wait_take(&pending) == O2N_WAIT_MAP);
        elapsed += O2N_COMMIT_OOM_WAIT_NS;
        if (++rounds == 40) {
            available = 16 * MIB;
        } else if (rounds == 41) {
            available = 19 * MIB;
        }
    }
    assert(rounds == 41 && o2n_gb_phys_fits(available, need));
    assert(o2n_gb_phys_fits(16 * MIB + need, need));
    /* Early signals can exhaust the nominal retry count before timeout. */
    assert(o2n_commit_phys_retry(&c, 8, true, deadline - 1, 9000, 100));
    assert(!o2n_commit_phys_retry(&c, 8, true, deadline, 10, 0));
    assert(!o2n_commit_phys_retry(&c, 8, false, 0, 1, 10));
    assert(!o2n_commit_phys_retry(&c, 7, true, 0, O2N_COMMIT_OOM_TRIES, 0));
    o2n_commit_wait_setup(&c, 0, 7);
    assert(!o2n_commit_phys_retry(&c, 8, true, 0, 1, 2));
}

static void check_owner_wait(void)
{
    const uint64_t tls = 8, another = 16, budget = O2N_COMMIT_OOM_WAIT_NS;
    assert(!o2n_phys_wait_slice(0, tls, 0, budget));
    assert(!o2n_phys_wait_slice(tls, tls, 0, budget));
    assert(o2n_phys_wait_slice(another, tls, 0, budget) == O2N_PHYS_POLL_NS);
    assert(o2n_phys_wait_slice(another, tls, budget - 1, budget) == 1);
    assert(!o2n_phys_wait_slice(another, tls, budget, budget));
    assert(!o2n_phys_wait_slice(another, tls, 0, 0));
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    check_config(argv[1]);
    check_reserve();
    check_aside();
#ifdef O2N_TEST_THREADS
    check_aside_interleave();
#endif
    check_phys_retry();
    check_owner_wait();
    const uint64_t need = 0x3c0000;
    const uint64_t sizes[] = {need, 0x780000, 0x6e0000, 2 * MIB, 16 * MIB};
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        O2nGbAttempt a = {.need = sizes[i], .available = 16 * MIB};
        assert(!o2n_gb_phys_fits(a.available, a.need));
        assert(o2n_rt_backing_ms(true, true, false, 10, a.need, a, true) == 1500);
        assert(o2n_rt_backing_ms(true, true, true, 20, a.need, a, true) == 1500);
        assert(o2n_rt_backing_ms(true, true, false, 10, a.need, a, false) == 320);
        a.available += a.need;
        assert(o2n_rt_backing_ms(true, true, true, 20, a.need, a, true) == 320);
    }
    O2nGbAttempt a = {.need = need, .available = 1 * MIB};
    assert(o2n_rt_backing_ms(true, true, false, 10, 16 * MIB + 1, a, true) == 320);
    assert(o2n_rt_backing_ms(true, true, false, 10, 64 * MIB, a, true) == 320);
    assert(o2n_rt_backing_ms(true, true, true, 20, 128 * MIB, a, true) == 320);
    assert(!o2n_rt_backing_ms(false, true, true, 20, need, a, true));
    assert(!o2n_rt_backing_ms(true, false, false, 10, need, a, true));
    assert(!o2n_rt_backing_ms(true, true, false, 10, 128 * MIB, a, true));
    assert(!o2n_rt_backing_ms(true, true, true, 2, need, a, true));
    assert(!o2n_rt_backing_ms(true, true, false, 1, need, a, true));
    assert(!o2n_gb_phys_fits(16 * MIB + need - 1, need));
    assert(o2n_gb_phys_fits(16 * MIB + need, need));
    return 0;
}
