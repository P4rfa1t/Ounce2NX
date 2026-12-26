#include "catalog.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PROFILE_LIMIT = 128 * 1024, LINE_LIMIT = 1024 };
static const char entry_marker[] = "# O2N-CHEATS entry ";
static const char startup_marker[] = "# O2N-CHEATS startup\n";

static char *trim(char *text)
{
    while (*text && isspace((unsigned char)*text)) {
        ++text;
    }
    size_t n = strlen(text);
    while (n && isspace((unsigned char)text[n - 1])) {
        text[--n] = '\0';
    }
    return text;
}

static int label(char *out, size_t capacity, const char *value)
{
    size_t n = strlen(value);
    if (!n || n >= capacity || *out) {
        return 0;
    }
    /* Tesla's renderer expects valid UTF-8, including for SD-provided labels. */
    for (size_t i = 0; i < n;) {
        unsigned char first = (unsigned char)value[i++];
        if (first >= 0x20 && first < 0x7f) {
            continue;
        }
        unsigned count = first >= 0xf0 && first <= 0xf4 ? 3 :
                         first >= 0xe0 && first <= 0xef ? 2 :
                         first >= 0xc2 && first <= 0xdf ? 1 : 0;
        if (!count || count > n - i) {
            return 0;
        }
        unsigned char second = (unsigned char)value[i];
        if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0) ||
            (first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90)) {
            return 0;
        }
        while (count--) {
            if (((unsigned char)value[i++] & 0xc0) != 0x80) {
                return 0;
            }
        }
    }
    memcpy(out, value, n + 1);
    return 1;
}

