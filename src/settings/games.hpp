// The games on the SD card and the app's files: each game's folder, its
// game.ini (O2nGameInfo) and settings.ini path, the log folder, and the
// running application.
#pragma once

#include <memory>
#include <string>
#include <vector>

extern "C" {
#include "o2n/config.h"
}
#include "platform.h"

namespace o2n::ui
{
struct Game
{
    std::string folder;              // under <root>/games
    std::unique_ptr<O2nGameInfo> info;
    bool hasInfo = false;            // game.ini loaded with a title ID

    std::string displayName() const;
    std::string dir() const;
    std::string settingsPath() const;
};

std::string root();
std::string logDir();
std::string loadUiLanguage();
bool saveUiLanguage(const std::string& language);

// Reads the game list again from the SD card.
void loadGames();
std::vector<Game>& games();

// The running application, read again by refreshApp().
const O2nUiApp& runningApp();
void refreshApp();
// The game of ours the running application is, or -1.
int runningGame();

// Text of a small file (at most `limit` bytes); empty when missing.
std::string readText(const std::string& path, size_t limit = 4096);
std::string hex16(uint64_t v);
}
