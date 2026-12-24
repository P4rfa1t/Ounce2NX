/* Version and DLC on the SD card: list, switch, turn on and off, repair
   (include/o2n/content.h). */
#include "o2n/content.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef _WIN32
/* UCRT has no lstat. Its rename refuses existing destinations, including
   a dangling link that stat cannot follow. */
#define lstat stat
#endif

#include "o2n/config.h"
#include "o2n/dlc.h"
#include "o2n/dump.h"
#include "o2n/packed.h"
#include "o2n/remove.h"

_Static_assert(O2N_CONTENT_DLC_MAX >= O2N_PACKED_DLC_MAX, "a row for each DLC packed.ini lists");
#include "o2n/util.h"

/* Parked names tried: .off, then .off-2 to .off-PARK_MAX. */
#define PARK_MAX 99u
#define DIR_MAX sizeof(((O2nContentVersion *)0)->dir)

static bool is_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool is_file(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

/* Something has this name, or it cannot be told: the name is not free. */
static bool taken(const char *p)
{
    struct stat st;
    return lstat(p, &st) == 0 || errno != ENOENT;
}

static bool join(char *out, size_t size, const char *a, const char *b)
{
    int n = snprintf(out, size, "%s/%s", a, b);
    return n > 0 && (size_t)n < size;
}

/* A rename that refuses a name in use, as FAT does (POSIX would replace a
   file or an empty folder). */
static int move(const char *from, const char *to)
{
    struct stat st;
    if (lstat(to, &st) == 0) {
        errno = EEXIST;
        return -1;
    }
    if (errno != ENOENT) {
        return -1;
    }
    return rename(from, to);
}

static bool game_dir(const char *root, const char *folder, char *out, size_t size, char *err,
                     size_t errsz)
{
    int n = snprintf(out, size, "%s/games/%s", root ? root : "", folder ? folder : "");
    if (!root || !root[0] || !o2n_remove_folder_ok(folder) || n <= 0 || (size_t)n >= size) {
        snprintf(err, errsz, "\"%s\" is not a game folder name", folder ? folder : "");
        return false;
    }
    return true;
}

/* A version folder's name from the game's folder: "base" or
   "updates/<digits>", then ".off" or ".off-<n>" when parked. Gives whether
   it is an update, its number, its park rank (0 unparked, 1 .off, n
   .off-n) and the length of its name without the park suffix. */
static bool parse_dir(const char *dir, bool *update, uint32_t *number, uint32_t *rank,
                      size_t *plain)
{
    const char *p = dir;
    *update = false;
    *number = 0;
    *rank = 0;
    if (strncmp(p, "base", 4) == 0) {
        p += 4;
    } else if (strncmp(p, "updates/", 8) == 0) {
        p += 8;
        const char *digits = p;
        uint64_t v = 0;
        for (; *p >= '0' && *p <= '9'; p++) {
            v = v * 10 + (uint64_t)(*p - '0');
            if (v > 0xFFFFFFFFu) {
                return false;
            }
        }
        if (p == digits) {
            return false;
        }
        *update = true;
        *number = (uint32_t)v;
    } else {
        return false;
    }
    *plain = (size_t)(p - dir);
    if (!*p) {
        return true;
    }
    if (strncmp(p, ".off", 4) != 0) {
        return false;
    }
    p += 4;
    *rank = 1;
    if (!*p) {
        return true;
    }
    if (*p++ != '-' || *p < '1' || *p > '9') {
        return false;
    }
    uint32_t n = 0;
    for (; *p >= '0' && *p <= '9'; p++) {
        n = n * 10 + (uint32_t)(*p - '0');
        if (n > PARK_MAX) {
            return false;
        }
    }
    if (*p || n < 2) {
        return false;
    }
    *rank = n;
    return true;
}

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) {
        s[--n] = 0;
    }
    return s;
}

typedef struct {
    uint64_t title_id;
    char name[O2N_GAME_VERSION_MAX];
} Ini;

/* title_id and game_version of a game.ini, read as the runtime reads it
   (o2n_game_info_load): the last good line of each counts. False when it
   cannot be opened. */
