/* Remove: a game's parts on the SD card (include/o2n/remove.h). */
#include "o2n/remove.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#endif

#include "o2n/dlc.h"
#include "o2n/filecheck.h"
#include "o2n/gsfold.h"
#include "o2n/nvn_pack.h"
#include "o2n/romfs.h"

static const char *const TITLES[O2N_RM_PARTS + 1] = {
    "Game data", "Other versions", "DLC",      "Game code",   "Shader pack",
    "Shader fix pack", "Movie pack", "Logs",   "Settings",    "Title (NSP)",
    "Uninstall game",
};

const char *o2n_remove_title(unsigned part)
{
    return part <= O2N_RM_PARTS ? TITLES[part] : "";
}

static bool title_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == ' ' || c == '.' || c == '_' || c == '(' || c == ')' || c == '-';
}

void o2n_title_file_name(const char *name, const char *folder, char *out, size_t size)
{
    size_t n = 0;
    if (!size) {
        return;
    }
    for (const char *p = name ? name : ""; *p && n + 1 < size; p++) {
        if (title_char(*p) && !(*p == ' ' && n == 0)) {
            out[n++] = *p;
        }
    }
    while (n && out[n - 1] == ' ') {
        n--;
    }
    out[n] = 0;
    if (!n) {
        snprintf(out, size, "%s", folder ? folder : "");
    }
}

