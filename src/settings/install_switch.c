/* The console's side of an install (install.h): ncm holds the content files
 * and their records, ns the HOME menu's. */
#include "install.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <sys/socket.h>
#include <time.h>

#include "net.h"
#include "o2n/one_nro.h"
#include "o2n/packed.h"
#include "platform.h"

/* --- Content -------------------------------------------------------------- */

enum { SD, NAND, STORAGES };
static const NcmStorageId STORAGE[STORAGES] = { NcmStorageId_SdCard, NcmStorageId_BuiltInUser };
static NcmContentStorage g_cs[STORAGES];
static NcmContentMetaDatabase g_db[STORAGES];
static bool g_open[STORAGES];

static const NcmContentId *cid(const uint8_t *id) { return (const NcmContentId *)id; }
/* A file's placeholder has its content ID. */
static const NcmPlaceHolderId *pid(const uint8_t *id) { return (const NcmPlaceHolderId *)id; }

static bool busy(void *c, uint64_t tid)
{
    (void)c;
    O2nUiApp a;
    o2n_ui_running_app(&a);
    return a.pid && a.tid == tid;
}

static uint32_t room(void *c, uint64_t *out)
{
    (void)c;
    s64 n = 0;
    Result rc = ncmContentStorageGetFreeSpaceSize(&g_cs[SD], &n);
    *out = n > 0 ? (uint64_t)n : 0;
    return rc;
}

static uint32_t has(void *c, const uint8_t *id, bool *out)
{
    (void)c;
    return ncmContentStorageHas(&g_cs[SD], out, cid(id));
}

static uint32_t begin(void *c, const uint8_t *id, uint64_t size)
{
    (void)c;
    ncmContentStorageDeletePlaceHolder(&g_cs[SD], pid(id)); /* of an install that was cut off */
    return ncmContentStorageCreatePlaceHolder(&g_cs[SD], cid(id), pid(id), (s64)size);
}

static uint32_t put(void *c, const uint8_t *id, uint64_t off, const void *data, size_t n)
{
    (void)c;
    return ncmContentStorageWritePlaceHolder(&g_cs[SD], pid(id), off, data, n);
}

static uint32_t commit(void *c, const uint8_t *id)
{
    (void)c;
    if (hosversionAtLeast(3, 0, 0)) {
        ncmContentStorageFlushPlaceHolder(&g_cs[SD]);
    }
    return ncmContentStorageRegister(&g_cs[SD], cid(id), pid(id));
}

static void discard(void *c, const uint8_t *id)
{
    (void)c;
    ncmContentStorageDeletePlaceHolder(&g_cs[SD], pid(id));
}

static uint32_t read_file(void *c, const uint8_t *id, uint64_t off, void *buf, size_t n)
{
    (void)c;
    return ncmContentStorageReadContentIdFile(&g_cs[SD], buf, n, cid(id), (s64)off);
}

static uint32_t erase(void *c, uint8_t storage, const uint8_t *id)
{
    (void)c;
    return ncmContentStorageDelete(&g_cs[storage], cid(id));
}

static uint32_t meta(void *c, const uint8_t *id, uint8_t *buf, size_t cap, size_t *got)
{
    (void)c;
    char path[FS_MAX_PATH] = "";
    FsFileSystem fs;
    FsDir dir;
    Result rc = ncmContentStorageGetPath(&g_cs[SD], path, sizeof(path), cid(id));
    if (R_FAILED(rc) || R_FAILED(rc = fsOpenFileSystem(&fs, FsFileSystemType_ContentMeta, path))) {
        return rc;
    }
    *got = 0;
    rc = fsFsOpenDirectory(&fs, "/", FsDirOpenMode_ReadFiles, &dir);
    if (R_SUCCEEDED(rc)) {
        FsDirectoryEntry e;
        s64 n = 0;
        rc = fsDirRead(&dir, &n, 1, &e);
        fsDirClose(&dir);
        if (R_SUCCEEDED(rc) && n == 1) { /* the .cnmt is its only file */
            FsFile f;
            u64 r = 0;
            snprintf(path, sizeof(path), "/%.700s", e.name);
            rc = fsFsOpenFile(&fs, path, FsOpenMode_Read, &f);
            if (R_SUCCEEDED(rc)) {
                rc = fsFileRead(&f, 0, buf, cap, FsReadOption_None, &r);
                fsFileClose(&f);
            }
            *got = r;
        }
    }
    fsFsClose(&fs);
    return rc;
}

