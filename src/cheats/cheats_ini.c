#include "cheats_ini.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define O2N_CHEATS_INI_LIMIT (1024u * 1024u)

static const char begin_marker[] = "# BEGIN O2N-CHEATS";
static const char end_marker[] = "# END O2N-CHEATS";

static size_t bom_size(const O2nCheatsIni *ini)
{
    return ini->size >= 3 && memcmp(ini->data, "\xef\xbb\xbf", 3) == 0 ? 3 : 0;
}

O2nCheatsResult o2n_cheats_read(const char *path, O2nCheatsIni *out)
{
    if (!out) {
        return O2N_CHEATS_INVALID;
    }
    *out = (O2nCheatsIni){0};
    if (!path || !*path) {
        return O2N_CHEATS_INVALID;
    }
    FILE *file = fopen(path, "rb");
    if (!file) {
        return errno == ENOENT ? O2N_CHEATS_MISSING : O2N_CHEATS_IO;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return O2N_CHEATS_IO;
    }
    long length = ftell(file);
    if (length < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return O2N_CHEATS_IO;
    }
    if ((unsigned long)length > O2N_CHEATS_INI_LIMIT) {
        fclose(file);
        return O2N_CHEATS_INVALID;
    }
    size_t size = (size_t)length;
    char *data = malloc(size + 1);
    if (!data) {
        fclose(file);
        return O2N_CHEATS_NO_MEMORY;
    }
    int complete = fread(data, 1, size, file) == size && fgetc(file) == EOF && !ferror(file);
    if (fclose(file) != 0 || !complete) {
        free(data);
        return O2N_CHEATS_IO;
    }
    if (memchr(data, '\0', size)) {
        free(data);
        return O2N_CHEATS_INVALID;
    }
    data[size] = '\0';
    *out = (O2nCheatsIni){data, size};
    return O2N_CHEATS_OK;
}

static const char *skip_space(const char *start, const char *end)
{
    while (start < end && (*start == ' ' || *start == '\t')) {
        ++start;
    }
    return start;
}

static int starts_with(const char *start, const char *end, const char *word)
{
    size_t n = strlen(word);
    return (size_t)(end - start) >= n && memcmp(start, word, n) == 0;
}

static int marker(const char *start, const char *end, const char *word)
{
    return starts_with(start, end, word) && skip_space(start + strlen(word), end) == end;
}

static const char *line_end(const char *start, const char *end)
{
    const char *nl = memchr(start, '\n', (size_t)(end - start));
    return nl ? nl : end;
}

static const char *value_for(const char *start, const char *end, const char *key)
{
    start = skip_space(start, end);
    if (!starts_with(start, end, key)) {
        return NULL;
    }
    start = skip_space(start + strlen(key), end);
    return start < end && *start == '=' ? skip_space(start + 1, end) : NULL;
}

O2nCheatsResult o2n_cheats_block(const O2nCheatsIni *ini, size_t *start, size_t *end)
{
    if (!ini || !ini->data || ini->size > O2N_CHEATS_INI_LIMIT || !start || !end ||
        start == end || memchr(ini->data, '\0', ini->size)) {
        return O2N_CHEATS_INVALID;
    }
    *start = *end = bom_size(ini);
    int opened = 0;
    int closed = 0;
    const char *limit = ini->data + ini->size;
    for (const char *line = ini->data + *start; line < limit;) {
        const char *nl = line_end(line, limit);
        const char *next = nl < limit ? nl + 1 : limit;
        const char *tail = nl > line && nl[-1] == '\r' ? nl - 1 : nl;
        const char *word = skip_space(line, tail);
        if (marker(word, tail, begin_marker)) {
            if (opened) {
                return O2N_CHEATS_INVALID;
            }
            *start = (size_t)(line - ini->data);
            opened = 1;
        } else if (marker(word, tail, end_marker)) {
            if (!opened || closed) {
                return O2N_CHEATS_INVALID;
            }
            *end = (size_t)(next - ini->data);
            closed = 1;
        } else if (opened && !closed && word < tail &&
                   *word != '#' && *word != ';' &&
                   !value_for(word, tail, "patch") && !value_for(word, tail, "code")) {
            return O2N_CHEATS_INVALID;
        }
        line = next;
    }
    return opened == closed ? O2N_CHEATS_OK : O2N_CHEATS_INVALID;
}