static bool read_ini(const char *path, Ini *ini)
{
    memset(ini, 0, sizeof(*ini));
    FILE *f = fopen(path, "r");
    if (!f) {
        return false;
    }
    char line[640];
    while (fgets(line, sizeof(line), f)) {
        char *s = trim(line);
        if (!*s || *s == '#' || *s == ';') {
            continue;
        }
        char *eq = strchr(s, '=');
        if (!eq) {
            continue;
        }
        *eq = 0;
        char *key = trim(s);
        char *val = trim(eq + 1);
        if (strcmp(key, "title_id") == 0 && *val && *val != '-') {
            char *end = NULL;
            unsigned long long x = strtoull(val, &end, 0);
            if (end && !*end) {
                ini->title_id = x;
            }
        } else if (strcmp(key, "game_version") == 0) {
            o2n_strlcpy(ini->name, val, sizeof(ini->name));
        }
    }
    fclose(f);
    return true;
}

/* 1 when both files hold the same bytes, 0 when not, -1 when one cannot be
   read. */
static int same_file(const char *a, const char *b)
{
    FILE *fa = fopen(a, "rb");
    FILE *fb = fa ? fopen(b, "rb") : NULL;
    int same = fa && fb ? 1 : -1;
    char ba[4096], bb[4096];
    while (same == 1) {
        size_t na = fread(ba, 1, sizeof(ba), fa);
        size_t nb = fread(bb, 1, sizeof(bb), fb);
        if (na != nb || memcmp(ba, bb, na) != 0) {
            same = 0;
        } else if (na == 0) {
            same = ferror(fa) || ferror(fb) ? -1 : 1;
            break;
        }
    }
    if (fa) {
        fclose(fa);
    }
    if (fb) {
        fclose(fb);
    }
    return same;
}

/* Copies a file; a part written is deleted when the copy fails. */
static int copy_file(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb");
    if (!in) {
        return -1;
    }
    FILE *out = fopen(to, "wb");
    if (!out) {
        int e = errno;
        fclose(in);
        errno = e;
        return -1;
    }
    char buf[8192];
    size_t n;
    int rc = 0, e = 0;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            rc = -1;
            e = errno;
            break;
        }
    }
    if (ferror(in)) {
        rc = -1;
        e = errno;
    }
    fclose(in);
    if (fclose(out) != 0 && rc == 0) {
        rc = -1;
        e = errno;
    }
    if (rc) {
        unlink(to);
        errno = e ? e : EIO;
    }
    return rc;
}

/* The version folder the runtime boots ("base", "updates/131072"); false
   when none. */
static bool active_dir(const char *game, char *out, size_t size)
{
    O2nDump d;
    char err[256], main_path[O2N_PATH_MAX + 8];
    /* The folder may be refused after its version was picked (no main.npdm,
       no rtld): the runtime picks that version all the same, then stops. */
    o2n_dump_discover(game, &d, err, sizeof(err));
    size_t g = strlen(game);
    if (!d.exefs[0] || strncmp(d.exefs, game, g) != 0 || d.exefs[g] != '/' ||
        !join(main_path, sizeof(main_path), d.exefs, "main") || !is_file(main_path)) {
        return false;
    }
    const char *rel = d.exefs + g + 1;
    size_t n = strlen(rel);
    /* A bare dump (game/exefs) has no version folder. */
    if (n <= 6 || strcmp(rel + n - 6, "/exefs") != 0 || n - 6 >= size) {
        return false;
    }
    memcpy(out, rel, n - 6);
    out[n - 6] = 0;
    return true;
}

static void add_version(O2nContent *c, const char *dir, bool *full)
{
    bool update;
    uint32_t number, rank;
    size_t plain;
    if (!parse_dir(dir, &update, &number, &rank, &plain) || strlen(dir) >= DIR_MAX) {
        return;
    }
    if (c->count >= O2N_CONTENT_VERSION_MAX) {
        *full = true;
        return;
    }
    O2nContentVersion *v = &c->v[c->count++];
    memset(v, 0, sizeof(*v));
    o2n_strlcpy(v->dir, dir, sizeof(v->dir));
    v->update = update;
    v->number = number;
    v->parked = rank != 0;
}

static int cmp_versions(const void *a, const void *b)
{
    const O2nContentVersion *x = a, *y = b;
    bool ux, uy;
    uint32_t nx, ny, rx, ry;
    size_t px, py;
    parse_dir(x->dir, &ux, &nx, &rx, &px);
    parse_dir(y->dir, &uy, &ny, &ry, &py);
    if (ux != uy) {
        return ux ? 1 : -1;
    }
    if (nx != ny) {
        return nx < ny ? -1 : 1;
    }
    if (rx != ry) {
        return rx < ry ? -1 : 1;
    }
    return strcmp(x->dir, y->dir);
}

