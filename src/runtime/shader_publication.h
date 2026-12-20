#pragma once

#include "o2n/config.h"
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/stat.h>

/* The publisher creates this journal before touching any active file.
   Only a confirmed absence allows loading, including an embedded fix. */
static inline bool o2n_shader_publication_ready(const char *dir)
{
    char path[O2N_PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/shaders.publish.pending", dir);
    if (n < 0 || n >= (int)sizeof(path)) {
        return false;
    }
    struct stat st;
    if (!stat(path, &st) || errno != ENOENT) {
        return false;
    }
#ifdef _WIN32
    /* UCRT also reports ENOENT when a path component is a regular file. */
    return !stat(dir, &st) && S_ISDIR(st.st_mode);
#else
    return true;
#endif
}