bool o2n_remove_folder_ok(const char *folder)
{
    size_t n = folder ? strlen(folder) : 0;
    if (n == 0 || n > 64 || strcmp(folder, ".") == 0 || strcmp(folder, "..") == 0) {
        return false;
    }
    for (size_t k = 0; k < n; k++) {
        char c = folder[k];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

static bool title_ok(const char *title)
{
    if (!title || !title[0] || strcmp(title, ".") == 0 || strcmp(title, "..") == 0) {
        return false;
    }
    for (const char *p = title; *p; p++) {
        if (!title_char(*p)) {
            return false;
        }
    }
    return true;
}

/* No empty, "." or ".." part in a relative path. */
static bool clean_rel(const char *rel)
{
    if (!*rel) {
        return false;
    }
    while (*rel) {
        const char *end = strchr(rel, '/');
        size_t n = end ? (size_t)(end - rel) : strlen(rel);
        if (n == 0 || (n == 1 && rel[0] == '.') || (n == 2 && rel[0] == '.' && rel[1] == '.')) {
            return false;
        }
#ifdef _WIN32
        if (memchr(rel, '\\', n) || memchr(rel, ':', n) || rel[n - 1] == '.' || rel[n - 1] == ' ') {
            return false;
        }
#endif
        if (!end) {
            return true;
        }
        rel = end + 1;
        if (!*rel) {
            return false; /* a trailing slash */
        }
    }
    return true;
}

bool o2n_remove_allowed(const char *root, const char *folder, const char *title,
                        const char *path)
{
    char base[O2N_PATH_MAX];
    if (!root || !root[0] || !path || !o2n_remove_folder_ok(folder)) {
        return false;
    }
    int n = snprintf(base, sizeof(base), "%s/games/%s", root, folder);
    if (n <= 0 || (size_t)n >= sizeof(base)) {
        return false;
    }
    if (strcmp(path, base) == 0) {
        return true;
    }
    if (strncmp(path, base, (size_t)n) == 0 && path[n] == '/') {
        return clean_rel(path + n + 1);
    }
    if (!title_ok(title)) {
        return false;
    }
    char nsp[O2N_PATH_MAX];
    n = snprintf(nsp, sizeof(nsp), "%s/install/%s.nsp", root, title);
    if (n <= 0 || (size_t)n >= sizeof(nsp)) {
        return false;
    }
    return strcmp(path, nsp) == 0 || (strncmp(path, nsp, (size_t)n) == 0 &&
                                      strcmp(path + n, ".part") == 0);
}

typedef enum {
    PATH_ERROR = -1,
    PATH_FILE,
    PATH_DIRECTORY,
    PATH_DIRECTORY_LINK,
} PathKind;

/* Windows junctions and directory symlinks are removed as leaf entries. */
static PathKind path_kind(const char *path)
{
#ifdef _WIN32
    DWORD attrs = GetFileAttributesA(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        DWORD err = GetLastError();
        errno = (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) ? ENOENT : EACCES;
        return PATH_ERROR;
    }
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
        return attrs & FILE_ATTRIBUTE_REPARSE_POINT ? PATH_DIRECTORY_LINK : PATH_DIRECTORY;
    }
    return PATH_FILE;
#else
    struct stat st;
    if (lstat(path, &st) != 0) {
        return PATH_ERROR;
    }
    return S_ISDIR(st.st_mode) ? PATH_DIRECTORY : PATH_FILE;
#endif
}

static bool is_dir(const char *path)
{
    return path_kind(path) == PATH_DIRECTORY;
}

/* Every component below the chosen root leading to a target must be a real directory. */
static bool real_parents(const char *root, const char *path)
{
    char parent[O2N_PATH_MAX];
    size_t root_len = strlen(root);
    for (const char *p = strchr(path + root_len + 1, '/'); p; p = strchr(p + 1, '/')) {
        size_t n = (size_t)(p - path);
        if (n >= sizeof(parent)) {
            errno = ENAMETOOLONG;
            return false;
        }
        memcpy(parent, path, n);
        parent[n] = 0;
        PathKind kind = path_kind(parent);
        if (kind != PATH_DIRECTORY) {
            if (kind != PATH_ERROR) {
                errno = ENOTDIR;
            }
            return false;
        }
    }
    return true;
}

typedef struct {
    const char *root;
    O2nRemovePlan *plan;
    char *err;
    size_t errsz;
    int failed;
} Builder;

/* Adds path when it exists and is not in the plan yet. */
static void add(Builder *b, uint8_t part, const char *fmt, const char *a, const char *c)
{
    char path[O2N_PATH_MAX];
    if (b->failed) {
        return;
    }
    int n = snprintf(path, sizeof(path), fmt, a, c);
    if (n <= 0 || (size_t)n >= sizeof(path) || !real_parents(b->root, path)) {
        return;
    }
    PathKind kind = path_kind(path);
    if (kind == PATH_ERROR) {
        return;
    }
    for (uint32_t k = 0; k < b->plan->count; k++) {
        const O2nRemoveTarget *t = &b->plan->t[k];
        size_t tn = strlen(t->path);
        /* The same path, or one inside a folder that goes already. */
        if (strcmp(t->path, path) == 0 ||
            (t->dir && strncmp(t->path, path, tn) == 0 && path[tn] == '/')) {
            return;
        }
    }
    if (b->plan->count >= O2N_RM_TARGET_MAX) {
        snprintf(b->err, b->errsz, "more than %u things to remove", O2N_RM_TARGET_MAX);
        b->failed = 1;
        return;
    }
    O2nRemoveTarget *t = &b->plan->t[b->plan->count++];
    memcpy(t->path, path, (size_t)n + 1);
    t->part = part;
    t->dir = kind == PATH_DIRECTORY;
}

/* A file and the .part a stopped copy left of it. */
static void add_file(Builder *b, uint8_t part, const char *dir, const char *name)
{
    add(b, part, "%s/%s", dir, name);
    char part_name[64];
    snprintf(part_name, sizeof(part_name), "%s.part", name);
    add(b, part, "%s/%s", dir, part_name);
}

/* The version folders: base, base.off*, and each folder in updates/. */
static int version_dirs(const char *root, const char *game, char (*out)[O2N_PATH_MAX], int max)
{
    int n = 0;
    char path[O2N_PATH_MAX];
    if (!real_parents(root, game) || !is_dir(game)) {
        return 0;
    }
    DIR *d = opendir(game);
    struct dirent *e;
    while (d && (e = readdir(d)) != NULL && n < max) {
        if (strcmp(e->d_name, "base") == 0 || strncmp(e->d_name, "base.off", 8) == 0) {
            int k = snprintf(path, sizeof(path), "%s/%s", game, e->d_name);
            if (k > 0 && (size_t)k < sizeof(path) && is_dir(path)) {
                memcpy(out[n++], path, (size_t)k + 1);
            }
        }
    }
    if (d) {
        closedir(d);
    }
    char updates[O2N_PATH_MAX + 16];
    snprintf(updates, sizeof(updates), "%s/updates", game);
    d = is_dir(updates) ? opendir(updates) : NULL;
    while (d && (e = readdir(d)) != NULL && n < max) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
            continue;
        }
        int k = snprintf(path, sizeof(path), "%s/%s", updates, e->d_name);
        if (k > 0 && (size_t)k < sizeof(path) && is_dir(path)) {
            memcpy(out[n++], path, (size_t)k + 1);
        }
    }
    if (d) {
        closedir(d);
    }
    return n;
}

#define VERSIONS_MAX 64