/* The version folders in the game's folder, sorted. False when there were
   more than fit. */
static bool list_versions(const char *game, O2nContent *c)
{
    char path[O2N_PATH_MAX + 64], rel[64];
    bool full = false;
    c->count = 0;
    DIR *d = opendir(game);
    struct dirent *e;
    while (d && (e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "base", 4) == 0 && join(path, sizeof(path), game, e->d_name) &&
            is_dir(path)) {
            add_version(c, e->d_name, &full);
        }
    }
    if (d) {
        closedir(d);
    }
    if (!join(path, sizeof(path), game, "updates")) {
        return !full;
    }
    d = opendir(path);
    while (d && (e = readdir(d)) != NULL) {
        int n = snprintf(rel, sizeof(rel), "updates/%s", e->d_name);
        if (n > 0 && (size_t)n < sizeof(rel) && join(path, sizeof(path), game, rel) &&
            is_dir(path)) {
            add_version(c, rel, &full);
        }
    }
    if (d) {
        closedir(d);
    }
    qsort(c->v, c->count, sizeof(c->v[0]), cmp_versions);
    return !full;
}

static void list_dlc(const char *game, O2nContent *c)
{
    char dir[O2N_PATH_MAX], path[O2N_PATH_MAX + 32];
    c->dlc_count = 0;
    if (!join(dir, sizeof(dir), game, O2N_DLC_DIR)) {
        return;
    }
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d)) != NULL) {
        size_t n = strlen(e->d_name);
        bool off = n == 20 && strcmp(e->d_name + 16, ".off") == 0;
        char name[17];
        uint64_t id;
        if (n != 16 && !off) {
            continue;
        }
        memcpy(name, e->d_name, 16);
        name[16] = 0;
        if (!o2n_dlc_parse_name(name, &id) || !join(path, sizeof(path), dir, e->d_name) ||
            !is_dir(path)) {
            continue;
        }
        uint32_t k = 0;
        while (k < c->dlc_count && c->dlc[k].id != id) {
            k++;
        }
        if (k == c->dlc_count) {
            if (c->dlc_count >= O2N_CONTENT_DLC_MAX) {
                /* Full: the lowest IDs stay, as the runtime serves the
                   lowest first. */
                uint32_t top = 0;
                for (uint32_t j = 1; j < c->dlc_count; j++) {
                    if (c->dlc[j].id > c->dlc[top].id) {
                        top = j;
                    }
                }
                if (id > c->dlc[top].id) {
                    continue;
                }
                k = top;
            } else {
                c->dlc_count++;
            }
            c->dlc[k].id = id;
            c->dlc[k].index = o2n_dlc_index(id);
            c->dlc[k].on = false;
        }
        c->dlc[k].on |= !off;
    }
    if (d) {
        closedir(d);
    }
    for (uint32_t i = 1; i < c->dlc_count; i++) {
        O2nContentDlc v = c->dlc[i];
        uint32_t j = i;
        for (; j > 0 && c->dlc[j - 1].id > v.id; j--) {
            c->dlc[j] = c->dlc[j - 1];
        }
        c->dlc[j] = v;
    }
}

int o2n_content_read(const char *root, const char *folder, O2nContent *c, char *err,
                     size_t errsz)
{
    char game[O2N_PATH_MAX], path[O2N_PATH_MAX + 64], act[DIR_MAX];
    memset(c, 0, sizeof(*c));
    c->active = -1;
    err[0] = 0;
    if (!game_dir(root, folder, game, sizeof(game), err, errsz)) {
        return -1;
    }
    Ini top, own;
    if (join(path, sizeof(path), game, O2N_GAME_INFO_NAME) && read_ini(path, &top)) {
        c->title_id = top.title_id;
    }
    list_versions(game, c);
    bool have_active = active_dir(game, act, sizeof(act));
    for (uint32_t k = 0; k < c->count; k++) {
        O2nContentVersion *v = &c->v[k];
        char vdir[O2N_PATH_MAX + 48];
        bool sw = false;
        join(vdir, sizeof(vdir), game, v->dir);
        if (have_active && strcmp(v->dir, act) == 0) {
            v->active = true;
            c->active = (int)k;
        }
        if (join(path, sizeof(path), vdir, O2N_GAME_INFO_NAME) && read_ini(path, &own)) {
            o2n_strlcpy(v->name, own.name, sizeof(v->name));
            sw = c->title_id && own.title_id == c->title_id &&
                 join(path, sizeof(path), vdir, "exefs/main") && is_file(path);
        }
        if (sw && v->parked) {
            /* Its name without .off must be free to switch to it. */
            char plain[DIR_MAX];
            o2n_strlcpy(plain, v->dir, sizeof(plain));
            *strstr(plain + 4, ".off") = 0;
            sw = join(path, sizeof(path), game, plain) && !taken(path);
        }
        for (uint32_t j = 0; j < k && sw; j++) {
            sw = !(c->v[j].switchable && c->v[j].update == v->update &&
                   c->v[j].number == v->number);
        }
        v->switchable = sw;
        c->switchable += sw;
    }
    list_dlc(game, c);
    return 0;
}

