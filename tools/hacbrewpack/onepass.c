/* hacBrewPack's --onepass: the title's program NCA is written straight into
   the NSP. The RomFS image is hashed and encrypted while it is copied there,
   and read once more for the NCA's own hash, instead of going through a file
   for the image, one for the NCA and then into the NSP. The result is the
   same, byte for byte, but for the order of the NCAs in the NSP.

   --savelayout keeps what an update of the title has to know: which files
   its RomFS image holds and where, and the image's hashes. --updatebase
   makes that update from it (kind Patch): the image stays as it is on the
   console, but for its first block, and goes on with the new files and the
   new tables. A table in the NCA (BKTR) says which part of the joined image
   comes from which of the two. A file of the RomFS directory that is empty
   and was there before stands for the one the title has.

   Part of the hacBrewPack that Ounce2NX builds (scripts/build-hacbrewpack.sh),
   from its nca.c, ivfc.c and pfs0.c: GPL-2.0, as hacBrewPack. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "aes.h"
#include "cnmt.h"
#include "ivfc.h"
#include "nca.h"
#include "onepass.h"
#include "pfs0.h"
#include "romfs.h"
#include "rsa.h"
#include "sha.h"
#include "utils.h"

#define HASH_BLOCK 0x4000ull /* IVFC_HASH_BLOCK_SIZE */
#define CHUNK (512 * HASH_BLOCK) /* 8 MiB */
#define HEADER_SIZE 0xC00
#define COPY_PERCENT 75 /* the rest: reading it back for the NCA's hash */
#define COMPARE_MAX (256ull << 20) /* a larger file gets no hash of its own */
#define FILES_AT 0x200 /* the files' place in the image */
#define NODE_SIZE 0x4000 /* of the two tables of an update */
#define TABLE_SIZE (2 * NODE_SIZE) /* one node, one set of entries */
#define GENERATION 1

typedef struct {
    FILE *f;
    uint64_t base;     /* the NCA's place in the NSP */
    aes_ctx_t *aes;    /* NULL: plaintext */
    uint8_t ctr_hi[8]; /* the section's half of the counter */
    uint64_t at;       /* the image's place in the NCA */
    uint64_t size;     /* of the image, with its padding */
    uint64_t pos;      /* how much of it is through */
    uint8_t *buf;
    size_t fill;
    uint8_t *hashes; /* one for each block: hash level 5 */
} image_t;

static void die(const char *what)
{
    fprintf(stderr, "Failed to %s!\n", what);
    exit(EXIT_FAILURE);
}

static void *get(uint64_t n)
{
    void *p = calloc(1, n ? n : 1);
    if (p == NULL)
        die("allocate memory");
    return p;
}

/* SHA-256 of data in whole 64-byte blocks, which is all that is hashed here:
   by the processor's own instructions where it has them, else Mbed TLS. */
static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

#if defined(__x86_64__)
#include <cpuid.h>
#include <immintrin.h>

static int cpu_has_sha(void)
{
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d) || !(c & (1u << 9)) || !(c & (1u << 19)))
        return 0; /* SSSE3, SSE4.1 */
    return __get_cpuid_count(7, 0, &a, &b, &c, &d) && (b & (1u << 29));
}

__attribute__((target("sha,ssse3,sse4.1")))
static void cpu_sha(uint32_t h[8], const uint8_t *p, uint64_t blocks)
{
    const __m128i swap = _mm_set_epi64x(0x0c0d0e0f08090a0bll, 0x0405060700010203ll);
    __m128i t = _mm_shuffle_epi32(_mm_loadu_si128((const __m128i *)h), 0xB1);
    __m128i s1 = _mm_shuffle_epi32(_mm_loadu_si128((const __m128i *)(h + 4)), 0x1B);
    __m128i s0 = _mm_alignr_epi8(t, s1, 8); /* ABEF */
    s1 = _mm_blend_epi16(s1, t, 0xF0);      /* CDGH */
    for (; blocks; blocks--, p += 64)
    {
        __m128i a = s0, b = s1, m[4];
        for (int i = 0; i < 4; i++)
            m[i] = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(p + 16 * i)), swap);
        for (int r = 0; r < 16; r++)
        {
            __m128i k = _mm_add_epi32(m[r & 3], _mm_loadu_si128((const __m128i *)(K + 4 * r)));
            s1 = _mm_sha256rnds2_epu32(s1, s0, k);
            s0 = _mm_sha256rnds2_epu32(s0, s1, _mm_shuffle_epi32(k, 0x0E));
            if (r < 12) /* the four words of round group r + 4 */
                m[r & 3] = _mm_sha256msg2_epu32(
                    _mm_add_epi32(_mm_sha256msg1_epu32(m[r & 3], m[(r + 1) & 3]),
                                  _mm_alignr_epi8(m[(r + 3) & 3], m[(r + 2) & 3], 4)),
                    m[(r + 3) & 3]);
        }
        s0 = _mm_add_epi32(s0, a);
        s1 = _mm_add_epi32(s1, b);
    }
    t = _mm_shuffle_epi32(s0, 0x1B);
    s1 = _mm_shuffle_epi32(s1, 0xB1);
    _mm_storeu_si128((__m128i *)h, _mm_blend_epi16(t, s1, 0xF0));
    _mm_storeu_si128((__m128i *)(h + 4), _mm_alignr_epi8(s1, t, 8));
}
#elif defined(__aarch64__) && (defined(__ARM_FEATURE_SHA2) || defined(__ARM_FEATURE_CRYPTO))
#include <arm_neon.h>