enum { KEYS = 8 };

/* The records with this ID on a storage: a game's app, one of its updates or
   of its DLC. */
static Result keys_of(int s, uint64_t app, uint64_t id, uint8_t type,
                      NcmContentMetaKey keys[KEYS], s32 *n)
{
    s32 all = 0, k = 0;
    *n = 0;
    Result rc = ncmContentMetaDatabaseList(&g_db[s], &all, &k, keys, KEYS, type, app, id, id,
                                           NcmContentInstallType_Full);
    for (s32 i = 0; R_SUCCEEDED(rc) && i < k; i++) {
        if (keys[i].id == id && keys[i].type == type) {
            keys[(*n)++] = keys[i];
        }
    }
    return rc;
}

/* A copy of a record, or NULL. */
static void *record_of(int s, const NcmContentMetaKey *k, u64 *size)
{
    void *b = NULL;
    if (R_SUCCEEDED(ncmContentMetaDatabaseGetSize(&g_db[s], size, k)) && *size &&
        (b = malloc(*size)) &&
        R_FAILED(ncmContentMetaDatabaseGet(&g_db[s], k, size, b, *size))) {
        free(b);
        b = NULL;
    }
    return b;
}

/* The build of its title an update is for, zeros when it does not say. */
static void build_of(int s, const NcmContentMetaKey *k, u8 out[8])
{
    u64 size = 0;
    u8 *r = record_of(s, k, &size);
    memset(out, 0, 8);
    if (r && size >= O2N_NSP_OURS_AT + 8) {
        memcpy(out, r + O2N_NSP_OURS_AT, 8);
    }
    free(r);
}

/* Whether an update is one of Ounce2NX's: it fits one build of its title. */
static bool ours(int s, const NcmContentMetaKey *k)
{
    static const u8 none[8];
    u8 build[8];
    build_of(s, k, build);
    return memcmp(build, none, sizeof(none)) != 0;
}

/* The records an install of key takes the place of: those with its ID, and
   with a title our update for the build that goes. A normal game's update and
   DLC stay. */
static Result keys_before(int s, const O2nNspKey *key, NcmContentMetaKey keys[2 * KEYS], s32 *n)
{
    Result rc = keys_of(s, key->app, key->title_id, key->type, keys, n);
    if (R_SUCCEEDED(rc) && key->type == O2N_NSP_TITLE) {
        NcmContentMetaKey up[KEYS];
        s32 more = 0;
        rc = keys_of(s, key->app, key->app + O2N_NSP_UPDATE_ID, O2N_NSP_UPDATE, up, &more);
        for (s32 i = 0; R_SUCCEEDED(rc) && i < more; i++) {
            if (ours(s, &up[i])) {
                keys[(*n)++] = up[i];
            }
        }
    }
    return rc;
}

/* Where the title is installed, and its record. */
static Result title_key(uint64_t tid, int *s, NcmContentMetaKey *key, bool *there)
{
    Result rc = 0;
    *there = false;
    for (*s = 0; *s < STORAGES; (*s)++) {
        NcmContentMetaKey keys[KEYS];
        s32 n = 0;
        if (g_open[*s] && R_SUCCEEDED(rc = keys_of(*s, tid, tid, O2N_NSP_TITLE, keys, &n)) &&
            n > 0) {
            *key = keys[n - 1]; /* sorted by version */
            *there = true;
            return 0;
        }
    }
    return rc;
}

