#pragma once

/*
 * DLC (add-on content) served from the player's own dump on the SD card:
 * games/<folder>/dlc/<id>/romfs/ (a folder tree) or
 * games/<folder>/dlc/<id>/romfs.o2n-pack/ (a packed RomFS, o2n/romfs.h).
 * <id> is the DLC's title ID in 16 hex digits, either case. Any other name
 * in dlc/ is skipped without a word (<id>.off, for one: a DLC left out).
 *
 * A DLC's title ID is its base plus its index: index = id & 0xfff, base =
 * id & ~0xfff. The game asks aoc:u for the base and for the indices it may
 * use, and opens DLC index i's data with fsp-srv 202
 * (OpenDataStorageByDataId) for data ID base + i.
 *
 * What is decided here is portable and host-tested: which folders are
 * served, the aoc:u answers, and whether a 202 asks for a served DLC. It
 * runs on game threads too (GAME_THREAD_OBJS: no libc).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define O2N_DLC_DIR "dlc"
/* DLC served at most; the rest are refused with a log line. The settings app
   lists as many (o2n/content.h, o2n/packed.h, o2n/remove.h). Both take the
   lowest IDs, so the limit leaves out no DLC that the app shows as on. */
#define O2N_DLC_MAX 128u
#define O2N_DLC_INDEX_MASK 0xfffull

static inline uint32_t o2n_dlc_index(uint64_t id)
{
    return (uint32_t)(id & O2N_DLC_INDEX_MASK);
}

static inline uint64_t o2n_dlc_base(uint64_t id)
{
    return id & ~O2N_DLC_INDEX_MASK;
}

/* Whether name is a DLC folder's name: exactly 16 hex digits, either case.
   The ID into *id. */
bool o2n_dlc_parse_name(const char *name, uint64_t *id);

/* IDs in ascending order (the card lists a folder in no set order). */
void o2n_dlc_sort(uint64_t *ids, uint32_t n);

typedef struct {
    uint64_t id;      /* base + index */
    const void *data; /* the caller's: what serves it */
} O2nDlcItem;

/* The DLC served, by ascending index; every one has the base. */
typedef struct O2nDlcSet {
    uint32_t count;
    uint64_t base;
    O2nDlcItem items[O2N_DLC_MAX];
} O2nDlcSet;

typedef enum {
    O2N_DLC_SERVE = 0,
    O2N_DLC_INDEX_ZERO, /* index 0: DLC indices start at 1 */
    O2N_DLC_OTHER_BASE, /* another base than the DLC served already */
    O2N_DLC_SAME_INDEX, /* that index is served already */
    O2N_DLC_FULL,       /* O2N_DLC_MAX are served already */
} O2nDlcVerdict;

/* Whether DLC id may join the set, checked before its files are read. */
O2nDlcVerdict o2n_dlc_check(const O2nDlcSet *s, uint64_t id);
/* Adds id in index order; false if o2n_dlc_check refuses it. */
bool o2n_dlc_add(O2nDlcSet *s, uint64_t id, const void *data);
/* The slot of the DLC with that index or data ID, or -1. s may be NULL. */
int o2n_dlc_find_index(const O2nDlcSet *s, int32_t index);
int o2n_dlc_find_data(const O2nDlcSet *s, uint64_t data_id);
/* The DLC the game sees while DLC is served: the served ones and those the
   console has installed for the game (sys: the nsys indices its service
   listed; any outside 1..0xfff and repeats are left out; NULL with 0), each
   index once, ascending. A served DLC and an installed one of the same
   index are one: the served one (Prepare and 202 answer it).
   CountAddOnContent: how many. */
uint32_t o2n_dlc_count(const O2nDlcSet *s, const int32_t *sys, uint32_t nsys);
/* ListAddOnContent: those indices from the offset-th on, at most count of
   them and at most cap, as little-endian s32 at out. Returns how many were
   written (0 when offset is past the last). */
uint32_t o2n_dlc_list(const O2nDlcSet *s, const int32_t *sys, uint32_t nsys, uint32_t offset,
                      uint32_t count, uint8_t *out, uint32_t cap);

/* aoc:u (IAddOnContentManager, a plain session) commands answered while at
   least one DLC is served. The Switch 2 SDK's proxy sends each with the
   process ID in the HIPC header and a u64 placeholder for it among the
   arguments:
     2   CountAddOnContent(u64 pid)                         -> u32 count
     3   ListAddOnContent(u32 offset, u32 count, u64 pid), one B buffer of
         s32 indices                                         -> u32 written
     5   GetAddOnContentBaseId(u64 pid)                      -> u64 base
     7   PrepareAddOnContent(s32 index, u32 padding, u64 pid)
     11  NotifyMountAddOnContent(u64 data ID, u64 pid)
     12  NotifyUnmountAddOnContent(u64 data ID, u64 pid)
     50  CheckAddOnContentMountStatus(u64 pid)
   7, 11 and 12 are answered only for a served index or data ID. Everything
   else goes to the service unchanged: 8 GetAddOnContentListChangedEvent
   (a real event, which the runtime cannot make), 9, 10, 13, 100, 101, 110,
   200, 300 and up, and the ByApplicationId commands 0, 1, 4 and 6. */
enum {
    O2N_AOC_FORWARD = 0, /* send it to the service */
    O2N_AOC_COUNT,       /* u32 o2n_dlc_count, with the console's installed list */
    O2N_AOC_LIST,        /* o2n_dlc_list(offset, count) into the B buffer, with the
                            console's installed list; u32 written */
    O2N_AOC_BASE,        /* u64 base */
    O2N_AOC_DONE,        /* success, no output */
};

typedef struct {
    int answer;              /* O2N_AOC_* */
    uint32_t offset, count;  /* 3 */
    int32_t index;           /* 7 */
    uint64_t data_id;        /* 11, 12 */
} O2nAocReq;

/* What the runtime does with aoc:u command cmd whose arguments are p[n].
   Forward when s is NULL or empty, for other commands, for arguments too
   short and for an index or data ID not served. Returns r->answer. */
int o2n_dlc_aoc(const O2nDlcSet *s, uint32_t cmd, const uint8_t *p, size_t n, O2nAocReq *r);

/* fsp-srv 202 OpenDataStorageByDataId(u8 storage ID, 7 bytes padding, u64
   data ID): the slot of the served DLC it opens, or -1 (sent to the
   service). *data_id and *storage get the arguments when they are there. */
int o2n_dlc_data_storage(const O2nDlcSet *s, const uint8_t *p, size_t n, uint64_t *data_id,
                         uint8_t *storage);
