/* A packed title's card files (o2n/packed.h). The launcher's main thread,
   the settings app and the runtime's boot thread: uses stdio. */

#include "o2n/packed.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#include <direct.h>
#define fsync _commit
#endif

#include "o2n/dlc.h"
#include "o2n/hbnro.h"
#include "o2n/one_nro.h"
#include "o2n/log.h"
#include "o2n/util.h"

#define COPY_CHUNK (64u << 10)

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

/* A folder name that is one plain path part: it also goes into the
   settings app's argv in quotes (src/game/hbnro_launch.c). */
static bool plain_name(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n >= O2N_NAME_MAX || strcmp(s, ".") == 0 || strcmp(s, "..") == 0) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 0x20 || *p == 0x7f || strchr("/\\:\"*?<>|", *p)) {
            return false;
        }
    }
    return true;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* 1 to 16 hex digits, with or without 0x. */
static bool parse_hex64(const char *v, uint64_t *out)
{
    if (v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) {
        v += 2;
    }
    uint64_t x = 0;
    size_t n = 0;
    for (; v[n]; n++) {
        int d = hex_digit(v[n]);
        if (d < 0 || n >= 16) {
            return false;
        }
        x = x << 4 | (uint64_t)d;
    }
    *out = x;
    return n > 0;
}

bool o2n_packed_read(const char *path, O2nPacked *out)
{
    memset(out, 0, sizeof(*out));
    FILE *f = fopen(path, "r");
    if (!f) {
        return false;
    }
    bool folder = false, tid = false, stamp = false, bad = false;
    char line[256];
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
        char *key = trim(s), *val = trim(eq + 1);
        if (strcmp(key, "folder") == 0) {
            folder = plain_name(val);
            bad |= !folder;
            if (folder) {
                o2n_strlcpy(out->folder, val, sizeof(out->folder));
            }
        } else if (strcmp(key, "title_id") == 0) {
            tid = parse_hex64(val, &out->title_id) && out->title_id != 0;
            bad |= !tid;
        } else if (strcmp(key, "stamp") == 0) {
            stamp = strlen(val) == O2N_PACKED_STAMP_LEN;
            for (size_t i = 0; stamp && i < O2N_PACKED_STAMP_LEN; i++) {
                int d = hex_digit(val[i]);
                stamp = d >= 0;
                out->stamp[i] = "0123456789abcdef"[d < 0 ? 0 : d];
            }
            bad |= !stamp;
        } else if (strcmp(key, "runtime") == 0) {
            o2n_strlcpy(out->runtime, val, sizeof(out->runtime));
        } else if (strcmp(key, "update") == 0) {
            o2n_strlcpy(out->update, val, sizeof(out->update));
        } else if (strcmp(key, "network") == 0) {
            out->network = strcmp(val, "on") == 0;
        } else if (strcmp(key, "dlc") == 0) {
            uint64_t id;
            bool seen = false;
            if (!o2n_dlc_parse_name(val, &id)) {
                bad = true;
                continue;
            }
            for (uint32_t k = 0; k < out->dlc_count; k++) {
                seen |= out->dlc[k] == id;
            }
            if (!seen && out->dlc_count < O2N_PACKED_DLC_MAX) {
                out->dlc[out->dlc_count++] = id;
            }
        }
    }
    fclose(f);
    if (bad || !folder || !tid || !stamp) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    return true;
}

static int fail(char *err, size_t errsz, const char *fmt, const char *a, const char *b)
{
    snprintf(err, errsz, fmt, a, b);
    return -1;
}

static bool is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

/* Copies from to `to`: written to <to>.tmp, synced, then put in place.
   The old file is removed first (a FAT rename does not replace). */
