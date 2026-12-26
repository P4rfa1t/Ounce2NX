#define _POSIX_C_SOURCE 200809L

#include "storage.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#endif

enum { PATH_CAPACITY = 384, CONFIG_LIMIT = 64, TOTAL_INI_LIMIT = 2 * 1024 * 1024 };

typedef struct {
    char path[PATH_CAPACITY];
    O2nCheatsIni old;
    O2nCheatsIni edited;
    char temporary[PATH_CAPACITY + 32];
    int published;
} Config;

static int folder_name(const char *name)
{
    if (!name || !*name || name[0] == '.') {
        return 0;
    }
    size_t size = strlen(name);
    if (size >= O2N_CHEATS_FOLDER || name[size - 1] == '.' || name[size - 1] == ' ') {
        return 0;
    }
    for (size_t i = 0; i < size; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7f || strchr("<>:\"/\\|?*", c)) {
            return 0;
        }
    }
    return 1;
}

static int game_path(char *out, const char *root, const char *folder)
{
    if (!root || !*root || !folder_name(folder)) {
        return 0;
    }
    int n = snprintf(out, PATH_CAPACITY, "%s/games/%s", root, folder);
    return n >= 0 && n < PATH_CAPACITY;
}

static int join(char *out, const char *parent, const char *child)
{
    int n = snprintf(out, PATH_CAPACITY, "%s/%s", parent, child);
    return n >= 0 && n < PATH_CAPACITY;
}

static int regular_file(const char *path)
{
    struct stat st;
    if (stat(path, &st) == 0) {
        return S_ISREG(st.st_mode) ? 1 : -1;
    }
    return errno == ENOENT ? 0 : -1;
}

static int directory_error(void)
{
#ifdef __SWITCH__
    /* libnx fsdev uses ENOENT when a directory iterator reaches its end. */
    return errno != 0 && errno != ENOENT;
#else
    return errno != 0;
#endif
}

static O2nCheatsResult read_regular(const char *path, O2nCheatsIni *ini)
{
    int exists = regular_file(path);
    *ini = (O2nCheatsIni){0};
    return exists > 0 ? o2n_cheats_read(path, ini) :
           exists < 0 ? O2N_CHEATS_IO : O2N_CHEATS_MISSING;
}

static O2nCheatsResult read_profile(const char *root, const char *folder, O2nCheatsIni *ini)
{
    char game[PATH_CAPACITY], path[PATH_CAPACITY];
    if (!game_path(game, root, folder) || !join(path, game, "cheats.ini")) {
        return O2N_CHEATS_INVALID;
    }
    O2nCheatsResult result = read_regular(path, ini);
    if (result != O2N_CHEATS_MISSING) {
        return result;
    }
    int n = snprintf(path, sizeof(path), "%s/cheats/%s.ini", root, folder);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        return O2N_CHEATS_INVALID;
    }
    return read_regular(path, ini);
}

O2nCheatsResult o2n_cheats_open(const char *root, const char *folder, O2nCheatProfile *profile)
{
    if (!profile) {
        return O2N_CHEATS_INVALID;
    }
    memset(profile, 0, sizeof(*profile));
    O2nCheatsIni ini;
    O2nCheatsResult result = read_profile(root, folder, &ini);
    if (result == O2N_CHEATS_OK) {
        result = o2n_cheats_parse(&ini, profile);
        free(ini.data);
    }
    return result;
}

static int compare_games(const void *a, const void *b)
{
    const O2nCheatGame *left = a, *right = b;
    int cmp = strcmp(left->name, right->name);
    return cmp ? cmp : strcmp(left->folder, right->folder);
}