/* A parked version folder (sdftp.py park_updates): base.off*, or
   updates/<digits>.off*. Its version into *number: 0 the base game, else
   the update's number. */
static bool parked_version(const char *path, uint32_t *number)
{
    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    *number = 0;
    if (strncmp(name, "base.off", 8) == 0) {
        return true;
    }
    const char *p = name;
    uint64_t v = 0;
    while (*p >= '0' && *p <= '9') {
        v = v < 0xFFFFFFFFu ? v * 10 + (uint64_t)(*p - '0') : v;
        p++;
    }
    *number = v > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)v;
    return p > name && strncmp(p, ".off", 4) == 0 && strstr(path, "/updates/") != NULL;
}

/* A DLC folder's name: <id>, or <id>.off when turned off (o2n/content.h). */
static bool dlc_folder(const char *name, uint64_t *id)
{
    char plain[17];
    size_t n = strlen(name);
    if (n == 20 && strcmp(name + 16, ".off") == 0) {
        memcpy(plain, name, 16);
        plain[16] = 0;
        name = plain;
    } else if (n != 16) {
        return false;
    }
    return o2n_dlc_parse_name(name, id);
}

static bool has_version(const O2nRemoveItems *items, uint32_t v)
{
    for (uint32_t k = 0; k < items->versions; k++) {
        if (items->version[k] == v) {
            return true;
        }
    }
    return false;
}

static bool has_dlc(const O2nRemoveItems *items, uint64_t id)
{
    for (uint32_t k = 0; k < items->dlcs; k++) {
        if (items->dlc[k] == id) {
            return true;
        }
    }
    return false;
}

/* A rollback could otherwise restore a file just removed by the plan. */
static bool settings_pending(const char *root, const char *folder, char *err, size_t errsz)
{
    char path[O2N_PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/games/%s/%s", root, folder,
                     O2N_SETTINGS_NAME O2N_SETTINGS_PENDING_SUFFIX);
    if (n > 0 && (size_t)n < sizeof(path) &&
        (!real_parents(root, path) || path_kind(path) == PATH_ERROR) && errno == ENOENT) {
        return false;
    }
    snprintf(err, errsz, "Settings recovery pending. Open the game's settings before removing them.");
    return true;
}

int o2n_remove_plan(const char *root, const char *folder, const char *title, uint32_t parts,
                    O2nRemovePlan *plan, char *err, size_t errsz)
{
    return o2n_remove_plan_items(root, folder, title, parts, NULL, plan, err, errsz);
}

