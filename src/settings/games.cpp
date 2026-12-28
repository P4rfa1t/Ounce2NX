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
        g.problem = "No valid game.ini";
    } else if (!g.packed) {
        bool starts = o2n_dump_discover(g.dir().c_str(), &d, err, sizeof(err)) == 0;
        if (!d.module_count) {
            g.problem = "No game code (exefs)";
        } else if (!starts) {
            g.problem = d.has_npdm ? "No rtld in exefs" : "No main.npdm in exefs";
        } else if (!d.romfs[0]) {
            g.problem = "No game data (romfs)";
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
    mkdir(root().c_str(), 0777);
    std::string games = root() + "/games";
    mkdir(games.c_str(), 0777);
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

}
