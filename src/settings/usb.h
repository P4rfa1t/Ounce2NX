#pragma once

/*
 * The console's USB port as a device of the computer, for one page at a time.
 * usb_switch.c uses the system's usb:ds; platform_desktop.c has none and can
 * play a computer that installs.
 */

#include "o2n/mtp.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    O2N_USB_INSTALL, /* Install a title: what every installer shows */
    O2N_USB_FILES,   /* Transfer files: an MTP device */
} O2nUsbKind;

/* False when the console does not give the port. */
bool o2n_ui_usb_open(O2nUsbKind kind, O2nMtpPort *out);
void o2n_ui_usb_close(void);
/* A computer is at the other end of the cable. */
bool o2n_ui_usb_connected(void);

/* The SD card, for Transfer files. */
void o2n_ui_card(O2nMtpCard *out);

#ifdef __cplusplus
}
#endif