int o2n_remove_plan_items(const char *root, const char *folder, const char *title,
                          uint32_t parts, const O2nRemoveItems *only, O2nRemovePlan *plan,
                          char *err, size_t errsz)
{
    Builder b = {root, plan, err, errsz, 0};
    char game[O2N_PATH_MAX];
    plan->count = 0;
    err[0] = 0;
    if (!o2n_remove_folder_ok(folder)) {
        snprintf(err, errsz, "\"%s\" is not a game folder name", folder ? folder : "");
        return -1;
    }
    char install[O2N_PATH_MAX], nsp[O2N_NAME_MAX + 8] = "";
    int ng = snprintf(game, sizeof(game), "%s/games/%s", root, folder);
    int ni = snprintf(install, sizeof(install), "%s/install", root);
    if (ng < 0 || (size_t)ng >= sizeof(game) || ni < 0 || (size_t)ni >= sizeof(install)) {
        snprintf(err, errsz, "card path is too long");
        return -1;
    }
    if (title_ok(title)) {
        snprintf(nsp, sizeof(nsp), "%s.nsp", title);
    }
    if (parts & O2N_RM_BIT(O2N_RM_GAME)) {
        if (nsp[0]) {
            add_file(&b, O2N_RM_GAME, install, nsp);
        }
        add(&b, O2N_RM_GAME, "%s%s", game, "");
        return b.failed ? -1 : 0;
    }
    static char versions[VERSIONS_MAX][O2N_PATH_MAX];
    int nv = (parts & (O2N_RM_BIT(O2N_RM_ROMFS) | O2N_RM_BIT(O2N_RM_CODE) |
                       O2N_RM_BIT(O2N_RM_OTHER)))
                 ? version_dirs(root, game, versions, VERSIONS_MAX)
                 : 0;
    /* First, so the parts below skip what is inside its folders. */
    if (parts & O2N_RM_BIT(O2N_RM_OTHER)) {
        for (int v = 0; v < nv; v++) {
            uint32_t number;
            if (parked_version(versions[v], &number) &&
                (!only || !only->versions || has_version(only, number))) {
                add(&b, O2N_RM_OTHER, "%s%s", versions[v], "");
            }
        }
    }
    if (parts & O2N_RM_BIT(O2N_RM_ROMFS)) {
        add(&b, O2N_RM_ROMFS, "%s/%s", game, "romfs");
        add(&b, O2N_RM_ROMFS, "%s/%s", game, O2N_ROMFS_IMG_DIR);
        add(&b, O2N_RM_ROMFS, "%s/%s", game, O2N_ROMFS_DELTA_DIR);
        add(&b, O2N_RM_ROMFS, "%s/%s", game, O2N_ROMFS_DELTA_MANIFEST);
        for (int v = 0; v < nv; v++) {
            add(&b, O2N_RM_ROMFS, "%s/%s", versions[v], "romfs");
            add(&b, O2N_RM_ROMFS, "%s/%s", versions[v], O2N_ROMFS_IMG_DIR);
            add(&b, O2N_RM_ROMFS, "%s/%s", versions[v], O2N_ROMFS_DELTA_DIR);
            add(&b, O2N_RM_ROMFS, "%s/%s", versions[v], O2N_ROMFS_DELTA_MANIFEST);
            add(&b, O2N_RM_ROMFS, "%s/%s", versions[v], "romfs" O2N_ROMFS_PACK_SUFFIX);
        }
    }
    if (parts & O2N_RM_BIT(O2N_RM_DLC)) {
        /* games/<folder>/dlc/<id>/romfs (or romfs.o2n-pack), <id>.off when
           turned off: scripts/sdftp.py push-dlc. */
        if (only && only->dlcs) {
            char dir[O2N_PATH_MAX + 8];
            snprintf(dir, sizeof(dir), "%s/dlc", game);
            DIR *d = opendir(dir);
            struct dirent *e;
            uint64_t id;
            while (d && (e = readdir(d)) != NULL) {
                if (dlc_folder(e->d_name, &id) && has_dlc(only, id)) {
                    add(&b, O2N_RM_DLC, "%s/%s", dir, e->d_name);
                }
            }
            if (d) {
                closedir(d);
            }
        } else {
            add(&b, O2N_RM_DLC, "%s/%s", game, "dlc");
        }
    }
    if (parts & O2N_RM_BIT(O2N_RM_CODE)) {
        for (int v = 0; v < nv; v++) {
            add(&b, O2N_RM_CODE, "%s/%s", versions[v], "exefs");
            /* Its own game.ini (a profile of several versions) is made for
               that code. */
            add(&b, O2N_RM_CODE, "%s/%s", versions[v], "game.ini");
        }
        add(&b, O2N_RM_CODE, "%s/%s", game, O2N_MODULE_DIR);
    }
    if (parts & O2N_RM_BIT(O2N_RM_PACK)) {
        add_file(&b, O2N_RM_PACK, game, O2N_PACK_NAME);
        for (unsigned k = 1; k < O2N_PACK_PARTS; k++) {
            char name[32];
            snprintf(name, sizeof(name), O2N_PACK_PART_FMT, k);
            add_file(&b, O2N_RM_PACK, game, name);
        }
        add_file(&b, O2N_RM_PACK, game, O2N_PACK_FIX_NAME);
        static const char *const k_alt[O2N_PACK_ALTS] = O2N_PACK_ALT_NAMES;
        for (unsigned k = 0; k < O2N_PACK_ALTS; k++) {
            add_file(&b, O2N_RM_PACK, game, k_alt[k]);
        }
        add_file(&b, O2N_RM_PACK, game, O2N_SBUF_NAME);
        add_file(&b, O2N_RM_PACK, game, O2N_GSFOLD_NAME);
        add_file(&b, O2N_RM_PACK, game, "shaders.id");
        add_file(&b, O2N_RM_PACK, game, O2N_WARM_NAME);
    }
    if (parts & O2N_RM_BIT(O2N_RM_FIX)) {
        add_file(&b, O2N_RM_FIX, game, O2N_PACK_FIX_NAME);
    }
    if (parts & O2N_RM_BIT(O2N_RM_MOVIES)) {
        add_file(&b, O2N_RM_MOVIES, game, O2N_ROVL_NAME);
        add_file(&b, O2N_RM_MOVIES, game, O2N_RFIL_NAME);
    }
    if (parts & O2N_RM_BIT(O2N_RM_LOGS)) {
        add(&b, O2N_RM_LOGS, "%s/%s", game, O2N_GAME_LOG_DIR);
        add(&b, O2N_RM_LOGS, "%s/%s", game, O2N_DRAWDUMP_NAME);
        add(&b, O2N_RM_LOGS, "%s/%s", game, O2N_FRAMEBENCH_NAME);
    }
    if (parts & O2N_RM_BIT(O2N_RM_SETTINGS)) {
        if (settings_pending(root, folder, err, errsz)) {
            return -1;
        }
        add(&b, O2N_RM_SETTINGS, "%s/%s", game, O2N_SETTINGS_EXT_NAME ".bak");
        add_file(&b, O2N_RM_SETTINGS, game, O2N_SETTINGS_EXT_NAME);
        add(&b, O2N_RM_SETTINGS, "%s/%s", game, O2N_SETTINGS_NAME ".bak");
        add_file(&b, O2N_RM_SETTINGS, game, O2N_SETTINGS_NAME);
    }
    if ((parts & O2N_RM_BIT(O2N_RM_TITLE)) && nsp[0]) {
        add_file(&b, O2N_RM_TITLE, install, nsp);
    }
    return b.failed ? -1 : 0;
}