O2nCheatsResult o2n_cheats_discover(const char *root, O2nCheatCatalog *catalog)
{
    if (!catalog || !root || !*root) {
        return O2N_CHEATS_INVALID;
    }
    memset(catalog, 0, sizeof(*catalog));
    char path[PATH_CAPACITY];
    if (!join(path, root, "games")) {
        return O2N_CHEATS_INVALID;
    }
    DIR *dir = opendir(path);
    if (!dir) {
        return errno == ENOENT ? O2N_CHEATS_OK : O2N_CHEATS_IO;
    }
    O2nCheatProfile *profile = malloc(sizeof(*profile));
    if (!profile) {
        closedir(dir);
        return O2N_CHEATS_NO_MEMORY;
    }
    O2nCheatsResult result = O2N_CHEATS_OK;
    for (;;) {
        errno = 0;
        const struct dirent *item = readdir(dir);
        if (!item) {
            if (directory_error()) {
                result = O2N_CHEATS_IO;
            }
            break;
        }
        char game[PATH_CAPACITY];
        struct stat st;
        if (!game_path(game, root, item->d_name) || stat(game, &st) || !S_ISDIR(st.st_mode)) {
            continue;
        }
        O2nCheatsResult loaded = o2n_cheats_open(root, item->d_name, profile);
        if (loaded == O2N_CHEATS_MISSING) {
            continue;
        }
        if (loaded != O2N_CHEATS_OK || catalog->count == O2N_CHEATS_GAMES) {
            ++catalog->skipped;
        } else {
            O2nCheatGame *row = &catalog->games[catalog->count++];
            strcpy(row->folder, item->d_name);
            strcpy(row->name, profile->name);
        }
        o2n_cheats_free_profile(profile);
    }
    free(profile);
    if (closedir(dir)) {
        result = O2N_CHEATS_IO;
    }
    qsort(catalog->games, catalog->count, sizeof(catalog->games[0]), compare_games);
    return result;
}

static int backup_name(const char *path, char *out, size_t size)
{
    int n = snprintf(out, size, "%s.o2n-cheats.bak", path);
    return n >= 0 && (size_t)n < size;
}

static O2nCheatsResult read_config(const char *path, O2nCheatsIni *out)
{
    O2nCheatsResult result = read_regular(path, out);
    if (result != O2N_CHEATS_MISSING) {
        return result;
    }
    char backup[PATH_CAPACITY + 32];
    if (!backup_name(path, backup, sizeof(backup))) {
        return O2N_CHEATS_INVALID;
    }
    int exists = regular_file(backup);
    if (exists < 0 || (exists && rename(backup, path) != 0)) {
        return O2N_CHEATS_IO;
    }
    return exists ? read_regular(path, out) : result;
}

static O2nCheatsResult list_configs(const char *game, Config *files, unsigned *count,
                                   char active[PATH_CAPACITY])
{
    char updates[PATH_CAPACITY];
    *count = 1;
    if (!join(files[0].path, game, "game.ini") || !join(updates, game, "updates")) {
        return O2N_CHEATS_INVALID;
    }
    active[0] = '\0';
    DIR *dir = opendir(updates);
    if (!dir) {
        return errno == ENOENT ? O2N_CHEATS_OK : O2N_CHEATS_IO;
    }
    O2nCheatsResult result = O2N_CHEATS_OK;
    unsigned long highest = 0;
    for (;;) {
        errno = 0;
        const struct dirent *item = readdir(dir);
        if (!item) {
            if (directory_error()) {
                result = O2N_CHEATS_IO;
            }
            break;
        }
        if (item->d_name[0] == '.') {
            continue;
        }
        char folder[PATH_CAPACITY], path[PATH_CAPACITY], backup[PATH_CAPACITY + 32];
        struct stat st;
        if (!join(folder, updates, item->d_name)) {
            result = O2N_CHEATS_INVALID;
            break;
        }
        if (stat(folder, &st) != 0) {
            result = O2N_CHEATS_IO;
            break;
        }
        if (!S_ISDIR(st.st_mode)) {
            continue;
        }
        if (!join(path, folder, "game.ini") || !backup_name(path, backup, sizeof(backup))) {
            result = O2N_CHEATS_INVALID;
            break;
        }
        int exists = regular_file(path);
        if (!exists) {
            exists = regular_file(backup);
        }
        if (exists < 0 || (exists && *count == CONFIG_LIMIT)) {
            result = exists < 0 ? O2N_CHEATS_IO : O2N_CHEATS_INVALID;
            break;
        }
        if (exists) {
            strcpy(files[(*count)++].path, path);
        }
        if (!item->d_name[strspn(item->d_name, "0123456789")]) {
            errno = 0;
            unsigned long version = strtoul(item->d_name, NULL, 10);
            if (!errno && version <= UINT32_MAX && (!*active || version > highest) &&
                join(path, folder, "exefs/main")) {
                int main_exists = regular_file(path);
                if (main_exists < 0) {
                    result = O2N_CHEATS_IO;
                    break;
                }
                if (main_exists) {
                    highest = version;
                    strcpy(active, path);
                }
            }
        }
    }
    if (closedir(dir)) {
        result = O2N_CHEATS_IO;
    }
    return result;
}

