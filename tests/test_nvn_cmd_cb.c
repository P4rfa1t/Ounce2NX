#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/nvn_cmd.h"
#include "o2n/nvn_ops.h"

typedef struct {
    int cmd_calls;
    int ctl_calls;
    uint8_t extra_cmd[256];
    uint8_t extra_ctl[256];
} CbState;

static void mem_cb(void *cmdbuf, int event, size_t min_size, void *user)
{
    (void)min_size;
    O2nNvnCmd *c = (O2nNvnCmd *)cmdbuf;
    CbState *st = (CbState *)user;
    if (event == O2N_NVN_OUT_OF_COMMAND_MEMORY) {
        st->cmd_calls++;
        o2n_nvn_cmd_add_command(c, st->extra_cmd, sizeof(st->extra_cmd));
    } else if (event == O2N_NVN_OUT_OF_CONTROL_MEMORY) {
        st->ctl_calls++;
        o2n_nvn_cmd_add_control(c, st->extra_ctl, sizeof(st->extra_ctl));
    }
}

static _Alignas(16) uint8_t spill[2][O2N_NVN_SPILL_BLOCK];
static unsigned spills_allocated, spills_freed;

static void *spill_alloc(void)
{
    return spills_allocated < 2 ? spill[spills_allocated++] : NULL;
}

static void spill_free(void *block)
{
    assert(block == spill[1 - spills_freed]);
    spills_freed++;
}

static void test_disabled_callbacks_with_spills(void)
{
    O2nNvnCmd c = {.game10 = 0x1234};
    CbState st = {0};
    g_o2n_nvn_cmd_spill = true;
    g_o2n_nvn_spill_alloc = spill_alloc;
    g_o2n_nvn_spill_free = spill_free;
    o2n_nvn_cmd_init(&c, NULL);
    o2n_nvn_cmd_fini(&c);
    o2n_nvn_cmd_init(&c, NULL);
    assert(c.game10 == 0x1234);
    o2n_nvn_cmd_set_callback(&c, mem_cb);
    o2n_nvn_cmd_set_callback_data(&c, &st);
    o2n_nvn_cmd_set_callback_enabled(&c, O2N_NVN_OUT_OF_COMMAND_MEMORY, false);
    o2n_nvn_cmd_set_callback_enabled(&c, O2N_NVN_OUT_OF_CONTROL_MEMORY, false);
    o2n_nvn_cmd_begin(&c);
    assert(o2n_nvn_cmd_put(&c, 1, 8));
    assert(!o2n_nvn_cmd_put(&c, 1, O2N_NVN_SPILL_DATA));
    assert(o2n_nvn_cmd_end(&c));
    assert(!st.cmd_calls && !st.ctl_calls && c.cb_skipped == 1);
    assert(c.spill_used == 2 && !c.cmd_used && !c.ctl_used);
    o2n_nvn_cmd_fini(&c);
    assert(spills_freed == 2 && c.game10 == 0x1234);
}

static uint64_t read_entry(uint64_t handle, unsigned at)
{
    assert(handle);
    return ((const uint64_t *)(uintptr_t)handle)[at];
}

static uint64_t finish_tagged(O2nNvnCmd *c)
{
    return o2n_nvn_cmd_tag_deferred(c, o2n_nvn_cmd_end(c));
}

static void test_deferred_lists(void)
{
    _Alignas(8) uint64_t cmd[512], ctl[256], tiny_ctl[2];
    O2nNvnCmd c = {0};
    o2n_nvn_cmd_init(&c, NULL);
    o2n_nvn_cmd_add_command(&c, cmd, sizeof(cmd));
    o2n_nvn_cmd_add_control(&c, ctl, sizeof(ctl));

    o2n_nvn_cmd_begin(&c);
    assert(o2n_nvn_cmd_put(&c, OP_DRAW, 8));
    uint64_t plain = finish_tagged(&c);
    assert(!o2n_nvn_cmd_has_deferred(plain));
    assert(o2n_nvn_cmd_pieces(plain, 16) == 1);

    o2n_nvn_cmd_begin(&c);
    assert(o2n_nvn_cmd_call(&c, plain));
    o2n_nvn_cmd_split(&c);
    assert(o2n_nvn_cmd_put(&c, OP_DEFER, 32));
    assert(o2n_nvn_cmd_put(&c, OP_DEFER, 32));
    assert(o2n_nvn_cmd_put(&c, OP_DRAW, 8));
    o2n_nvn_cmd_split(&c);
    assert(o2n_nvn_cmd_put(&c, OP_DEFER, 32));
    uint64_t deferred = finish_tagged(&c);
    assert(o2n_nvn_cmd_has_deferred(deferred));
    assert(o2n_nvn_cmd_pieces(deferred, 16) == 3);
    assert(read_entry(deferred, 0) >> 62 == O2N_NVN_CTL_LINK);

    o2n_nvn_cmd_begin(&c);
    assert(o2n_nvn_cmd_call(&c, deferred));
    uint64_t called = finish_tagged(&c);
    assert(o2n_nvn_cmd_has_deferred(called));

    o2n_nvn_cmd_begin(&c);
    assert(o2n_nvn_cmd_call(&c, called));
    assert(o2n_nvn_cmd_has_deferred(finish_tagged(&c)));

    o2n_nvn_cmd_begin(&c);
    assert(o2n_nvn_cmd_copy(&c, deferred, OP_DEFER));
    uint64_t copied = finish_tagged(&c);
    assert(o2n_nvn_cmd_has_deferred(copied));

    o2n_nvn_cmd_add_control(&c, tiny_ctl, sizeof(tiny_ctl));
    o2n_nvn_cmd_begin(&c);
    assert(o2n_nvn_cmd_put(&c, OP_DRAW, 8));
    assert(o2n_nvn_cmd_put(&c, OP_DEFER, 8));
    uint64_t tight = finish_tagged(&c);
    assert(read_entry(tight, 0) >> 62 == O2N_NVN_CTL_PIECE);
    assert(o2n_nvn_cmd_has_deferred(tight));
    assert(o2n_nvn_cmd_pieces(tight, 16) == 1);
    assert(!o2n_nvn_cmd_has_deferred(0));
    assert(!o2n_nvn_cmd_put(NULL, OP_DRAW, 8));

    uint64_t bad[] = {(uint64_t)O2N_NVN_CTL_PIECE << 62 | 1ull << 44, 0};
    O2nNvnWalk w;
    uint8_t window[16];
    intptr_t delta;
    o2n_nvn_cmd_walk((uintptr_t)bad, NULL, NULL, &w);
    assert(w.bad == 1 && w.records == 0);
    o2n_nvn_cmd_walk_win_inline((uintptr_t)bad, NULL, NULL, window, sizeof(window), &delta, &w);
    assert(w.bad == 1 && w.records == 0 && delta == 0);
    assert(o2n_nvn_cmd_pieces((uintptr_t)bad, 8) < 0);
    uint64_t flat[2] = {1, 1};
    o2n_nvn_cmd_flatten((uintptr_t)bad, flat, 1);
    assert(!flat[0] && flat[1] == 1);
    uint64_t null_tag[] = {UINT64_C(2) << 62 | (uint64_t)(O2N_NVN_DEFER_LINK_TAG + 1) << 44, 0};
    assert(!o2n_nvn_cmd_has_deferred((uintptr_t)null_tag));
    o2n_nvn_cmd_walk_win_inline(plain, NULL, NULL, window, 1, NULL, &w);
    assert(!w.bad && w.records == 1);
}

