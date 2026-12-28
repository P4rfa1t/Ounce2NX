#pragma once

/*
 * What Install a title asks of the console: its content services and the
 * network address (the USB port: usb.h); and what the games list reads of an
 * installed title. install_switch.c uses the system's; platform_desktop.c
 * answers from environment variables (screenshots).
 */

#include "o2n/keyset.h"
#include "o2n/nsp_install.h"
#include "o2n/nsp_link.h"
#include "o2n/title_update.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Opens what an install needs; new titles go to the SD card. Returns 0, or
   the console's result code. */
uint32_t o2n_ui_install_open(O2nNspTarget *out);
void o2n_ui_install_close(void);
/* Opens the part of an installed title that holds its name and icon, or that
   of its update. root gets the folder with what our titles put there for the
   settings app (o2n_packed_enter, o2n_packed_built); it can be missing. One
   at a time, on one thread at a time. Returns 0, or the console's result
   code; o2n_ui_entry_close closes it. The desktop build:
   $O2N_UI_TITLES/<title ID>, else $O2N_UI_TITLE_DIR, stands in for it. */
uint32_t o2n_ui_entry_open(uint64_t tid, char *root, size_t rootsz);
void o2n_ui_entry_close(void);
/* Makes the update that brings the installed title tid to this version
   (o2n/title_update.h) and gives it as an NSP to install, for as long as
   o2n_ui_title_update_close is not called. Blocks; between o2n_ui_install_open
   and _close. patches: with the app's own game.ini for the title's version of
   the game, where it has one. app: the file this app runs from, which goes
   into the title. why: a line for the log. The desktop build: it
   is $O2N_UI_TITLE_UPDATE/<title ID>.nsp, and a title without one is
   damaged. */
O2nTupEnd o2n_ui_title_update(uint64_t tid, bool patches, const O2nKeyset *keys, const char *app,
                              bool (*go)(void *ctx, uint64_t done, uint64_t total), void *ctx,
                              O2nNspSource *nsp, char *why, size_t whysz);
void o2n_ui_title_update_close(void);

/* The console stays awake while on. */
void o2n_ui_stay_awake(bool on);

/* The console's address in the network, "" without one. */
void o2n_ui_address(char out[16]);

#ifdef __cplusplus
}
#endif
