#include <switch.h>

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "o2n/boot.h"
#include "o2n/config.h"
#include "o2n/gfx.h"
#include "o2n/dumpmode.h"
#include "o2n/loader.h"
#include "o2n/log.h"
#include "o2n/util.h"
#include "o2n/version.h"
#include "title.h"

/*
 * Main of a game's installed title. It boots into the game, like the game's
 * own title would. The title finds its game files on the SD card through
 * games/<folder>/game.ini, which names this title's program ID. With
 * start_screen on in the game's settings (the default) it first shows its
 * start screen for a moment: + or - there opens the settings app inside the
 * title, which then restarts and boots the game. The screen is used
 * otherwise only to report a boot that could not start.
 *
 * A packed title (o2n/packed.h) carries the game's files in its own RomFS.
 * It installs game.ini and the settings app on the SD card when they are
 * missing or older, and boots the game from its RomFS with the card
 * folder's settings.
 */

extern uint64_t g_o2n_launcher_tid;
extern uint64_t g_o2n_self_start, g_o2n_self_end;

static bool g_console_up;

static void print_line(const char *line, size_t len)
{
    if (!g_console_up) {
        return;
    }
    printf("%.*s\n", (int)(len > 79 ? 79 : len), line);
    consoleUpdate(NULL);
}

static void release_display(void)
{
    if (g_console_up) {
        consoleExit(NULL);
        g_console_up = false;
    }
}

/* Shows a message and waits for a button; the title then closes normally. */
void o2n_title_message(const char *title, const char *text, const char *log)
{
    if (!g_console_up) {
        if (!o2n_gfx_ensure_boot_window()) {
            return;
        }
        consoleInit(NULL);
        g_console_up = true;
    }
    consoleClear();
    printf("%s\n", title);
    printf("==============================================================================\n");
    printf("%s\n\n", text);
    printf("Log: %s/%s\n\nPress any button to close.\n", o2n_log_dir(), log);
    consoleUpdate(NULL);
    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad)) {
            break;
        }
        svcSleepThread(16000000ULL);
    }
    consoleExit(NULL);
    g_console_up = false;
}

/* The folder under games/ whose game.ini names program ID pid. */
static bool find_game(uint64_t pid, char *folder, size_t folder_sz, O2nGameInfo *gi)
{
    DIR *d = opendir(O2N_GAMES_DIR);
    if (!d) {
        return false;
    }
    bool found = false;
    struct dirent *e;
    while (!found && (e = readdir(d))) {
        if (e->d_name[0] == '.') {
            continue;
        }
        char p[O2N_PATH_MAX];
        snprintf(p, sizeof(p), "%s/%s/%s", O2N_GAMES_DIR, e->d_name, O2N_GAME_INFO_NAME);
        if (o2n_game_info_load(gi, p) && gi->title_id == pid) {
            o2n_strlcpy(folder, e->d_name, folder_sz);
            found = true;
        }
    }
    closedir(d);
    return found;
}

/* The module dump title (pack-game.py --module-dump): its RomFS holds the
   mark, with the game's files or alone. */
static bool g_dump_title;