int o2n_remove_items(const char *root, const char *folder, O2nRemoveItems *out, char *err,
                     size_t errsz)
{
    memset(out, 0, sizeof(*out));
    err[0] = 0;
    if (!o2n_remove_folder_ok(folder)) {
        snprintf(err, errsz, "\"%s\" is not a game folder name", folder ? folder : "");
        return -1;
    }
    char game[O2N_PATH_MAX], dir[O2N_PATH_MAX + 8];
    snprintf(game, sizeof(game), "%s/games/%s", root, folder);
    static char versions[VERSIONS_MAX][O2N_PATH_MAX];
    int nv = version_dirs(root, game, versions, VERSIONS_MAX);
    for (int v = 0; v < nv; v++) {
        uint32_t number;
        if (parked_version(versions[v], &number) && !has_version(out, number) &&
            out->versions < O2N_RM_ITEM_MAX) {
            /* In ascending order. */
            uint32_t k = out->versions++;
            for (; k > 0 && out->version[k - 1] > number; k--) {
                out->version[k] = out->version[k - 1];
            }
            out->version[k] = number;
        }
    }
    snprintf(dir, sizeof(dir), "%s/dlc", game);
    DIR *d = opendir(dir);
    struct dirent *e;
    uint64_t id;
    while (d && (e = readdir(d)) != NULL) {
        if (!dlc_folder(e->d_name, &id) || has_dlc(out, id)) {
            continue;
        }
        if (out->dlcs < O2N_RM_ITEM_MAX) {
            out->dlc[out->dlcs++] = id;
            continue;
        }
        /* Full: the lowest IDs stay, as the settings app's DLC rows
           (o2n/content.h) list them. */
        uint32_t top = 0;
        for (uint32_t k = 1; k < out->dlcs; k++) {
            if (out->dlc[k] > out->dlc[top]) {
                top = k;
            }
        }
        if (id < out->dlc[top]) {
            out->dlc[top] = id;
        }
    }
    if (d) {
        closedir(d);
    }
    o2n_dlc_sort(out->dlc, out->dlcs);
    return 0;
}

typedef struct {
    O2nRemoveProgress progress;
    void *ctx;
    uint32_t removed;
    char *err;
    size_t errsz;
} Runner;

static int fail(Runner *r, const char *path)
{
    snprintf(r->err, r->errsz, "%s: %s", path, strerror(errno));
    return -1;
}

static void done(Runner *r)
{
    r->removed++;
    if (r->progress) {
        r->progress(r->ctx, r->removed);
    }
}

/* Deletes path and, for a folder, everything in it first. A link is
   deleted itself. Gone already: done. */