static int identifier(const char *value)
{
    const char allowed[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
    return *value && value[strspn(value, allowed)] == '\0';
}

static int number(const char *value, uint32_t *out)
{
    char *end;
    errno = 0;
    if (*value < '0' || *value > '9') {
        return 0;
    }
    int base = value[0] == '0' && (value[1] == 'x' || value[1] == 'X') ? 16 : 10;
    unsigned long long n = strtoull(value, &end, base);
    if (*end || errno || n > UINT32_MAX) {
        return 0;
    }
    *out = (uint32_t)n;
    return 1;
}

static int build_id(O2nCheatProfile *profile, const char *value)
{
    size_t n = strlen(value);
    if (profile->has_build_id || (n != 32 && n != 64) ||
        value[strspn(value, "0123456789abcdefABCDEF")]) {
        return 0;
    }
    for (size_t i = 0; i < n / 2; ++i) {
        char pair[] = {value[2 * i], value[2 * i + 1], 0};
        profile->build_id[i] = (unsigned char)strtoul(pair, NULL, 16);
    }
    profile->has_build_id = 1;
    return 1;
}

static int levels(O2nCheatEntry *entry, char *value)
{
    if (entry->count) {
        return 0;
    }
    do {
        if (entry->count == O2N_CHEATS_LEVELS) {
            return 0;
        }
        char *next = strchr(value, '/');
        if (next) {
            *next++ = '\0';
        }
        value = trim(value);
        for (unsigned i = 0; i < entry->count; ++i) {
            if (!strcmp(entry->levels[i].label, value)) {
                return 0;
            }
        }
        O2nCheatLevel *level = &entry->levels[entry->count++];
        if (!label(level->label, sizeof(level->label), value)) {
            return 0;
        }
        value = next;
    } while (value);
    return entry->count >= 2;
}

static const char *hex_word(const char *value, uint32_t *out)
{
    if (value[0] != '0' || (value[1] != 'x' && value[1] != 'X')) {
        return NULL;
    }
    const char *hex = value + 2;
    size_t digits = strspn(hex, "0123456789abcdefABCDEF");
    if (!digits || digits > 8 || (hex[digits] && hex[digits] != ' ' && hex[digits] != '\t')) {
        return NULL;
    }
    *out = (uint32_t)strtoul(hex, NULL, 16);
    return hex + digits;
}

static const char *site(const char *value, char module[16], uint32_t *offset)
{
    const char allowed[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    size_t n = strspn(value, allowed);
    if (!n || n >= 16 || value[n] != '+') {
        return NULL;
    }
    const char *tail = hex_word(value + n + 1, offset);
    if (!tail || (*offset & 3)) {
        return NULL;
    }
    memcpy(module, value, n);
    module[n] = '\0';
    return tail;
}

static const char *instruction(const char *value)
{
    uint32_t word;
    if (!strncmp(value, "b:", 2) || !strncmp(value, "bl:", 3)) {
        char module[16];
        return site(strchr(value, ':') + 1, module, &word);
    }
    return hex_word(value, &word);
}

static int span(const char *value, int code, char module[16], uint32_t *offset, unsigned *words)
{
    const char *tail = site(value, module, offset);
    if (!tail) {
        return 0;
    }
    if (!code) {
        uint32_t expected;
        tail = hex_word(tail + strspn(tail, " \t"), &expected);
        *words = 1;
        return tail && instruction(tail + strspn(tail, " \t"));
    }
    if (strcmp(module, "cave") || *offset >= 0x4000) {
        return 0;
    }
    *words = 0;
    while (*(tail += strspn(tail, " \t"))) {
        tail = instruction(tail);
        if (!tail || ++*words > 16) {
            return 0;
        }
    }
    return *words && *words <= (0x4000u - *offset) / 4;
}

static O2nCheatsResult append_line(char **lines, const char *key, const char *value)
{
    char module[16];
    uint32_t offset;
    unsigned words;
    if (!span(value, !strcmp(key, "code"), module, &offset, &words)) {
        return O2N_CHEATS_INVALID;
    }
    size_t used = *lines ? strlen(*lines) : 0;
    size_t added = strlen(key) + strlen(value) + 4;
    if (added > LINE_LIMIT) {
        return O2N_CHEATS_INVALID;
    }
    char *body = realloc(*lines, used + added + 1);
    if (!body) {
        return O2N_CHEATS_NO_MEMORY;
    }
    *lines = body;
    snprintf(body + used, added + 1, "%s = %s\n", key, value);
    return O2N_CHEATS_OK;
}

void o2n_cheats_free_profile(O2nCheatProfile *profile)
{
    if (profile) {
        free(profile->startup);
        for (unsigned i = 0; i < profile->count; ++i) {
            for (unsigned j = 0; j < profile->entries[i].count; ++j) {
                free(profile->entries[i].levels[j].body);
            }
        }
        memset(profile, 0, sizeof(*profile));
    }
}

static int valid_profile(const O2nCheatProfile *profile)
{
    if (!profile->name[0] || !profile->count) {
        return 0;
    }
    for (unsigned i = 0; i < profile->count; ++i) {
        const O2nCheatEntry *entry = &profile->entries[i];
        if (!entry->name[0] || entry->count < 2 || (entry->slot >= 0 && !profile->magic[0])) {
            return 0;
        }
        for (unsigned j = 0; j < i; ++j) {
            if (!strcmp(entry->id, profile->entries[j].id) ||
                (entry->slot >= 0 && entry->slot == profile->entries[j].slot)) {
                return 0;
            }
        }
        for (unsigned j = 0; j < entry->count; ++j) {
            const O2nCheatLevel *level = &entry->levels[j];
            if (level->has_value != (entry->slot >= 0) || (j && !level->body && entry->slot < 0)) {
                return 0;
            }
            for (unsigned k = 0; k < j; ++k) {
                const O2nCheatLevel *other = &entry->levels[k];
                if ((entry->slot >= 0 && level->slot_value == other->slot_value) ||
                    (level->body && other->body && !strcmp(level->body, other->body))) {
                    return 0;
                }
            }
        }
    }
    return 1;
}

static O2nCheatsResult parse(const O2nCheatsIni *ini, O2nCheatProfile *profile)
{
    if (!ini || !ini->data || ini->size > PROFILE_LIMIT || memchr(ini->data, '\0', ini->size)) {
        return O2N_CHEATS_INVALID;
    }
    const char *line = ini->data;
    const char *end = line + ini->size;
    if (ini->size >= 3 && !memcmp(line, "\xef\xbb\xbf", 3)) {
        line += 3;
    }
    O2nCheatEntry *entry = NULL;
    int selected = -1;
    while (line < end) {
        const char *nl = memchr(line, '\n', (size_t)(end - line));
        size_t n = (size_t)((nl ? nl : end) - line);
        char buffer[LINE_LIMIT];
        if (n >= sizeof(buffer)) {
            return O2N_CHEATS_INVALID;
        }
        memcpy(buffer, line, n);
        buffer[n] = '\0';
        line = nl ? nl + 1 : end;
        char *key = trim(buffer);
        if (!*key || *key == '#' || *key == ';') {
            continue;
        }
        if (*key == '[') {
            size_t size = strlen(key);
            if (size < 3 || key[size - 1] != ']' || profile->count == O2N_CHEATS_ENTRIES) {
                return O2N_CHEATS_INVALID;
            }
            key[size - 1] = '\0';
            entry = &profile->entries[profile->count++];
            if (!identifier(key + 1) || !label(entry->id, sizeof(entry->id), key + 1)) {
                return O2N_CHEATS_INVALID;
            }
            entry->slot = -1;
            selected = -1;
            continue;
        }
        char *value = strchr(key, '=');
        if (!value) {
            return O2N_CHEATS_INVALID;
        }
        *value++ = '\0';
        value = trim(value);
        key = trim(key);
        int ok = 0;
        if (!entry) {
            if (!strcmp(key, "game")) {
                ok = label(profile->name, sizeof(profile->name), value);
            } else if (!strcmp(key, "magic")) {
                ok = identifier(value) && strlen(value) >= 8 &&
                     label(profile->magic, sizeof(profile->magic), value);
            } else if (!strcmp(key, "build_id")) {
                ok = build_id(profile, value);
            } else if (!strcmp(key, "patch")) {
                O2nCheatsResult result = append_line(&profile->startup, key, value);
                if (result != O2N_CHEATS_OK) {
                    return result;
                }
                ok = 1;
            }
        } else if (!strcmp(key, "level")) {
            uint32_t index;
            ok = number(value, &index) && index < entry->count && (int)index > selected;
            if (ok) {
                selected = (int)index;
            }
        } else if (selected < 0) {
            uint32_t slot;
            if (!strcmp(key, "name")) {
                ok = label(entry->name, sizeof(entry->name), value);
            } else if (!strcmp(key, "levels")) {
                ok = levels(entry, value);
            } else if (!strcmp(key, "slot") && entry->slot < 0 &&
                       number(value, &slot) && slot < O2N_CHEATS_SLOTS) {
                entry->slot = (int)slot;
                ok = 1;
            }
        } else {
            O2nCheatLevel *level = &entry->levels[selected];
            if (!strcmp(key, "slot_val") && !level->has_value) {
                ok = number(value, &level->slot_value);
                level->has_value = ok;
            } else if (selected && (!strcmp(key, "patch") || !strcmp(key, "code"))) {
                O2nCheatsResult result = append_line(&level->body, key, value);
                if (result != O2N_CHEATS_OK) {
                    return result;
                }
                ok = 1;
            }
        }
        if (!ok) {
            return O2N_CHEATS_INVALID;
        }
    }
    return valid_profile(profile) ? O2N_CHEATS_OK : O2N_CHEATS_INVALID;
}

O2nCheatsResult o2n_cheats_parse(const O2nCheatsIni *ini, O2nCheatProfile *profile)
{
    if (!profile) {
        return O2N_CHEATS_INVALID;
    }
    memset(profile, 0, sizeof(*profile));
    O2nCheatsResult result = parse(ini, profile);
    if (result != O2N_CHEATS_OK) {
        o2n_cheats_free_profile(profile);
    }
    return result;
}

static const char *match_body(const char *pattern, const char *actual, const char *last)
{
    const char *first = actual;
    for (; *pattern && actual < last; ++pattern, ++actual) {
        if (*pattern == '\n' && *actual == '\r' && actual + 1 < last) {
            ++actual;
        }
        if (*pattern != *actual) {
            break;
        }
    }
    return *pattern ? first : actual;
}

static const char *match_levels(const O2nCheatEntry *entry, const char *first,
                                 const char *last, unsigned char *selected)
{
    const char *best = first;
    for (unsigned j = 1; j < entry->count; ++j) {
        const char *pattern = entry->levels[j].body;
        if (!pattern) {
            continue;
        }
        const char *actual = match_body(pattern, first, last);
        if (actual > best) {
            best = actual;
            *selected = (unsigned char)j;
        }
    }
    return best;
}

static int is_entry_marker(const char *first, const char *last)
{
    return (size_t)(last - first) >= sizeof(entry_marker) - 1 &&
           !memcmp(first, entry_marker, sizeof(entry_marker) - 1);
}

static int match_marked_block(const O2nCheatProfile *profile, const char *first,
                             const char *last, O2nCheatSelection found)
{
    while (first < last) {
        if (!is_entry_marker(first, last)) {
            return 0;
        }
        const char *id = first + sizeof(entry_marker) - 1;
        const char *nl = memchr(id, '\n', (size_t)(last - id));
        if (!nl) {
            return 0;
        }
        size_t length = (size_t)(nl - id);
        if (length && nl[-1] == '\r') {
            --length;
        }
        unsigned i = 0;
        while (i < profile->count && (strlen(profile->entries[i].id) != length ||
                                      memcmp(profile->entries[i].id, id, length))) {
            ++i;
        }
        if (i == profile->count || found[i]) {
            return 0;
        }
        first = match_levels(&profile->entries[i], nl + 1, last, &found[i]);
        if (!found[i]) {
            return 0;
        }
    }
    return 1;
}

O2nCheatsResult o2n_cheats_load_block(const O2nCheatProfile *profile, const O2nCheatsIni *ini,
                                     O2nCheatSelection selection)
{
    if (!profile || !selection) {
        return O2N_CHEATS_INVALID;
    }
    memset(selection, 0, sizeof(O2nCheatSelection));
    size_t start, end;
    O2nCheatsResult result = o2n_cheats_block(ini, &start, &end);
    if (result != O2N_CHEATS_OK || start == end) {
        return result;
    }

    const char *first = memchr(ini->data + start, '\n', end - start);
    if (!first) {
        return O2N_CHEATS_INVALID;
    }
    ++first;
    const char *last = ini->data + end;
    if (last[-1] == '\n') {
        --last;
    }
    while (last > first && last[-1] != '\n') {
        --last;
    }
    O2nCheatSelection found = {0};
    if (profile->startup) {
        const char *body = match_body(startup_marker, first, last);
        const char *entries = match_body(profile->startup, body, last);
        if (body == first || entries == body || !match_marked_block(profile, entries, last, found)) {
            return O2N_CHEATS_CONFLICT;
        }
    } else if (is_entry_marker(first, last)) {
        if (!match_marked_block(profile, first, last, found)) {
            return O2N_CHEATS_CONFLICT;
        }
    } else {
        /* Legacy blocks contain only patch and code lines. */
        for (unsigned i = 0; i < profile->count && first < last; ++i) {
            first = match_levels(&profile->entries[i], first, last, &found[i]);
        }
        if (first != last) {
            return O2N_CHEATS_CONFLICT;
        }
    }
    memcpy(selection, found, sizeof(found));
    return O2N_CHEATS_OK;
}

static O2nCheatsResult copy_patches(const O2nCheatsIni *ini, char *body, size_t *used,
                                   const char *line)
{
    while (*line) {
        const char *nl = strchr(line, '\n');
        char module[16], value[LINE_LIMIT];
        uint32_t offset;
        unsigned words;
        if (!nl || nl - line < 7 || (size_t)(nl - line) >= sizeof(value)) {
            return O2N_CHEATS_INVALID;
        }
        int code = !strncmp(line, "code = ", 7);
        size_t prefix = code ? 7 : 8;
        size_t n = (size_t)(nl - line);
        if (n < prefix) {
            return O2N_CHEATS_INVALID;
        }
        memcpy(value, line + prefix, n - prefix);
        value[n - prefix] = '\0';
        if (!span(value, code, module, &offset, &words)) {
            return O2N_CHEATS_INVALID;
        }
        O2nCheatsIni prior = {body, *used};
        for (unsigned j = 0; j < words; ++j) {
            unsigned long address = offset + 4u * j;
            if (o2n_cheats_conflict(ini, module, address) ||
                o2n_cheats_conflict(&prior, module, address)) {
                return O2N_CHEATS_CONFLICT;
            }
        }
        memcpy(body + *used, line, n + 1);
        *used += n + 1;
        body[*used] = '\0';
        line = nl + 1;
    }
    return O2N_CHEATS_OK;
}

O2nCheatsResult o2n_cheats_set_block(const O2nCheatProfile *profile, const O2nCheatSelection selection,
                                    const O2nCheatsIni *ini, O2nCheatsIni *out)
{
    if (!profile || !out || ini == out) {
        return O2N_CHEATS_INVALID;
    }
    if (!selection) {
        return o2n_cheats_edit(ini, "", out);
    }
    *out = (O2nCheatsIni){0};
    size_t start, end;
    O2nCheatsResult result = o2n_cheats_block(ini, &start, &end);
    if (result != O2N_CHEATS_OK) {
        return result;
    }
    size_t capacity = 1;
    if (profile->startup) {
        capacity += sizeof(startup_marker) - 1 + strlen(profile->startup);
    }
    for (unsigned i = 0; i < profile->count; ++i) {
        const O2nCheatEntry *entry = &profile->entries[i];
        if (selection[i] >= entry->count || (selection[i] && !entry->levels[selection[i]].body)) {
            return O2N_CHEATS_INVALID;
        }
        if (selection[i]) {
            capacity += sizeof(entry_marker) + strlen(entry->id) +
                        strlen(entry->levels[selection[i]].body);
        }
    }
    char *body = malloc(capacity);
    if (!body) {
        return O2N_CHEATS_NO_MEMORY;
    }
    size_t used = 0;
    body[0] = '\0';
    if (profile->startup) {
        used = sizeof(startup_marker) - 1;
        memcpy(body, startup_marker, used + 1);
        result = copy_patches(ini, body, &used, profile->startup);
    }
    for (unsigned i = 0; i < profile->count && result == O2N_CHEATS_OK; ++i) {
        if (!selection[i]) {
            continue;
        }
        const char *id = profile->entries[i].id;
        size_t marker_size = sizeof(entry_marker) - 1;
        size_t id_size = strlen(id);
        memcpy(body + used, entry_marker, marker_size);
        used += marker_size;
        memcpy(body + used, id, id_size);
        used += id_size;
        body[used++] = '\n';
        body[used] = '\0';
        result = copy_patches(ini, body, &used, profile->entries[i].levels[selection[i]].body);
    }
    if (result == O2N_CHEATS_OK) {
        result = o2n_cheats_edit(ini, body, out);
    }
    free(body);
    return result;
}

size_t o2n_cheats_match_control(const O2nCheatProfile *profile, const void *data, size_t size)
{
    if (!profile || !profile->magic[0] || !data || size < O2N_CHEATS_CONTROL_HEADER) {
        return 0;
    }
    const unsigned char *bytes = data;
    unsigned slots = bytes[20];
    if (memcmp(bytes, profile->magic, O2N_CHEATS_MAGIC) || memcmp(bytes + 16, "O2N1", 4) ||
        bytes[21] || bytes[22] || bytes[23] || !slots || slots > O2N_CHEATS_SLOTS ||
        size < O2N_CHEATS_CONTROL_HEADER + 4u * slots) {
        return 0;
    }
    int found_slot = 0;
    for (unsigned i = 0; i < profile->count; ++i) {
        int slot = profile->entries[i].slot;
        if (slot >= (int)slots) {
            return 0;
        }
        found_slot |= slot >= 0;
    }
    return found_slot ? O2N_CHEATS_CONTROL_HEADER + 4u * slots : 0;
}

int o2n_cheats_slot_address(const O2nCheatProfile *profile, unsigned entry,
                            uint64_t address, size_t size, uint64_t *slot_address)
{
    if (!profile || entry >= profile->count || !slot_address || (address & 3) ||
        address > UINT64_MAX - size) {
        return 0;
    }
    int slot = profile->entries[entry].slot;
    if (slot < 0 || slot >= O2N_CHEATS_SLOTS) {
        return 0;
    }
    unsigned offset = O2N_CHEATS_CONTROL_HEADER + 4u * (unsigned)slot;
    if (size < offset + 4) {
        return 0;
    }
    *slot_address = address + offset;
    return 1;
}
