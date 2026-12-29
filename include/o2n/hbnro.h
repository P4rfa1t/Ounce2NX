#pragma once

/*
 * A homebrew NRO file, as elf2nro writes it (the settings app,
 * Ounce2NX.nro): its header, the way a loader maps it, and the display
 * version in the NACP of its asset section. The packed title's install
 * compares the settings app's versions with it (src/common/packed.c), and
 * the title loads the settings app with it (src/game/hbnro_launch.c).
 *
 * File layout:
 *
 *   0x00  the entry (a branch) and the MOD0 offset
 *   0x10  the NRO header: "NRO0", the image size, the text, ro and data
 *         segments (offsets from the file's start, each following the one
 *         before on a page bound), bss size, build ID
 *   size  the asset header: "ASET", then icon, NACP and RomFS, each an
 *         offset from the asset header and a size
 *
 * The image is the first `size` bytes; bss follows it in memory.
 */

#include <stddef.h>
#include <stdint.h>

/* Bytes from the file's start through the NRO header. */
#define O2N_HBNRO_HEAD 0x80u
#define O2N_HBNRO_PAGE 0x1000u
/* The NACP's display version: its offset, and its size with the NUL. */
#define O2N_HBNRO_NACP_VERSION 0x3060u
#define O2N_HBNRO_VERSION_MAX 16u
/* Our build date, in the NACP's reserved end (scripts/stamp-nacp.py): the
   mark, 4 bytes 0, the seconds since 1970 as a little endian u64. */
#define O2N_HBNRO_NACP_BUILT 0x3ff0u
#define O2N_HBNRO_BUILT_MARK "O2NB\0\0\0"

typedef struct {
    uint64_t built;      /* the build date, 0 without one (o2n_hbnro_read) */
    uint32_t size;       /* the image: text + ro + data, from the file's start */
    uint32_t seg_off[3]; /* text, ro, data */
    uint32_t seg_size[3];
    uint32_t bss_size;
    uint8_t build_id[32];
} O2nHbNro;

/* Checks the first O2N_HBNRO_HEAD bytes of an NRO of file_size bytes:
   magic, an image inside the file, segments that start at 0 and follow
   each other on page bounds up to the image's end. Returns 0, or -1 with
   err set. */
int o2n_hbnro_parse(const uint8_t *head, size_t len, uint64_t file_size, O2nHbNro *out,
                    char *err, size_t errsz);

/* Reads the NRO at path: its header and the display version of the NACP
   in its asset section ("" when it has no asset section, no NACP or no
   version). *file_size: the file's size. Returns 0, or -1 (missing,
   unreadable, not an NRO) with err set. */
int o2n_hbnro_read(const char *path, O2nHbNro *out, char version[O2N_HBNRO_VERSION_MAX],
                   uint64_t *file_size, char *err, size_t errsz);

/* Compares two dotted versions ("0.1.6.3") number by number: below 0, 0
   or above 0. An initial 'v' is optional, and missing numbers count as 0.
   For equal base versions, a numeric -rN revision is compared next, with
   no revision counting as 0. Other trailing text is ignored ("0.1.7-dev"
   equals "0.1.7"). Empty or nonnumeric versions are older than numeric ones. */
int o2n_version_cmp(const char *a, const char *b);

/* Which of two apps is newer, as o2n_version_cmp: by version va and vb, and
   for one version by build date. One without a date is older. */
int o2n_hbnro_cmp(const O2nHbNro *a, const char *va, const O2nHbNro *b, const char *vb);