/* The game folder's settings, as the settings apps wrote them. */
static void load_settings(O2nConfig *cfg, const O2nGameInfo *gi, const char *folder)
{
    char path[O2N_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s/%s", O2N_GAMES_DIR, folder, O2N_SETTINGS_NAME);
    o2n_config_load(cfg, path);
    O2nConfig global;
    if (!cfg->raw_spill_rate_set && o2n_config_load(&global, O2N_SD_ROOT "/" O2N_SETTINGS_NAME)) {
        o2n_config_inherit_raw_spill(cfg, &global);
    }
    o2n_config_game_defaults(cfg, gi);
    o2n_log_set_level(cfg->log_level);
}

/* Boots the game; shows why when it did not start. */
static void run_game(const O2nConfig *cfg, const O2nGameInfo *gi, const char *folder)
{
    char err[256];
    O2nBootHooks hooks = {print_line, release_display};
    int rc = o2n_boot(cfg, gi, folder, &hooks, err, sizeof(err));
    /* o2n_boot returns only when the game was not entered. */
    char title[200], text[400];
    snprintf(title, sizeof(title), "%s - Ounce2NX %s", gi->name[0] ? gi->name : folder,
             O2N_VERSION);
    if (rc != 0) {
        snprintf(text, sizeof(text), "The %s could not start:\n%s",
                 g_dump_title ? "module dump" : "game", err);
    } else {
        snprintf(text, sizeof(text),
                 "Stopped before the game, as set (boot_stop = %s).\n"
                 "Change it in the Ounce2NX settings app.",
                 o2n_stop_name(cfg->boot_stop));
    }
    o2n_title_message(title, text, "last.log");
}

/* Whether this title is a packed one: its RomFS has packed.ini. The RomFS
   stays mounted then (the game's files are read from it). */
static bool title_is_packed(void)
{
    if (R_FAILED(romfsInit())) {
        return false;
    }
    struct stat st;
    g_dump_title = stat(O2N_PACKED_ROOT "/" O2N_DUMP_MARK, &st) == 0 && S_ISREG(st.st_mode);
    if (stat(O2N_PACKED_ROOT "/" O2N_PACKED_NAME, &st) == 0 && S_ISREG(st.st_mode)) {
        return true;
    }
    romfsExit();
    return false;
}

/* Whether the title was started by its own restart after the settings app
   (title.h): O2N_TITLE_BOOT_MARKER on the user channel, or a fresh
   O2N_TITLE_RESTART_FILE in the game's folder. The marker is taken out, so
   the game never sees it; any other parameter (the game's own restart) is
   put back for the game. The file is deleted. */
static bool restarted_for_game(const char *folder)
{
    AppletStorage s;
    const char *channel = "empty";
    bool marker = false;
    Result rc = appletPopLaunchParameter(&s, AppletLaunchParameterKind_UserChannel);
    if (R_SUCCEEDED(rc)) {
        char buf[O2N_TITLE_BOOT_MARKER_LEN];
        s64 size = 0;
        marker = R_SUCCEEDED(appletStorageGetSize(&s, &size)) &&
                 size == O2N_TITLE_BOOT_MARKER_LEN &&
                 R_SUCCEEDED(appletStorageRead(&s, 0, buf, sizeof(buf))) &&
                 memcmp(buf, O2N_TITLE_BOOT_MARKER, sizeof(buf)) == 0;
        channel = "the restart's marker";
        if (!marker) {
            /* IApplicationFunctions 122, UnpopToUserChannel: libnx keeps it
               to itself (appletRestartProgram uses it). */
            Service *fn = appletGetServiceSession_Functions();
            serviceAssumeDomain(fn);
            rc = serviceDispatch(fn, 122, .in_num_objects = 1, .in_objects = {&s.s}, );
            O2N_INFO("title: a launch parameter of %lu bytes, put back for the game: 0x%x",
                     (unsigned long)size, rc);
            channel = "another parameter";
        }
        appletStorageClose(&s);
    }

    char path[O2N_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s/%s", O2N_GAMES_DIR, folder, O2N_TITLE_RESTART_FILE);
    const char *mark = "none";
    bool fresh = false;
    FILE *f = fopen(path, "r");
    if (f) {
        unsigned long long tick = 0;
        bool read = fscanf(f, "%llu", &tick) == 1;
        fclose(f);
        remove(path);
        uint64_t now = armGetSystemTick();
        fresh = read && now >= tick &&
                now - tick <= (uint64_t)O2N_TITLE_RESTART_SECONDS * armGetSystemTickFreq();
        mark = !read ? "unreadable" : fresh ? "fresh" : "too old";
    }
    O2N_INFO("title: user channel %s (0x%x), restart file %s", channel, rc, mark);
    return marker || fresh;
}

/* A step before the game failed: logged (O2N_TITLE_LOG) and shown. */
static void title_failed(const char *text)
{
    O2N_ERR("title: %s", text);
    o2n_title_log_open();
    o2n_title_log_close();
    o2n_title_message("Ounce2NX " O2N_VERSION, text, O2N_TITLE_LOG);
}

/* The start screen, when the game's settings have it on (start_screen),
   and the settings app opened from it. True: start the game now; false:
   the title was closed there, or the settings app did not start (shown). */
static bool title_start(const char *folder, const O2nGameInfo *gi, const O2nConfig *cfg)
{
    if (g_dump_title) {
        /* Its own start screen, whatever start_screen says: the run is not
           the game's. */
        O2N_INFO("title: the module dump title: the game runs once without its picture");
        o2n_dump_mode_set(gi->name[0] ? gi->name : folder);
        if (o2n_title_dump_intro(gi->name[0] ? gi->name : NULL) == O2N_START_CLOSE) {
            O2N_INFO("title: closed at the start screen");
            o2n_title_log_open();
            o2n_title_log_close();
            return false;
        }
        return true;
    }
    if (restarted_for_game(folder)) {
        O2N_INFO("title: restarted after the settings app: no start screen");
        return true;
    }
    if (!cfg->start_screen) {
        O2N_INFO("title: no start screen (start_screen = off)");
        return true;
    }
    bool settings = o2n_title_settings_ok(O2N_TITLE_SETTINGS_NRO);
    O2nStartChoice choice = o2n_title_start_screen(gi->name[0] ? gi->name : NULL, settings);
    if (choice == O2N_START_CLOSE) {
        O2N_INFO("title: closed at the start screen");
        o2n_title_log_open();
        o2n_title_log_close();
        return false;
    }
    if (choice == O2N_START_SETTINGS) {
        char err[256], text[320];
        /* Returns only when the settings app did not start. */
        o2n_title_run_settings(folder, err, sizeof(err));
        snprintf(text, sizeof(text), "The settings app could not start:\n%s", err);
        title_failed(text);
        return false;
    }
    return true;
}

static void run_packed(uint64_t pid, O2nGameInfo *gi)
{
    static O2nPacked pk;
    char err[256], text[O2N_PATH_MAX + 256];
    if (!o2n_packed_fits(O2N_PACKED_ROOT, &pk)) {
        o2n_log_set_dir(pk.folder);
        title_failed("This update is for another build of the game.\n"
                     "Use Delete Software, then install the full title again.");
        return;
    }
    if (o2n_packed_install(O2N_PACKED_ROOT, O2N_SD_ROOT, &pk, err, sizeof(err)) != 0) {
        snprintf(text, sizeof(text), "The game's files could not be set up on the SD card:\n%s",
                 err);
        o2n_log_set_dir(pk.folder); /* when its packed.ini was read */
        title_failed(text);
        return;
    }
    o2n_log_set_dir(pk.folder);
    char path[O2N_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s/%s", O2N_GAMES_DIR, pk.folder, O2N_GAME_INFO_NAME);
    if (!o2n_game_info_load(gi, path) || gi->title_id != pid) {
        snprintf(text, sizeof(text),
                 "%s is missing or is not this title's (program ID %016lx).\n"
                 "Install the title again.",
                 path, (unsigned long)pid);
        title_failed(text);
        return;
    }
    O2nConfig cfg;
    load_settings(&cfg, gi, pk.folder);
    O2N_INFO("packed title: %s, stamp %s, packed by %s", pk.folder, pk.stamp,
             pk.runtime[0] ? pk.runtime : "(unknown)");
    if (!title_start(pk.folder, gi, &cfg)) {
        return;
    }
    o2n_boot_set_files(O2N_PACKED_GAME_DIR);
    run_game(&cfg, gi, pk.folder);
}

/* A title without the game's files, installed over a packed one of the
   same game, finds the packed title's packed.ini in the game's folder: the
   settings apps would still take the game's files for being in the title.
   It goes, unless it names another title. */
static void drop_packed_mark(const char *folder, uint64_t pid)
{
    char path[O2N_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s/%s", O2N_GAMES_DIR, folder, O2N_PACKED_NAME);
    struct stat st;
    if (stat(path, &st) != 0) {
        return;
    }
    O2nPacked pk;
    if (o2n_packed_read(path, &pk) && pk.title_id != pid) {
        O2N_INFO("title: %s names title %016llx, kept", O2N_PACKED_NAME,
                 (unsigned long long)pk.title_id);
        return;
    }
    O2N_INFO("title: the game's files are on the SD card, not in this title: %s %s",
             O2N_PACKED_NAME, remove(path) == 0 ? "removed" : "could not be removed");
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    svcGetThreadId(&g_o2n_launcher_tid, CUR_THREAD_HANDLE);
    o2n_loader_launcher_image(&g_o2n_self_start, &g_o2n_self_end);
    /* Each folder that is missing, from the card's switch/ down (a title
       with the game's files sets up a card that never had Ounce2NX). */
    mkdir("sdmc:/switch", 0777);
    mkdir(O2N_SD_ROOT, 0777);
    mkdir(O2N_GAMES_DIR, 0777);
    mkdir(O2N_LOG_DIR, 0777);

    u64 pid = 0;
    svcGetInfo(&pid, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0);
    /* Both launch paths share one profile. Its tables are too large for this stack. */
    static O2nGameInfo gi;
    if (title_is_packed()) {
        run_packed(pid, &gi);
        return 0;
    }
    char folder[O2N_NAME_MAX];
    if (!find_game(pid, folder, sizeof(folder), &gi)) {
        char text[400];
        snprintf(text, sizeof(text),
                 "No game files for this title (program ID %016lx).\n\n"
                 "No folder in %s has a %s with that title_id.\n"
                 "Upload the game with: scripts/sdftp.py push-game <profile>",
                 (unsigned long)pid, O2N_GAMES_DIR, O2N_GAME_INFO_NAME);
        o2n_title_message("Ounce2NX " O2N_VERSION, text, "last.log");
        return 0;
    }

    o2n_log_set_dir(folder);
    drop_packed_mark(folder, pid);
    O2nConfig cfg;
    load_settings(&cfg, &gi, folder);
    if (title_start(folder, &gi, &cfg)) {
        run_game(&cfg, &gi, folder);
    }
    return 0;
}
