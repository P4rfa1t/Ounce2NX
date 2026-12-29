#pragma once

/*
 * A game's file lists, and the check of its files (the settings app's
 * "Check files"), for a game on the card and for a packed title.
 *
 * Lists. The PC writes one list into each folder of a game that the copy
 * fills and the settings app moves or deletes as a whole, so a list moves
 * and goes with its files:
 *
 *   games/<folder>/              its top-level files only (shader packs,
 *                                shaders.sbuf, movies.pack, pictures.pack)
 *   games/<folder>/base/         everything under it
 *   games/<folder>/updates/<v>/  the same, parked names too (<v>.off,
 *                                <v>.off-<n>)
 *   games/<folder>/dlc/<id>/     the same, a DLC turned off too (<id>.off)
 *
 * A packed title carries the same lists in the same folders under
 * ounce2nx/game/ (o2n/packed.h).
 *
 * The list is O2N_FILES_NAME in that folder. Text, '\n' line ends, UTF-8:
 *
 *   # o2n files 1
 *   <SHA-256: 64 lowercase hex digits> <size: decimal bytes> <path>
 *
 * one line per file, one space between the fields; the path, from the
 * list's folder with '/' between names, runs to the line's end (it may
 * hold spaces). No path is absolute, empty or has an empty, "." or ".."
 * name; none appears twice. Lines are sorted by path (byte order).
 *
 * Never listed, anywhere: what the console writes or rewrites, what the
 * player puts there, and the list itself (o2n_files_listed says false for
 * these):
 *   game.ini (the settings app rewrites the top one and version folders'
 *   ones when it switches versions), settings.ini, packed.ini,
 *   shaders-warm.txt, drawdump.txt, .o2n-restart (a title's restart),
 *   patches.ini (the player's own patches),
 *   every file under logs/ and modules/,
 *   *.part and *.o2n-part, files.sha256, files.sha256.new.
 *
 * Trust. The PC deletes a folder's list before its first change to that
 * folder and writes it again (as O2N_FILES_NEXT, then renamed) after every
 * file of the folder went through, so a copy that stopped leaves the
 * folder without a list. A folder without a list gets only the checks that
 * need none. A file that is there but not listed is never called damaged.
 * Only a listed file whose size or SHA-256 differs from its line counts as
 * damaged ("differs from the last copy": an older desktop app may have
 * copied after the list was written).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define O2N_FILES_NAME "files.sha256"
#define O2N_FILES_NEXT "files.sha256.new"
#define O2N_FILES_HEADER "# o2n files 1"

/* Whether a file at rel (a path from a list's folder, '/' between names)
   may be listed: false for the names above. top: rel is in the game
   folder itself (there only plain files directly in it are listed; base/,
   updates/ and dlc/ have their own lists). */
bool o2n_files_listed(const char *rel, bool top);

/* --- Lists ---------------------------------------------------------------- */

/* A list's size at most; a path in a list at most (without its terminator:
   no file on the console's card has a longer one under a game's folder). */
#define O2N_FILES_LIST_MAX (64u << 20)
#define O2N_FILES_REL_MAX 0x2ffu

/* One file line of a list. */
typedef struct {
    uint8_t sha256[32];
    uint64_t size;
    const char *path; /* into the list's own text */
} O2nFilesEntry;

typedef struct {
    char *text; /* the list's text, each line cut at its end */
    O2nFilesEntry *entry;
    uint32_t count;
    bool unsorted; /* lines not in path order: accepted */
} O2nFilesList;

/* Parses a list's text of len bytes (copied). Refuses a list without the
   header line or whose last line has no '\n', a line not of the form above
   (exactly one space between the fields, 64 lowercase hex digits, a
   decimal size, no control characters), a path that is absolute, empty,
   longer than O2N_FILES_REL_MAX or has an empty, "." or ".." name, and a
   path twice. Returns 0; -1 with a message naming the line; -2 with no
   memory for it. o2n_files_free frees *out. */
int o2n_files_parse(const char *text, size_t len, O2nFilesList *out, char *err, size_t errsz);
void o2n_files_free(O2nFilesList *l);

/* --- The check ------------------------------------------------------------ */

/* The one buffer the check reads files through. */
#define O2N_FILES_CHUNK (4u << 20)
/* Problems kept with their path; more are only counted. */
#define O2N_FILES_PROBLEM_MAX 256u
/* A path from a game's folder, with its terminator. */
#define O2N_FILES_PATH_MAX 0x340u
/* Folders of one game checked at most (the game folder, versions, DLC). */
#define O2N_FILES_UNIT_MAX 128u