static int copy_file(const char *from, const char *to, char *err, size_t errsz)
{
    char tmp[O2N_PATH_MAX + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", to);
    FILE *in = fopen(from, "rb");
    if (!in) {
        return fail(err, errsz, "cannot read %s%s", from, "");
    }
    setvbuf(in, NULL, _IONBF, 0); /* else newlib reads it 1 KiB at a time */
    FILE *out = fopen(tmp, "wb");
    if (!out) {
        int e = errno;
        fclose(in);
        return fail(err, errsz, "cannot write %s: %s", tmp, strerror(e));
    }
    char *buf = malloc(COPY_CHUNK);
    int rc = buf ? 0 : fail(err, errsz, "no memory to copy %s%s", from, "");
    size_t n;
    while (rc == 0 && (n = fread(buf, 1, COPY_CHUNK, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            rc = fail(err, errsz, "cannot write %s: %s", tmp, strerror(errno));
        }
    }
    if (rc == 0 && ferror(in)) {
        rc = fail(err, errsz, "cannot read %s%s", from, "");
    }
    if (rc == 0 && (fflush(out) != 0 || fsync(fileno(out)) != 0)) {
        rc = fail(err, errsz, "cannot write %s: %s", tmp, strerror(errno));
    }
    free(buf);
    fclose(in);
    if (fclose(out) != 0 && rc == 0) {
        rc = fail(err, errsz, "cannot write %s: %s", tmp, strerror(errno));
    }
    if (rc == 0) {
        remove(to);
        if (rename(tmp, to) != 0) {
            rc = fail(err, errsz, "cannot rename %s: %s", tmp, strerror(errno));
        }
    }
    if (rc != 0) {
        remove(tmp);
    }
    return rc;
}

/* Whether an NRO file holds its whole asset section (icon, NACP and RomFS,
   as its header names them): a copy cut short at its end still shows its
   version. */
static bool asset_whole(const char *path, const O2nHbNro *nro, uint64_t file_size)
{
    uint8_t a[0x38];
    FILE *f = fopen(path, "rb");
    bool ok = f && fseek(f, (long)nro->size, SEEK_SET) == 0 &&
              fread(a, 1, sizeof(a), f) == sizeof(a) && memcmp(a, "ASET", 4) == 0;
    if (f) {
        fclose(f);
    }
    for (int k = 0; ok && k < 3; k++) {
        uint64_t off = o2n_rd64(a + 0x08 + 16 * k), size = o2n_rd64(a + 0x10 + 16 * k);
        ok = off <= file_size && size <= file_size && (uint64_t)nro->size + off + size <= file_size;
    }
    return ok;
}

/* The card's settings app: replaced by the title's when the card has none,
   an unreadable or cut short one, or an older one: by version, then by build
   date, so two titles never swap it at each start. Failures are logged only:
   the game still starts without it. */
static void install_nro(const char *from, const char *to)
{
    O2nHbNro a, b;
    char va[O2N_HBNRO_VERSION_MAX], vb[O2N_HBNRO_VERSION_MAX], e[O2N_PATH_MAX + 64];
    uint64_t sa, sb;
    if (o2n_hbnro_read(from, &a, va, &sa, e, sizeof(e)) != 0) {
        O2N_ERR("packed: the title's %s: %s; the card's is left as it is", O2N_PACKED_NRO, e);
        return;
    }
    const char *why;
    if (!exists(to)) {
        why = "the card has none";
    } else if (o2n_hbnro_read(to, &b, vb, &sb, e, sizeof(e)) != 0) {
        O2N_INFO("packed: the card's %s: %s", O2N_PACKED_NRO, e);
        why = "the card's cannot be read";
    } else {
        int c = o2n_hbnro_cmp(&a, va, &b, vb);
        if (c < 0) {
            O2N_INFO("packed: %s: the card's (version %s) is newer than the title's (%s); kept",
                     O2N_PACKED_NRO, vb[0] ? vb : "(none)", va[0] ? va : "(none)");
            return;
        }
        if (c == 0 && asset_whole(to, &b, sb)) {
            O2N_INFO("packed: %s: the card has version %s, as the title; kept", O2N_PACKED_NRO,
                     vb[0] ? vb : "(none)");
            return;
        }
        why = c > 0 ? "the card's is older" : "the card's is cut short";
    }
    if (copy_file(from, to, e, sizeof(e)) != 0) {
        O2N_ERR("packed: %s not installed (%s): %s", O2N_PACKED_NRO, why, e);
        return;
    }
    O2N_INFO("packed: %s version %s installed (%s)", O2N_PACKED_NRO, va[0] ? va : "(none)", why);
}

bool o2n_packed_fits(const char *nsp_root, O2nPacked *out)
{
    char path[O2N_PATH_MAX], build[O2N_PACKED_STAMP_LEN + 1] = "";
    snprintf(path, sizeof(path), "%s/%s", nsp_root, O2N_PACKED_NAME);
    if (!o2n_packed_read(path, out) || !out->update[0]) {
        return true;
    }
    snprintf(path, sizeof(path), "%s/%s", nsp_root, O2N_PACKED_BUILD);
    FILE *f = fopen(path, "r");
    if (f) {
        /* On another build the console finds a wrong checksum: no bytes. */
        build[fread(build, 1, O2N_PACKED_STAMP_LEN, f)] = 0;
        fclose(f);
    }
    O2N_INFO("packed: an update of build %s, on build %s", out->update,
             build[0] ? build : "(unreadable)");
    return strcmp(build, out->update) == 0;
}

bool o2n_packed_version(const char *entry, char *out, size_t outsz)
{
    char path[O2N_PATH_MAX], line[32] = "";
    snprintf(path, sizeof(path), "%s/%s", entry, O2N_BUILT_NAME);
    FILE *f = fopen(path, "r");
    if (f) {
        if (!fgets(line, sizeof(line), f)) {
            line[0] = 0;
        }
        fclose(f);
    }
    O2nPacked p;
    snprintf(path, sizeof(path), "%s/%s", entry, O2N_PACKED_NAME);
    const char *built = trim(line);
    if (!*built && o2n_packed_read(path, &p)) {
        built = p.runtime;
    }
    bool known = *built >= '0' && *built <= '9';
    o2n_strlcpy(out, known ? built : O2N_BUILT_LAST_WITHOUT, outsz);
    return known;
}

bool o2n_packed_built(const char *entry, const char *version, char *out, size_t outsz)
{
    char built[32];
    bool known = o2n_packed_version(entry, built, sizeof(built));
    snprintf(out, outsz, "Ounce2NX %s%s", built, known ? "" : " or older");
    return o2n_version_cmp(built, version) < 0;
}

int o2n_packed_enter(const char *nsp_root, const char *card_root, O2nPacked *out, char *err,
                     size_t errsz)
{
    /* The game's card folder, with room for a file name after it. */
    char dir[O2N_PATH_MAX - 32];
    char nsp_ini[O2N_PATH_MAX], card_ini[O2N_PATH_MAX], from[O2N_PATH_MAX], to[O2N_PATH_MAX];
    err[0] = 0;
    snprintf(nsp_ini, sizeof(nsp_ini), "%s/%s", nsp_root, O2N_PACKED_NAME);
    if (!o2n_packed_read(nsp_ini, out)) {
        return fail(err, errsz, "the title's %s is missing or broken%s", O2N_PACKED_NAME, "");
    }
    O2N_INFO("packed: folder %s, title %016llx, stamp %s, packed by runtime %s", out->folder,
             (unsigned long long)out->title_id, out->stamp, out->runtime[0] ? out->runtime : "?");

    const char *parts[3] = {card_root, "games", out->folder};
    dir[0] = 0;
    for (int k = 0; k < 3; k++) {
        size_t n = strlen(dir);
        int w = snprintf(dir + n, sizeof(dir) - n, "%s%s", k ? "/" : "", parts[k]);
        if (w < 0 || (size_t)w >= sizeof(dir) - n) {
            return fail(err, errsz, "the card folder's path is too long (%s)%s", card_root, "");
        }
#ifdef _WIN32
        _mkdir(dir);
#else
        mkdir(dir, 0777);
#endif
        if (!is_dir(dir)) {
            return fail(err, errsz, "cannot make the folder %s: %s", dir, strerror(errno));
        }
    }

    snprintf(card_ini, sizeof(card_ini), "%s/%s", dir, O2N_PACKED_NAME);
    snprintf(to, sizeof(to), "%s/%s", dir, O2N_GAME_INFO_NAME);
    O2nPacked card;
    bool have = o2n_packed_read(card_ini, &card);
    if (have && strcmp(card.stamp, out->stamp) == 0 && exists(to)) {
        O2N_INFO("packed: %s on the card is this pack's (stamp %s); kept", O2N_GAME_INFO_NAME,
                 out->stamp);
        /* The same game.ini, other DLC or frame generation's network came or
           went: only packed.ini, so a game.ini pushed to the card stays. */
        if (card.network != out->network || card.dlc_count != out->dlc_count ||
            memcmp(card.dlc, out->dlc, sizeof(out->dlc[0]) * out->dlc_count) != 0) {
            if (copy_file(nsp_ini, card_ini, err, errsz) != 0) {
                return -1;
            }
            O2N_INFO("packed: %s installed (the title holds other DLC or files)", O2N_PACKED_NAME);
        }
    } else {
        snprintf(from, sizeof(from), "%s/game/%s", nsp_root, O2N_GAME_INFO_NAME);
        if (copy_file(from, to, err, errsz) != 0 || copy_file(nsp_ini, card_ini, err, errsz) != 0) {
            return -1;
        }
        O2N_INFO("packed: %s installed (%s)", O2N_GAME_INFO_NAME,
                 !have ? "the card had no packed.ini" :
                 strcmp(card.stamp, out->stamp) ? "another pack's was there" :
                                                  "the card had none");
    }
    return 0;
}

int o2n_packed_install(const char *nsp_root, const char *card_root, O2nPacked *out, char *err,
                       size_t errsz)
{
    char from[O2N_PATH_MAX], to[O2N_PATH_MAX];
    if (o2n_packed_enter(nsp_root, card_root, out, err, errsz) != 0) {
        return -1;
    }
    snprintf(from, sizeof(from), "%s/%s", nsp_root, O2N_PACKED_NRO);
    snprintf(to, sizeof(to), "%s/%s", card_root, O2N_PACKED_NRO);
    install_nro(from, to);
    o2n_one_nro(to, NULL);
    return 0;
}

uint32_t o2n_packed_dlc_off_read(const char *path, uint64_t *ids, uint32_t max)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        return 0;
    }
    uint32_t n = 0;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char *s = trim(line);
        uint64_t id;
        bool seen = false;
        if (!o2n_dlc_parse_name(s, &id)) {
            continue;
        }
        for (uint32_t k = 0; k < n; k++) {
            seen |= ids[k] == id;
        }
        if (!seen && n < max) {
            ids[n++] = id;
        }
    }
    fclose(f);
    return n;
}

