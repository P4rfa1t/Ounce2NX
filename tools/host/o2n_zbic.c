/* SPDX-License-Identifier: GPL-2.0-only */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "zstd.h"

static int read_size(const char *arg, size_t *size)
{
    char *end;
    if (*arg < '0' || *arg > '9') {
        return 0;
    }
    errno = 0;
    unsigned long long value = strtoull(arg, &end, 10);
    if (errno || *end || value > 0x80000000ULL) {
        return 0;
    }
    *size = (size_t)value;
    return 1;
}

static int decode(const void *src, size_t stored, void *dst, size_t expected)
{
    if (memcmp(src, "ZBIC", 4) != 0) {
        fputs("o2n-zbic: missing ZBIC signature\n", stderr);
        return 1;
    }
    size_t frame = ZSTD_findFrameCompressedSize(src, stored);
    if (ZSTD_isError(frame)) {
        fprintf(stderr, "o2n-zbic: %s\n", ZSTD_getErrorName(frame));
        return 1;
    }
    if (frame != stored) {
        fputs("o2n-zbic: trailing bytes after the ZBIC frame\n", stderr);
        return 1;
    }

    size_t decoded = ZSTD_decompress(dst, expected, src, stored);
    if (ZSTD_isError(decoded)) {
        fprintf(stderr, "o2n-zbic: %s\n", ZSTD_getErrorName(decoded));
        return 1;
    }
    if (decoded != expected) {
        fprintf(stderr, "o2n-zbic: decoded size mismatch (%zu of %zu bytes)\n", decoded, expected);
        return 1;
    }
    if (fwrite(dst, 1, decoded, stdout) != decoded || fflush(stdout) != 0) {
        fputs("o2n-zbic: could not write decoded segment\n", stderr);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    size_t expected, stored;
    if (argc != 3 || !read_size(argv[1], &expected) || !read_size(argv[2], &stored) || stored < 4) {
        fputs("usage: o2n-zbic <decoded-size> <frame-size> < frame > segment\n", stderr);
        return 2;
    }
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) < 0 || _setmode(_fileno(stdout), _O_BINARY) < 0) {
        fputs("o2n-zbic: could not set binary I/O mode\n", stderr);
        return 1;
    }
#endif
    void *src = malloc(stored);
    /* Zstd still has to validate an empty frame. Give it a valid pointer with zero capacity. */
    void *dst = malloc(expected ? expected : 1);
    int result = 1;
    if (!src || !dst) {
        fputs("o2n-zbic: could not allocate segment buffers\n", stderr);
    } else if (fread(src, 1, stored, stdin) != stored || fgetc(stdin) != EOF || ferror(stdin)) {
        fputs("o2n-zbic: input does not match the frame size\n", stderr);
    } else {
        result = decode(src, stored, dst, expected);
    }
    free(dst);
    free(src);
    return result;
}