void o2n_content_label(const O2nContentVersion *v, char *out, size_t size)
{
    char num[32];
    if (v->update) {
        snprintf(num, sizeof(num), "update %u", (unsigned)v->number);
    } else {
        snprintf(num, sizeof(num), "base game");
    }
    if (v->name[0]) {
        snprintf(out, size, "Version %s (%s)", v->name, num);
    } else if (v->update) {
        snprintf(out, size, "Update %u", (unsigned)v->number);
    } else {
        snprintf(out, size, "Base game");
    }
}

void o2n_content_short_label(const O2nContentVersion *v, char *out, size_t size)
{
    if (v->name[0]) {
        snprintf(out, size, "Version %s", v->name);
    } else if (v->update) {
        snprintf(out, size, "Update %u", (unsigned)v->number);
    } else {
        snprintf(out, size, "Base game");
    }
}

/* Puts game.ini.new in place of the top game.ini: delete, then rename (FAT
   renames over no file). */
static int replace_top(const char *top, const char *next, char *err, size_t errsz)
{
    if (unlink(top) != 0 && errno != ENOENT) {
        snprintf(err, errsz, "cannot delete " O2N_GAME_INFO_NAME " (%s)", strerror(errno));
        return -1;
    }
    if (move(next, top) != 0) {
        snprintf(err, errsz, "cannot rename " O2N_GAME_INFO_NEXT " to " O2N_GAME_INFO_NAME " (%s)",
                 strerror(errno));
        return -1;
    }
    return 0;
}

int o2n_content_repair(const char *root, const char *folder, bool *changed, char *err,
                       size_t errsz)
{
    char game[O2N_PATH_MAX], top[O2N_PATH_MAX + 16], next[O2N_PATH_MAX + 16];
    char own[O2N_PATH_MAX + 64], act[DIR_MAX];
    Ini t, o;
    *changed = false;
    err[0] = 0;
    if (!game_dir(root, folder, game, sizeof(game), err, errsz) ||
        !join(top, sizeof(top), game, O2N_GAME_INFO_NAME) ||
        !join(next, sizeof(next), game, O2N_GAME_INFO_NEXT)) {
        return err[0] ? -1 : 0;
    }
    /* A switch stopped between deleting the top game.ini and renaming
       game.ini.new: finish it. */
    if (!taken(top) && is_file(next) && read_ini(next, &t) && t.title_id) {
        if (move(next, top) != 0) {
            snprintf(err, errsz, "cannot rename " O2N_GAME_INFO_NEXT " to " O2N_GAME_INFO_NAME
                                 " (%s)",
                     strerror(errno));
            return -1;
        }
        *changed = true;
    }
    if (!read_ini(top, &t) || !t.title_id) {
        return 0;
    }
    if (active_dir(game, act, sizeof(act))) {
        int n = snprintf(own, sizeof(own), "%s/%s/" O2N_GAME_INFO_NAME, game, act);
        if (n > 0 && (size_t)n < sizeof(own) && read_ini(own, &o) && o.title_id == t.title_id &&
            same_file(own, top) == 0) {
            if (copy_file(own, next) != 0) {
                snprintf(err, errsz, "cannot write " O2N_GAME_INFO_NEXT " (%s)", strerror(errno));
                return -1;
            }
            if (replace_top(top, next, err, errsz) != 0) {
                return -1;
            }
            *changed = true;
        }
    }
    if (unlink(next) != 0 && errno != ENOENT) {
        snprintf(err, errsz, "cannot delete " O2N_GAME_INFO_NEXT " (%s)", strerror(errno));
        return -1;
    }
    return 0;
}

