/* What a cached pass of the boot GPU self-test (nvn_selftest.c,
 * selftest_cache) still does on a deko3d device of its own, before the game
 * makes one.
 *
 * The first deko3d device of a process runs checks that are made once
 * (nvn_dk.c, make_device). A full self-test makes that device, and closes
 * it before the game makes its own. A cached pass that makes no device
 * leaves those checks to the game's device.
 *
 * On a Switch that is the same. On Eden (Android, Qualcomm driver) it is
 * not: the cubemap view check maps and unmaps a small image memory block,
 * and when that is the first block of the device a game then draws with,
 * the host GPU stops answering some seconds into the game's first frames
 * and Eden ends with a lost device. The same check on a device that is
 * closed again does no harm. So with emulator_compat on, a cached pass
 * opens and closes a device as a full test does, and the game's device is
 * never the first of the process.
 *
 * Portable: it builds on the PC as is.
 */
#pragma once

#include <stdbool.h>

enum {
    O2N_SELFTEST_DEVICE_NONE,   /* no device: the game's is the first */
    O2N_SELFTEST_DEVICE_OPEN,   /* a device, opened and closed */
    O2N_SELFTEST_DEVICE_LAYERS, /* a device, and the layer probes of the
                                   geometry shader fold on it */
};

static inline int o2n_selftest_cached_device(bool gs_fold, bool emulator_compat)
{
    if (gs_fold) {
        return O2N_SELFTEST_DEVICE_LAYERS;
    }
    return emulator_compat ? O2N_SELFTEST_DEVICE_OPEN : O2N_SELFTEST_DEVICE_NONE;
}
