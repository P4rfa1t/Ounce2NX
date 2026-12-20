#pragma once

static bool wait_storage(DkQueue queue, DkFence *fence)
{
    while (!dkQueueIsInErrorState(queue)) {
        DkResult r = observe_fence(dkFenceWait(fence, 100000000), 3);
        if (r != DkResult_Timeout) {
            return r == DkResult_Success;
        }
        if (__atomic_load_n(&g_o2n_stop.reason, __ATOMIC_ACQUIRE) != O2N_STOP_NONE) {
            break;
        }
    }
    return false;
}
