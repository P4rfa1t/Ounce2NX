#pragma once

/*
 * Installs a title (an NSP) on the console: where its bytes come from
 * (O2nNspSource: the USB cable, the network, a file) and what it is
 * installed with (O2nNspTarget: the console's content services) are behind
 * two small interfaces, so all that is decided here runs in the host tests.
 *
 * The title installed before goes too, with all its files: a console keeps
 * one record per title, and a new one put over it leaves the old files on
 * the card with nothing that names them. Where both fit, the new title is
 * complete before the old one goes, so an install that ends early changes
 * nothing. Where they do not, the old one goes first, but not when the new
 * one is made from it (O2nNspSource.from_old). Files an earlier install left
 * behind go in any case. Saves are not touched.
 *
 * Titles share files: an update made without a new icon or name has its
 * title's own file for them. So an old file goes only when no record names it
 * any more.
 *
 * An update goes onto the installed title and takes only the update before
 * it away. Ours fits one build of the title (tools/hacbrewpack/onepass.c):
 * the last 8 bytes of the extended header in its list are the start of that
 * build's program ID. A new title takes such an update away too.
 *
 * A normal game's NSPs go the same way, with their tickets. Its update and
 * DLC need no title on the console (it can be on a cartridge), a DLC takes
 * only the same DLC away, and a full game keeps its update and its DLC.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define O2N_NSP_ID 16          /* a content file's ID: its SHA-256's first half */
#define O2N_NSP_CONTENTS 128   /* content files in one title */
#define O2N_NSP_OLD_MAX 512    /* files of the title installed before */
#define O2N_NSP_ROOM (64u << 20) /* left free on the card */
#define O2N_NSP_TITLE 0x80     /* O2nNspKey.type */
#define O2N_NSP_UPDATE 0x81    /* its title_id: the title's + O2N_NSP_UPDATE_ID */
#define O2N_NSP_UPDATE_ID 0x800
#define O2N_NSP_DLC 0x82
#define O2N_NSP_DLC_UPDATE 0x84
/* In a title's record, after its first 8 bytes: the extended header, and in
   an update's the 8 bytes that only ours fill. */
#define O2N_NSP_OURS_AT (8 + 0x10)

typedef struct {
    void *ctx;
    const char *name; /* the NSP's file name */
    uint64_t size;
    /* The next reads give the bytes from off, len of them in all. */
    int (*open)(void *ctx, uint64_t off, uint64_t len);
    /* Exactly n bytes, or not 0: the connection is gone, or it was stopped. */
    int (*read)(void *ctx, void *buf, size_t n);
    /* NULL, or told of the len bytes from off that the console has already,
       while it checks them: they are read only when they turn out damaged. */
    void (*have)(void *ctx, uint64_t off, uint64_t len);
    /* Its bytes come from the title installed before (o2n/title_update.h). */
    bool from_old;
} O2nNspSource;

typedef struct {
    uint8_t id[O2N_NSP_ID];
    uint64_t size;
    uint8_t storage; /* the target's own number of the storage it is on */
    bool here;       /* on the storage new titles go to: erasing it makes room */
    bool stray;      /* no record names it */
} O2nNspOld;

typedef struct {
    uint64_t title_id;
    uint64_t app; /* the game it is, or belongs to */
    uint32_t version;
    uint8_t type;
} O2nNspKey;

/* Every function gives 0 or the console's result code. */
typedef struct {
    void *ctx;
    bool (*busy)(void *ctx, uint64_t title_id); /* it runs now */
    uint32_t (*room)(void *ctx, uint64_t *bytes);
    uint32_t (*has)(void *ctx, const uint8_t *id, bool *out);
    uint32_t (*begin)(void *ctx, const uint8_t *id, uint64_t size);
    uint32_t (*write)(void *ctx, const uint8_t *id, uint64_t off, const void *data, size_t n);
    uint32_t (*commit)(void *ctx, const uint8_t *id); /* what was written is a content file */
    void (*discard)(void *ctx, const uint8_t *id);    /* what was written goes */
    /* n bytes of a content file. */
    uint32_t (*read)(void *ctx, const uint8_t *id, uint64_t off, void *buf, size_t n);
    /* The .cnmt file in a content file of the kind Meta. */
    uint32_t (*meta)(void *ctx, const uint8_t *id, uint8_t *buf, size_t cap, size_t *got);
    /* The program file of an installed title; *there: whether it is one. */
    uint32_t (*program)(void *ctx, uint64_t title_id, uint8_t *id, bool *there);
    /* The files key takes the place of, on every storage: those with the same
       ID, with a title also those of our update; and its files that no record
       names. */
    uint32_t (*old)(void *ctx, const O2nNspKey *key, O2nNspOld *list, uint32_t cap,
                    uint32_t *count);
    /* Drops the records of those files; key's own only with all. */
    uint32_t (*unrecord)(void *ctx, const O2nNspKey *key, bool all);
    /* Whether a record on that storage names the file. */
    uint32_t (*named)(void *ctx, uint8_t storage, const uint8_t *id, bool *out);
    uint32_t (*erase)(void *ctx, uint8_t storage, const uint8_t *id);
    /* The title is installed: its record, and its place on the HOME menu. When
       it fails, the record that was there before stays. */
    uint32_t (*record)(void *ctx, const O2nNspKey *key, const void *data, size_t size);
    /* A normal game's files open only with its ticket. */
    uint32_t (*ticket)(void *ctx, const void *tik, size_t tik_size, const void *cert,
                       size_t cert_size);
} O2nNspTarget;

typedef enum {
    O2N_NSP_OK,
    O2N_NSP_STOPPED, /* by the person */
    O2N_NSP_LINK,    /* the source ended early */
    O2N_NSP_BAD,     /* not a whole NSP */
    O2N_NSP_OTHER,   /* an NSP of a kind this does not install */
    O2N_NSP_FULL,    /* no room, also without the old title */
    O2N_NSP_RUNS,    /* the title runs */
    O2N_NSP_CONSOLE, /* the console refused: rc */
    O2N_NSP_ALONE,   /* an update, and its title is not installed */
    O2N_NSP_APART,   /* an update of another build of the title */
} O2nNspKind;

typedef struct {
    O2nNspKind kind;
    uint32_t rc;
    uint64_t title_id;    /* the game's, also for its update and DLC */
    uint64_t need, room;  /* O2N_NSP_FULL */
    uint64_t freed;       /* bytes of old files that went */
    bool old_gone;        /* the old title went, and the new one is not there */
    char why[128];        /* a line for the log */
} O2nNspEnd;

/* Called often, from the calling thread; false stops the install. */
typedef bool (*O2nNspProgress)(void *ctx, uint64_t done, uint64_t total);

/* Installs src. Returns end->kind. Blocks; needs about 16 MiB. */
O2nNspKind o2n_nsp_install(const O2nNspSource *src, const O2nNspTarget *to, O2nNspProgress progress,
                           void *ctx, O2nNspEnd *end);

/* What to tell the person about end: one line, and what to do ("" for
   nothing). */
void o2n_nsp_words(const O2nNspEnd *end, char *what, size_t whatsz, char *todo, size_t todosz);

/* The title's name in an NSP's file name, without its .nsp. */
void o2n_nsp_title(const char *file, char *out, size_t outsz);

#ifdef __cplusplus
}
#endif
