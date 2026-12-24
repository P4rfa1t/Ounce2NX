#include "i18n.hpp"
// Install over USB on Linux and macOS (usb_driver.hpp).
#ifndef _WIN32
#include "usb_driver.hpp"
#endif

#ifdef __linux__
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <thread>
#include <unistd.h>

#include "proc.hpp"

namespace o2n::gui
{
namespace
{
// The console at Install a title, and what lets every user open it (the same
// as in scripts/o2n_nspinstall.py). Rules are read in the order of their
// files' names.
const char VENDOR[]  = "057e";
const char PRODUCT[] = "3000";
const char RULE[] =
    "SUBSYSTEM==\"usb\", ATTRS{idVendor}==\"057e\", ATTRS{idProduct}==\"3000\", MODE=\"0666\"";
const char RULE_FILE[] = "/etc/udev/rules.d/70-ounce2nx.rules";
// Rules that tag with uaccess count only before the one that reads the tag.
const char TAG_READ[] = "73-seat-late.rules";
// The device that is connected now follows the rule too.
const char AGAIN[] = "udevadm control --reload-rules && "
                     "{ udevadm trigger --subsystem-match=usb --attr-match=idVendor=057e || true; }";

std::string firstLine(const std::string& path)
{
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    return s;
}

std::vector<std::string> names(const std::string& folder)
{
    std::vector<std::string> out;
    if (DIR* d = opendir(folder.c_str())) {
        while (dirent* e = readdir(d)) {
            out.push_back(e->d_name);
        }
        closedir(d);
    }
    return out;
}

bool allows(const std::string& line, const std::string& file)
{
    auto has     = [&line](const std::string& what) { return line.find(what) != std::string::npos; };
    size_t first = line.find_first_not_of(" \t");
    return first != std::string::npos && line[first] != '#' &&
           has("\"" + std::string(VENDOR) + "\"") &&
           (!has("idProduct") || has("\"" + std::string(PRODUCT) + "\"")) &&
           (has("\"0666\"") || (has("uaccess") && file < TAG_READ));
}

// `script` as root, once the system's own window has the password. The exit
// code; -1 when there is no pkexec. Without such a window pkexec would ask in
// a terminal nobody looks at: it may not.
int asRoot(const std::string& script)
{
    Process p;
    std::string error, line;
    if (!p.start({ "pkexec", "--disable-internal-agent", "/bin/sh", "-c", script }, {}, error)) {
        return -1;
    }
    while (p.readLine(line)) {
    }
    return p.wait();
}

DriverEnd ended(int code, const std::string& failed)
{
    if (code == 0) {
        return {};
    }
    if (code == 126) { // the window was closed
        return { "stopped", "", "" };
    }
    return { "usb_access",
             code == -1 || code == 127 ? o2n::ui::tr("gui/release/this_system_shows_no_password_window") : failed,
             "" };
}
}

int consoleAccess(const std::string& root)
{
    const std::string usb = root + "/sys/bus/usb/devices";
    for (const auto& name : names(usb)) {
        const std::string at = usb + "/" + name + "/";
        if (firstLine(at + "idVendor") != VENDOR || firstLine(at + "idProduct") != PRODUCT) {
            continue;
        }
        char node[40];
        snprintf(node, sizeof(node), "/dev/bus/usb/%03d/%03d",
                 atoi(firstLine(at + "busnum").c_str()), atoi(firstLine(at + "devnum").c_str()));
        return access((root + node).c_str(), R_OK | W_OK) == 0 ? 1 : 0;
    }
    return -1;
}

bool accessRule(const std::string& root)
{
    for (const char* folder : { "/etc/udev/rules.d", "/run/udev/rules.d",
                                "/usr/local/lib/udev/rules.d", "/usr/lib/udev/rules.d",
                                "/lib/udev/rules.d" }) {
        for (const auto& name : names(root + folder)) {
            if (name.size() < 6 || name.compare(name.size() - 6, 6, ".rules") != 0) {
                continue;
            }
            std::ifstream f(root + folder + "/" + name);
            for (std::string line; std::getline(f, line);) {
                if (allows(line, name)) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool accessThere(const std::string& root)
{
    int connected = consoleAccess(root);
    return connected == -1 ? accessRule(root) : connected == 1;
}

const DriverWords& driverWords()
{
    static const DriverWords words = {
        "usb_access",
        o2n::ui::tr("gui/release/usb_access"),
        o2n::ui::tr("gui/release/for_install_over_usb"),
        o2n::ui::tr("gui/release/allowed"),
        o2n::ui::tr("gui/release/allow_access"),
        o2n::ui::tr("gui/release/remove_access"),
        o2n::ui::tr("gui/release/allowing_access_enter_your_password_when_asked"),
        o2n::ui::tr("gui/release/removing_access_enter_your_password_when_asked"),
        o2n::ui::tr("gui/release/allow_access_to_the_console_over_usb_once"),
        o2n::ui::tr("gui/release/access_allowed_now_press_install_over_usb"),
        o2n::ui::tr("gui/release/access_not_allowed_enter_your_password_when_asked"),
        "allow USB access",
        "remove USB access",
    };
    return words;
}

void* usbDriverWindow()
{
    return nullptr;
}

DriverEnd allowAccess(const std::string& root)
{
    // Done by hand meanwhile: no password for it.
    if (accessThere(root)) {
        return {};
    }
    DriverEnd e = ended(asRoot("umask 022 && mkdir -p /etc/udev/rules.d && printf '%s\\n' '" +
                               std::string(RULE) + "' > " + RULE_FILE + " && " + AGAIN),
                        o2n::ui::tr("gui/release/the_rule_could_not_be_written"));
    // The connected console follows a moment later.
    for (int i = 0; e.code.empty() && consoleAccess(root) == 0; i++) {
        if (i == 30) {
            return { "usb_access", o2n::ui::tr("gui/release/the_console_still_cannot_be_opened"),
                     o2n::ui::tr("gui/release/connect_the_cable_again_then_try_once_more") };
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return e;
}

DriverEnd setUpUsbDriver(void*)
{
    return allowAccess("");
}

DriverEnd removeUsbDriver(void*)
{
    return ended(asRoot("rm -f " + std::string(RULE_FILE) + " && " + AGAIN),
                 o2n::ui::tr("gui/release/the_rule_could_not_be_removed"));
}

bool usbDriverThere()
{
    return accessThere("");
}

bool usbDriverOurs()
{
    return access(RULE_FILE, F_OK) == 0;
}

std::string usbByHand(bool remove)
{
    const std::string reload = " && sudo udevadm control --reload-rules";
    return remove ? "sudo rm " + std::string(RULE_FILE) + reload
                  : "echo '" + std::string(RULE) + "' | sudo tee " + RULE_FILE + reload;
}
}
#elif !defined(_WIN32)
namespace o2n::gui
{
const DriverWords& driverWords()
{
    static const DriverWords none;
    return none;
}

void* usbDriverWindow()
{
    return nullptr;
}

DriverEnd setUpUsbDriver(void*)
{
    return {};
}

DriverEnd removeUsbDriver(void*)
{
    return {};
}

bool usbDriverThere()
{
    return true;
}

bool usbDriverOurs()
{
    return false;
}

std::string usbByHand(bool)
{
    return "";
}
}
#endif