typedef struct {
    O2nContentStep step;
    void *ctx;
    uint32_t change;
} Steps;

/* Before each change: 0 go on, 1 stop there, -1 the change fails. */
static int next_change(Steps *s)
{
    int what = s->step ? s->step(s->ctx, s->change) : O2N_CONTENT_GO;
    s->change++;
    if (what == O2N_CONTENT_STOP) {
        return 1;
    }
    if (what == O2N_CONTENT_FAIL) {
        errno = EIO;
        return -1;
    }
    return 0;
}

typedef struct {
    char from[DIR_MAX], to[DIR_MAX];
} Rename;

int o2n_content_switch_steps(const char *root, const char *folder, const char *dir,
                             O2nContentStep step, void *ctx, char *err, size_t errsz)
{
    char game[O2N_PATH_MAX], top[O2N_PATH_MAX + 16], next[O2N_PATH_MAX + 16];
    char vdir[O2N_PATH_MAX + 48], path[O2N_PATH_MAX + 64], to[O2N_PATH_MAX + 64];
    char plain[DIR_MAX];
    bool update, changed;
    uint32_t number, rank;
    size_t plain_len;
    err[0] = 0;
    if (!game_dir(root, folder, game, sizeof(game), err, errsz)) {
        return -1;
    }
    if (!dir || strlen(dir) >= DIR_MAX || !parse_dir(dir, &update, &number, &rank, &plain_len)) {
        snprintf(err, errsz, "\"%s\" is not a version folder", dir ? dir : "");
        return -1;
    }
    if (o2n_content_repair(root, folder, &changed, err, errsz) != 0) {
        return -1;
    }
    Ini t, v;
    join(top, sizeof(top), game, O2N_GAME_INFO_NAME);
    join(next, sizeof(next), game, O2N_GAME_INFO_NEXT);
    if (!read_ini(top, &t) || !t.title_id) {
        snprintf(err, errsz, O2N_GAME_INFO_NAME " has no title ID");
        return -1;
    }
    if (!join(vdir, sizeof(vdir), game, dir) || !is_dir(vdir)) {
        snprintf(err, errsz, "%s is not on the SD card", dir);
        return -1;
    }
    if (!join(path, sizeof(path), vdir, "exefs/main") || !is_file(path)) {
        snprintf(err, errsz, "%s has no exefs/main", dir);
        return -1;
    }
    char own[O2N_PATH_MAX + 64];
    if (!join(own, sizeof(own), vdir, O2N_GAME_INFO_NAME) || !read_ini(own, &v)) {
        snprintf(err, errsz, "%s has no " O2N_GAME_INFO_NAME, dir);
        return -1;
    }
    if (v.title_id != t.title_id) {
        snprintf(err, errsz, "%s/" O2N_GAME_INFO_NAME " is for another game", dir);
        return -1;
    }
    memcpy(plain, dir, plain_len);
    plain[plain_len] = 0;
    if (rank && (!join(path, sizeof(path), game, plain) || taken(path))) {
        snprintf(err, errsz, "%s is on the SD card already", plain);
        return -1;
    }
    /* Every other unparked version folder gets parked, as the desktop's
       copy does: a lower update left unparked would still lend its RomFS
       to a higher one, and base its RomFS to every update without one. */
    static O2nContent list;
    if (!list_versions(game, &list)) {
        snprintf(err, errsz, "more than %u versions on the SD card", O2N_CONTENT_VERSION_MAX);
        return -1;
    }
    /* The version that boots now keeps its game.ini: without one of its
       own (copied before each version had one), the top one is its, and
       the switch replaces that. It can then be switched back to. */
    char act[DIR_MAX], act_own[O2N_PATH_MAX + 64];
    int an = active_dir(game, act, sizeof(act)) && strcmp(act, plain) != 0
                 ? snprintf(act_own, sizeof(act_own), "%s/%s/" O2N_GAME_INFO_NAME, game, act)
                 : 0;
    bool keep_act = an > 0 && (size_t)an < sizeof(act_own) && !taken(act_own);
    Rename done[O2N_CONTENT_VERSION_MAX + 1];
    uint32_t ndone = 0;
    Steps s = {step, ctx, 0};
    int k = next_change(&s);
    if (k > 0) {
        snprintf(err, errsz, "stopped");
        return -1;
    }
    if (k < 0 || copy_file(own, next) != 0) {
        snprintf(err, errsz, "cannot write " O2N_GAME_INFO_NEXT " (%s)", strerror(errno));
        return -1;
    }
    if (keep_act && copy_file(top, act_own) != 0) {
        snprintf(err, errsz, "cannot write %s/" O2N_GAME_INFO_NAME " (%s)", act, strerror(errno));
        unlink(next);
        return -1;
    }
    for (uint32_t i = 0; i <= list.count; i++) {
        Rename r;
        if (i < list.count) {
            /* Park one. */
            const O2nContentVersion *o = &list.v[i];
            if (o->parked || strcmp(o->dir, plain) == 0) {
                continue;
            }
            o2n_strlcpy(r.from, o->dir, sizeof(r.from));
            uint32_t n = 1;
            for (; n <= PARK_MAX; n++) {
                int m = n == 1 ? snprintf(r.to, sizeof(r.to), "%s.off", o->dir)
                               : snprintf(r.to, sizeof(r.to), "%s.off-%u", o->dir, (unsigned)n);
                if (m > 0 && (size_t)m < sizeof(r.to) && join(to, sizeof(to), game, r.to) &&
                    !taken(to)) {
                    break;
                }
            }
            if (n > PARK_MAX) {
                snprintf(err, errsz, "no free name to park %s", o->dir);
                goto undo;
            }
        } else if (rank) {
            /* Then the chosen one back to its name. */
            o2n_strlcpy(r.from, dir, sizeof(r.from));
            o2n_strlcpy(r.to, plain, sizeof(r.to));
        } else {
            break;
        }
        k = next_change(&s);
        if (k > 0) {
            snprintf(err, errsz, "stopped");
            return -1;
        }
        join(path, sizeof(path), game, r.from);
        join(to, sizeof(to), game, r.to);
        if (k < 0 || move(path, to) != 0) {
            snprintf(err, errsz, "cannot rename %s to %s (%s)", r.from, r.to, strerror(errno));
            goto undo;
        }
        done[ndone++] = r;
    }
    k = next_change(&s);
    if (k > 0) {
        snprintf(err, errsz, "stopped");
        return -1;
    }
    if (k < 0 || (unlink(top) != 0 && errno != ENOENT)) {
        snprintf(err, errsz, "cannot delete " O2N_GAME_INFO_NAME " (%s)", strerror(errno));
        return -1;
    }
    k = next_change(&s);
    if (k > 0) {
        snprintf(err, errsz, "stopped");
        return -1;
    }
    if (k < 0 || move(next, top) != 0) {
        snprintf(err, errsz, "cannot rename " O2N_GAME_INFO_NEXT " to " O2N_GAME_INFO_NAME " (%s)",
                 strerror(errno));
        return -1;
    }
    return 0;

undo:
    /* Back as it was, newest rename first. One that fails is left for the
       next switch or repair. */
    while (ndone--) {
        join(path, sizeof(path), game, done[ndone].to);
        join(to, sizeof(to), game, done[ndone].from);
        move(path, to);
    }
    unlink(next);
    return -1;
}

