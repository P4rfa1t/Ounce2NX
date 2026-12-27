#pragma once

/*
 * The SD card as a storage on the computer (MTP), over the settings app's
 * USB port: Transfer files. File Explorer, the file managers of Linux, and
 * Ounce2NX's own USB copies speak it.
 *
 * MTP: "Media Transfer Protocol" revision 1.1. The computer asks, the console
 * answers: a command, sometimes data, a response, each a container with a
 * header of 12 bytes. The Android extension (parts of files) is there for the
 * programs that open files in place.
 *
 * Portable: the port is an O2nMtpPort, the card a folder.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/nsp_link.h"

#ifdef __cplusplus
extern "C" {
#endif

#define O2N_MTP_NAME 256u

/* What a folder holds, told one by one by O2nMtpCard.list. */
typedef void (*O2nMtpEntry)(void *to, const char *name, uint64_t size, bool folder);

typedef struct {
    const char *root;  /* the card's top folder without the last '/': "sdmc:" */
    const char *label; /* the storage's name on the computer */
    /* Both may be NULL: the C library's then. Return 0, or -1. */
    int (*list)(const char *path, O2nMtpEntry each, void *to);
    int (*create)(const char *path, bool big); /* an empty file; big: 4 GiB and more */
} O2nMtpCard;

/* The USB port. The last three may be NULL. A read or write whose time is up
   may still be under way: the same call again goes on with it. */
typedef struct {
    O2nLinkPipe pipe;               /* write with 0 bytes: an empty packet */
    unsigned (*packet)(void *ctx);  /* a full packet's size now; NULL: 512 */
    bool (*ended)(void *ctx);       /* the last read ended with a packet that
                                       was not full (or empty) */
    void (*drop)(void *ctx);        /* gives up what is under way */
} O2nMtpPort;

/* What happens now, for the screen. */
typedef struct {
    char name[O2N_MTP_NAME]; /* the file on its way, "" none */
    uint64_t done, total;    /* its bytes; total 0: not known */
    bool to_card;
    uint32_t files;          /* finished ones, both ways */
} O2nMtpNow;

typedef struct {
    bool (*stop)(void *ctx);
    void (*now)(void *ctx, const O2nMtpNow *now); /* often: keep it short */
    void *ctx;
} O2nMtpWatch;

/* Answers the computer until watch->stop says so. Blocking; takes about
   9 MiB while it runs. Returns 0, or -1 when there is no memory. */
int o2n_mtp_serve(const O2nMtpPort *port, const O2nMtpCard *card, const O2nMtpWatch *watch);

#ifdef __cplusplus
}
#endif
