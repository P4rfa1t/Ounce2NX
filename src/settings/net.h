#pragma once

/*
 * The settings app's connection to GitHub (o2n/app_update.h), and its
 * restart into a new version. net_switch.c uses the console's own secure
 * connections (ssl), which check a host against the certificates the system
 * trusts. The desktop build answers from the folder $O2N_UI_NET
 * (platform_desktop.c).
 */

#include "o2n/app_update.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Fills in the connection's calls; go and user stay the caller's. */
void o2n_ui_net(O2nNet *net);

/* For another thread, after go has begun to say false: ends a name lookup,
   which does not ask it. */
void o2n_ui_net_cancel(void);

/* The app's place on the card. */
const char *o2n_ui_home(void);
/* Whether the app can start itself again: the loader that started it takes
   a next app. Not inside a packed title. */
bool o2n_ui_can_restart(void);
/* Starts the app at o2n_ui_home once this one has ended. */
void o2n_ui_restart(void);

#ifdef __cplusplus
}
#endif
