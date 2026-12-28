#pragma once

/*
 * One settings app on the SD card. A packed title puts it into its own
 * folder (O2N_PACKED_NRO); a person puts it into /switch, where the homebrew
 * menu then lists it twice, and the one that is opened can be an old one.
 *
 * The newest copy is the one in the folder; a copy that lies directly in
 * /switch goes there or goes. Copies in other folders are left where they
 * are: someone chose that place.
 */

#include <stdbool.h>
#include <stddef.h>

#include "o2n/hbnro.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Tidies /switch. home: the app's place ("sdmc:/switch/ounce2nx/Ounce2NX.nro");
   its folder's parent is looked through. started: the copy that runs now, or
   NULL; of two that are equally new that one stays. That copy's file must
   not be open (its RomFS is): the console moves and deletes no open file.
   True when home is another file now. */
bool o2n_one_nro(const char *home, const char *started);

/* After it: whether the copy that runs should give way to home, as its file
   is gone or home is newer. replaced: what o2n_one_nro said. */
bool o2n_one_nro_hand_over(const char *home, const char *started, bool replaced);

/* An update the app has fetched (o2n/app_update.h) waits beside home under
   this name. */
#define O2N_ONE_NRO_NEW ".new"

/* Puts the update that waits in home's place when it is newer than the app
   there; else it goes. home's file must not be open. True when home is
   another file now. */
bool o2n_one_nro_update(const char *home);

/* Whether the file is an Ounce2NX settings app, and its version. */
bool o2n_one_nro_is(const char *path, char version[O2N_HBNRO_VERSION_MAX]);

#ifdef __cplusplus
}
#endif
