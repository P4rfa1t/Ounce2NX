#include "o2n/cardq.h"
#include "o2n/gpu_fast.h"
#include "o2n/mem_calm.h"
#include "o2n/hook.h"

#include <assert.h>
#include <stdio.h>

static O2nGameInfo game;

static void o2n_parse(const char *text)
{
    FILE *f = fopen("wave1.ini", "wb");
    assert(f && fputs("title_id = 1\n", f) >= 0 && fputs(text, f) >= 0 && !fclose(f));
    assert(o2n_game_info_load(&game, "wave1.ini"));
    assert(!remove("wave1.ini"));
}

static const uintptr_t engine_ptr = UINT64_C(0x0000001d4cc9b000);
static const uintptr_t cache_ptr = UINT64_C(0x0000002e12345000);
static uint64_t tick, available, force_arg, page_arg, room, used;
static unsigned enters, forces, pages, evictions, queries;
static bool in_page;

uint64_t o2n_calm_tick(void)
{
    return tick;
}

bool o2n_free_bytes(uint64_t *out)
{
    queries++;
    *out = available;
    return available != UINT64_MAX;
}

static void conditional(uintptr_t engine)
{
    assert(engine == engine_ptr);
    enters++;
}

static void force(uintptr_t engine, uint64_t full)
{
    assert(engine == engine_ptr);
    force_arg = full;
    forces++;
}

/* Model the original's slow path. Only it may select an arena, pass a
   writable local ID and apply the helper's 64-bit return to both counters. */
static uint64_t evict(uintptr_t arena, uint64_t bytes, uint32_t *id)
{
    assert(in_page && arena == cache_ptr + 0xd8);
    assert(bytes == UINT64_C(0x100003000));
    assert(id && *id == 1);
    *id = 0;
    evictions++;
    return UINT64_C(0x100004000);
}

static void ensure_room(uintptr_t cache, uint64_t want)
{
    assert(cache == cache_ptr);
    pages++;
    page_arg = want;
    if (want > room) {
        O2nPageEvict helper = evict;
        uint32_t id = 1;
        in_page = true;
        uint64_t freed = helper(cache + 0xd8, want - room, &id);
        in_page = false;
        assert(!id);
        room += freed;
        used -= freed;
    }
}

static void test_memory_hooks(void)
{
    g_o2n_calm = (O2nMemCalm){.enter_body = (uintptr_t)conditional, .try_body = (uintptr_t)force,
                             .page_body = (uintptr_t)ensure_room, .gc_min_mib = 256};
    tick = 10 * O2N_CALM_SECOND;
    available = 722u << 20;
    o2n_calm_present(tick - 1);
    o2n_calm_present(tick);
    o2n_collect_enter(engine_ptr);
    assert(enters == 1 && g_o2n_calm.last_enter == tick);
    o2n_collect_enter(engine_ptr);
    assert(enters == 1 && g_o2n_calm.deferred == 1);
    const uint64_t flags = UINT64_C(0xffab1234aaaaaa00);
    const uint64_t requests[] = {0, flags, flags | 1};
    unsigned before = queries;
    for (unsigned i = 0; i < 3; i++) {
        assert(!g_o2n_calm.full_pending);
        o2n_collect_try(engine_ptr, requests[i]);
        assert(forces == i + 1 && force_arg == requests[i] && g_o2n_calm.full_pending);
        o2n_collect_enter(engine_ptr);
        assert(enters == i + 2 && !g_o2n_calm.full_pending && queries == before);
        assert(g_o2n_calm.deferred == 1); /* Even full == 0 bypasses deferral. */
    }
    o2n_collect_enter(engine_ptr);
    assert(enters == 4 && g_o2n_calm.deferred == 2);
    available = UINT64_MAX;
    o2n_collect_enter(engine_ptr);
    assert(enters == 5);
    available = 1;
    o2n_collect_enter(engine_ptr);
    assert(enters == 6);

    before = queries;
    room = 0x2000;
    used = UINT64_C(0x100005000);
    o2n_page_cache(cache_ptr, room);
    assert(pages == 1 && page_arg == room && !evictions);
    o2n_page_cache(cache_ptr, UINT64_C(0x100005000));
    assert(pages == 2 && page_arg == UINT64_C(0x100005000) && evictions == 1);
    assert(room == UINT64_C(0x100006000) && used == 0x1000);
    assert(queries == before && !g_o2n_calm.flushes);
}

