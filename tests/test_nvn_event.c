#include <assert.h>
#include <stddef.h>

#include "../src/runtime/nvn_event.h"

static unsigned commands, barriers;
static DkPipelinePos signal_pos;
static DkVarOp signal_op;
static uint32_t signal_value;
static uint32_t producer_data, published_data, semaphore;

void dkCmdBufBarrier(DkCmdBuf cb, DkBarrier barrier, uint32_t invalidation)
{
    assert(cb == NULL && barrier == DkBarrier_Full && invalidation == DkInvalidateFlags_L2Cache);
    assert(commands == 0);
    commands++;
    barriers++;
    published_data = producer_data;
}

void dkCmdBufSignalVariable(DkCmdBuf cb, const DkVariable *var, DkVarOp op, uint32_t value,
                            DkPipelinePos pos)
{
    assert(cb == NULL && var != NULL);
    assert(commands == barriers);
    commands++;
    signal_op = op;
    signal_pos = pos;
    signal_value = value;
    if (pos == DkPipelinePos_Top) {
        semaphore = op == DkVarOp_Add ? semaphore + value : value;
    }
}

int main(void)
{
    DkVariable var = {0};
    o2n_event_signal(NULL, &var, 0x1234, 0, DkPipelinePos_Bottom, true);
    assert(commands == 2 && barriers == 1 && signal_pos == DkPipelinePos_Top);
    assert(signal_op == DkVarOp_Set && signal_value == 0x1234);

    commands = barriers = 0;
    o2n_event_signal(NULL, &var, 3, 1, DkPipelinePos_Bottom, true);
    assert(commands == 2 && barriers == 1 && signal_pos == DkPipelinePos_Top);
    assert(signal_op == DkVarOp_Add && signal_value == 3);

    commands = barriers = 0;
    o2n_event_signal(NULL, &var, 7, 0, DkPipelinePos_Rasterizer, true);
    assert(commands == 1 && barriers == 0 && signal_pos == DkPipelinePos_Rasterizer);
    commands = barriers = 0;
    o2n_event_signal(NULL, &var, 9, 0, DkPipelinePos_Bottom, false);
    assert(commands == 1 && barriers == 0 && signal_pos == DkPipelinePos_Bottom);

    /* The dependent queue requires each exact ticket, and its work must
       see the corresponding producer data as soon as the ticket arrives. */
    for (uint32_t ticket = 1; ticket <= 3139; ticket++) {
        commands = barriers = 0;
        producer_data = ticket * 7;
        assert(semaphore != ticket && published_data != producer_data);
        o2n_event_signal(NULL, &var, ticket, 0, DkPipelinePos_Bottom, true);
        assert(semaphore == ticket && published_data == producer_data);
    }
    return 0;
}
