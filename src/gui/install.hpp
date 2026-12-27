// Installs from this computer into the console, open at Ounce2NX's Install a
// title or at another installer: what the pages that offer them share (a
// game's page: its title; the Console page: any NSP file).
#pragma once

#include <string>

#include "tasks.hpp"

namespace o2n::gui
{
// --- what the install over USB needs first ----------------------------------
// Windows needs a driver for the console once, Linux a rule that lets the user
// open it (usb_driver.hpp). The install over USB that ended for it makes its
// button Assign driver, or Allow access, until it is there. `folder` and `id`:
// the game and its step that offer it; FILE_INSTALL's for the Console page.
bool driverMissing(const Task& t);
std::string driverKey(const std::string& folder, const std::string& id);
bool wantsDriver(const std::string& folder, const std::string& id);
void installDriver(const std::string& folder, const std::string& id);
// Somebody did it by hand.
void driverDone(const std::string& folder, const std::string& id);
// The same for a terminal, once the app could not do it itself; else "".
std::string driverByHand(const std::string& folder, const std::string& id);

// The driver for the console's USB device, from Setup (Windows).
constexpr const char* SETUP_DRIVER        = "usb-driver";
constexpr const char* SETUP_DRIVER_REMOVE = "usb-driver-remove";
void installSetupDriver();
void removeSetupDriver();

// --- an NSP file ------------------------------------------------------------
// Any NSP, chosen on the Console page (engine protocol 1.28, install-file).
// Its tasks are "install::usb" and "install::lan": those of a game without a
// name.
constexpr const char* FILE_INSTALL = "";
std::string fileInstallKey(const std::string& way);
// Forgets how the installs before ended.
void installFile(const std::string& path, const std::string& way);
// The file that is being installed, or "".
std::string installingFile();
// The file is the game's title, its update or its module dump, by its name.
bool isTitleOf(const std::string& folder, const std::string& path);
}