static int remove_tree(Runner *r, const char *path)
{
    PathKind kind = path_kind(path);
    if (kind == PATH_ERROR) {
        return errno == ENOENT ? 0 : fail(r, path);
    }
    if (kind != PATH_DIRECTORY) {
        int rc = kind == PATH_DIRECTORY_LINK ? rmdir(path) : unlink(path);
        if (rc != 0 && errno != ENOENT) {
            return fail(r, path);
        }
        done(r);
        return 0;
    }
    /* The names first, then the deletes: no reading a folder while its
       entries go. */
    DIR *d = opendir(path);
    if (!d) {
        return errno == ENOENT ? 0 : fail(r, path);
    }
    size_t count = 0, cap = 0, bytes = 0;
    char *names = NULL;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
            continue;
        }
        size_t n = strlen(e->d_name) + 1;
        if (bytes + n > cap) {
            size_t want = cap ? cap * 2 : 4096;
            while (want < bytes + n) {
                want *= 2;
            }
            char *grown = realloc(names, want);
            if (!grown) {
                free(names);
                closedir(d);
                errno = ENOMEM;
                return fail(r, path);
            }
            names = grown;
            cap = want;
        }
        memcpy(names + bytes, e->d_name, n);
        bytes += n;
        count++;
    }
    closedir(d);
    char child[O2N_PATH_MAX];
    int rc = 0;
    for (size_t off = 0, k = 0; k < count && rc == 0; k++) {
        const char *name = names + off;
        off += strlen(name) + 1;
        int n = snprintf(child, sizeof(child), "%s/%s", path, name);
        if (n <= 0 || (size_t)n >= sizeof(child)) {
            errno = ENAMETOOLONG;
            rc = fail(r, path);
            break;
        }
        rc = remove_tree(r, child);
    }
    free(names);
    if (rc) {
        return rc;
    }
    if (rmdir(path) != 0 && errno != ENOENT) {
        return fail(r, path);
    }
    done(r);
    return 0;
}

/* Deletes an empty folder; one with something in it stays. */
static void remove_if_empty(Runner *r, const char *path)
{
    if (rmdir(path) == 0) {
        done(r);
    }
}

int o2n_remove_run(const char *root, const char *folder, const char *title,
                   const O2nRemovePlan *plan, O2nRemoveProgress progress, void *ctx, char *err,
                   size_t errsz)
{
    Runner r = {progress, ctx, 0, err, errsz};
    bool versions = false, dlc = false;
    char game[O2N_PATH_MAX], path[O2N_PATH_MAX + 16];
    snprintf(game, sizeof(game), "%s/games/%s", root, folder);
    err[0] = 0;
    for (uint32_t k = 0; k < plan->count; k++) {
        const O2nRemoveTarget *t = &plan->t[k];
        if (!o2n_remove_allowed(root, folder, title, t->path)) {
            snprintf(err, errsz, "%s: not a file of this game", t->path);
            return -1;
        }
        if (!real_parents(root, t->path)) {
            if (errno == ENOENT) {
                continue;
            }
            return fail(&r, t->path);
        }
        if (t->part == O2N_RM_SETTINGS && settings_pending(root, folder, err, errsz)) {
            return -1;
        }
        /* Gone from the folder's file list too, so a file check does not
           report it missing (before the empty folders go: a list left
           without lines is deleted). */
        if (remove_tree(&r, t->path) != 0 ||
            o2n_files_forget(game, t->path, t->dir, err, errsz) != 0) {
            return -1;
        }
        versions |=
            t->part == O2N_RM_ROMFS || t->part == O2N_RM_CODE || t->part == O2N_RM_OTHER;
        dlc |= t->part == O2N_RM_DLC;
    }
    if (dlc) {
        /* The last DLC chosen one by one. */
        snprintf(path, sizeof(path), "%s/dlc", game);
        remove_if_empty(&r, path);
    }
    if (versions) {
        static char dirs[VERSIONS_MAX][O2N_PATH_MAX];
        snprintf(game, sizeof(game), "%s/games/%s", root, folder);
        int nv = version_dirs(root, game, dirs, VERSIONS_MAX);
        for (int v = 0; v < nv; v++) {
            remove_if_empty(&r, dirs[v]);
        }
        snprintf(path, sizeof(path), "%s/updates", game);
        if (real_parents(root, path) && is_dir(path)) {
            remove_if_empty(&r, path);
        }
    }
    return 0;
}

int o2n_remove_path(const char *root, const char *folder, const char *path, char *err,
                    size_t errsz)
{
    Runner r = {NULL, NULL, 0, err, errsz};
    err[0] = 0;
    if (!o2n_remove_allowed(root, folder, NULL, path)) {
        snprintf(err, errsz, "%s: not a file of this game", path ? path : "");
        return -1;
    }
    bool dir = is_dir(path);
    char game[O2N_PATH_MAX];
    snprintf(game, sizeof(game), "%s/games/%s", root, folder);
    if (remove_tree(&r, path) != 0) {
        return -1;
    }
    return o2n_files_forget(game, path, dir, err, errsz);
}
