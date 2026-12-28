#pragma once

/*
 * Brings an installed Ounce2NX title to this version, on the console: makes
 * from the installed title itself what scripts/pack-game.py makes on the
 * computer, and the installer (o2n/nsp_install.h) takes it like any NSP.
 *
 * A packed title gets an update (a Switch update, title ID + 0x800). It
 * holds the new runtime and settings app, and the files an update installed
 * before brought (the shader fix pack); all other files
 * stay in the title, which is only read. A table in the update (BKTR) says
 * which part of the joined RomFS comes from which of the two: the title's
 * image stays as it is but for its first block, and goes on with the new
 * files and the new tables. Of the title only its tables, its list of
 * hashes and a few blocks are read, so its size does not matter.
 *
 * A title without the game's files is small: it is made anew.
 *
 * Every hash on the way from the title's header to what is read is checked,
 * so an update is only made from a title that reads right. The game's patches
 * (game.ini) come from the app when it has them for the title's version of the
 * game. The shaders and the game's data are those of the title: new ones come
 * with a build on the computer.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The keys (o2n/keyset.h) and the console's AES, behind an interface for the
   host tests. */
typedef struct {
    void *ctx;
    uint8_t header_key[32];
    /* Opens a key of a content file's key area, of this key generation. */
    bool (*unwrap)(void *ctx, uint8_t generation, const uint8_t in[16], uint8_t out[16]);
    /* AES-128-CTR over data, in place. */
    void (*ctr)(const uint8_t key[16], const uint8_t counter[16], void *data, size_t n);
    /* AES-128-XTS over sectors of 0x200 bytes from sector 0, their numbers
       big endian as in a content file's header, in place. */
    void (*xts)(const uint8_t key[32], bool encrypt, void *data, size_t n);
} O2nTupCrypto;

/* A content file. */
typedef struct {
    void *ctx;
    uint64_t size; /* 0: there is none */
    uint32_t (*read)(void *ctx, uint64_t off, void *buf, size_t n); /* 0, or the console's code */
} O2nTupFile;

typedef struct {
    O2nTupFile program, control;       /* the title's */
    O2nTupFile up_program, up_control; /* its installed update's */
    /* The build that update is for, as its record has it (O2N_NSP_OURS_AT);
       zeros: it does not say. With another program_id it is left out: the
       title was built and installed again since. */
    uint8_t up_for[8];
    uint8_t program_id[16];            /* the ID of the title's program file */
    uint64_t title_id;
    uint32_t version;  /* the new update's; not used for a title made anew */
    const char *built; /* the O2N_VERSION of what follows */
    /* The new runtime, the main.npdm of an Ounce2NX title (its IDs and name
       are filled in), and the settings app. */
    const void *main, *npdm, *app;
    size_t main_size, npdm_size, app_size;
    /* The game.ini a packed title gets, for the version of the game that its
       own names (game_version); NULL: it keeps its own. *n: its size. The
       bytes are used until o2n_tup_free. patches NULL: never asked. */
    const void *(*patches)(void *ctx, const char *version, size_t *n);
    void *patches_ctx;
    /* While the update is made: how far it is (total 0: not known yet); false
       stops. NULL: never asked. */
    bool (*go)(void *ctx, uint64_t done, uint64_t total);
    void *go_ctx;
} O2nTupIn;

typedef enum {
    O2N_TUP_OK,
    O2N_TUP_STOPPED,
    O2N_TUP_CONSOLE, /* a file could not be read */
    O2N_TUP_OTHER,   /* not a title this can update */
    O2N_TUP_DAMAGED, /* its files are not what their hashes say */
    O2N_TUP_MEMORY,
    O2N_TUP_KEYS, /* the keys do not open its files */
} O2nTupEnd;

/* An NSP that is made while it is read. Files taken over from an installed
   update can be large (a shader pack), so they are read from it each time. */
typedef struct O2nTup O2nTup;

/* Reads the title and gets everything ready but the bytes of the NSP: those
   files are read twice for their hashes. in's files, its buffers and the
   crypto are used until o2n_tup_free. why: a line for the log. */
O2nTupEnd o2n_tup_make(const O2nTupIn *in, const O2nTupCrypto *crypto, O2nTup **out, char *why,
                       size_t whysz);
uint64_t o2n_tup_size(const O2nTup *t);
/* n bytes of the NSP at off. False: the title could not be read any more. */
bool o2n_tup_read(O2nTup *t, uint64_t off, void *buf, size_t n);
void o2n_tup_free(O2nTup *t);

/* The version of an update made now (seconds since 1970), as pack-game.py
   counts it, and always higher than the one installed. */
uint32_t o2n_tup_version(uint64_t now, uint32_t installed);

/* What to tell the person about end: one line, and what to do. */
void o2n_tup_words(O2nTupEnd end, const char **what, const char **todo);

/* An NCA's second signature (RSA-2048-PSS, SHA-256) over n bytes: the loader
   checks it with the key it finds in main.npdm. */
void o2n_tup_sign(const void *data, size_t n, uint8_t sig[256]);
void o2n_tup_modulus(uint8_t out[256]);

#ifdef __cplusplus
}
#endif
