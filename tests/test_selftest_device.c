/* o2n_selftest_cached_device (o2n/selftest_device.h): what a cached pass of
   the boot GPU self-test still does on a deko3d device of its own. On a
   Switch, nothing, or the layer probes when geometry shaders are folded.
   With emulator_compat, always a device, so that the game's is never the
   first of the process.

   gcc -std=c11 -Wall -Wextra -Werror -Iinclude tests/test_selftest_device.c \
       -o /tmp/t && /tmp/t */

#include <assert.h>
#include <stdbool.h>

#include "o2n/selftest_device.h"

int main(void)
{
    /* A Switch: as before. */
    assert(o2n_selftest_cached_device(false, false) == O2N_SELFTEST_DEVICE_NONE);
    assert(o2n_selftest_cached_device(true, false) == O2N_SELFTEST_DEVICE_LAYERS);

    /* emulator_compat: a device of its own either way; the layer probes
       still only for the fold. */
    assert(o2n_selftest_cached_device(false, true) == O2N_SELFTEST_DEVICE_OPEN);
    assert(o2n_selftest_cached_device(true, true) == O2N_SELFTEST_DEVICE_LAYERS);

    /* run() takes the full test for 0. */
    assert(O2N_SELFTEST_DEVICE_NONE == 0);
    return 0;
}