int o2n_packed_dlc_off_set(const char *path, uint64_t id, bool on, char *err, size_t errsz)
{
    uint64_t ids[O2N_PACKED_DLC_MAX];
    uint32_t n = o2n_packed_dlc_off_read(path, ids, O2N_PACKED_DLC_MAX), m = 0;
    err[0] = 0;
    for (uint32_t k = 0; k < n; k++) {
        if (ids[k] != id) {
            ids[m++] = ids[k];
        }
    }
    if (!on) {
        if (m >= O2N_PACKED_DLC_MAX) {
            return fail(err, errsz, "%s lists too many DLC%s", path, "");
        }
        ids[m++] = id;
    }
    if (m == 0) {
        if (remove(path) != 0 && errno != ENOENT) {
            return fail(err, errsz, "cannot delete %s: %s", path, strerror(errno));
        }
        return 0;
    }
    /* By ID, so the file does not depend on the order of the presses. */
    for (uint32_t i = 1; i < m; i++) {
        uint64_t v = ids[i];
        uint32_t j = i;
        for (; j > 0 && ids[j - 1] > v; j--) {
            ids[j] = ids[j - 1];
        }
        ids[j] = v;
    }
    char tmp[O2N_PATH_MAX + 8];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) {
        return fail(err, errsz, "the path %s is too long%s", path, "");
    }
    FILE *out = fopen(tmp, "w");
    if (!out) {
        return fail(err, errsz, "cannot write %s: %s", tmp, strerror(errno));
    }
    bool ok = fputs("# The DLC of this packed title that are off (the settings app writes\n"
                    "# this file): a DLC ID a line.\n",
                    out) >= 0;
    for (uint32_t k = 0; k < m && ok; k++) {
        ok = fprintf(out, "%016llx\n", (unsigned long long)ids[k]) > 0;
    }
    ok = ok && fflush(out) == 0 && fsync(fileno(out)) == 0;
    int e = errno;
    if (fclose(out) != 0 && ok) {
        ok = false;
        e = errno;
    }
    if (ok) {
        remove(path); /* a FAT rename does not replace */
        if (rename(tmp, path) != 0) {
            e = errno;
            ok = false;
        }
    }
    if (!ok) {
        remove(tmp);
        return fail(err, errsz, "cannot write %s: %s", path, strerror(e));
    }
    return 0;
}
