/* One settings app on the SD card (o2n/one_nro.h). */
#include "o2n/one_nro.h"

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "o2n/hbnro.h"
#include "o2n/log.h"
#include "o2n/util.h"

#define NAME "Ounce2NX" /* starts its file's name and its NACP's */
#define PATH 2048 /* as O2N_PATH_MAX */

/* The app at path: its version and size. False for any other file. */
static bool ours(const char *path, O2nHbNro *h, char version[O2N_HBNRO_VERSION_MAX],
                 uint64_t *size)
{
    char err[1024], name[sizeof(NAME) - 1];
    uint8_t asset[0x38];
    if (o2n_hbnro_read(path, h, version, size, err, sizeof(err)) != 0) {
        return false;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    bool ok = fseek(f, (long)h->size, SEEK_SET) == 0 && fread(asset, sizeof(asset), 1, f) == 1 &&
              memcmp(asset, "ASET", 4) == 0 &&
              fseek(f, (long)(h->size + o2n_rd64(asset + 0x18)), SEEK_SET) == 0 &&
              fread(name, sizeof(name), 1, f) == 1 && memcmp(name, NAME, sizeof(name)) == 0;
    fclose(f);
    return ok;
}

/* Puts path in home's place. The console's rename does not write over a
   file, so the one there steps aside first, and back when path cannot be
   moved. Aside it is an .nro too: when the power goes just then, the homebrew
   menu still has an app to open. */
static bool put_at(const char *home, const char *path)
{
    char aside[PATH + 8];
    snprintf(aside, sizeof(aside), "%s.old.nro", home);
    unlink(aside);
    bool had = rename(home, aside) == 0;
    bool ok = rename(path, home) == 0;
    if (had && ok) {
        unlink(aside);
    } else if (had) {
        rename(aside, home);
    }
    return ok;
}

bool o2n_one_nro(const char *home, const char *started)
{
    bool replaced = false;
    char dir[PATH], path[PATH + 260], vh[O2N_HBNRO_VERSION_MAX], v[O2N_HBNRO_VERSION_MAX];
    snprintf(dir, sizeof(dir), "%s", home);
    for (int up = 0; up < 2; up++) {
        char *slash = strrchr(dir, '/');
        if (!slash) {
            return false;
        }
        *slash = 0;
    }
    DIR *d = opendir(dir);
    if (!d) {
        return false;
    }
    /* Names first: files go while the folder is not being read. */
    char found[8][256];
    int n = 0;
    for (struct dirent *e; n < 8 && (e = readdir(d));) {
        size_t len = strlen(e->d_name);
        if (len > 4 && len < sizeof(found[0]) && !strcasecmp(e->d_name + len - 4, ".nro") &&
            !strncasecmp(e->d_name, NAME, strlen(NAME))) {
            strcpy(found[n++], e->d_name);
        }
    }
    closedir(d);
    for (int i = 0; i < n; i++) {
        O2nHbNro a, b;
        uint64_t size, size_h = 0;
        if (snprintf(path, sizeof(path), "%s/%s", dir, found[i]) >= (int)sizeof(path) ||
            !ours(path, &a, v, &size)) {
            continue;
        }
        bool have = ours(home, &b, vh, &size_h);
        int c = have ? o2n_hbnro_cmp(&a, v, &b, vh) : 1;
        bool runs = started && !strcasecmp(path, started);
        if (c > 0 || (c == 0 && runs)) {
            bool ok = put_at(home, path);
            replaced = replaced || ok;
            O2N_INFO("app: %s (version %s) %s %s", path, v, ok ? "moved to" : "does not move to",
                     home);
        } else if (c < 0 || size == size_h) {
            bool ok = unlink(path) == 0;
            O2N_INFO("app: %s (version %s) %s: %s has version %s", path, v,
                     ok ? "deleted" : "cannot be deleted", home, vh);
        }
    }
    return replaced;
}

bool o2n_one_nro_is(const char *path, char version[O2N_HBNRO_VERSION_MAX])
{
    O2nHbNro h;
    uint64_t size;
    return ours(path, &h, version, &size);
}

bool o2n_one_nro_update(const char *home)
{
    O2nHbNro a, b;
    char path[PATH + 8], vh[O2N_HBNRO_VERSION_MAX], v[O2N_HBNRO_VERSION_MAX];
    uint64_t size;
    snprintf(path, sizeof(path), "%s" O2N_ONE_NRO_NEW, home);
    if (access(path, F_OK) != 0) {
        return false;
    }
    if (!ours(path, &a, v, &size) ||
        (ours(home, &b, vh, &size) && o2n_hbnro_cmp(&a, v, &b, vh) <= 0)) {
        unlink(path);
        return false;
    }
    bool ok = put_at(home, path);
    O2N_INFO("app: update to version %s %s", v, ok ? "in place" : "cannot be put in place");
    return ok;
}

bool o2n_one_nro_hand_over(const char *home, const char *started, bool replaced)
{
    O2nHbNro a, b;
    char vh[O2N_HBNRO_VERSION_MAX], v[O2N_HBNRO_VERSION_MAX];
    uint64_t size;
    if (!started || !ours(home, &b, vh, &size)) {
        return false;
    }
    return strcasecmp(home, started) == 0
               ? replaced
               : !ours(started, &a, v, &size) || o2n_hbnro_cmp(&b, vh, &a, v) > 0;
}
