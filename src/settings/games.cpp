#include "games.hpp"
#include "i18n.hpp"

#include <dirent.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#endif

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <utility>

extern "C" {
#include "o2n/dump.h"
}

namespace o2n::ui
{
namespace
{
std::vector<Game> g_games;
O2nUiApp g_app;
int g_appGame = -1;
}

std::string Game::displayName() const
{
    if (!hasInfo || !info) {
        return folder;
    }
    std::string name = simplifiedChinese() && info->name_zh_hans[0] ? info->name_zh_hans : info->name;
    // Older game.ini files can contain the Windows-safe modifier colon (U+A789).
    constexpr std::string_view colon = u8"\uA789";
    for (size_t i = 0; (i = name.find(colon, i)) != std::string::npos; ++i) {
        name.replace(i, colon.size(), ":");
    }
    return name.empty() ? folder : name;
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
    static char names[32][O2N_NAME_MAX];
    int n = o2n_dump_list(games.c_str(), names, 32);
    g_games.clear();
    for (int k = 0; k < n; k++) {
        Game g;
        g.folder = names[k];
        g.info = std::make_unique<O2nGameInfo>();
        std::string p = g.dir() + "/" + O2N_GAME_INFO_NAME;
        g.hasInfo = o2n_game_info_load(g.info.get(), p.c_str());
        g_games.push_back(std::move(g));
    }
    refreshApp();
}

std::vector<Game>& games()
{
    return g_games;
}

const O2nUiApp& runningApp()
{
    return g_app;
}

void refreshApp()
{
    o2n_ui_running_app(&g_app);
    g_appGame = -1;
    for (size_t k = 0; k < g_games.size(); k++) {
        if (g_app.tid && g_games[k].hasInfo && g_games[k].info->title_id == g_app.tid) {
            g_appGame = (int)k;
        }
    }
}

int runningGame()
{
    return g_app.self ? -1 : g_appGame;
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
