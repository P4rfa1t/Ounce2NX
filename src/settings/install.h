#pragma once

/*
 * What Install a title asks of the console: its content services and the
 * network address (the USB port: usb.h). install_switch.c uses the system's;
 * platform_desktop.c answers from environment variables (screenshots).
 */

#include "o2n/nsp_install.h"
#include "o2n/nsp_link.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Opens what an install needs; new titles go to the SD card. Returns 0, or
   the console's result code. */
uint32_t o2n_ui_install_open(O2nNspTarget *out);
void o2n_ui_install_close(void);
/* Opens the part of an installed title that holds its name and icon, or that
   of its update. root gets the folder with what our titles put there for the
   settings app (o2n_packed_enter); other titles have none. While the install
   is open. Returns 0, or the console's result code; o2n_ui_entry_close
   closes it. The desktop build: $O2N_UI_TITLE_DIR stands in for it. */
uint32_t o2n_ui_entry_open(uint64_t tid, char *root, size_t rootsz);
void o2n_ui_entry_close(void);
/* The console stays awake while on. */
void o2n_ui_stay_awake(bool on);

/* The console's address in the network, "" without one. */
void o2n_ui_address(char out[16]);

#ifdef __cplusplus
}
#endif
