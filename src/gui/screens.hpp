// The desktop app's tabs and the activity that holds them.
#pragma once

#include <borealis.hpp>

#include <functional>
#include <string>
#include <vector>

#include "json.hpp"

namespace o2n::gui
{
brls::View* makeSetupTab();
brls::View* makeGamesTab();
brls::View* makeConsoleTab();
brls::View* makeLogTab();
brls::View* makeSettingsTab();

// The app's one screen: the sidebar and the page beside it.
brls::Activity* mainActivity();

enum class Screen
{
    Games,
    Setup,
    Console,
    Activity,
    Settings,
};
// Shows another page.
void goTo(Screen s);
// The Games page goes back to its list (Escape, or Games in the sidebar
// while a game is open).
void gamesShowList();
// The Settings page changed which games the list shows (experimental).
void gamesChanged();
// Another checkout: the Games page opens on its list, not the game of the
// checkout before.
void gamesForget();
// "A, B and C" from a list.
std::string joinAnd(const std::vector<std::string>& items);

// Uses another checkout: saves it and starts over with its games.
// false (and why) if `path` is not an Ounce2NX checkout.
// `after` runs once the checkout is in use (not when a question is
// answered no).
bool useRepo(const std::string& path, std::string& why, std::function<void()> after = nullptr);
// Asks whether a downloaded checkout's code may run; `then` after yes.
void askTrust(const std::string& path, std::function<void()> then);
// Installs the version this app carries (payloadDir()) and uses it: its
// Python, its checkout and that commit's tools. It is the app's own code,
// so nothing is asked.
void useBundled();
// The checkout in use is the version this app carries.
bool usingBundled();

// A check of the engine's doctor; null before its answer.
const json::Value& doctorCheck(const std::string& id);
// The console's address is set: on the Console page, or in the source
// folder's .env. An install over LAN needs it whatever way copies go.
bool hasAddress();
// The tools or folders changed: the checks and the games again.
void afterTools();
// The engine builds Ounce2NX from source (protocol 1.3, not on Windows), and
// devkitPro and the build tools are here.
bool canBuildApp();
void startBuildApp();
// Asks for the console's prod.keys; `then` after a choice.
void pickKeys(std::function<void()> then);
}
