#include "i18n.hpp"
#include <filesystem>
#ifdef _WIN32
#include <direct.h>
#endif
#include <fstream>
#include "games.hpp"

#include <dirent.h>
#include <sys/stat.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iterator>
#include <utility>

#include <borealis.hpp>

extern "C" {
#include "o2n/content.h"
#include "o2n/dump.h"
#include "o2n/packed.h"
#include "o2n/parts.h"
#include "o2n/settings_start.h"
}
#include "install.h"

namespace o2n::ui
{
namespace
{
std::vector<Game> g_games;
O2nUiApp g_app;
int g_appGame = -1;
O2nSettingsStart g_start;
std::string g_appFile;
int g_titleGame = -1;
bool g_changed = false; // the card may hold something else than g_games
std::function<void()> g_listener; // of gamesChanged()
}

std::string Game::displayName() const
{
    return hasInfo && info->name[0] ? std::string(info->name) : folder;
}

std::string Game::dir() const
{
    return root() + "/games/" + folder;
}

std::string Game::settingsPath() const
{
    return dir() + "/" + O2N_SETTINGS_NAME;
}

std::string root()
{
    return o2n_ui_root();
}

std::string loadUiLanguage()
{
    auto path = std::filesystem::u8path(root() + "/ui.ini");
    std::ifstream file(path);
#ifdef __SWITCH__
    if (!file) {
        path += ".bak";
        file.open(path);
    }
#endif
    std::string language = "auto";
    for (std::string line; std::getline(file, line);) {
        auto equal = line.find('=');
        if (equal == std::string::npos) {
            continue;
        }
        std::string_view key(line.data(), equal);
        auto first = key.find_first_not_of(" \t");
        if (first != std::string_view::npos &&
            key.substr(first, key.find_last_not_of(" \t") - first + 1) == "language") {
            std::string_view value = std::string_view(line).substr(equal + 1);
            language = normalizeLanguage(value.substr(0, value.find_first_of("#;")));
        }
    }
    return language;
}

bool saveUiLanguage(const std::string& language)
{
    auto path = std::filesystem::u8path(root() + "/ui.ini");
    auto temp = path;
    temp += ".tmp";
    std::ofstream file(temp, std::ios::binary | std::ios::trunc);
    file << "language = " << normalizeLanguage(language) << '\n';
    file.close();
    std::error_code error;
    if (file) {
#ifdef __SWITCH__
        // libnx delegates rename to FS, where the target must be absent.
        auto backup = path;
        backup += ".bak";
        if (std::filesystem::exists(path, error) && !error) {
            std::filesystem::remove(backup, error);
            if (!error) {
                std::filesystem::rename(path, backup, error);
            }
        }
        if (!error) {
            std::filesystem::rename(temp, path, error);
            if (error) {
                std::error_code ignored;
                std::filesystem::rename(backup, path, ignored);
            } else {
                std::filesystem::remove(backup, error);
                return true;
            }
        }
#else
        std::filesystem::rename(temp, path, error);
        if (!error) {
            return true;
        }
#endif
    }
    std::filesystem::remove(temp, error);
    return false;
}

std::string Game::logDir() const
{
    return dir() + "/" + O2N_GAME_LOG_DIR;
}

std::string logDir()
{
    return root() + "/logs";
}

bool lastRun(std::string& summary, std::string& dir, std::string& game)
{
    std::vector<std::pair<std::string, std::string>> dirs = { { logDir(), "" } };
    for (const Game& g : g_games) {
        dirs.push_back({ g.logDir(), g.displayName() });
    }
    // A card without file times gives 0 for each: then the last game found.
    time_t newest = 0;
    bool found = false;
    for (auto& [d, name] : dirs) {
        struct stat st;
        if (stat((d + "/last-summary.txt").c_str(), &st) == 0 &&
            (!found || st.st_mtime >= newest)) {
            newest = st.st_mtime;
            dir = d;
            game = name;
            found = true;
        }
    }
    if (!found) {
        return false;
    }
    summary = readText(dir + "/last-summary.txt", 600);
    return true;
}

int deleteLogs()
{
    std::vector<std::string> dirs = { logDir() };
    for (const Game& g : g_games) {
        dirs.push_back(g.logDir());
    }
    int left = 0;
    for (const std::string& d : dirs) {
        DIR* dp = opendir(d.c_str());
        if (!dp) {
            continue;
        }
        std::vector<std::string> files;
        while (struct dirent* e = readdir(dp)) {
            std::string p = d + "/" + e->d_name;
            struct stat st;
            if (stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                files.push_back(p);
            }
        }
        closedir(dp);
        for (const std::string& p : files) {
            left += std::remove(p.c_str()) != 0;
        }
    }
    return left;
}

void setStart(int argc, char* argv[])
{
    o2n_settings_start(argc, argv, &g_start);
    g_appFile = argc > 0 && argv[0] ? argv[0] : "";
}

const std::string& appFile()
{
    return g_appFile;
}

bool startedByTitle()
{
    return g_start.title;
}

int titleGame()
{
    return g_titleGame;
}

namespace
{
// Reads the game's game.ini and whether the card holds what a start needs:
// the program and the game's data. A packed game has them in its title.
void readGame(Game& g)
{
    static O2nDump d;
    char err[160] = "";
    g.hasInfo = o2n_game_info_load(g.info.get(), (g.dir() + "/" + O2N_GAME_INFO_NAME).c_str());
    g.problem.clear();
    if (!g.hasInfo) {
        g.problem = o2n::ui::tr("o2n/release/no_valid_game_ini");
    } else if (!g.packed) {
        bool starts = o2n_dump_discover(g.dir().c_str(), &d, err, sizeof(err)) == 0;
        if (!d.module_count) {
            g.problem = o2n::ui::tr("o2n/release/no_game_code_exefs");
        } else if (!starts) {
            g.problem = d.has_npdm ? o2n::ui::tr("o2n/release/no_rtld_in_exefs") : o2n::ui::tr("o2n/release/no_main_npdm_in_exefs");
        } else if (!d.romfs[0]) {
            g.problem = o2n::ui::tr("o2n/release/no_game_data_romfs");
        }
    }
    g.complete = g.problem.empty();
}

// Reads what built the game's title and its parts from the title itself.
void readTitle(Game& g)
{
    static const std::string list = readText(o2n_ui_parts(), 0x10000);
    g.installed = g.hasInfo ? o2n_ui_title_installed(g.info->title_id) : -1;
    if (g.installed <= 0) {
        return;
    }
    char dir[512] = "", built[64] = "";
    uint32_t rc = o2n_ui_entry_open(g.info->title_id, dir, sizeof(dir));
    if (rc) {
        brls::Logger::error("games: the title of {} did not open (0x{:x})", g.folder, rc);
        return;
    }
    g.old = o2n_packed_built(dir, O2N_UI_VERSION, built, sizeof(built));
    g.built = built;
    if (g.packed) {
        o2n_packed_version(dir, built, sizeof(built));
        g.rebuild = partsToRebuild(list, g.info->title_id,
                                   readText(std::string(dir) + "/" O2N_PARTS_NAME, 0x10000),
                                   built, O2N_UI_VERSION, &g.patches);
    }
    o2n_ui_entry_close();
}

// Whether the running application is this game's title.
bool runs(const Game& g)
{
    return g_app.tid && g.hasInfo && g.info->title_id == g_app.tid;
}

void findRunning()
{
    g_appGame = -1;
    for (size_t k = 0; k < g_games.size(); k++) {
        if (runs(g_games[k])) {
            g_appGame = (int)k;
        }
    }
}
}

void loadGames()
{
    std::string games = root() + "/games";
#ifdef _WIN32
    _mkdir(root().c_str());
    _mkdir(games.c_str());
#else
    mkdir(root().c_str(), 0777);
    mkdir(games.c_str(), 0777);
#endif
    static char names[128][O2N_NAME_MAX];
    int n = o2n_dump_list(games.c_str(), names, (int)std::size(names));
    g_games.clear();
    g_titleGame = -1;
    g_changed = false;
    o2n_ui_running_app(&g_app);
    for (int k = 0; k < n; k++) {
        Game g;
        g.folder = names[k];
        g.info = std::make_shared<O2nGameInfo>();
        g.packed = o2n_settings_packed(root().c_str(), g.folder.c_str());
        readGame(g);
        repairGame(g, runs(g) && !g_app.self);
        readTitle(g);
        if (g_start.folder[0] && g.folder == g_start.folder) {
            g_titleGame = k;
        }
        g_games.push_back(std::move(g));
    }
    findRunning();
}

void gamesChanged()
{
    g_changed = true;
    if (g_listener) {
        g_listener();
    }
}

void onGamesChanged(std::function<void()> changed)
{
    g_listener = std::move(changed);
}

void enterTitle(uint64_t tid)
{
    char dir[512] = "", err[512] = ""; // the desktop build's stand-in folder can be long
    O2nPacked p;
    struct stat st;
    uint32_t rc = o2n_ui_entry_open(tid, dir, sizeof(dir));
    if (rc) {
        brls::Logger::error("install: the title's entry did not open (0x{:x})", rc);
        return;
    }
    // The title does the same at its start, so a failure is only logged.
    if (stat((std::string(dir) + "/" + O2N_PACKED_NAME).c_str(), &st) == 0 &&
        o2n_packed_enter(dir, root().c_str(), &p, err, sizeof(err)) != 0) {
        brls::Logger::error("install: the title's entry: {}", err);
    }
    o2n_ui_entry_close();
}

void updateGames()
{
    if (g_changed) {
        loadGames();
    }
}

void repairGame(Game& g, bool running)
{
    bool changed = false;
    char err[256];
    if (!running && !g.packed &&
        o2n_content_repair(root().c_str(), g.folder.c_str(), &changed, err, sizeof(err)) == 0 &&
        changed) {
        readGame(g);
    }
}

std::vector<Game>& games()
{
    return g_games;
}

int gameIndex(const std::string& folder)
{
    for (size_t k = 0; k < g_games.size(); k++) {
        if (g_games[k].folder == folder) {
            return (int)k;
        }
    }
    return -1;
}

GameState gameState(int index)
{
    const Game& g = g_games[index];
    if (runningGame() == index) {
        return GameState::Running;
    }
    if (!g.complete) {
        return GameState::FilesMissing;
    }
    return g.installed < 0    ? GameState::Unknown
           : g.installed == 0 ? GameState::NotInstalled
                              : GameState::Installed;
}

const O2nUiApp& runningApp()
{
    return g_app;
}

void refreshApp()
{
    o2n_ui_running_app(&g_app);
    findRunning();
}

int runningGame()
{
    return g_app.self ? -1 : g_appGame;
}

std::string cardPath(const std::string& path)
{
    size_t at = path.find("/switch/");
    return at == std::string::npos ? path : path.substr(at);
}

std::string cardRoot()
{
    std::string r = root();
    size_t at = r.rfind("/switch/");
    return at == std::string::npos ? r : r.substr(0, at);
}

std::string readText(const std::string& path, size_t limit)
{
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) {
        return "";
    }
    std::string s(limit, '\0');
    size_t n = std::fread(&s[0], 1, limit, f);
    std::fclose(f);
    s.resize(n);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
        s.pop_back();
    }
    return s;
}