static int cpu_has_sha(void)
{
    return 1; /* built for processors that have it */
}

static void cpu_sha(uint32_t h[8], const uint8_t *p, uint64_t blocks)
{
    uint32x4_t s0 = vld1q_u32(h), s1 = vld1q_u32(h + 4);
    for (; blocks; blocks--, p += 64)
    {
        uint32x4_t a = s0, b = s1, m[4];
        for (int i = 0; i < 4; i++)
            m[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 16 * i)));
        for (int r = 0; r < 16; r++)
        {
            uint32x4_t k = vaddq_u32(m[r & 3], vld1q_u32(K + 4 * r)), t = s0;
            s0 = vsha256hq_u32(s0, s1, k);
            s1 = vsha256h2q_u32(s1, t, k);
            if (r < 12)
                m[r & 3] = vsha256su1q_u32(vsha256su0q_u32(m[r & 3], m[(r + 1) & 3]),
                                           m[(r + 2) & 3], m[(r + 3) & 3]);
        }
        s0 = vaddq_u32(s0, a);
        s1 = vaddq_u32(s1, b);
    }
    vst1q_u32(h, s0);
    vst1q_u32(h + 4, s1);
}
#else
static int cpu_has_sha(void)
{
    return 0;
}

static void cpu_sha(uint32_t h[8], const uint8_t *p, uint64_t blocks)
{
    (void)h, (void)p, (void)blocks, (void)K;
}
#endif

typedef struct {
    int cpu;
    uint32_t h[8];
    uint64_t n;
    sha_ctx_t *lib;
    uint8_t rest[128]; /* the end that fills no block of 64 */
} hash_t;

static int use_cpu; /* set by hash_choose */

