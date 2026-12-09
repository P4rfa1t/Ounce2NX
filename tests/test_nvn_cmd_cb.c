#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/nvn_cmd.h"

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

int main(void)
{
    O2nNvnCmd c;
    CbState st = {0};
    uint8_t ctl_small[16];
    uint8_t cmd_small[16];

    o2n_nvn_cmd_init(&c, NULL);
    o2n_nvn_cmd_set_callback(&c, mem_cb);
    o2n_nvn_cmd_set_callback_data(&c, &st);
    o2n_nvn_cmd_add_control(&c, ctl_small, sizeof(ctl_small));
    o2n_nvn_cmd_add_command(&c, cmd_small, sizeof(cmd_small));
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
    O2nNvnCmd c2;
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
    return 0;
}