std::string hex16(uint64_t v)
{
    char b[24];
    std::snprintf(b, sizeof(b), "%016llX", (unsigned long long)v);
    return b;
}

std::string categoryGame()
{
    return tr("o2n/release/category_game");
}

std::string categoryFiles()
{
    return tr("o2n/release/category_files");
}

std::string trOpt(const char* kind, std::string_view fallback)
{
    if (fallback.empty()) {
        return "";
    }
    std::string key = std::string("o2n/opt/") + kind + '/';
    bool sep = false;
    for (char ch : fallback) {
        if (ch >= 'A' && ch <= 'Z') {
            key.push_back(static_cast<char>(ch + ('a' - 'A')));
            sep = false;
        } else if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) {
            key.push_back(ch);
            sep = false;
        } else if (!sep && key.back() != '/') {
            key.push_back('_');
            sep = true;
        }
    }
    while (!key.empty() && key.back() == '_') {
        key.pop_back();
    }
    if (key.empty() || key.back() == '/') {
        return std::string(fallback);
    }
    std::string got = tr(key.c_str());
    return got == key ? std::string(fallback) : got;
}

std::string trModel(std::string_view text)
{
    if (text.empty()) {
        return "";
    }
    struct Map {
        std::string_view src;
        const char* key;
    };
    static constexpr Map kFixed[] = {
        {"Couldn't reach GitHub", "o2n/update/offline"},
        {"Check the internet connection, then try again.", "o2n/update/check_internet"},
        {"No secure connection to GitHub", "o2n/update/unsafe"},
        {"Check the console's date and its internet connection.", "o2n/update/check_date"},
        {"GitHub takes no more requests for now", "o2n/update/busy"},
        {"Try again in an hour.", "o2n/update/try_hour"},
        {"Couldn't read GitHub's answer", "o2n/update/answer"},
        {"Get Ounce2NX.nro from GitHub on your computer.", "o2n/update/get_nro"},
        {"Not enough memory for the update", "o2n/update/memory"},
        {"Couldn't write the update to the SD card", "o2n/update/card"},
        {"Check its free space, then try again.", "o2n/update/free_space"},
        {"The download is damaged", "o2n/update/download_damaged"},
        {"The console refused to read the title", "o2n/update/title_refused"},
        {"Build the title again on the computer.", "o2n/update/build_title"},
        {"This title can't be updated here", "o2n/update/title_unsupported"},
        {"Build it again on the computer.", "o2n/update/build_again"},
        {"The installed title is damaged", "o2n/update/title_damaged"},
        {"Install it again.", "o2n/update/install_again"},
        {"The console keys don't open this title", "o2n/update/keys_wrong"},
        {"Choose another prod.keys under System > Console keys.", "o2n/update/choose_other_keys"},
        {"Update cancelled", "o2n/update/update_cancelled"},
        {"Close the app, then try again.", "o2n/release/close_the_app_then_try_again"},
        {"Default", "o2n/game/default"},
        {"None", "o2n/game/none"},
        {"Full", "o2n/game/full"},
        {"On", "o2n/opt/label/on"},
        {"Off", "o2n/opt/label/off"},
        {"Lower is faster and blurrier", "o2n/release/render_lower_v2"},
        {"Lower: lighter, blurrier", "o2n/game/render_lower"},
        {"Text stays sharp", "o2n/release/text_stays_sharp"},
        {"Text gets blurrier too", "o2n/release/text_blurrier"},
        {"Lighter than FSR 1", "o2n/game/scale_lighter"},
        {"Sharpest, heaviest", "o2n/game/scale_sharpest"},
        {"Stretches the picture", "o2n/release/upscale_stretches"},
        {"Render resolution is already the lowest", "o2n/game/render_at_minimum"},
        {"Must be below the render resolution", "o2n/game/floor_below_render"},
        {"Lowers the resolution to hold the FPS limit", "o2n/game/dynamic_description"},
        {"Lowers 3D resolution to hold the FPS limit", "o2n/game/dynamic_description"},
        {"Needs an FPS limit", "o2n/game/dynamic_requires_fps"},
        {"Dynamic resolution is off", "o2n/game/dynamic_off"},
        {"Less memory, blurrier textures", "o2n/game/smaller_textures"},
        {"Do the Frame generation step on the PC first", "o2n/release/fg_need_pc"},
        {"Do the Frame generation step on the PC again", "o2n/release/fg_redo_pc"},
        {"Its file is damaged: copy the game again", "o2n/release/fg_damaged"},
        {"Adds frames: finer motion, more GPU time", "o2n/release/fg_quality_note"},
        {"Adds frames: less GPU time than Quality", "o2n/release/fg_perf_note"},
        {"Adds frames: 30, 20 or 15 fps shown at 45", "o2n/release/fg_off_45"},
        {"Frame rates below 45 fps shown at 45", "o2n/release/fg_target_below_45"},
        {"30, 20 or 15 fps shown at 45", "o2n/release/fg_target_30_20_15_45"},
        {"Adds frames: 20 or 15 fps shown at 30", "o2n/release/fg_off_30"},
        {"Adds frames: 30 fps at 60, 20 or 15 at 30", "o2n/release/fg_off_auto"},
        {"Adds frames: 30 or 20 fps shown at 60", "o2n/release/fg_off_60"},
        {"Frame generation is off", "o2n/release/fg_is_off"},
        {"Frame generation stays off", "o2n/release/fg_stays_off"},
        {"20 fps shown at 30, other rates unchanged", "o2n/release/fg_target_20_to_30"},
        {"20 or 15 fps shown at 30, less GPU time", "o2n/release/fg_target_15_20_to_30"},
        {"30 fps shown at 60, 20 or 15 at 30", "o2n/release/fg_target_auto"},
        {"Any frame rate shown at 60", "o2n/release/fg_target_any_60"},
        {"30, 20 or 15 fps shown at 60", "o2n/release/fg_target_30_20_15_60"},
        {"Console", "o2n/release/console_lang"},
        {"Base game", "o2n/release/base_game"},
        {"Installed", "o2n/release/nsp_installed"},
        {"Install stopped", "o2n/release/nsp_stopped"},
        {"Not enough space on the SD card", "o2n/release/nsp_no_space"},
        {"The game is running", "o2n/release/nsp_running"},
        {"Close it, then install again.", "o2n/release/nsp_close_retry"},
        {"The NSP is damaged", "o2n/release/nsp_damaged"},
        {"Copy or build it again.", "o2n/release/nsp_copy_build_again"},
        {"The connection was lost", "o2n/release/nsp_lost_conn"},
        {"Check the cable or the network, then install again.", "o2n/release/nsp_check_cable"},
        {"The game is not installed", "o2n/release/nsp_not_installed"},
        {"Install the full title first.", "o2n/release/nsp_install_full_first"},
        {"This update is for another build of the game", "o2n/release/nsp_other_build"},
        {"Install the full title.", "o2n/release/nsp_install_full"},
        {"This kind of NSP can't be installed here", "o2n/release/nsp_unsupported"},
        {"The old version is already removed. Install again.", "o2n/release/nsp_old_gone_retry"},
        {"ran out of memory", "o2n/release/run_oom"},
        {"stopped after repeated errors", "o2n/release/run_retry_stop"},
        {"crashed", "o2n/release/run_crashed"},
        {"saved its modules", "o2n/release/run_modules_saved"},
        {"did not start", "o2n/release/run_not_started"},
        {"failed the self-test", "o2n/release/run_selftest_failed"},
        {"passed the self-test", "o2n/release/run_selftest_passed"},
        {"loaded without errors", "o2n/release/run_loaded_ok"},
    };
    for (const auto& entry : kFixed) {
        if (text == entry.src) {
            return tr(entry.key);
        }
    }
    std::string s(text);
    unsigned w = 0, h = 0, fps = 0, u = 0;
    int end = 0;
    if (std::sscanf(s.c_str(), "Only used below %ux%u%n", &w, &h, &end) == 2 && !s[end]) {
        return trf("o2n/release/upscale_below", w, h);
    }
    if (std::sscanf(s.c_str(), "Lowest resolution must be below %ux%u%n", &w, &h, &end) == 2 &&
        !s[end]) {
        return trf("o2n/game/floor_below_dimensions", w, h);
    }
    if (std::sscanf(s.c_str(), "Down to %ux%u to hold %u fps%n", &w, &h, &fps, &end) == 3 &&
        !s[end]) {
        return trf("o2n/game/dynamic_target", w, h, fps);
    }
    if (std::sscanf(s.c_str(), "Update %u%n", &u, &end) == 1 && !s[end]) {
        return trf("o2n/release/update_num", u);
    }
    if (s.rfind("Console: ", 0) == 0 && s.back() == ')') {
        size_t lp = s.rfind(" (");
        if (lp != std::string::npos && lp > 9) {
            return trf("o2n/release/console_lang_both", s.substr(9, lp - 9),
                       s.substr(lp + 2, s.size() - lp - 3));
        }
    }
    if (s.rfind("Console (", 0) == 0 && s.back() == ')') {
        return trf("o2n/release/console_lang_one", s.substr(9, s.size() - 10));
    }
    if (s.rfind("Version ", 0) == 0) {
        if (s.back() == ')') {
            size_t lp = s.rfind(" (");
            if (lp != std::string::npos && lp > 8) {
                return trf("o2n/release/version_str_sub", s.substr(8, lp - 8),
                           s.substr(lp + 2, s.size() - lp - 3));
            }
        }
        return trf("o2n/release/version_str", s.substr(8));
    }
    if (s.rfind("Old version removed (", 0) == 0 && s.back() == ')') {
        return trf("o2n/release/nsp_old_removed", s.substr(21, s.size() - 22));
    }
    if (s.rfind("Free ", 0) == 0 && s.size() > 11 && s.compare(s.size() - 6, 6, " more.") == 0) {
        return trf("o2n/release/nsp_free_more", s.substr(5, s.size() - 11));
    }
    if (s.rfind("The console refused the install (", 0) == 0 && s.back() == ')') {
        return trf("o2n/release/nsp_refused", s.substr(33, s.size() - 34));
    }
    std::string optNote = trOpt("note", text);
    if (optNote != text) {
        return optNote;
    }
    return s;
}

}