static void hash_begin(hash_t *x)
{
    static const uint32_t first[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                      0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    x->cpu = use_cpu;
    x->n = 0;
    memcpy(x->h, first, sizeof(first));
    if (!x->cpu)
        x->lib = new_sha_ctx(HASH_TYPE_SHA256, 0);
}

/* Whole blocks of 64 bytes, but for the last call. */
static void hash_add(hash_t *x, const uint8_t *data, uint64_t n)
{
    if (x->n % 64)
        die("hash whole blocks");
    x->n += n;
    if (x->cpu)
    {
        cpu_sha(x->h, data, n / 64);
        memcpy(x->rest, data + n / 64 * 64, n % 64);
    }
    else
        sha_update(x->lib, data, n);
}

static void hash_end(hash_t *x, uint8_t out[0x20])
{
    if (!x->cpu)
    {
        sha_get_hash(x->lib, out);
        free_sha_ctx(x->lib);
        return;
    }
    int at = (int)(x->n % 64), size = at < 56 ? 64 : 128;
    memset(x->rest + at, 0, sizeof(x->rest) - at);
    x->rest[at] = 0x80;
    for (int i = 0; i < 8; i++)
        x->rest[size - 1 - i] = (uint8_t)((x->n * 8) >> (8 * i));
    cpu_sha(x->h, x->rest, size / 64);
    for (int i = 0; i < 32; i++)
        out[i] = (uint8_t)(x->h[i / 4] >> (24 - 8 * (i % 4)));
}

static void hash_of(uint8_t out[0x20], const uint8_t *data, uint64_t n)
{
    hash_t x;
    hash_begin(&x);
    hash_add(&x, data, n);
    hash_end(&x, out);
}

/* The processor's way only when it gives what Mbed TLS gives. */
static void hash_choose(void)
{
    uint8_t data[640], cpu[0x20], lib[0x20];
    for (size_t i = 0; i < sizeof(data); i++)
        data[i] = (uint8_t)(i * 167 + (i >> 5));
    if (!cpu_has_sha())
        return;
    sha256_hash_buffer(lib, data, sizeof(data));
    use_cpu = 1;
    hash_of(cpu, data, sizeof(data));
    use_cpu = memcmp(cpu, lib, sizeof(cpu)) == 0;
}

static void progress(uint64_t done, uint64_t total, int from, int to)
{
    static int last = -1;
    int p = from + (int)((to - from) * (done / 0x1000) / (total / 0x1000 + 1));
    if (p != last)
    {
        last = p;
        printf("onepass: %d%%\n", p);
        fflush(stdout);
    }
}

static void put(FILE *f, uint64_t ofs, const void *data, uint64_t n)
{
    if (fseeko64(f, ofs, SEEK_SET) != 0 || fwrite(data, 1, n, f) != n)
        die("write the NSP");
}

/* Encrypts n bytes that lie at ofs of the NCA. */
static void encrypt_at(image_t *im, uint64_t ofs, uint8_t *data, uint64_t n)
{
    uint8_t ctr[0x10];
    if (im->aes == NULL)
        return;
    memcpy(ctr, im->ctr_hi, 8);
    for (int i = 0; i < 8; i++)
        ctr[15 - i] = (uint8_t)((ofs >> 4) >> (8 * i));
    aes_setiv(im->aes, ctr, 0x10);
    aes_encrypt(im->aes, data, data, n);
}

static void image_flush(image_t *im)
{
    if (im->fill == 0)
        return;
    if (im->pos + im->fill > im->size)
        die("fit the RomFS into its place");
    for (size_t o = 0; o < im->fill; o += HASH_BLOCK)
        hash_of(im->hashes + (im->pos + o) / HASH_BLOCK * 0x20, im->buf + o, HASH_BLOCK);
    encrypt_at(im, im->at + im->pos, im->buf, im->fill);
    put(im->f, im->base + im->at + im->pos, im->buf, im->fill);
    im->pos += im->fill;
    im->fill = 0;
    progress(im->pos, im->size, 0, COPY_PERCENT);
}

/* The image's next n bytes, which lie at ofs of it: zeros up to there. */
static void image_write(void *ctx, uint64_t ofs, const void *data, uint64_t n)
{
    image_t *im = ctx;
    const uint8_t *p = data;
    uint64_t gap = ofs - (im->pos + im->fill);
    if (ofs < im->pos + im->fill)
        die("write the RomFS in order");
    while (gap + n > 0)
    {
        uint64_t part = gap ? gap : n;
        if (part > CHUNK - im->fill)
            part = CHUNK - im->fill;
        if (gap)
        {
            memset(im->buf + im->fill, 0, part);
            gap -= part;
        }
        else
        {
            memcpy(im->buf + im->fill, p, part);
            p += part;
            n -= part;
        }
        im->fill += part;
        if (im->fill == CHUNK)
            image_flush(im);
    }
}

/* A size with ivfc.c's and romfs.c's padding: a whole block when it is
   already a multiple of one. */
static uint64_t padded(uint64_t n)
{
    return n + HASH_BLOCK - n % HASH_BLOCK;
}

static uint8_t *file_bytes(filepath_t *path, uint8_t *to, uint64_t *size)
{
    FILE *f = os_fopen(path->os_path, OS_MODE_READ);
    if (f == NULL)
        die("open a temporary file");
    fseeko64(f, 0, SEEK_END);
    *size = (uint64_t)ftello64(f);
    fseeko64(f, 0, SEEK_SET);
    if (to && fread(to, 1, *size, f) != *size)
        die("read a temporary file");
    fclose(f);
    return to;
}

/* The layout file: this, the files, their names, the image's first block and
   hash level 5 without its padding. All little endian. */
#pragma pack(push, 1)
typedef struct {
    char magic[8]; /* O2NBASE1 */
    uint64_t title_id;
    uint8_t nca_hash[0x20];
    uint64_t image_size; /* without its padding */
    uint32_t files, names;
} layout_head_t;

typedef struct {
    uint64_t offset, size; /* in the image */
    uint8_t hash[0x20];    /* zeros: a file over COMPARE_MAX */
    uint32_t name, reserved;
} layout_file_t;
#pragma pack(pop)

typedef struct {
    layout_head_t head;
    layout_file_t *file;
    char *names;
    uint32_t room, names_room;
    uint8_t *first;  /* the image's first block */
    uint8_t *hashes; /* one for each block */
} layout_t;

typedef struct {
    nca_header_t *header;
    image_t im;
    uint8_t *levels; /* hash levels 1 to 5, as they lie in the NCA */
    uint64_t level_at[5], levels_size;
    layout_t out;    /* --savelayout */
    int hashing;     /* the last file of out gets its hash */
    hash_t file_hash;
    layout_t *old;   /* --updatebase */
    const char *root; /* the RomFS directory */
} program_t;

/* The image's size is known: the places of everything in the section. */
static void levels_begin(program_t *p, uint64_t size)
{
    p->out.head.title_id = p->header->title_id;
    p->out.head.image_size = size;
    ivfc_level_hdr_t *lv = p->header->fs_headers[1].romfs_superblock.ivfc_header.level_headers;
    uint64_t below = padded(size), at = 0;
    lv[5].hash_data_size = size;
    p->im.size = below;
    for (int i = 4; i >= 0; i--)
        lv[i].hash_data_size = below = padded(below / HASH_BLOCK * 0x20);
    for (int i = 0; i < 6; i++)
    {
        lv[i].logical_offset = at;
        lv[i].block_size = 0x0E; /* 0x4000 */
        if (i < 5)
            p->level_at[i] = at;
        at += lv[i].hash_data_size;
        if (i == 4)
            p->levels_size = at;
    }
    p->levels = get(p->levels_size);
}

static void image_begin(void *ctx, uint64_t size)
{
    program_t *p = ctx;
    levels_begin(p, size);
    p->im.hashes = p->levels + p->level_at[4];
    p->im.at += p->levels_size;
}

/* Hash levels 4 to 1 and the master hash, from level 5. */
static void levels_end(program_t *p)
{
    ivfc_hdr_t *iv = &p->header->fs_headers[1].romfs_superblock.ivfc_header;
    for (int i = 3; i >= 0; i--)
        for (uint64_t o = 0; o < iv->level_headers[i + 1].hash_data_size; o += HASH_BLOCK)
            hash_of(p->levels + p->level_at[i] + o / HASH_BLOCK * 0x20,
                    p->levels + p->level_at[i + 1] + o, HASH_BLOCK);
    hash_of(iv->master_hash, p->levels, iv->level_headers[0].hash_data_size);
}

/* --- The layout file ------------------------------------------------------ */

static void *grown(void *p, uint64_t n)
{
    p = realloc(p, n);
    if (p == NULL)
        die("get memory");
    return p;
}

/* A file's path in the RomFS. */
static const char *romfs_name(const program_t *p, const romfs_fent_ctx_t *f)
{
    const char *name = f->sum_path.char_path + strlen(p->root);
    return name + strspn(name, "/\\");
}

static void file_ends(program_t *p)
{
    if (p->hashing)
        hash_end(&p->file_hash, p->out.file[p->out.head.files - 1].hash);
    p->hashing = 0;
}

/* The next bytes of the image are this file's. */
static void layout_file(void *ctx, const romfs_fent_ctx_t *f)
{
    program_t *p = ctx;
    layout_t *l = &p->out;
    const char *name = romfs_name(p, f);
    uint32_t n = (uint32_t)strlen(name) + 1;
    file_ends(p);
    if (l->head.files == l->room)
        l->file = grown(l->file, (l->room = 2 * l->room + 64) * sizeof(*l->file));
    while (l->head.names + n > l->names_room)
        l->names = grown(l->names, l->names_room = 2 * l->names_room + 4096);
    layout_file_t *e = &l->file[l->head.files++];
    memset(e, 0, sizeof(*e));
    e->offset = f->offset + FILES_AT;
    e->size = f->size;
    e->name = l->head.names;
    for (uint32_t i = 0; i < n; i++)
        l->names[l->head.names++] = name[i] == '\\' ? '/' : name[i];
    if (f->size <= COMPARE_MAX)
    {
        hash_begin(&p->file_hash);
        p->hashing = 1;
    }
}

static void layout_write(void *ctx, uint64_t ofs, const void *data, uint64_t n)
{
    program_t *p = ctx;
    const layout_file_t *e = p->hashing ? &p->out.file[p->out.head.files - 1] : NULL;
    if (e && ofs >= e->offset && ofs + n <= e->offset + e->size)
        hash_add(&p->file_hash, data, n);
    if (ofs < HASH_BLOCK)
        memcpy(p->out.first + ofs, data, n < HASH_BLOCK - ofs ? n : HASH_BLOCK - ofs);
    image_write(&p->im, ofs, data, n);
}

static void layout_save(program_t *p, hbp_settings_t *settings, const uint8_t *nca_hash)
{
    layout_t *l = &p->out;
    FILE *f = os_fopen(settings->savelayout.os_path, OS_MODE_WRITE);
    file_ends(p);
    memcpy(l->head.magic, "O2NBASE1", 8);
    memcpy(l->head.nca_hash, nca_hash, 0x20);
    uint64_t blocks = p->im.size / HASH_BLOCK;
    if (f == NULL || fwrite(&l->head, sizeof(l->head), 1, f) != 1 ||
        fwrite(l->file, sizeof(*l->file), l->head.files, f) != l->head.files ||
        fwrite(l->names, 1, l->head.names, f) != l->head.names ||
        fwrite(l->first, 1, HASH_BLOCK, f) != HASH_BLOCK ||
        fwrite(p->levels + p->level_at[4], 0x20, blocks, f) != blocks || fclose(f) != 0)
        die("write the layout file");
}

static void layout_part(FILE *f, void *to, uint64_t n)
{
    if (n && fread(to, 1, n, f) != n)
        die("read the layout file");
}

static void layout_load(layout_t *l, filepath_t *path)
{
    FILE *f = os_fopen(path->os_path, OS_MODE_READ);
    memset(l, 0, sizeof(*l));
    if (f == NULL)
        die("open the layout file");
    layout_part(f, &l->head, sizeof(l->head));
    if (memcmp(l->head.magic, "O2NBASE1", 8) != 0 || l->head.image_size == 0 ||
        l->head.image_size >> 40 || l->head.files > 1u << 24 || l->head.names > 1u << 30)
        die("use the layout file");
    uint64_t blocks = padded(l->head.image_size) / HASH_BLOCK;
    l->file = get(l->head.files * sizeof(*l->file) + 1);
    l->names = get(l->head.names + 1);
    l->first = get(HASH_BLOCK);
    l->hashes = get(padded(blocks * 0x20));
    layout_part(f, l->file, l->head.files * sizeof(*l->file));
    layout_part(f, l->names, l->head.names);
    layout_part(f, l->first, HASH_BLOCK);
    layout_part(f, l->hashes, blocks * 0x20);
    for (uint32_t i = 0; i < l->head.files; i++)
        if (l->file[i].name >= l->head.names || l->file[i].offset > l->head.image_size ||
            l->file[i].size > l->head.image_size - l->file[i].offset)
            die("use the layout file");
    fclose(f);
}

/* --- An update ------------------------------------------------------------ */

/* Whether the file on this computer is the title's file e. */
static int same_file(filepath_t *path, const layout_file_t *e, uint8_t *buf)
{
    static const uint8_t none[0x20];
    uint8_t h[0x20];
    uint64_t n;
    hash_t x;
    if (memcmp(e->hash, none, sizeof(none)) == 0)
        return 0;
    FILE *f = os_fopen(path->os_path, OS_MODE_READ);
    if (f == NULL)
        die("open a file of the update");
    hash_begin(&x);
    while ((n = fread(buf, 1, CHUNK, f)) > 0)
        hash_add(&x, buf, n);
    fclose(f);
    hash_end(&x, h);
    return memcmp(h, e->hash, sizeof(h)) == 0;
}

/* Not 0: the file is the title's own and stays at its place. */
static int update_place(void *ctx, romfs_fent_ctx_t *f)
{
    program_t *p = ctx;
    const layout_t *l = p->old;
    const char *name = romfs_name(p, f);
    for (uint32_t i = 0; i < l->head.files; i++)
    {
        const char *a = l->names + l->file[i].name, *b = name;
        while (*a && (*a == *b || (*a == '/' && *b == '\\')))
            a++, b++;
        if (*a || *b)
            continue;
        if (f->size == 0 || (f->size == l->file[i].size && same_file(&f->sum_path, &l->file[i], p->im.buf)))
        {
            f->offset = l->file[i].offset - FILES_AT;
            f->size = l->file[i].size;
            return 1;
        }
        break;
    }
    return 0;
}

/* The image as the update holds it: the first block, then what comes after
   the title's image. */
static void update_begin(void *ctx, uint64_t size)
{
    program_t *p = ctx;
    levels_begin(p, size);
    p->im.size = HASH_BLOCK + padded(size) - padded(p->old->head.image_size);
    p->im.hashes = get(p->im.size / HASH_BLOCK * 0x20);
}

static void update_write(void *ctx, uint64_t ofs, const void *data, uint64_t n)
{
    program_t *p = ctx;
    uint64_t tail = padded(p->old->head.image_size);
    if (ofs == 0)
    {
        /* The header. The files behind it in its block are the title's. */
        memcpy(p->old->first, data, n);
        image_write(&p->im, 0, p->old->first, HASH_BLOCK);
        return;
    }
    if (ofs < tail)
        die("write the update in order");
    image_write(&p->im, ofs - tail + HASH_BLOCK, data, n);
}

#pragma pack(push, 1)
typedef struct {
    uint32_t index, count;
    uint64_t end;
} node_t;

typedef struct {
    uint64_t at, from;
    uint32_t storage; /* 0: the title, 1: the update */
} join_t;

typedef struct {
    uint64_t table, size;
    char magic[4];
    uint32_t version, count, reserved;
} table_info_t;
#pragma pack(pop)

static void table_fill(uint8_t *t, uint32_t count, uint64_t end, const void *entries, uint64_t n)
{
    node_t node = {0, 1, end}, set = {0, count, end};
    memcpy(t, &node, sizeof(node)); /* its one offset is 0 */
    memcpy(t + NODE_SIZE, &set, sizeof(set));
    memcpy(t + NODE_SIZE + sizeof(set), entries, n);
}

#define JOINS ((NODE_SIZE - sizeof(node_t)) / sizeof(join_t))

typedef struct {
    join_t e[JOINS];
    uint32_t n;
    uint64_t end;
} joins_t;

/* The joined section's next n bytes. */
static void join(joins_t *j, uint32_t storage, uint64_t from, uint64_t n)
{
    join_t *l = j->n ? &j->e[j->n - 1] : NULL;
    if (n == 0)
        return;
    if (l == NULL || l->storage != storage || l->from + (j->end - l->at) != from)
    {
        if (j->n == JOINS)
            die("fit the update's table");
        j->e[j->n++] = (join_t){j->end, from, storage};
    }
    j->end += n;
}

/* The rest of the section, after the image's new parts: the hash levels that
   differ and the two tables. Its size. */
static uint64_t update_finish(program_t *p)
{
    image_t *im = &p->im;
    const layout_t *l = p->old;
    uint64_t blocks = padded(l->head.image_size) / HASH_BLOCK;
    uint64_t old5 = padded(blocks * 0x20), old_levels = old5;
    for (uint64_t n = old5, i = 0; i < 4; i++)
        old_levels += n = padded(n / HASH_BLOCK * 0x20);

    uint8_t *l5 = p->levels + p->level_at[4];
    memcpy(l5, l->hashes, blocks * 0x20);
    memcpy(l5, im->hashes, 0x20);
    memcpy(l5 + blocks * 0x20, im->hashes + 0x20, (im->size / HASH_BLOCK - 1) * 0x20);
    levels_end(p);

    joins_t *j = get(sizeof(*j));
    uint8_t *out = get(p->levels_size + 2 * TABLE_SIZE);
    uint64_t made = 0;
    for (uint64_t o = 0; o < p->levels_size; o += HASH_BLOCK)
    {
        uint64_t at5 = o - p->level_at[4];
        if (o >= p->level_at[4] && at5 < old5 && memcmp(p->levels + o, l->hashes + at5, HASH_BLOCK) == 0)
            join(j, 0, old_levels - old5 + at5, HASH_BLOCK);
        else
        {
            memcpy(out + made, p->levels + o, HASH_BLOCK);
            join(j, 1, im->size + made, HASH_BLOCK);
            made += HASH_BLOCK;
        }
    }
    join(j, 1, 0, HASH_BLOCK);
    join(j, 0, old_levels + HASH_BLOCK, (blocks - 1) * HASH_BLOCK);
    join(j, 1, HASH_BLOCK, im->size - HASH_BLOCK);

    uint64_t data = im->size + made;
    struct {
        uint64_t at;
        uint32_t plain, generation;
    } counter = {0, 0, GENERATION};
    table_info_t info[2] = {{data, TABLE_SIZE, {'B', 'K', 'T', 'R'}, 1, j->n, 0},
                            {data + TABLE_SIZE, TABLE_SIZE, {'B', 'K', 'T', 'R'}, 1, 1, 0}};
    table_fill(out + made, j->n, j->end, j->e, j->n * sizeof(join_t));
    table_fill(out + made + TABLE_SIZE, 1, data + TABLE_SIZE, &counter, sizeof(counter));
    memcpy((uint8_t *)&p->header->fs_headers[1] + 0x100, info, sizeof(info));
    made += 2 * TABLE_SIZE;
    encrypt_at(im, im->at + im->size, out, made);
    put(im->f, im->base + im->at + im->size, out, made);
    free(out);
    free(j);
    return im->size + made;
}

void onepass_create_program(hbp_settings_t *settings, cnmt_ctx_t *cnmt_ctx, FILE *nsp, uint64_t base)
{
    static nca_header_t h;
    program_t p;
    memset(&h, 0, sizeof(h));
    memset(&p, 0, sizeof(p));
    p.header = &h;

    hash_choose();
    printf("----> Creating Program NCA in one pass%s\n", use_cpu ? " (SHA-256 by the processor)" : "");

    /* Section 0, the ExeFS: small, through temporary files. */
    filepath_t exefs, table;
    pfs0_superblock_t *sb = &h.fs_headers[0].pfs0_superblock;
    filepath_init(&exefs);
    filepath_copy(&exefs, &settings->temp_dir);
    filepath_append(&exefs, "program_sec0_exefs");
    filepath_init(&table);
    filepath_copy(&table, &settings->temp_dir);
    filepath_append(&table, "program_sec0_exefs_hashtable");
    uint32_t exefs_block = PFS0_EXEFS_HASH_BLOCK_SIZE /* its macro ends in a semicolon */
    pfs0_build(&settings->exefs_dir, &exefs, &sb->pfs0_size);
    pfs0_create_hashtable(&exefs, &table, exefs_block, &sb->hash_table_size, &sb->pfs0_offset);
    uint64_t table_size, exefs_size;
    file_bytes(&table, NULL, &table_size);
    file_bytes(&exefs, NULL, &exefs_size);
    uint64_t sec0_size = (table_size + exefs_size + 0x1FF) & ~(uint64_t)0x1FF;
    uint8_t *sec0 = get(sec0_size);
    file_bytes(&table, sec0, &table_size);
    file_bytes(&exefs, sec0 + table_size, &exefs_size);

    h.magic = MAGIC_NCA3;
    h.content_type = 0x0; /* Program */
    h.sdk_version = settings->sdk_version;
    h.title_id = cnmt_ctx->cnmt_header.title_id;
    nca_set_keygen(&h, settings);
    h.section_entries[0].media_start_offset = HEADER_SIZE / 0x200;
    h.section_entries[0].media_end_offset = (uint32_t)((HEADER_SIZE + sec0_size) / 0x200);
    h.section_entries[0]._0x8[0] = 0x1;
    h.fs_headers[0].hash_type = HASH_TYPE_PFS0;
    h.fs_headers[0].fs_type = FS_TYPE_PFS0;
    h.fs_headers[0].version = 0x2;
    h.fs_headers[0].crypt_type = settings->plaintext ? 0x1 : 0x3;
    sb->always_2 = 0x2;
    sb->block_size = exefs_block;
    pfs0_calculate_master_hash(&table, sb->hash_table_size, sb->master_hash);
    nca_calculate_section_hash(&h.fs_headers[0], h.section_hashes[0]);

    memcpy(h.encrypted_keys[2], settings->keyareakey, 0x10);
    image_t *im = &p.im;
    im->f = nsp;
    im->base = base;
    im->aes = settings->plaintext ? NULL : new_aes_ctx(h.encrypted_keys[2], 16, AES_MODE_CTR);
    for (int i = 0; i < 8; i++)
        im->ctr_hi[i] = h.fs_headers[0].section_ctr[7 - i];
    encrypt_at(im, HEADER_SIZE, sec0, sec0_size);
    put(nsp, base + HEADER_SIZE, sec0, sec0_size);
    free(sec0);

    /* Section 1, the RomFS: its image goes by, then its hash levels. */
    uint64_t sec1 = HEADER_SIZE + sec0_size;
    for (int i = 0; i < 8; i++)
        im->ctr_hi[i] = h.fs_headers[1].section_ctr[7 - i];
    im->at = sec1;
    im->buf = get(CHUNK);
    romfs_sink_t sink = {&p, im, image_begin, image_write, NULL, NULL, 0};
    p.root = settings->romfs_dir.char_path;
    layout_t old;
    int update = settings->updatebase.valid == VALIDITY_VALID;
    int layout = settings->savelayout.valid == VALIDITY_VALID;
    if (update)
    {
        layout_load(&old, &settings->updatebase);
        if (old.head.title_id != h.title_id)
            die("use another title's layout file");
        p.old = &old;
        /* The counter's low half: the update's own. */
        h.fs_headers[1].section_ctr[0] = GENERATION;
        im->ctr_hi[7] = GENERATION;
        sink = (romfs_sink_t){&p, &p, update_begin, update_write, update_place, NULL,
                              padded(old.head.image_size) - FILES_AT};
    }
    else if (layout)
    {
        p.out.first = get(HASH_BLOCK);
        sink = (romfs_sink_t){&p, &p, image_begin, layout_write, NULL, layout_file, 0};
    }
    romfs_build_to(&settings->romfs_dir, &sink);
    uint64_t left = im->size - (im->pos + im->fill);
    static const uint8_t zeros[HASH_BLOCK];
    if (left > HASH_BLOCK)
        die("write the whole RomFS");
    image_write(im, im->pos + im->fill, zeros, left);
    image_flush(im);
    ivfc_hdr_t *iv = &h.fs_headers[1].romfs_superblock.ivfc_header;
    uint64_t size = im->at + im->size;
    if (update)
        size = sec1 + update_finish(&p);
    else
    {
        levels_end(&p);
        /* Encrypted in a copy: the layout file takes level 5 as it is. */
        uint8_t *levels = get(p.levels_size);
        memcpy(levels, p.levels, p.levels_size);
        encrypt_at(im, sec1, levels, p.levels_size);
        put(nsp, base + sec1, levels, p.levels_size);
        free(levels);
    }

    h.section_entries[1].media_start_offset = h.section_entries[0].media_end_offset;
    h.section_entries[1].media_end_offset = (uint32_t)(size / 0x200);
    h.section_entries[1]._0x8[0] = 0x1;
    h.fs_headers[1].hash_type = HASH_TYPE_ROMFS;
    h.fs_headers[1].version = 0x2;
    h.fs_headers[1].crypt_type = settings->plaintext ? 0x1 : update ? CRYPT_BKTR : 0x3;
    iv->magic = MAGIC_IVFC;
    iv->id = 0x20000;
    iv->master_hash_size = 0x20;
    iv->num_levels = 0x7;
    nca_calculate_section_hash(&h.fs_headers[1], h.section_hashes[1]);

    h.nca_size = size;
    nca_encrypt_key_area(&h, settings);
    if (settings->nosignncasig2 == 0)
        rsa_sign(&h.magic, 0x200, (unsigned char *)&h.npdm_key_sig, 0x100);
    nca_encrypt_header(&h, settings);
    put(nsp, base, &h, sizeof(h));

    /* The NCA's own hash covers the header first, so it comes last. */
    hash_t sha;
    hash_begin(&sha);
    if (fflush(nsp) != 0 || fseeko64(nsp, base, SEEK_SET) != 0)
        die("write the NSP");
    for (uint64_t o = 0; o < size;)
    {
        uint64_t n = size - o < CHUNK ? size - o : CHUNK;
        if (fread(im->buf, 1, n, nsp) != n)
            die("read the NSP");
        hash_add(&sha, im->buf, n);
        o += n;
        progress(o, size, COPY_PERCENT, 100);
    }
    cnmt_content_record_t *rec = &cnmt_ctx->cnmt_content_records[0];
    hash_end(&sha, rec->hash);
    memcpy(rec->ncaid, rec->hash, 0x10);
    memcpy(rec->size, &size, 0x6);
    if (layout)
        layout_save(&p, settings, rec->hash);
    if (update)
        memcpy(settings->updateid, old.head.nca_hash, sizeof(settings->updateid));

    if (im->aes)
        free_aes_ctx(im->aes);
    free(im->buf);
    free(p.levels);
}

/* The NSP's header for count NCAs, one of them the .cnmt.nca. */
uint64_t onepass_header_size(int count)
{
    uint64_t names = (uint64_t)count * (32 + 4 + 1) + 5;
    return sizeof(pfs0_header_t) + (uint64_t)count * sizeof(pfs0_file_entry_t) +
           ((names + 0x1F) & ~(uint64_t)0x1F);
}

/* Appends the NCAs in nca_dir to the program NCA in the NSP and writes the
   header, which has room for count NCAs. */
void onepass_finish_nsp(hbp_settings_t *settings, cnmt_ctx_t *cnmt_ctx, FILE *nsp, int count)
{
    uint64_t head_size = onepass_header_size(count), at = 0, names = 0;
    uint8_t *head = get(head_size), *buf = get(CHUNK);
    pfs0_header_t *ph = (pfs0_header_t *)head;
    pfs0_file_entry_t *e = (pfs0_file_entry_t *)(ph + 1);
    char *strings = (char *)(e + count);
    memcpy(&at, cnmt_ctx->cnmt_content_records[0].size, 0x6);
    ph->magic = le_word(0x30534650); /* PFS0 */
    ph->num_files = le_word(count);
    ph->string_table_size = le_word((uint32_t)(head_size - (uint64_t)((uint8_t *)strings - head)));
    e[0].size = at;
    hexBinaryString(cnmt_ctx->cnmt_content_records[0].ncaid, 16, strings, 33);
    strcpy(strings + 32, ".nca");
    names = 37;

    DIR *dir = opendir(settings->nca_dir.char_path);
    struct dirent *ent;
    int k = 1;
    if (dir == NULL)
        die("open the NCA directory");
    while ((ent = readdir(dir)) != NULL)
    {
        const char *name = ent->d_name;
        if (name[0] == '.')
            continue;
        filepath_t path;
        filepath_init(&path);
        filepath_copy(&path, &settings->nca_dir);
        filepath_append(&path, "%s", name);
        uint64_t size, o = 0;
        file_bytes(&path, NULL, &size);
        if (k == count || (uint64_t)((uint8_t *)strings - head) + names + strlen(name) + 1 > head_size)
            die("fit the NCAs into the NSP's header");
        FILE *f = os_fopen(path.os_path, OS_MODE_READ);
        if (f == NULL)
            die("open an NCA");
        while (o < size)
        {
            uint64_t n = size - o < CHUNK ? size - o : CHUNK;
            if (fread(buf, 1, n, f) != n)
                die("read an NCA");
            put(nsp, head_size + at + o, buf, n);
            o += n;
        }
        fclose(f);
        e[k].offset = at;
        e[k].size = size;
        e[k].string_table_offset = (uint32_t)names;
        strcpy(strings + names, name);
        names += strlen(name) + 1;
        at += size;
        k++;
    }
    closedir(dir);
    if (k != count)
        die("find every NCA");
    put(nsp, 0, head, head_size);
    free(buf);
    free(head);
}