static void test_wrap(uint32_t entry)
{
    const uint64_t base = UINT64_C(0x1234000000);
    uint32_t code[] = {entry, 0}, patch[O2N_HOOK_WRAP_WORDS];
    O2nRewriteTarget t = {.patch = patch, .patch_addr = base + 0x100,
                          .patch_cap = O2N_HOOK_WRAP_WORDS};
    uint64_t body;
    char why[128];
    assert(o2n_hook_install_wrap_at((uint8_t *)code, sizeof(code), base, &t, 0, engine_ptr,
                                    &body, why, sizeof(why)));
    /* B, mov w17, ldr x16, BR. No link, stack or argument writes. */
    assert(code[0] == 0x14000040 && patch[0] == 0x52800011);
    assert(patch[1] == 0x58000070 && patch[2] == 0xd61f0200);
    assert(((uint64_t)patch[5] << 32 | patch[4]) == engine_ptr);
    assert(body == t.patch_addr + 24 && patch[6] == entry);
    assert(patch[7] == (0x14000000u | (((base + 4 - (body + 4)) >> 2) & 0x03ffffffu)));
}

static void test_card_quiet(void)
{
    const uint64_t end = O2N_CARDQ_TICK_HZ, now = end + O2N_CARDQ_TICK_HZ / 1000;
    const uint64_t expiry = end + 2 * O2N_CARDQ_TICK_HZ / 1000;
    O2nCardQ q = {0};
    o2n_cardq_read_completed(&q, end);
    assert(!q.burst_end);
    o2n_cardq_read_completed(&q, end + O2N_CARDQ_BURST_TICKS + 1);
    assert(!q.burst_end);
    o2n_cardq_sync_begin(&q);
    o2n_cardq_sync_end_at(&q, end + 2 * O2N_CARDQ_BURST_TICKS + 1);
    assert(q.burst_end == q.read_end && !q.sync_readers);
    o2n_cardq_read_completed(&q, end); /* Late report cannot rewind the clocks. */
    assert(q.burst_end == q.read_end && q.read_end == end + 2 * O2N_CARDQ_BURST_TICKS + 1);
    assert(!o2n_card_quiet_wait_ns(false, end, now, 0, false, false, 0, true));
    const uint64_t budget = O2N_CARDQ_RUN_PAUSE_NS;
    assert(o2n_card_quiet_wait_ns(false, end, now, 0, false, false, 3, false) == O2N_CARDQ_STEP_NS);
    assert(o2n_card_quiet_wait_ns(false, end, expiry - 1, 0, false, false, 3, false) == 52);
    assert(!o2n_card_quiet_wait_ns(false, end, expiry, 0, false, false, 3, false));
    assert(!o2n_card_quiet_wait_ns(false, 0, 1, 0, false, false, 3, false));
    assert(!o2n_card_quiet_wait_ns(false, end, end - 1, 0, false, false, 3, false));
    assert(!o2n_card_quiet_wait_ns(true, end, now, 0, false, false, 3, false));
    assert(o2n_card_quiet_wait_ns(false, end, now, budget - 1, false, false, 3, false) == 1);
    assert(!o2n_card_quiet_wait_ns(false, end, now, budget, false, false, 3, false));
    assert(!o2n_card_quiet_wait_ns(false, end, now, 0, true, false, 3, false));
    assert(!o2n_card_quiet_wait_ns(false, end, now, 0, false, true, 3, false));
    assert(!o2n_card_quiet_wait_ns(false, end, now, 0, false, false, 4, false));
}