int o2n_content_switch(const char *root, const char *folder, const char *dir, char *err,
                       size_t errsz)
{
    return o2n_content_switch_steps(root, folder, dir, NULL, NULL, err, errsz);
}

int o2n_content_dlc_set(const char *root, const char *folder, uint64_t id, bool on, char *err,
                        size_t errsz)
{
    char game[O2N_PATH_MAX], dir[O2N_PATH_MAX + 8], from[O2N_PATH_MAX + 32];
    char to[O2N_PATH_MAX + 32], probe[O2N_PATH_MAX + 32];
    /* <id> and <id>.off as found on the card. */
    char on_name[17] = "", off_name[21] = "";
    err[0] = 0;
    if (!game_dir(root, folder, game, sizeof(game), err, errsz) ||
        !join(dir, sizeof(dir), game, O2N_DLC_DIR)) {
        return -1;
    }
    /* The names as they are on the card: the ID in either case. */
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d)) != NULL) {
        size_t n = strlen(e->d_name);
        bool off = n == 20 && strcmp(e->d_name + 16, ".off") == 0;
        char name[17];
        uint64_t got;
        if (n != 16 && !off) {
            continue;
        }
        memcpy(name, e->d_name, 16);
        name[16] = 0;
        if (o2n_dlc_parse_name(name, &got) && got == id) {
            if (off) {
                o2n_strlcpy(off_name, e->d_name, sizeof(off_name));
            } else if (join(probe, sizeof(probe), dir, e->d_name) && is_dir(probe)) {
                /* A file of that name is no DLC (list_dlc): it is not on. */
                o2n_strlcpy(on_name, e->d_name, sizeof(on_name));
            }
        }
    }
    if (d) {
        closedir(d);
    }
    if (on) {
        if (on_name[0]) {
            return 0;
        }
        if (!off_name[0]) {
            snprintf(err, errsz, "DLC %016llX is not on the SD card", (unsigned long long)id);
            return -1;
        }
        char plain[17];
        o2n_strlcpy(plain, off_name, sizeof(plain));
        join(from, sizeof(from), dir, off_name);
        join(to, sizeof(to), dir, plain);
        if (move(from, to) != 0) {
            snprintf(err, errsz, "cannot rename " O2N_DLC_DIR "/%s to %s (%s)", off_name, plain,
                     strerror(errno));
            return -1;
        }
        return 0;
    }
    if (!on_name[0]) {
        return 0;
    }
    /* An older copy turned off before goes first, as the desktop's copy
       does. */
    if (off_name[0]) {
        join(from, sizeof(from), dir, off_name);
        if (o2n_remove_path(root, folder, from, err, errsz) != 0) {
            return -1;
        }
    }
    char parked[sizeof(on_name) + 4];
    snprintf(parked, sizeof(parked), "%s.off", on_name);
    join(from, sizeof(from), dir, on_name);
    join(to, sizeof(to), dir, parked);
    if (move(from, to) != 0) {
        snprintf(err, errsz, "cannot rename " O2N_DLC_DIR "/%s to %s (%s)", on_name, parked,
                 strerror(errno));
        return -1;
    }
    return 0;
}

