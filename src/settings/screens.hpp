// The screens of the settings app and the ways between them. Home lists the
// games beside System and About; a game opens on a screen of its own, and
// Check files and Remove files open theirs over that.
#pragma once

#include <borealis.hpp>

#include <functional>
#include <string>
#include <vector>

#include "games.hpp"
#include "kit.hpp"
#include "o2n/app_update.h"
#include "o2n/keyset.h"

namespace o2n::ui
{
// --- home.cpp: Home, and moving between the screens ---------------------------

// The first screen: Home, or the game of the packed title that opened the app.
void openFirstScreen();
// Over the game's screen, a page of its own named `title`.
void openGamePage(int index, const std::string& title, Pane* page);

// Over the first screen, a page of its own that belongs to no game.
Screen* openPage(const std::string& title, Pane* page);

// The game's screen on top is made anew from the SD card, on the row `row`
// of `category`: its files have changed. Back to the games when it is no
// longer there.
void reloadGame(const std::string& folder, const std::string& category, const std::string& row);

// The games list again from the SD card, on the first screen.
void refreshHome();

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

// app.ini, the app's own settings (update_page.cpp). saveAppIni: false when
// the SD card did not take it.
O2nAppIni& appIni();
bool saveAppIni();

// New versions of this app (update_page.cpp). Not where it cannot start
// itself again: see o2n_ui_can_restart.
bool canUpdate();
// At the app's start: says so when it was updated. Looks for a new version in
// the background when the player has turned that on, and asks whether to
// update.
void startUpdate();
// The version, or a newer one ("0.1.9 available"); `newer`: there is one.
std::string updateState(bool& newer);
// Called when that has changed; one listener.
void onUpdateState(std::function<void()> changed);
// Looks for a new version and opens its page.
void openUpdate();
bool looksItself();
void setLooksItself(bool on);
Row* looksItselfRow(); // its row, on two pages
// As stopInstall.
void stopUpdate();

// Installed titles from an older Ounce2NX, brought to this version
// (title_page.cpp). Not where a title opened the app: it runs.
bool canUpdateTitles();
// Of the game at `index`, whose Files page is open.
void updateTitle(int index);
// All of them; asks first, with `before` as the question's first line, if any.
void updateTitles(const std::string& before = "");
// The games whose title is older.
std::vector<int> oldTitles();
// As stopInstall.
void stopTitleUpdate();

// The player's prod.keys, which that needs (keys_page.cpp). False when none is
// chosen or copied by the desktop app, or the file is no longer there.
bool loadKeys(O2nKeyset& out);
// Where the file is, for its row; `missing`: it is no longer there.
std::string keysState(bool& missing);
// The page to choose the file on; `then` once that is done.
void chooseKeys(std::function<void()> then);

// Remove files and Remove all files (remove_page.cpp).
void openRemoveFiles(int index);
void removeAllFiles(int index);

// Why a row takes no press while a game runs.
inline const char* const CLOSE_FIRST = "Close the game first";

// The names of what comes back into focus after a change.
inline const char* const CATEGORY_GAME = "Game";
inline const char* const CATEGORY_FILES = "Files";
inline const char* const ROW_INSTALL = "Install a title";
inline const char* const ROW_TRANSFER = "Transfer files";
inline const char* const ROW_UPDATE = "Update Ounce2NX";
inline const char* const ROW_LOOKS_ITSELF = "Automatic update check";
inline const char* const ROW_UPDATE_TITLES = "Update titles";
inline const char* const ROW_UPDATE_TITLE = "Update title";
inline const char* const ROW_REBUILD = "Rebuild recommended"; // a game's state too
inline const char* const ROW_KEYS = "Console keys";
inline const char* const ROW_VERSION = "Game version";
inline const char* const ROW_CHECK_FILES = "Check files";
inline const char* const ROW_REMOVE_FILES = "Remove files";
inline const char* const ROW_REMOVE_ALL = "Remove all files";
}