int main(void)
{
    test_card_quiet();
    test_memory_hooks();
    test_wrap(0xd503237f);
    test_wrap(0xf9401008);
    O2nShaderReplay *r = &game.shader_replay;
    o2n_parse("");
    assert(!r->gpu_quad_clear && !r->gpu_present_direct && !game.page_min_mib && !game.gc_min_mib);
    o2n_parse("gpu_quad_clear = on\ngpu_present_direct = on\n"
              "quad_clear_zero = 0000000000000001 0000000000000002\n"
              "page_cache = on main+0x10 0xf9401008 0x20 96\n"
              "collect_calm = on main+0x30 0xd503237f main+0x40 0xd503237f 128\n");
    assert(!game.shader_replay_bad_line && r->gpu_quad_clear && r->gpu_present_direct);
    assert(!game.mem_calm_bad_line && game.page_cache.offset == 16 && game.page_flush.offset == 32);
    assert(game.gc_enter.offset == 48 && game.gc_try.offset == 64 && game.gc_min_mib == 128);
    assert(game.page_min_mib == 96 && game.page_cache.old_word == 0xf9401008);
    for (unsigned m = 0; m < 32; m++) {
        assert(o2n_gpu_quad_clear(r, 1, 2, m & 1, m & 2, m & 4, m & 8, m & 16) == (m == 31));
        assert(o2n_gpu_present_direct(1280, 720, (m & 1) ? 1280 : 1920, (m & 2) ? 720 : 1080,
                                      m & 4, m & 8, !(m & 16)) == (m == 31));
    }
    assert(!o2n_gpu_quad_clear(r, 1, 3, true, true, true, true, true));
    r->gpu_quad_clear = false;
    assert(!o2n_gpu_quad_clear(r, 1, 2, true, true, true, true, true));
    o2n_parse("collect_calm = on main+0x30 0xd503237f main+0x40 0xd503237f\n");
    assert(game.gc_min_mib == 256 && !game.mem_calm_bad_line);
    o2n_parse("page_cache = off\ncollect_calm = off\n");
    assert(game.page_cache_set && game.collect_calm_set);
    assert(!game.page_cache.module[0] && !game.page_flush.module[0]);
    assert(!game.gc_enter.module[0] && !game.gc_try.module[0]);
    assert(!game.page_min_mib && !game.gc_min_mib && !game.mem_calm_bad_line);
    o2n_parse("page_cache = on main+0x10 0xf9401008 0x21 96\n");
    assert(game.mem_calm_bad_line == 2 && !game.page_min_mib);
    o2n_parse("collect_calm = on main+0x30 0xd503237f main+0x30 0xd503237f\n");
    assert(game.mem_calm_bad_line == 2 && !game.gc_min_mib);
    o2n_parse("gpu_present_direct = maybe\n");
    assert(game.shader_replay_bad_line == 2 && !r->gpu_present_direct);
    o2n_parse("gpu_quad_clear = yes\n");
    assert(game.shader_replay_bad_line == 2 && !r->gpu_quad_clear);
    const uint64_t second = O2N_CALM_SECOND, now = 10 * second, limit = 96u << 20;
    assert(o2n_page_due(now, now - second, limit - 1, 96));
    assert(!o2n_page_due(now, now - second + 1, limit - 1, 96));
    assert(!o2n_page_due(now, 0, limit, 96));
    assert(o2n_collect_defer(now, now, now - second, limit, 96, false));
    assert(!o2n_collect_defer(now, now, now - second, limit - 1, 96, false));
    assert(!o2n_collect_defer(now, now, now - second, limit, 96, true));
    assert(!o2n_collect_defer(now, now, now - 5 * second, limit, 96, false));
    assert(!o2n_collect_defer(now, now - second / 4, now - second, limit, 96, false));
    assert(!o2n_collect_defer(now, now, 0, limit, 96, false));
    return 0;
}