static O2nCheatsResult check_build(const char *game, char active[PATH_CAPACITY],
                                   const O2nCheatProfile *profile)
{
    if (!*active) {
        if (!join(active, game, "base/exefs/main")) {
            return O2N_CHEATS_INVALID;
        }
        if (!regular_file(active) && !join(active, game, "exefs/main")) {
            return O2N_CHEATS_INVALID;
        }
    }
    FILE *file = fopen(active, "rb");
    if (!file) {
        return O2N_CHEATS_IO;
    }
    unsigned char header[0x100];
    int complete = fread(header, 1, sizeof(header), file) == sizeof(header);
    int failed = ferror(file);
    if (fclose(file) != 0 || failed) {
        return O2N_CHEATS_IO;
    }
    return complete && !memcmp(header, "NSO0", 4) &&
           !memcmp(header + 0x40, profile->build_id, sizeof(profile->build_id))
           ? O2N_CHEATS_OK : O2N_CHEATS_INVALID;
}

O2nCheatsResult o2n_cheats_load_sd(const char *root, const char *folder, const O2nCheatProfile *profile,
                                  O2nCheatSelection selection, int *different)
{
    char game[PATH_CAPACITY], active[PATH_CAPACITY];
    if (!profile || !selection || !different || !game_path(game, root, folder)) {
        return O2N_CHEATS_INVALID;
    }
    memset(selection, 0, sizeof(O2nCheatSelection));
    *different = 0;
    Config *files = calloc(CONFIG_LIMIT, sizeof(*files));
    if (!files) {
        return O2N_CHEATS_NO_MEMORY;
    }
    unsigned count;
    O2nCheatsResult result = list_configs(game, files, &count, active);
    for (unsigned i = 0; i < count && result == O2N_CHEATS_OK; ++i) {
        O2nCheatsIni ini;
        result = read_config(files[i].path, &ini);
        if (result == O2N_CHEATS_OK) {
            O2nCheatSelection current;
            result = o2n_cheats_load_block(profile, &ini, current);
            if (result == O2N_CHEATS_OK) {
                if (i == 0) {
                    memcpy(selection, current, sizeof(current));
                } else {
                    *different |= memcmp(selection, current, sizeof(current)) != 0;
                }
            }
        }
        free(ini.data);
    }
    free(files);
    return result;
}

static int flush_fd(int fd)
{
#ifdef _WIN32
    return _commit(fd);
#else
    return fsync(fd);
#endif
}

static O2nCheatsResult stage(Config *config, const O2nCheatsIni *ini)
{
    int n = snprintf(config->temporary, sizeof(config->temporary),
                     "%s.o2n-cheats.XXXXXX", config->path);
    if (n < 0 || (size_t)n >= sizeof(config->temporary)) {
        config->temporary[0] = '\0';
        return O2N_CHEATS_INVALID;
    }
    int fd = mkstemp(config->temporary);
    if (fd < 0) {
        config->temporary[0] = '\0';
        return O2N_CHEATS_IO;
    }
    FILE *file = fdopen(fd, "wb");
    if (!file) {
        close(fd);
        return O2N_CHEATS_IO;
    }
    int ok = fwrite(ini->data, 1, ini->size, file) == ini->size &&
             fflush(file) == 0 && flush_fd(fd) == 0;
    return fclose(file) == 0 && ok ? O2N_CHEATS_OK : O2N_CHEATS_IO;
}

static int same_contents(const char *path, const O2nCheatsIni *expected)
{
    O2nCheatsIni current;
    if (o2n_cheats_read(path, &current) != O2N_CHEATS_OK) {
        return 0;
    }
    int same = current.size == expected->size &&
               memcmp(current.data, expected->data, expected->size) == 0;
    free(current.data);
    return same;
}

