// The games on the SD card and the app's files: each game's folder, its
// game.ini (O2nGameInfo) and settings.ini path, the log folder, the
// running application, and how the app was started.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

extern "C" {
#include "o2n/config.h"
}
#include "parts.hpp"
#include "platform.h"

namespace o2n::ui
{
struct Game
{
    std::string folder;              // under <root>/games
    std::shared_ptr<O2nGameInfo> info; // a page keeps it over loadGames()
    bool hasInfo = false;            // game.ini loaded with a title ID
    bool packed = false;             // its files are in its title (packed.ini)
    bool complete = false;           // it has what a start needs
    std::string problem;             // else what is wrong
    int installed = -1;              // its title: 1, 0, or -1 when not known
    std::string built;               // what built that title: "Ounce2NX 0.1.8"; "" when not known
    bool old = false;                // that is older than this app: it can be updated
    std::vector<Part> rebuild;       // its parts worth building again on the computer
    bool patches = false;            // this app's patches fit its shader pack

    std::string displayName() const;
    std::string dir() const;
    std::string settingsPath() const;
    std::string logDir() const;      // its logs and captures
};

std::string root();
// The shared logs: a title that did not find its folder, and titles built
// before each game had its own.
std::string logDir();
std::string loadUiLanguage();
bool saveUiLanguage(const std::string& language);

// The newest last-summary.txt of the games' logs and the shared logs: its
// text and folder, and the game's name ("" for the shared folder). False
// when no game has run.
bool lastRun(std::string& summary, std::string& dir, std::string& game);

// Deletes the files in every game's logs and in the shared logs; returns how
// many could not be deleted.
int deleteLogs();

// How the app was started (o2n/settings_start.h); before loadGames().
void setStart(int argc, char* argv[]);
// The file this app runs from, as its loader named it, or "".
const std::string& appFile();
// Started by a packed title ("--title <folder>"): leaving the app starts
// that title's game.
bool startedByTitle();
// The game the title started the app for, or -1 (none, or its folder is
// not on the card). Found again by each loadGames().
int titleGame();

// Reads the game list again from the SD card.
void loadGames();
// Install a title and Transfer files can change what the list says: after
// gamesChanged(), updateGames() reads it again. Not while a page of a game is
// open, which knows its game by its place in the list.
void gamesChanged();
void updateGames();
// Called after each gamesChanged(); one listener.
void onGamesChanged(std::function<void()> changed);
// After an install: the list has a title that holds its game from now on, not
// only after its first start. From any thread.
void enterTitle(uint64_t tid);
// A version switch stopped half way can leave the top game.ini behind the
// version that boots: puts it right and reads the game again. Not while the
// game runs. Never for a packed game: its game.ini is its title's, and
// version folders left on the card are not what it boots.
void repairGame(Game& g, bool running);
std::vector<Game>& games();
// The game in that folder, or -1.
int gameIndex(const std::string& folder);

// What the games list says about a game. Unknown (it says nothing then): the
// console does not tell whether its title is installed.
enum class GameState { Running, Installed, NotInstalled, FilesMissing, Unknown };
GameState gameState(int index);

// The running application, read again by refreshApp().
const O2nUiApp& runningApp();
void refreshApp();
// The game of ours the running application is, or -1.
int runningGame();

// Text of a small file (at most `limit` bytes); empty when missing.
std::string readText(const std::string& path, size_t limit = 4096);
// A path as the SD card has it: "/switch/ounce2nx/...".
std::string cardPath(const std::string& path);
// What such a path starts with to open it: "sdmc:".
std::string cardRoot();
std::string hex16(uint64_t v);
}
