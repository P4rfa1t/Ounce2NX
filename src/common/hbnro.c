/* A homebrew NRO file's header and NACP display version (o2n/hbnro.h).
   Launcher main thread only: uses stdio. */

#include "o2n/hbnro.h"

#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "o2n/util.h"

#define ASSET_HEAD 0x38u /* "ASET", version, icon, NACP, RomFS */

static int fail(char *err, size_t errsz, const char *what)
{
    if (err && errsz) {
        snprintf(err, errsz, "%s", what);
    }
    return -1;
}

int o2n_hbnro_parse(const uint8_t *head, size_t len, uint64_t file_size, O2nHbNro *out,
                    char *err, size_t errsz)
{
    memset(out, 0, sizeof(*out));
    if (len < O2N_HBNRO_HEAD || file_size < O2N_HBNRO_HEAD) {
        return fail(err, errsz, "shorter than an NRO header");
    }
    if (memcmp(head + 0x10, "NRO0", 4) != 0) {
        return fail(err, errsz, "no NRO0 magic");
    }
    out->size = o2n_rd32(head + 0x18);
    if (out->size < O2N_HBNRO_HEAD || out->size > file_size) {
        return fail(err, errsz, "the image size lies outside the file");
    }
    uint64_t at = 0;
    for (int k = 0; k < 3; k++) {
        out->seg_off[k] = o2n_rd32(head + 0x20 + 8 * k);
        out->seg_size[k] = o2n_rd32(head + 0x24 + 8 * k);
        if (out->seg_off[k] != at || (out->seg_off[k] & (O2N_HBNRO_PAGE - 1))) {
            return fail(err, errsz, "segments must follow each other from 0 on page bounds");
        }
        at += out->seg_size[k];
    }
    if (at != out->size || out->seg_size[0] == 0 || (out->size & (O2N_HBNRO_PAGE - 1))) {
        return fail(err, errsz, "the segments do not end at the image's page-aligned end");
    }
    out->bss_size = o2n_rd32(head + 0x38);
    memcpy(out->build_id, head + 0x40, sizeof(out->build_id));
    return 0;
}

static bool read_at(FILE *f, uint64_t off, void *buf, size_t len)
{
    return off <= (uint64_t)LONG_MAX && fseek(f, (long)off, SEEK_SET) == 0 &&
           fread(buf, 1, len, f) == len;
}

int o2n_hbnro_read(const char *path, O2nHbNro *out, char version[O2N_HBNRO_VERSION_MAX],
                   uint64_t *file_size, char *err, size_t errsz)
{
    version[0] = 0;
    *file_size = 0;
    memset(out, 0, sizeof(*out));
    FILE *f = fopen(path, "rb");
    if (!f) {
        return fail(err, errsz, "cannot open it");
    }
    int rc = -1;
    uint8_t head[O2N_HBNRO_HEAD];
    if (fseek(f, 0, SEEK_END) != 0) {
        fail(err, errsz, "cannot read it");
        goto out;
    }
    long end = ftell(f);
    if (end < 0 || !read_at(f, 0, head, sizeof(head))) {
        fail(err, errsz, "cannot read its header");
        goto out;
    }
    *file_size = (uint64_t)end;
    if (o2n_hbnro_parse(head, sizeof(head), *file_size, out, err, errsz) != 0) {
        goto out;
    }
    rc = 0;
    /* The asset section and its NACP are optional: no version then. */
    uint8_t asset[ASSET_HEAD];
    if ((uint64_t)out->size + ASSET_HEAD > *file_size ||
        !read_at(f, out->size, asset, sizeof(asset)) || memcmp(asset, "ASET", 4) != 0) {
        goto out;
    }
    uint64_t nacp_off = o2n_rd64(asset + 0x18), nacp_size = o2n_rd64(asset + 0x20);
    uint64_t at = (uint64_t)out->size + nacp_off;
    char v[O2N_HBNRO_VERSION_MAX];
    if (nacp_size < O2N_HBNRO_NACP_VERSION + O2N_HBNRO_VERSION_MAX || nacp_off > *file_size ||
        at + O2N_HBNRO_NACP_VERSION + O2N_HBNRO_VERSION_MAX > *file_size ||
        !read_at(f, at + O2N_HBNRO_NACP_VERSION, v, sizeof(v))) {
        goto out;
    }
    v[sizeof(v) - 1] = 0;
    memcpy(version, v, sizeof(v));
    uint8_t built[16];
    if (nacp_size >= O2N_HBNRO_NACP_BUILT + sizeof(built) &&
        at + O2N_HBNRO_NACP_BUILT + sizeof(built) <= *file_size &&
        read_at(f, at + O2N_HBNRO_NACP_BUILT, built, sizeof(built)) &&
        memcmp(built, O2N_HBNRO_BUILT_MARK, 8) == 0) {
        out->built = o2n_rd64(built + 8);
    }
out:
    fclose(f);
    return rc;
}

/* The next number of a dotted version, or false at its end. */
static bool next_number(const char **p, uint64_t *n)
{
    const char *s = *p;
    if (*s < '0' || *s > '9') {
        return false;
    }
    uint64_t v = 0;
    while (*s >= '0' && *s <= '9') {
        if (v < 1000000000000ull) {
            v = v * 10 + (uint64_t)(*s - '0');
        }
        s++;
    }
    if (*s == '.' && s[1] >= '0' && s[1] <= '9') {
        s++;
    }
    *p = s;
    *n = v;
    return true;
}

static uint64_t revision(const char *s)
{
    uint64_t n = 0;
    if (s[0] == '-' && s[1] == 'r') {
        s += 2;
        next_number(&s, &n);
    }
    return n;
}

int o2n_version_cmp(const char *a, const char *b)
{
    if (a && a[0] == 'v') {
        a++;
    }
    if (b && b[0] == 'v') {
        b++;
    }
    bool na = a && a[0] >= '0' && a[0] <= '9', nb = b && b[0] >= '0' && b[0] <= '9';
    if (!na || !nb) {
        return (int)na - (int)nb;
    }
    for (;;) {
        uint64_t x = 0, y = 0;
        bool ha = next_number(&a, &x), hb = next_number(&b, &y);
        if (!ha && !hb) {
            x = revision(a);
            y = revision(b);
            return (x > y) - (x < y);
        }
        if (x != y) {
            return x < y ? -1 : 1;
        }
    }
}

int o2n_hbnro_cmp(const O2nHbNro *a, const char *va, const O2nHbNro *b, const char *vb)
{
    int c = o2n_version_cmp(va, vb);
    return c ? c : (a->built > b->built) - (a->built < b->built);
}
