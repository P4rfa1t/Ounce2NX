#pragma once

/*
 * The keys that open an installed title's files, from the player's own
 * prod.keys: lines of "name = hex digits", as dump tools write them.
 * Ounce2NX has none of them.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* No keyset is larger. */
#define O2N_KEYSET_MAX (1u << 20)

typedef struct {
    uint8_t header[32];   /* header_key */
    uint8_t area[32][16]; /* key_area_key_application_00 and on */
    uint32_t have;        /* a bit for each of these that is there */
} O2nKeyset;

/* False when the text has no header key or no key for a key area. */
bool o2n_keyset_read(const char *text, size_t len, O2nKeyset *out);
/* The same from a file; false too when it cannot be read. */
bool o2n_keyset_load(const char *path, O2nKeyset *out);
/* The key for the key area of a content file of this key generation, as its
   header has it (0 and 1 are the first), or NULL. */
const uint8_t *o2n_keyset_area(const O2nKeyset *k, uint8_t generation);

#ifdef __cplusplus
}
#endif