typedef enum {
    O2N_FILES_MISSING = 1, /* not there */
    O2N_FILES_SIZE,        /* another size than its list line or its RomFS index says */
    O2N_FILES_DIFFERS,     /* the size of its line, other bytes (SHA-256) */
    O2N_FILES_UNREADABLE,  /* there, but a read failed */
    O2N_FILES_BAD,         /* fails a check of its own content (why) */
    O2N_FILES_LIST_BAD,    /* the folder's list cannot be used (why) */
    O2N_FILES_NOT_CHECKED, /* not enough memory to check it */
} O2nFilesKind;

typedef struct {
    char path[O2N_FILES_PATH_MAX]; /* from the game's folder: "base/exefs/main" */
    uint8_t kind;                  /* O2nFilesKind */
    bool listed;                   /* found against its folder's list */
    bool title;                    /* in a packed title's files; else on the card */
    uint64_t size;                 /* on disk; 0 when missing */
    uint64_t expect;               /* the size its line or index gives; else 0 */
    char why[96];                  /* BAD, LIST_BAD, UNREADABLE: what failed */
} O2nFilesProblem;

/* Damage that a copy from the PC replaces once the file is gone: a listed
   file on the card whose size or SHA-256 differs from its line. Nothing
   else is ever offered for removal. */
bool o2n_files_damaged(const O2nFilesProblem *p);

typedef struct {
    char dir[48]; /* from the game's folder: "" (the folder itself), "base",
                     "updates/131072.off", "dlc/<id>" */
    bool listed;  /* its list was read */
    /* A listed folder: files there that could be listed (o2n_files_listed)
       but its list does not name, as after a stopped copy rebuilt the list
       from only the files it sent. Not checked, never damaged. */
    uint32_t unlisted;
} O2nFilesUnit;

typedef struct {
    O2nFilesProblem problem[O2N_FILES_PROBLEM_MAX];
    uint32_t count; /* problems kept */
    uint32_t more;  /* found after those, not kept */
    O2nFilesUnit unit[O2N_FILES_UNIT_MAX];
    uint32_t units, listed_units;
    uint32_t unsorted_lists;
    uint32_t skipped;  /* list lines naming a file that is never listed: not checked */
    uint32_t unlisted; /* every unit's unlisted */
    uint32_t files_hashed;
    uint64_t bytes_read, bytes_total;
    bool cancelled;
} O2nFilesResult;

/* done and total in bytes; path: the file being read, from the game's
   folder. False stops the check. */
typedef bool (*O2nFilesProgress)(void *ctx, uint64_t done, uint64_t total, const char *path);

typedef struct {
    /* The game's files: its folder on the card, or a packed title's
       ounce2nx/game. NULL: a packed game whose title is not open. */
    const char *files;
    /* A packed game: its folder on the card, whose game.ini and packed.ini
       are checked. NULL: files is a game on the card. */
    const char *card;
    /* A packed game with files: the title's packed.ini. Its stamp must be
       the card's. */
    const char *title_packed;
    O2nFilesProgress progress; /* may be NULL */
    void *ctx;
    size_t chunk; /* the read buffer's size; 0: O2N_FILES_CHUNK (at least 128 KiB) */
} O2nFilesCheck;

/* Checks a game's files into *r (cleared first). Each folder of files
   (o2n/filecheck.h, Lists; parked names too) with a list: each listed
   file is there, has its size and its SHA-256. Every folder, list or not:
   each ExeFS module's code matches the SHA-256 in its own header, the
   ExeFS's main.npdm parses, a packed RomFS's index parses and its parts
   have the sizes it gives. game.ini loads with a title ID; for a packed
   game the card's game.ini and packed.ini too, and with the title's files
   the two packed.ini have one stamp. Returns 0 when it ran to its end or
   was stopped (r->cancelled), -1 with a message when it could not start
   (no memory for its buffer). */
int o2n_files_check(const O2nFilesCheck *c, O2nFilesResult *r, char *err, size_t errsz);

/* Deletes r's damaged files (o2n_files_damaged) under files, each only
   while it still has the size the check saw. *removed: how many went.
   Returns 0 when every one went, else -1 with the first failure. */
int o2n_files_remove_damaged(const char *files, const O2nFilesResult *r, uint32_t *removed,
                             char *err, size_t errsz);

/* After a removal from a game's folder `game` (the settings app's Remove):
   `path` inside it, a folder when `dir`, is gone, so the list of the
   folder it was in loses its lines at or under it. files.sha256.new is
   written, then put in the list's place. A list left without lines is
   deleted, and so is one that cannot be read or rewritten. Nothing changes
   for a path no list can name (logs/, modules/, settings.ini, a version's
   game.ini...) or for a whole folder with a list (its list went with it).
   Returns 0, or -1 with "<list>: <reason>" when a list that has to go
   cannot be deleted. */
int o2n_files_forget(const char *game, const char *path, bool dir, char *err, size_t errsz);