O2nCheatsResult o2n_cheats_edit(const O2nCheatsIni *ini, const char *body, O2nCheatsIni *out)
{
    if (!out || ini == out) {
        return O2N_CHEATS_INVALID;
    }
    *out = (O2nCheatsIni){0};
    if (!body) {
        return O2N_CHEATS_INVALID;
    }
    size_t start, end;
    O2nCheatsResult result = o2n_cheats_block(ini, &start, &end);
    if (result != O2N_CHEATS_OK) {
        return result;
    }
    size_t body_size = strlen(body);
    size_t size = ini->size - (end - start);
    size_t overhead = sizeof(begin_marker) + sizeof(end_marker);
    if (body_size && (body_size > O2N_CHEATS_INI_LIMIT - overhead ||
                      size > O2N_CHEATS_INI_LIMIT - overhead - body_size ||
                      body[body_size - 1] != '\n')) {
        return O2N_CHEATS_INVALID;
    }
    if (body_size) {
        size += overhead + body_size;
    }
    char *data = malloc(size + 1);
    if (!data) {
        return O2N_CHEATS_NO_MEMORY;
    }
    memcpy(data, ini->data, start);
    char *tail = data + start;
    if (body_size) {
        memcpy(tail, begin_marker, sizeof(begin_marker) - 1);
        tail += sizeof(begin_marker) - 1;
        *tail++ = '\n';
        memcpy(tail, body, body_size);
        tail += body_size;
        memcpy(tail, end_marker, sizeof(end_marker) - 1);
        tail += sizeof(end_marker) - 1;
        *tail++ = '\n';
        /* Validate the generated block independently of the surrounding file. */
        O2nCheatsIni block = {data + start, (size_t)(tail - data) - start};
        size_t left, right;
        if (o2n_cheats_block(&block, &left, &right) != O2N_CHEATS_OK ||
            left != 0 || right != block.size) {
            free(data);
            return O2N_CHEATS_INVALID;
        }
    }
    memcpy(tail, ini->data + end, ini->size - end);
    data[size] = '\0';
    *out = (O2nCheatsIni){data, size};
    return O2N_CHEATS_OK;
}

int o2n_cheats_conflict(const O2nCheatsIni *ini, const char *module, unsigned long offset)
{
    size_t start, end;
    if (!module || o2n_cheats_block(ini, &start, &end) != O2N_CHEATS_OK) {
        return 1;
    }
    const char *limit = ini->data + ini->size;
    for (const char *line = ini->data + bom_size(ini); line < limit;) {
        if (start != end && line == ini->data + start) {
            line = ini->data + end;
            continue;
        }
        const char *nl = line_end(line, limit);
        const char *value = value_for(line, nl, "patch");
        const char *code = value_for(line, nl, "code");
        if (!value) {
            value = value_for(line, nl, "probe");
        }
        if (!value) {
            value = value_for(line, nl, "game_log");
        }
        if (!value) {
            value = value_for(line, nl, "present_gate");
        }
        if (!value) {
            value = value_for(line, nl, "scene_size");
        }
        if (!value) {
            value = code;
        }
        if (value && value < nl && *value == '@') {
            while (value < nl && !isspace((unsigned char)*value)) {
                ++value;
            }
            value = skip_space(value, nl);
        }
        size_t module_len = strlen(module);
        if (value && starts_with(value, nl, module) &&
            (size_t)(nl - value) > module_len + 1 && value[module_len] == '+') {
            char number[32];
            size_t length = 0;
            value += module_len + 1;
            while (value + length < nl && !isspace((unsigned char)value[length]) &&
                   length < sizeof(number) - 1) {
                ++length;
            }
            number[length] = '\0';
            memcpy(number, value, length);
            char *rest;
            errno = 0;
            unsigned long existing = strtoul(number, &rest, 0);
            if (!errno && rest != number && !*rest && existing <= offset) {
                if (!code && existing == offset) {
                    return 1;
                }
                const char *token = skip_space(value + length, nl);
                for (unsigned long i = 0; code && token < nl && *token != '#' &&
                                          *token != ';' && !isspace((unsigned char)*token); ++i) {
                    if ((offset - existing) / 4 == i) {
                        return 1;
                    }
                    while (token < nl && !isspace((unsigned char)*token)) {
                        ++token;
                    }
                    token = skip_space(token, nl);
                }
            }
        }
        line = nl < limit ? nl + 1 : limit;
    }
    return 0;
}
