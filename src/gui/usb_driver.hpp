// What Install over USB needs from the system, once per computer.
// Windows (usb_driver.cpp): the console's USB device gets Windows' own WinUSB
// driver, which libusb reads it through. Windows picks none by itself, as the
// console names none.
// Linux (usb_access.cpp): a udev rule lets every user open that device.
// macOS needs nothing.
#pragma once

#include <string>

namespace o2n::gui
{
// What it is called on this system. `code`: the engine's error of an install
// that ended for it; empty where nothing is needed.
struct DriverWords
{
    std::string code;
    std::string row, idle, there;     // Setup: the row, and its note without and with it
    std::string install, remove;      // the buttons
    std::string installing, removing; // while the system asks
    std::string needed;               // the install step: why the button is there
    std::string done, refused;        // then, how it ended
    std::string activity, activityOff;
};
const DriverWords& driverWords();

// How it ended: `code` empty when the driver is there; "stopped" when the
// system's question was answered with No; "restart" when Windows has to
// restart first.
struct DriverEnd
{
    std::string code, error, fix;
};
// Puts the driver on the connected console: Windows asks for permission, then
// the program runs once more with it (DRIVER_ARGUMENT). Asks nothing when the
// driver is there already. Takes seconds: not for the UI thread. `window`: the
// app's (usbDriverWindow, on the UI thread), which the question belongs to.
DriverEnd setUpUsbDriver(void* window);
// Takes the driver off again, in the same way: Windows forgets every entry of
// the console (one per USB port), connected or not. Its own driver files stay.
DriverEnd removeUsbDriver(void* window);
void* usbDriverWindow();
// Whether the console has its driver: the connected one, else one that was
// connected before. On Linux whether this user may open it. Needs no rights.
// Not for the UI thread.
bool usbDriverThere();
// Whether removeUsbDriver has something to take off: on Linux only the app's
// own rule, not one that was there.
bool usbDriverOurs();
// The same by hand, for a terminal, where the app cannot do it: Linux only,
// else "".
std::string usbByHand(bool remove);

#ifdef __linux__
// The parts of it, which a test runs in a folder in place of "/".
// The connected console: 1 this user may open it, 0 not, -1 none connected.
int consoleAccess(const std::string& root);
// Whether a rule lets every user open the console's device.
bool accessRule(const std::string& root);
bool accessThere(const std::string& root);
DriverEnd allowAccess(const std::string& root);
#endif

#ifdef _WIN32
// What the elevated run of the program ends with: 0, one of these, or
// Windows' error code.
constexpr unsigned long DRIVER_NO_DEVICE = 0x20000001; // the console is not connected
constexpr unsigned long DRIVER_RESTART   = 0x20000002; // installed, Windows has to restart
constexpr unsigned long DRIVER_PROBLEM   = 0x20001000; // + why Windows does not start it (CM_PROB_*)

// The program's argument for that run (main.cpp).
constexpr const char* DRIVER_ARGUMENT        = "--install-usb-driver";
constexpr const char* DRIVER_REMOVE_ARGUMENT = "--remove-usb-driver";

// Whether the console's USB device is connected. Needs no rights.
bool consoleOnUsb();
// Puts WinUSB on it. Needs administrator rights. Writes nothing but the
// device's own settings in Windows.
unsigned long installUsbDriver();
// Removes the console's entries. Needs administrator rights.
unsigned long uninstallUsbDriver();
#endif
}