static uint32_t program(void *c, uint64_t tid, uint8_t *id, bool *there)
{
    (void)c;
    int s;
    NcmContentMetaKey key;
    Result rc = title_key(tid, &s, &key, there);
    if (R_SUCCEEDED(rc) && *there) {
        NcmContentId got;
        rc = ncmContentMetaDatabaseGetContentIdByType(&g_db[s], &got, &key,
                                                      NcmContentType_Program);
        if (R_SUCCEEDED(rc)) {
            memcpy(id, &got, O2N_NSP_ID);
        }
    }
    return rc;
}

/* Files of what is installed that no record names: another installer's
   reinstall leaves them. A game's files and its update's can have either ID.
   The program ID of a file can be asked since 17.0.0. */
static void strays(int s, const O2nNspKey *key, O2nNspOld *list, uint32_t cap, uint32_t *n)
{
    const bool game = key->type == O2N_NSP_TITLE || key->type == O2N_NSP_UPDATE;
    const uint64_t tid = game ? key->app : key->title_id;
    const uint64_t too = game ? key->app + O2N_NSP_UPDATE_ID : tid;
    enum { STEP = 64 };
    NcmContentId ids[STEP];
    bool orphan[STEP];
    s32 got = 0;
    if (!hosversionAtLeast(17, 0, 0)) {
        return;
    }
    for (s32 at = 0; R_SUCCEEDED(ncmContentStorageListContentId(&g_cs[s], ids, STEP, &got, at)) &&
                     got > 0; at += got) {
        memset(orphan, 0, sizeof(orphan));
        if (R_FAILED(ncmContentMetaDatabaseLookupOrphanContent(&g_db[s], orphan, ids, got))) {
            return;
        }
        for (s32 i = 0; i < got && *n < cap; i++) {
            u64 program = 0;
            s64 size = 0;
            if (orphan[i] &&
                R_SUCCEEDED(ncmContentStorageGetProgramId(&g_cs[s], &program, &ids[i],
                                                          FsContentAttributes_None)) &&
                (program == tid || program == too) &&
                R_SUCCEEDED(ncmContentStorageGetSizeFromContentId(&g_cs[s], &size, &ids[i])) &&
                size > 0) {
                O2nNspOld *o = &list[(*n)++];
                memcpy(o->id, &ids[i], O2N_NSP_ID);
                o->size = (uint64_t)size;
                o->storage = (uint8_t)s;
                o->here = s == SD;
                o->stray = true;
            }
        }
    }
}

static uint32_t old(void *c, const O2nNspKey *key, O2nNspOld *list, uint32_t cap, uint32_t *count)
{
    (void)c;
    uint32_t n = 0;
    for (int s = 0; s < STORAGES; s++) {
        NcmContentMetaKey keys[2 * KEYS];
        s32 k = 0;
        if (!g_open[s]) {
            continue;
        }
        Result rc = keys_before(s, key, keys, &k);
        for (s32 i = 0; R_SUCCEEDED(rc) && i < k; i++) {
            NcmContentInfo info[O2N_NSP_CONTENTS + 1];
            s32 got = 0;
            rc = ncmContentMetaDatabaseListContentInfo(&g_db[s], &got, info, O2N_NSP_CONTENTS + 1,
                                                       &keys[i], 0);
            for (s32 f = 0; R_SUCCEEDED(rc) && f < got && n < cap; f++) {
                O2nNspOld *o = &list[n++];
                memcpy(o->id, &info[f].content_id, O2N_NSP_ID);
                o->size = info[f].size_low | (uint64_t)info[f].size_high << 32;
                o->storage = (uint8_t)s;
                o->here = s == SD;
                o->stray = false;
            }
        }
        if (R_FAILED(rc)) {
            return rc;
        }
        strays(s, key, list, cap, &n);
    }
    *count = n;
    return 0;
}

