// The screens of the settings app and the ways between them. Home lists the
// games beside System and About; a game opens on a screen of its own, and
// Check files and Remove files open theirs over that.
#pragma once

#include <borealis.hpp>

#include <string>

#include "games.hpp"
#include "kit.hpp"

namespace o2n::ui
{
// --- home.cpp: Home, and moving between the screens ---------------------------

// The first screen: Home, or the game of the packed title that opened the app.
void openFirstScreen();
// Over the game's screen, a page of its own named `title`.
void openGamePage(int index, const std::string& title, Pane* page);

// Over the first screen, a page of its own that belongs to no game.
void openPage(const std::string& title, Pane* page);

// The game's screen on top is made anew from the SD card, on the row `row`
// of `category`: its files have changed. Back to the games when it is no
// longer there.
void reloadGame(const std::string& folder, const std::string& category, const std::string& row);

// System and About, in the first screen's sidebar.
void addAppTabs(Tabs* tabs);

// --- The pages ----------------------------------------------------------------

// A game's categories (game_tab.cpp); `first`: with System and About, as the
// first screen.
Tabs* gameTabs(int index, bool first);
brls::View* makeSystemPage(); // console_tab.cpp
brls::View* makeAboutPage();

// Check files (check_page.cpp).
void startCheck(int index);
// Stops a running file check, waits for its thread and closes the title's
// files. Before the app exits, by any way.
void stopFileCheck();

// Install a title (install_page.cpp).
void openInstall();
// Stops a running install, waits for its thread and gives the USB port back.
// Before the app exits, by any way.
void stopInstall();

// Transfer files (transfer_page.cpp).
void openTransfer();
// As stopInstall.
void stopTransfer();

// Remove files and Uninstall game or Remove all (remove_page.cpp).
void openRemoveFiles(int index);
void uninstallGame(int index);
const char* uninstallTitle(const Game& game);

// The names of what comes back into focus after a change.
inline const char* const CATEGORY_GAME = "Game";
inline const char* const CATEGORY_FILES = "Files";
inline const char* const ROW_INSTALL = "Install a title";
inline const char* const ROW_TRANSFER = "Transfer files";
inline const char* const ROW_VERSION = "Game version";
inline const char* const ROW_CHECK_FILES = "Check files";
inline const char* const ROW_REMOVE_FILES = "Remove files";
}
