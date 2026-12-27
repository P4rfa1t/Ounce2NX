// Installs from this computer (install.hpp).
#include "install.hpp"

#include <algorithm>
#include <thread>

#include <borealis.hpp>

#include "usb_driver.hpp"

namespace o2n::gui
{
bool driverMissing(const Task& t)
{
    return !t.ok && !t.code.empty() && t.code == driverWords().code;
}

std::string driverKey(const std::string& folder, const std::string& id)
{
    return "usb-driver:" + folder + ":" + id;
}

bool wantsDriver(const std::string& folder, const std::string& id)
{
    unsigned long long asked = 0;
    for (const auto& key : { "install:" + folder + ":usb", "install:" + folder + ":usb:dump" }) {
        const Task& t = task(key);
        if (t.running) {
            return false;
        }
        if (t.ran && driverMissing(t)) {
            asked = std::max(asked, t.finished);
        }
    }
    for (const auto& key : { driverKey(folder, id), std::string(SETUP_DRIVER) }) {
        const Task& d = task(key);
        if (d.ran && d.finished > asked && (d.ok || d.code == "restart")) {
            return false;
        }
    }
    return asked;
}

static void startDriver(const std::string& key)
{
    unsigned long long run =
        beginLocalTask(key, driverWords().installing, driverWords().activity);
    if (!run) {
        return;
    }
    void* window = usbDriverWindow();
    std::thread([key, run, window] {
        DriverEnd e = setUpUsbDriver(window);
        brls::sync([key, run, e] { endLocalTask(key, run, e.code, e.error, e.fix); });
    }).detach();
}

void installDriver(const std::string& folder, const std::string& id)
{
    startDriver(driverKey(folder, id));
}

void driverDone(const std::string& folder, const std::string& id)
{
    const std::string key  = driverKey(folder, id);
    unsigned long long run = beginLocalTask(key, driverWords().installing, driverWords().activity);
    if (run) {
        endLocalTask(key, run);
    }
}

std::string driverByHand(const std::string& folder, const std::string& id)
{
    if (!wantsDriver(folder, id)) {
        return "";
    }
    const Task& own   = task(driverKey(folder, id));
    const Task& setup = task(SETUP_DRIVER);
    const Task& t     = own.finished > setup.finished ? own : setup;
    return t.ran && !t.ok && !own.running && !setup.running ? usbByHand(false) : "";
}

void installSetupDriver()
{
    startDriver(SETUP_DRIVER);
}

void removeSetupDriver()
{
    unsigned long long run =
        beginLocalTask(SETUP_DRIVER_REMOVE, driverWords().removing, driverWords().activityOff);
    if (!run) {
        return;
    }
    void* window = usbDriverWindow();
    std::thread([run, window] {
        DriverEnd e = removeUsbDriver(window);
        brls::sync([run, e] {
            // No step says any more that the driver is installed.
            if (endLocalTask(SETUP_DRIVER_REMOVE, run, e.code, e.error, e.fix) && e.code.empty()) {
                forgetTasks(SETUP_DRIVER);
            }
        });
    }).detach();
}

namespace
{
std::string g_file; // the last one sent
}

std::string fileInstallKey(const std::string& way)
{
    return std::string("install:") + FILE_INSTALL + ":" + way;
}

void installFile(const std::string& path, const std::string& way)
{
    if (cardBusy()) {
        return;
    }
    forgetTasks(fileInstallKey(""));
    g_file = path;
    startTask(fileInstallKey(way), { "install-file", path, way }, [](const Task& t) {
        // A title built here: its game's page counts it as installed.
        std::string game = t.result["game"].str();
        if (t.ok && !game.empty()) {
            refreshGame(game);
        }
    });
}

std::string installingFile()
{
    return anyRunning(fileInstallKey("")) ? g_file : "";
}

bool isTitleOf(const std::string& folder, const std::string& path)
{
    std::string title = task("state:" + folder).result["game"]["name"].str();
    std::string file  = path.substr(path.find_last_of("/\\") + 1);
    return !title.empty() && (file == title + ".nsp" || file == title + " Update.nsp" ||
                              file == title + " (module dump).nsp");
}
} // namespace o2n::gui