int o2n_content_read_packed(const char *root, const char *folder, O2nContent *c, char *err,
                            size_t errsz)
{
    char game[O2N_PATH_MAX], path[O2N_PATH_MAX + 64];
    memset(c, 0, sizeof(*c));
    c->active = -1;
    err[0] = 0;
    if (!game_dir(root, folder, game, sizeof(game), err, errsz)) {
        return -1;
    }
    Ini top;
    if (join(path, sizeof(path), game, O2N_GAME_INFO_NAME) && read_ini(path, &top)) {
        c->title_id = top.title_id;
    }
    O2nPacked pk;
    if (!join(path, sizeof(path), game, O2N_PACKED_NAME) || !o2n_packed_read(path, &pk)) {
        snprintf(err, errsz, "%s is missing or broken. Start the game to put it back",
                 O2N_PACKED_NAME);
        return -1;
    }
    uint64_t off[O2N_PACKED_DLC_MAX];
    uint32_t noff = join(path, sizeof(path), game, O2N_PACKED_DLC_OFF_NAME)
                        ? o2n_packed_dlc_off_read(path, off, O2N_PACKED_DLC_MAX)
                        : 0;
    for (uint32_t k = 0; k < pk.dlc_count; k++) {
        O2nContentDlc *d = &c->dlc[c->dlc_count++];
        d->id = pk.dlc[k];
        d->index = o2n_dlc_index(pk.dlc[k]);
        d->on = true;
        for (uint32_t j = 0; j < noff; j++) {
            d->on &= off[j] != pk.dlc[k];
        }
    }
    /* By ID, as for a game on the card. */
    for (uint32_t i = 1; i < c->dlc_count; i++) {
        O2nContentDlc v = c->dlc[i];
        uint32_t j = i;
        for (; j > 0 && c->dlc[j - 1].id > v.id; j--) {
            c->dlc[j] = c->dlc[j - 1];
        }
        c->dlc[j] = v;
    }
    return 0;
}

int o2n_content_packed_dlc_set(const char *root, const char *folder, uint64_t id, bool on,
                               char *err, size_t errsz)
{
    char game[O2N_PATH_MAX], path[O2N_PATH_MAX + 64];
    err[0] = 0;
    if (!game_dir(root, folder, game, sizeof(game), err, errsz)) {
        return -1;
    }
    if (!join(path, sizeof(path), game, O2N_PACKED_DLC_OFF_NAME)) {
        snprintf(err, errsz, "the game's folder name is too long");
        return -1;
    }
    return o2n_packed_dlc_off_set(path, id, on, err, errsz);
}