static O2nCheatsResult publish(Config *config, int *recovery_needed)
{
    if (rename(config->temporary, config->path) != 0) {
        if (errno != EEXIST) {
            return O2N_CHEATS_IO;
        }
        /* Some SD drivers reject rename over an existing file. Park it first. */
        char backup[PATH_CAPACITY + 32];
        if (!backup_name(config->path, backup, sizeof(backup)) ||
            regular_file(backup) != 0 || rename(config->path, backup) != 0) {
            return O2N_CHEATS_IO;
        }
        if (rename(config->temporary, config->path) != 0) {
            if (rename(backup, config->path) != 0) {
                *recovery_needed = 1;
            }
            return O2N_CHEATS_IO;
        }
        if (remove(backup) != 0) {
            *recovery_needed = 1;
        }
    }
    config->temporary[0] = '\0';
    return O2N_CHEATS_OK;
}


O2nCheatsResult o2n_cheats_save_sd(const char *root, const char *folder, const O2nCheatProfile *profile,
                                  const O2nCheatSelection selection, int *recovery_needed)
{
    char game[PATH_CAPACITY], active[PATH_CAPACITY];
    if (!profile || !recovery_needed || !game_path(game, root, folder)) {
        return O2N_CHEATS_INVALID;
    }
    *recovery_needed = 0;
    Config *files = calloc(CONFIG_LIMIT, sizeof(*files));
    if (!files) {
        return O2N_CHEATS_NO_MEMORY;
    }
    unsigned count;
    int enabled = selection && profile->startup;
    for (unsigned i = 0; selection && i < profile->count && !enabled; ++i) {
        enabled = selection[i] != 0;
    }
    O2nCheatsResult result = list_configs(game, files, &count, active);
    if (result == O2N_CHEATS_OK && enabled && profile->has_build_id) {
        result = check_build(game, active, profile);
    }
    size_t total = 0;
    for (unsigned i = 0; i < count && result == O2N_CHEATS_OK; ++i) {
        Config *file = &files[i];
        result = read_config(file->path, &file->old);
        if (result == O2N_CHEATS_OK && enabled) {
            O2nCheatSelection existing;
            result = o2n_cheats_load_block(profile, &file->old, existing);
        }
        if (result == O2N_CHEATS_OK) {
            result = o2n_cheats_set_block(profile, selection, &file->old, &file->edited);
        }
        if (result == O2N_CHEATS_OK) {
            total += file->old.size + file->edited.size;
            if (total > TOTAL_INI_LIMIT) {
                result = O2N_CHEATS_INVALID;
            } else if (file->old.size != file->edited.size ||
                       memcmp(file->old.data, file->edited.data, file->old.size) != 0) {
                result = stage(file, &file->edited);
            }
        }
    }
    for (unsigned i = 0; i < count && result == O2N_CHEATS_OK; ++i) {
        Config *file = &files[i];
        if (!same_contents(file->path, &file->old)) {
            result = O2N_CHEATS_CONFLICT;
        } else if (*file->temporary) {
            result = publish(file, recovery_needed);
            file->published = result == O2N_CHEATS_OK;
        }
    }
    for (unsigned i = count; i > 0; --i) {
        Config *file = &files[i - 1];
        if (result != O2N_CHEATS_OK && file->published &&
            (!same_contents(file->path, &file->edited) ||
             stage(file, &file->old) != O2N_CHEATS_OK ||
             publish(file, recovery_needed) != O2N_CHEATS_OK)) {
            *recovery_needed = 1;
        }
        if (*file->temporary) {
            remove(file->temporary);
        }
        free(file->old.data);
        free(file->edited.data);
    }
    free(files);
    return result;
}

const char *o2n_cheats_error_text(O2nCheatsResult result)
{
    switch (result) {
        case O2N_CHEATS_OK: return "保存成功，下次启动游戏生效。";
        case O2N_CHEATS_MISSING: return "未找到 game.ini 或 cheats.ini。";
        case O2N_CHEATS_INVALID: return "配置无效或游戏版本不匹配。";
        case O2N_CHEATS_CONFLICT: return "配置已变更、区块未知或补丁地址冲突。";
        case O2N_CHEATS_NO_MEMORY: return "内存不足。";
        case O2N_CHEATS_IO: return "SD 卡读写失败。";
    }
    return "无法处理配置。";
}
