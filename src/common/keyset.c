/* A player's prod.keys: see o2n/keyset.h. */
#include "o2n/keyset.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AREA "key_area_key_application_"

static int digit(char c)
{
    return c >= '0' && c <= '9'   ? c - '0'
           : c >= 'a' && c <= 'f' ? c - 'a' + 10
           : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                  : -1;
}

/* Exactly n bytes in hex digits, and nothing else. */
static bool hex(const char *s, size_t len, uint8_t *out, size_t n)
{
    if (len != 2 * n) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if (digit(s[i]) < 0) {
            return false;
        }
    }
    for (size_t i = 0; i < n; i++) {
        out[i] = (uint8_t)(digit(s[2 * i]) << 4 | digit(s[2 * i + 1]));
    }
    return true;
}

static bool blank(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

/* Cuts the blanks at both ends. */
static const char *trim(const char *s, const char *end, size_t *len)
{
    while (s < end && blank(*s)) {
        s++;
    }
    while (end > s && blank(end[-1])) {
        end--;
    }
    *len = (size_t)(end - s);
    return s;
}

bool o2n_keyset_read(const char *text, size_t len, O2nKeyset *out)
{
    const size_t area = strlen(AREA);
    const char *at = text, *end = text + len;
    bool header = false;
    memset(out, 0, sizeof(*out));
    while (at < end) {
        const char *stop = memchr(at, '\n', (size_t)(end - at));
        stop = stop ? stop : end;
        const char *is = memchr(at, '=', (size_t)(stop - at));
        if (is) {
            size_t nlen, vlen;
            const char *name = trim(at, is, &nlen), *value = trim(is + 1, stop, &vlen);
            uint8_t i;
            if (nlen == 10 && !memcmp(name, "header_key", 10)) {
                header = hex(value, vlen, out->header, 32) || header;
            } else if (nlen == area + 2 && !memcmp(name, AREA, area) &&
                       hex(name + area, 2, &i, 1) && i < 32 &&
                       hex(value, vlen, out->area[i], 16)) {
                out->have |= 1u << i;
            }
        }
        at = stop + 1;
    }
    return header && out->have;
}

bool o2n_keyset_load(const char *path, O2nKeyset *out)
{
    memset(out, 0, sizeof(*out));
    FILE *f = fopen(path, "rb");
    char *text = f ? malloc(O2N_KEYSET_MAX + 1) : NULL;
    size_t n = text ? fread(text, 1, O2N_KEYSET_MAX + 1, f) : 0;
    bool ok = text && !ferror(f) && n <= O2N_KEYSET_MAX && o2n_keyset_read(text, n, out);
    free(text);
    if (f) {
        fclose(f);
    }
    return ok;
}

const uint8_t *o2n_keyset_area(const O2nKeyset *k, uint8_t generation)
{
    uint8_t i = generation ? generation - 1 : 0;
    return i < 32 && k->have >> i & 1 ? k->area[i] : NULL;
}
