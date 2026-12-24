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

extern "C" {
#include "o2n/content.h"
#include "o2n/dump.h"
#include "o2n/settings_start.h"
}

namespace o2n::ui
{
namespace
{
std::vector<Game> g_games;
O2nUiApp g_app;
int g_appGame = -1;
O2nSettingsStart g_start;
int g_titleGame = -1;
bool g_changed = false; // the card may hold something else than g_games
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
        g.installed = g.hasInfo ? o2n_ui_title_installed(g.info->title_id) : -1;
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

}