int main(void)
{
    o2n_nvn_cmd_init(NULL, NULL);
    o2n_nvn_cmd_fini(NULL);
    o2n_nvn_cmd_add_command(NULL, NULL, 32);
    o2n_nvn_cmd_add_control(NULL, NULL, 32);
    o2n_nvn_cmd_set_callback(NULL, mem_cb);
    o2n_nvn_cmd_set_callback_data(NULL, NULL);
    o2n_nvn_cmd_set_callback_enabled(NULL, O2N_NVN_OUT_OF_COMMAND_MEMORY, true);
    assert(!o2n_nvn_cmd_command_free(NULL));
    assert(!o2n_nvn_cmd_control_free(NULL));
    test_deferred_lists();
    O2nNvnCmd c = {0};
    CbState st = {0};
    uint8_t ctl_small[16];
    uint8_t cmd_small[16];

    o2n_nvn_cmd_init(&c, NULL);
    o2n_nvn_cmd_set_callback(&c, mem_cb);
    o2n_nvn_cmd_set_callback_data(&c, &st);
    o2n_nvn_cmd_add_control(&c, ctl_small, sizeof(ctl_small));
    o2n_nvn_cmd_add_command(&c, cmd_small, sizeof(cmd_small));
    o2n_nvn_cmd_add_command(&c, NULL, SIZE_MAX);
    o2n_nvn_cmd_add_control(&c, NULL, SIZE_MAX);
    assert(o2n_nvn_cmd_command_free(&c) >= 8);
    assert(o2n_nvn_cmd_control_free(&c) >= 8);
    o2n_nvn_cmd_begin(&c);

    /* Turn off command-memory callback only: oversized record must drop without calling mem_cb. */
    o2n_nvn_cmd_set_callback_enabled(&c, O2N_NVN_OUT_OF_COMMAND_MEMORY, false);
    assert(o2n_nvn_cmd_put(&c, 1, 64) == NULL);
    assert(st.cmd_calls == 0);
    assert(st.ctl_calls == 0);
    assert(c.cb_skipped == 1);
    assert(g_o2n_nvn_cb_skipped == 1);
    assert(c.drops == 1);

    /* Re-enable command-memory callback: next oversized record invokes mem_cb and succeeds. */
    o2n_nvn_cmd_set_callback_enabled(&c, O2N_NVN_OUT_OF_COMMAND_MEMORY, true);
    assert(o2n_nvn_cmd_put(&c, 1, 64) != NULL);
    assert(st.cmd_calls == 1);
    assert(c.cb_skipped == 1);

    /* Turn off control-memory callback independently and verify isolation. */
    O2nNvnCmd c2 = {0};
    CbState st2 = {0};
    uint8_t cmd2[64];
    o2n_nvn_cmd_init(&c2, NULL);
    o2n_nvn_cmd_set_callback(&c2, mem_cb);
    o2n_nvn_cmd_set_callback_data(&c2, &st2);
    o2n_nvn_cmd_add_command(&c2, cmd2, sizeof(cmd2));
    o2n_nvn_cmd_begin(&c2);
    o2n_nvn_cmd_set_callback_enabled(&c2, O2N_NVN_OUT_OF_CONTROL_MEMORY, false);
    assert(o2n_nvn_cmd_put(&c2, 1, 8) != NULL);
    assert(o2n_nvn_cmd_end(&c2) == 0);
    assert(st2.ctl_calls == 0);
    assert(c2.cb_skipped >= 1);
    assert(g_o2n_nvn_cb_skipped >= 2);
    test_disabled_callbacks_with_spills();
    return 0;
}