static uint32_t unrecord(void *c, const O2nNspKey *key, bool all)
{
    (void)c;
    for (int s = 0; s < STORAGES; s++) {
        NcmContentMetaKey keys[2 * KEYS];
        s32 k = 0;
        bool gone = false;
        if (!g_open[s]) {
            continue;
        }
        Result rc = keys_before(s, key, keys, &k);
        for (s32 i = 0; R_SUCCEEDED(rc) && i < k; i++) {
            if (all || s != SD || keys[i].id != key->title_id || keys[i].version != key->version) {
                rc = ncmContentMetaDatabaseRemove(&g_db[s], &keys[i]);
                gone = true;
            }
        }
        if (R_SUCCEEDED(rc) && gone) {
            rc = ncmContentMetaDatabaseCommit(&g_db[s]);
        }
        if (R_FAILED(rc)) {
            return rc;
        }
    }
    return 0;
}

static uint32_t named(void *c, uint8_t storage, const uint8_t *id, bool *out)
{
    (void)c;
    bool orphan = false;
    Result rc = ncmContentMetaDatabaseLookupOrphanContent(&g_db[storage], &orphan, cid(id), 1);
    *out = !orphan;
    return rc;
}

/* What the HOME menu's record of a title lists: its files' records and the
   storage each is on. */
typedef struct {
    NcmContentMetaKey key;
    u64 storage;
} Listed;

/* PushApplicationRecord: adds these to that list. */
static Result push(Service *am, uint64_t tid, const Listed *list, s32 n)
{
    const struct {
        u8 event;
        u64 tid;
    } in = { 3 /* installed */, tid };
    return serviceDispatchIn(am, 16, in,
                             .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In },
                             .buffers = { { list, (size_t)n * sizeof(*list) } });
}

/* Whether an update in that list goes with its title: one of ours, also when
   its record went before, for room. */
static bool goes(const Listed *l)
{
    for (int s = 0; s < STORAGES; s++) {
        u64 size = 0;
        if (l->storage == STORAGE[s]) {
            return g_open[s] && (ours(s, &l->key) ||
                                 R_FAILED(ncmContentMetaDatabaseGetSize(&g_db[s], &size,
                                                                        &l->key)));
        }
    }
    return false; /* on a cartridge */
}

/* The console keeps the highest version it had of a game, also after Delete
   Software, and starts no lower one ("A software update is required"). A
   title has version 0 and each update a higher one, so a title installed
   where an update was needs that number set to what is installed now. The
   title is installed with or without it. */
static void set_version(uint64_t tid, const Listed *list, s32 n)
{
    u32 version = 0;
    for (s32 i = 0; i < n; i++) {
        const NcmContentMetaKey *k = &list[i].key;
        if ((k->type == O2N_NSP_TITLE || k->type == O2N_NSP_UPDATE) && k->version > version) {
            version = k->version;
        }
    }
    if (hosversionAtLeast(6, 0, 0) && R_SUCCEEDED(avmInitialize())) {
        avmPushLaunchVersion(tid, version);
        avmExit();
    }
}

/* The HOME menu shows the game, with k as one of its records. All that the
   list has besides stays in it: the game's other update and its DLC. */
