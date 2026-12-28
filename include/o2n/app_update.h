#pragma once

/*
 * New versions of the settings app from the project's releases on GitHub:
 * asking for the newest release, fetching its Ounce2NX.nro and the settings
 * that belong to it (app.ini). The connection is the caller's: the console's
 * own secure one (src/settings/net_switch.c), a stand-in on the PC.
 *
 * A fetched app waits beside the one on the card as Ounce2NX.nro.new, whole
 * and checked: its size and SHA-256 are those GitHub gives, and it is an
 * Ounce2NX of the release's version. The app's next start puts it in place
 * (o2n_one_nro_update in o2n/one_nro.h), as no running app can replace its
 * own file.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/hbnro.h"

#ifdef __cplusplus
extern "C" {
#endif

#define O2N_RELEASE_URL "https://api.github.com/repos/traumzip/Ounce2NX/releases/latest"
#define O2N_RELEASE_NOTES 0x6000u
/* What the app may weigh, and GitHub's answer. */
#define O2N_APP_MAX (64u << 20)
#define O2N_RELEASE_MAX (1u << 20)

/* How a request ended. A connection's calls give the failures as negative
   numbers. */
typedef enum {
    O2N_UP_OK = 0,
    O2N_UP_STOPPED,
    O2N_UP_OFFLINE, /* no network, or the host does not answer */
    O2N_UP_UNSAFE,  /* the host's certificate is not good */
    O2N_UP_LOST,    /* the connection broke */
    O2N_UP_BUSY,    /* GitHub takes no more requests from this network for now */
    O2N_UP_ANSWER,  /* an answer this app does not understand */
    O2N_UP_MEMORY,
    O2N_UP_CARD,    /* the SD card */
    O2N_UP_DAMAGED, /* the file is not the release's */
} O2nUpEnd;

typedef struct O2nNet O2nNet;
struct O2nNet {
    /* A secure connection to host, port 443, only when its certificate is
       that host's. 0, or a failure. One at a time. */
    int (*open)(O2nNet *net, const char *host);
    /* Bytes read, 0 at the end, or a failure. */
    int (*read)(O2nNet *net, void *buf, size_t n);
    /* 0 when all n are sent, or a failure. */
    int (*write)(O2nNet *net, const void *buf, size_t n);
    void (*close)(O2nNet *net);
    void *own;
    /* Asked again and again, also while a call above waits; false stops. */
    bool (*go)(void *user, uint64_t done, uint64_t total);
    void *user;
    uint64_t done, total; /* of what is being fetched; total 0: not known */
};

/* What go says now. */
bool o2n_net_go(const O2nNet *net);

/* Fetches url, of max bytes at most, and hands it to put in pieces (false:
   the card took no more). Follows redirects, only to GitHub's own hosts. */
O2nUpEnd o2n_https_get(O2nNet *net, const char *url, uint64_t max,
                       bool (*put)(void *ctx, const void *data, size_t n), void *ctx);

typedef struct {
    char version[O2N_HBNRO_VERSION_MAX]; /* "0.1.9", from the tag v0.1.9 */
    char url[512];                       /* of its Ounce2NX.nro */
    uint64_t size;
    uint8_t sha256[32];
    char notes[O2N_RELEASE_NOTES]; /* its text, in Markdown; cut when longer */
} O2nRelease;

/* Reads GitHub's answer about one release (JSON). False when it is not one,
   or has no Ounce2NX.nro with a size and a SHA-256. */
bool o2n_release_read(const char *json, size_t len, O2nRelease *out);
/* The newest release. */
O2nUpEnd o2n_release_latest(O2nNet *net, O2nRelease *out);

/* The release's text in lines to show, without its Markdown signs and
   without the list of files at its end. *at: where to go on, notes at first.
   A line over several lines of the text is one. */
typedef enum { O2N_NOTE_END, O2N_NOTE_HEADING, O2N_NOTE_ITEM, O2N_NOTE_TEXT } O2nNoteKind;
O2nNoteKind o2n_release_note(const char **at, char *out, size_t outsz);

/* Fetches the release's app to <home>.new, or to home when no app is there.
   home: the app's place on the card. */
O2nUpEnd o2n_app_fetch(O2nNet *net, const O2nRelease *r, const char *home);

/* What to tell the player: what went wrong, and what to do. */
void o2n_up_words(O2nUpEnd end, const char **what, const char **todo);

/* app.ini in the Ounce2NX folder: the app's own settings. */
#define O2N_APP_INI "app.ini"
#define O2N_APP_INI_PATH 512
typedef struct {
    bool auto_update; /* look for new versions at each start; off until turned on */
    /* The version that ran before an update, until the new one has said so. */
    char updated_from[O2N_HBNRO_VERSION_MAX];
    /* The player's prod.keys, as a path from the SD card's top
       ("/switch/prod.keys"); "" until chosen (o2n/keyset.h). */
    char keys[O2N_APP_INI_PATH];
} O2nAppIni;

/* The defaults when there is no such file. */
void o2n_app_ini_read(const char *path, O2nAppIni *out);
bool o2n_app_ini_write(const char *path, const O2nAppIni *in);

#ifdef __cplusplus
}
#endif
