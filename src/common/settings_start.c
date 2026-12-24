/* The settings app's start and packed games (include/o2n/settings_start.h). */
#include "o2n/settings_start.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "o2n/packed.h"
#include "o2n/remove.h"

void o2n_settings_start(int argc, char *const argv[], O2nSettingsStart *out)
{
    memset(out, 0, sizeof(*out));
    for (int k = 1; k < argc; k++) {
        if (!argv[k] || strcmp(argv[k], "--title") != 0) {
            continue;
        }
        out->title = true;
        const char *folder = k + 1 < argc ? argv[k + 1] : NULL;
        /* A name that is not a plain folder name opens no game: the app
           shows every game, and leaving it still starts the title's. */
        if (folder && o2n_remove_folder_ok(folder)) {
            snprintf(out->folder, sizeof(out->folder), "%s", folder);
        }
        return;
    }
}

bool o2n_settings_packed(const char *root, const char *folder)
{
    char path[O2N_PATH_MAX];
    struct stat st;
    if (!root || !o2n_remove_folder_ok(folder)) {
        return false;
    }
    int n = snprintf(path, sizeof(path), "%s/games/%s/" O2N_PACKED_NAME, root, folder);
    return n > 0 && (size_t)n < sizeof(path) && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}