static Result tell_home(Service *am, uint64_t tid, const NcmContentMetaKey *k)
{
    enum { MANY = 2048 };
    Listed *was = calloc(2 * MANY + 2, sizeof(*was)), *now = was + MANY;
    s32 n = 0, m = 0;
    bool title = k->type == O2N_NSP_TITLE, anew = false;
    if (!was) {
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    const struct {
        u64 offset, tid;
    } in = { 0, tid };
    /* ListApplicationRecordContentMeta. */
    if (R_FAILED(serviceDispatchInOut(am, 17, in, n,
                                      .buffer_attrs = { SfBufferAttr_HipcMapAlias |
                                                        SfBufferAttr_Out },
                                      .buffers = { { was, MANY * sizeof(*was) } }))) {
        n = 0; /* not on the HOME menu yet */
    }
    if (title) {
        now[m++] = (Listed){ *k, NcmStorageId_SdCard };
    } else {
        bool there = false, listed = false;
        int s;
        for (s32 i = 0; i < n && i < MANY; i++) {
            listed = listed || was[i].key.type == O2N_NSP_TITLE;
        }
        if (!listed && R_SUCCEEDED(title_key(tid, &s, &now[m].key, &there)) && there) {
            now[m++].storage = STORAGE[s];
        }
    }
    for (s32 i = 0; i < n && i < MANY; i++) {
        const Listed *l = &was[i];
        if (l->key.id == k->id && l->key.type == k->type) {
            anew = anew || l->key.version != k->version || l->storage != NcmStorageId_SdCard;
        } else if (title && l->key.type == O2N_NSP_UPDATE && goes(l)) {
            anew = true;
        } else {
            now[m++] = *l;
        }
    }
    if (!title) {
        now[m++] = (Listed){ *k, NcmStorageId_SdCard };
    }
    Result rc = 0;
    if (anew && n < MANY) {
        /* A list is only added to, so one with something to drop is made anew:
           DeleteApplicationRecord. */
        rc = serviceDispatchIn(am, 27, tid);
    }
    if (R_SUCCEEDED(rc) && R_FAILED(rc = push(am, tid, now, m)) && anew && n < MANY) {
        push(am, tid, was, n);
    }
    if (R_SUCCEEDED(rc)) {
        set_version(tid, now, m);
    }
    free(was);
    return rc;
}

static uint32_t record(void *c, const O2nNspKey *key, const void *data, size_t size)
{
    (void)c;
    NcmContentMetaKey k = { .id = key->title_id, .version = key->version, .type = key->type,
                            .install_type = NcmContentInstallType_Full };
    Service am;
    Result rc = nsInitialize();
    if (R_FAILED(rc)) {
        return rc;
    }
    if (R_FAILED(rc = nsGetApplicationManagerInterface(&am))) {
        nsExit();
        return rc;
    }
    u64 size_before = 0;
    void *before = NULL;
    NcmContentMetaKey keys[KEYS];
    s32 count = 0;
    bool exists = false;
    /* Establish absence separately from failure to read an existing record. */
    rc = keys_of(SD, key->app, key->title_id, key->type, keys, &count);
    if (R_SUCCEEDED(rc) && count == KEYS) {
        rc = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    for (s32 i = 0; R_SUCCEEDED(rc) && i < count; i++) {
        if (keys[i].version == k.version && keys[i].install_type == k.install_type) {
            exists = true;
            break;
        }
    }
    if (R_SUCCEEDED(rc) && exists) {
        rc = ncmContentMetaDatabaseGetSize(&g_db[SD], &size_before, &k);
        if (R_SUCCEEDED(rc)) {
            before = size_before ? malloc(size_before) : NULL;
            if (!before) {
                rc = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
            } else {
                u64 capacity = size_before;
                rc = ncmContentMetaDatabaseGet(&g_db[SD], &k, &size_before, before, capacity);
                if (R_SUCCEEDED(rc) && size_before != capacity) {
                    rc = MAKERESULT(Module_Libnx, LibnxError_NotFound);
                }
            }
        }
    }
    if (R_FAILED(rc)) {
        free(before);
        serviceClose(&am);
        nsExit();
        return rc;
    }
    rc = ncmContentMetaDatabaseSet(&g_db[SD], &k, data, size);
    if (R_SUCCEEDED(rc)) {
        rc = ncmContentMetaDatabaseCommit(&g_db[SD]);
    }
    if (R_SUCCEEDED(rc)) {
        u64 tid = key->app;
        rc = tell_home(&am, tid, &k);
        if (R_SUCCEEDED(rc)) {
            /* InvalidateApplicationControlCache: its new icon and name. A
               console that refuses shows them after Refresh HOME menu icons. */
            serviceDispatchIn(&am, 404, tid);
        }
    }
    serviceClose(&am);
    nsExit();
    if (R_FAILED(rc)) {
        if (before) {
            ncmContentMetaDatabaseSet(&g_db[SD], &k, before, size_before);
        } else {
            ncmContentMetaDatabaseRemove(&g_db[SD], &k);
        }
        ncmContentMetaDatabaseCommit(&g_db[SD]);
    }
    free(before);
    return rc;
}

static uint32_t ticket(void *c, const void *tik, size_t tik_size, const void *cert,
                       size_t cert_size)
{
    (void)c;
    Service es;
    Result rc = smGetService(&es, "es");
    if (R_SUCCEEDED(rc)) { /* ImportTicket */
        rc = serviceDispatch(&es, 1,
                             .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In,
                                               SfBufferAttr_HipcMapAlias | SfBufferAttr_In },
                             .buffers = { { tik, tik_size }, { cert, cert_size } });
        serviceClose(&es);
    }
    return rc;
}

/* The storages are open for an install and for reading a title's entry, which
   an install does too. */
static int g_users;

static void storages_close(void)
{
    if (--g_users) {
        return;
    }
    for (int s = 0; s < STORAGES; s++) {
        if (g_open[s]) {
            ncmContentMetaDatabaseClose(&g_db[s]);
            ncmContentStorageClose(&g_cs[s]);
            g_open[s] = false;
        }
    }
    ncmExit();
}

/* Opens those that are there; sd: the SD card has to be one of them. */
static Result storages_open(bool sd)
{
    if (g_users) {
        g_users++;
        return 0;
    }
    Result rc = ncmInitialize();
    if (R_FAILED(rc)) {
        return rc;
    }
    g_users = 1;
    for (int s = 0; s < STORAGES; s++) {
        rc = ncmOpenContentStorage(&g_cs[s], STORAGE[s]);
        if (R_SUCCEEDED(rc)) {
            rc = ncmOpenContentMetaDatabase(&g_db[s], STORAGE[s]);
            if (R_FAILED(rc)) {
                ncmContentStorageClose(&g_cs[s]);
            }
        }
        g_open[s] = R_SUCCEEDED(rc);
        if (sd && s == SD && R_FAILED(rc)) {
            storages_close();
            return rc;
        }
    }
    return 0;
}

uint32_t o2n_ui_install_open(O2nNspTarget *out)
{
    *out = (O2nNspTarget){ NULL, busy, room, has, begin, put, commit, discard, read_file,
                           meta, program, old, unrecord, named, erase, record, ticket };
    return storages_open(true);
}

void o2n_ui_install_close(void)
{
    storages_close();
}

#define ENTRY_DEV "o2nentry"
static bool g_entry;

static Result entry_mount(uint64_t tid, char *root, size_t rootsz)
{
    NcmContentMetaKey keys[KEYS], key;
    NcmContentId id;
    char path[FS_MAX_PATH] = "";
    FsFileSystem fs;
    bool there = false;
    s32 n = 0;
    int s = 0;
    Result rc = title_key(tid, &s, &key, &there);
    for (int u = 0; u < STORAGES; u++) {
        if (g_open[u] &&
            R_SUCCEEDED(keys_of(u, tid, tid + O2N_NSP_UPDATE_ID, O2N_NSP_UPDATE, keys, &n)) &&
            n > 0) {
            s = u;
            key = keys[n - 1]; /* sorted by version */
            there = true;
        }
    }
    if (!there) {
        return R_FAILED(rc) ? rc : MAKERESULT(Module_Libnx, LibnxError_NotFound);
    }
    rc = ncmContentMetaDatabaseGetContentIdByType(&g_db[s], &id, &key, NcmContentType_Control);
    if (R_FAILED(rc) ||
        R_FAILED(rc = ncmContentStorageGetPath(&g_cs[s], path, sizeof(path), &id)) ||
        R_FAILED(rc = fsOpenFileSystemWithId(&fs, tid, FsFileSystemType_ContentControl, path,
                                             FsContentAttributes_All))) {
        return rc;
    }
    if (fsdevMountDevice(ENTRY_DEV, fs) < 0) { /* it closes fs */
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    snprintf(root, rootsz, "%s:/%s", ENTRY_DEV, O2N_PACKED_DIR);
    return 0;
}

uint32_t o2n_ui_entry_open(uint64_t tid, char *root, size_t rootsz)
{
    o2n_ui_entry_close();
    Result rc = storages_open(false);
    if (R_FAILED(rc)) {
        return rc;
    }
    rc = entry_mount(tid, root, rootsz);
    g_entry = R_SUCCEEDED(rc);
    if (!g_entry) {
        storages_close();
    }
    return rc;
}

void o2n_ui_entry_close(void)
{
    if (g_entry) {
        fsdevUnmountDevice(ENTRY_DEV);
        g_entry = false;
        storages_close();
    }
}

/* --- A title's update made here ------------------------------------------- */

static bool unwrap(void *c, uint8_t generation, const uint8_t in[16], uint8_t out[16])
{
    const uint8_t *key = o2n_keyset_area(c, generation);
    if (key) {
        Aes128Context a;
        aes128ContextCreate(&a, key, false);
        aes128DecryptBlock(&a, out, in);
    }
    return key != NULL;
}

static void ctr(const uint8_t key[16], const uint8_t counter[16], void *data, size_t n)
{
    Aes128CtrContext c;
    aes128CtrContextCreate(&c, key, counter);
    aes128CtrCrypt(&c, data, data, n);
}

static void xts(const uint8_t key[32], bool encrypt, void *data, size_t n)
{
    Aes128XtsContext c;
    aes128XtsContextCreate(&c, key, key + 16, encrypt);
    for (size_t at = 0; at < n; at += 0x200) {
        u8 *p = (u8 *)data + at;
        aes128XtsContextResetSector(&c, at / 0x200, true);
        (encrypt ? aes128XtsEncrypt : aes128XtsDecrypt)(&c, p, p, 0x200);
    }
}

typedef struct {
    int s;
    NcmContentId id;
} Where;

static struct {
    Where at[4]; /* the program and control files of the title, and of its update */
    void *main, *npdm, *app, *patches;
    uint64_t tid;
    O2nTup *made;
    uint64_t off;
    O2nKeyset keys;
} g_up;

static uint32_t up_file(void *c, uint64_t off, void *buf, size_t n)
{
    const Where *w = c;
    return ncmContentStorageReadContentIdFile(&g_cs[w->s], buf, n, &w->id, (s64)off);
}

static Result up_content(int s, const NcmContentMetaKey *k, NcmContentType type, Where *w,
                         O2nTupFile *out)
{
    s64 size = 0;
    w->s = s;
    Result rc = ncmContentMetaDatabaseGetContentIdByType(&g_db[s], &w->id, k, type);
    if (R_SUCCEEDED(rc)) {
        rc = ncmContentStorageGetSizeFromContentId(&g_cs[s], &size, &w->id);
    }
    *out = (O2nTupFile){ w, (uint64_t)size, up_file };
    return rc;
}

static void *up_load(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    void *p = NULL;
    *n = 0;
    if (f && fseek(f, 0, SEEK_END) == 0) {
        long size = ftell(f);
        rewind(f);
        if (size > 0 && (p = malloc((size_t)size)) != NULL) {
            *n = fread(p, 1, (size_t)size, f);
            if (*n != (size_t)size) {
                free(p);
                p = NULL;
            }
        }
    }
    if (f) {
        fclose(f);
    }
    return p;
}

/* The app's game.ini of the title's game (scripts/title-inis.py). */
static const void *up_patches(void *c, const char *version, size_t *n)
{
    char path[128];
    (void)c;
    snprintf(path, sizeof(path), "romfs:/patches/%016llx-%s.ini", (unsigned long long)g_up.tid,
             version);
    free(g_up.patches);
    return g_up.patches = up_load(path, n);
}

static int up_open(void *c, uint64_t off, uint64_t len)
{
    (void)c, (void)len;
    g_up.off = off;
    return 0;
}

static int up_read(void *c, void *buf, size_t n)
{
    (void)c;
    if (!o2n_tup_read(g_up.made, g_up.off, buf, n)) {
        return -1;
    }
    g_up.off += n;
    return 0;
}

O2nTupEnd o2n_ui_title_update(uint64_t tid, bool patches, const O2nKeyset *keys, const char *app,
                              bool (*go)(void *, uint64_t, uint64_t), void *ctx,
                              O2nNspSource *nsp, char *why, size_t whysz)
{
    O2nTupIn in = { .title_id = tid, .built = O2N_UI_VERSION, .go = go, .go_ctx = ctx,
                    .patches = patches ? up_patches : NULL };
    O2nTupCrypto crypto = { .ctx = &g_up.keys, .unwrap = unwrap, .ctr = ctr, .xts = xts };
    NcmContentMetaKey key, up[KEYS];
    bool there = false;
    s32 n = 0;
    int s = 0;
    o2n_ui_title_update_close();
    g_up.tid = tid;
    g_up.keys = *keys;
    memcpy(crypto.header_key, keys->header, sizeof(crypto.header_key));
    Result rc = title_key(tid, &s, &key, &there);
    if (R_SUCCEEDED(rc) && !there) {
        rc = MAKERESULT(Module_Libnx, LibnxError_NotFound);
    }
    if (R_SUCCEEDED(rc)) {
        rc = up_content(s, &key, NcmContentType_Program, &g_up.at[0], &in.program);
    }
    if (R_SUCCEEDED(rc)) {
        rc = up_content(s, &key, NcmContentType_Control, &g_up.at[1], &in.control);
    }
    memcpy(in.program_id, &g_up.at[0].id, sizeof(in.program_id));
    uint32_t installed = 0;
    for (int u = 0; R_SUCCEEDED(rc) && u < STORAGES; u++) {
        if (g_open[u] &&
            R_SUCCEEDED(keys_of(u, tid, tid + O2N_NSP_UPDATE_ID, O2N_NSP_UPDATE, up, &n)) &&
            n > 0 && up[n - 1].version >= installed) {
            installed = up[n - 1].version; /* sorted by version */
            build_of(u, &up[n - 1], in.up_for);
            rc = up_content(u, &up[n - 1], NcmContentType_Program, &g_up.at[2], &in.up_program);
            if (R_SUCCEEDED(rc)) {
                rc = up_content(u, &up[n - 1], NcmContentType_Control, &g_up.at[3],
                                &in.up_control);
            }
        }
    }
    if (R_FAILED(rc)) {
        snprintf(why, whysz, "the title's files are not there (%#x)", rc);
        return O2N_TUP_CONSOLE;
    }
    in.version = o2n_tup_version((uint64_t)time(NULL), installed);

    in.main = g_up.main = up_load("romfs:/title/main", &in.main_size);
    in.npdm = g_up.npdm = up_load("romfs:/title/main.npdm", &in.npdm_size);
    /* The one that runs: at home there can be none, or an older one. */
    char version[O2N_HBNRO_VERSION_MAX];
    if (!o2n_one_nro_is(app, version)) {
        app = o2n_ui_home();
    }
    in.app = g_up.app = up_load(app, &in.app_size);
    if (!in.main || !in.npdm || !in.app) {
        snprintf(why, whysz, "no %s", !in.app ? app : "romfs:/title");
        return O2N_TUP_MEMORY;
    }
    O2nTupEnd end = o2n_tup_make(&in, &crypto, &g_up.made, why, whysz);
    if (!end) {
        *nsp = (O2nNspSource){ NULL, "update.nsp", o2n_tup_size(g_up.made), up_open, up_read,
                               NULL, true };
    }
    return end;
}

void o2n_ui_title_update_close(void)
{
    o2n_tup_free(g_up.made);
    free(g_up.main);
    free(g_up.npdm);
    free(g_up.app);
    free(g_up.patches);
    memset(&g_up, 0, sizeof(g_up));
}

void o2n_ui_stay_awake(bool on)
{
    appletSetMediaPlaybackState(on);
}

/* --- The network ---------------------------------------------------------- */

void o2n_ui_address(char out[16])
{
    u32 ip = 0;
    out[0] = 0;
    if (R_SUCCEEDED(nifmInitialize(NifmServiceType_User))) {
        if (R_SUCCEEDED(nifmGetCurrentIpAddress(&ip)) && ip) {
            struct in_addr a = { .s_addr = ip };
            inet_ntop(AF_INET, &a, out, 16);
        }
        nifmExit();
    }
}
