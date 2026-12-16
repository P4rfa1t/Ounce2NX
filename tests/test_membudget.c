#include <assert.h>
#include <stdio.h>

#include "o2n/config.h"
#include "o2n/membudget.h"

#define MIB (1ull << 20)

static void check_queries(void)
{
    const uint64_t total = 8192 * MIB, used = 5120 * MIB, limit = 2048 * MIB;
    O2nBudgetStats s = {.min_free = UINT64_MAX};
    assert(o2n_budget_query(&s, 7, total, used, 0, limit, limit) == used);
    assert(o2n_budget_query(&s, 22, total, used, 256 * MIB - 1, limit, limit) == used);
    assert(o2n_budget_query(&s, 21, total, used, limit, limit, limit) == used);
    assert(!s.queries_id7 && !s.queries_id22 && s.min_free == UINT64_MAX);
    assert(!s.active_clamps && !s.shadow_clamps);

    assert(o2n_budget_query(&s, 7, total, used, 256 * MIB, 0, 0) == used);
    assert(o2n_budget_query(&s, 22, total, used, limit, 0, 0) == used);
    assert(s.queries_id7 == 1 && s.queries_id22 == 1 && s.min_free == total - used);
    assert(!s.active_clamps && !s.shadow_clamps);

    assert(o2n_budget_query(&s, 7, total, used, 256 * MIB, limit, 0) == total - 1792 * MIB);
    assert(s.min_free == 1792 * MIB);
    assert(o2n_budget_query(&s, 7, total, used, limit - 1, limit, 0) == total - 1);
    assert(s.min_free == 1);
    assert(o2n_budget_query(&s, 22, total, used, limit, limit, 0) == total);
    assert(o2n_budget_query(&s, 7, total, used, limit + 1, limit, 0) == total);
    assert(o2n_budget_query(&s, 22, total, total - 1, limit - 2, limit, 0) == total - 1);
    assert(s.queries_id7 == 4 && s.queries_id22 == 3 && s.min_free == 0);
    assert(s.active_clamps == 4 && s.active_zero == 2 && !s.shadow_clamps);

    assert(o2n_budget_used(total, total, limit, limit) == total);
    assert(o2n_budget_used(total, total + 1, limit, limit) == total + 1);
    assert(o2n_budget_used(UINT64_MAX, 0, UINT64_MAX, limit) == UINT64_MAX);
    assert(o2n_budget_used(total, used, limit, UINT64_MAX) == used);
    assert(o2n_budget_used(0, 0, limit, limit) == 0);
}

static void check_shadow(void)
{
    const uint64_t total = 4096 * MIB, used = 1024 * MIB, limit = 2048 * MIB;
    O2nBudgetStats s = {.min_free = UINT64_MAX};
    assert(o2n_budget_query(&s, 22, total, used, limit - 12, 0, limit) == used);
    assert(o2n_budget_query(&s, 7, total, used, limit - 24, 0, limit) == used);
    assert(o2n_budget_query(&s, 22, total, total - 16, limit - 16, 0, limit) == total - 16);
    assert(s.queries_id7 == 1 && s.queries_id22 == 2 && s.min_free == 12);
    assert(!s.active_clamps && !s.active_zero && s.shadow_clamps == 2);
    /* A tighter active limit must not mask a hypothetical shadow clamp. */
    assert(o2n_budget_query(&s, 7, total, used, limit - 4, limit / 2, limit) == total);
    assert(s.active_clamps == 1 && s.shadow_clamps == 3 && s.min_free == 4);
    assert(o2n_budget_query(&s, 22, total, used, limit + 1, 0, limit) == used);
    assert(s.active_clamps == 1 && s.shadow_clamps == 4 && s.min_free == 0);
}

static void check_config(const char *path, const char *lines, uint32_t active, uint32_t shadow,
                         uint32_t bad_line)
{
    static O2nGameInfo game;
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fputs("title_id = 1\n", f) >= 0);
    assert(fputs(lines, f) >= 0);
    assert(fclose(f) == 0);
    assert(o2n_game_info_load(&game, path));
    assert(game.memory_budget_mib == active && game.memory_budget_shadow_mib == shadow);
    assert(game.memory_budget_bad_line == bad_line);
}

int main(int argc, char **argv)
{
    assert(argc == 2); /* Temporary game.ini path. */
    check_queries();
    check_shadow();
    check_config(argv[1], "", 0, 0, 0);
    check_config(argv[1], "memory_budget_shadow = 2048\n", 0, 2048, 0);
    check_config(argv[1], "memory_budget = 512\nmemory_budget_shadow = 16384\n", 512, 16384, 0);
    check_config(argv[1], "memory_budget = 2048\nmemory_budget = 0\nmemory_budget_shadow = 0\n",
                 0, 0, 0);
    check_config(argv[1], "memory_budget = 1024\nmemory_budget = 511\n", 1024, 0, 3);
    check_config(argv[1], "memory_budget_shadow = 16385\nmemory_budget = -1\n", 0, 0, 2);
    check_config(argv[1], "memory_budget_shadow = bad\n", 0, 0, 2);
    return 0;
}
