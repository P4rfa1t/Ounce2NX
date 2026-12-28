// Console keys: Update title opens an installed title with the player's own
// prod.keys, as this app has no keys. The desktop app copies them into the
// Ounce2NX folder, or the player chooses the file on the SD card, which app.ini
// remembers. This app copies nothing.
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>

#include <algorithm>
#include <memory>

#include "games.hpp"
#include "kit.hpp"
#include "screens.hpp"

namespace o2n::ui
{
namespace
{
constexpr const char* TITLE = "Select prod.keys";

// The screen the folders are shown on, one after the other.
struct Picker
{
    Screen* screen;
    std::function<void()> then;
};
using Picked = std::shared_ptr<Picker>;

void showFolder(Picked p, const std::string& folder, const std::string& row);

bool keysFile(const std::string& name)
{
    return name.size() > 5 && strcasecmp(name.c_str() + name.size() - 5, ".keys") == 0;
}

void choose(Picked p, const std::string& path)
{
    O2nKeyset k;
    std::string old = appIni().keys;
    if (path.size() >= sizeof(appIni().keys) || !o2n_keyset_load((cardRoot() + path).c_str(), &k)) {
        alert(question("No console keys in ", path.substr(path.rfind('/') + 1), ""),
              "Select the prod.keys of your console.");
        return;
    }
    path.copy(appIni().keys, path.size());
    appIni().keys[path.size()] = 0;
    if (!saveAppIni()) {
        old.copy(appIni().keys, old.size());
        appIni().keys[old.size()] = 0;
        alert("Couldn't save the setting", "Check the SD card, then try again.");
        return;
    }
    brls::Application::popActivity(brls::TransitionAnimation::FADE, p->then);
}

// A folder of the SD card: its files with keys, then its folders. `folder`
// is a path from the card's top without a slash at its end: "" is the top.
Pane* folderPage(Picked p, const std::string& folder)
{
    std::vector<std::string> files, folders;
    if (DIR* d = opendir((cardRoot() + folder + "/").c_str())) {
        while (dirent* e = readdir(d)) {
            std::string name = e->d_name;
            struct stat st;
            if (name[0] == '.' || stat((cardRoot() + folder + "/" + name).c_str(), &st)) {
                continue;
            }
            if (S_ISDIR(st.st_mode)) {
                folders.push_back(name);
            } else if (keysFile(name)) {
                files.push_back(name);
            }
        }
        closedir(d);
    }
    auto before = [](const std::string& a, const std::string& b) {
        return strcasecmp(a.c_str(), b.c_str()) < 0;
    };
    std::sort(files.begin(), files.end(), before);
    std::sort(folders.begin(), folders.end(), before);

    auto page = new Pane();
    page->standAlone();
    for (const std::string& name : files) {
        auto r = new Row(name, Row::Kind::Setting);
        r->onPress([p, folder, name] { choose(p, folder + "/" + name); });
        page->add(r);
    }
    for (const std::string& name : folders) {
        auto r = new Row(name, Row::Kind::Action);
        r->onPress([p, folder, name] { showFolder(p, folder + "/" + name, ""); });
        page->add(r);
    }
    if (page->empty()) {
        page->addText("No keys here");
    }
    if (!folder.empty()) { // B goes up one folder, and leaves at the top
        size_t cut = folder.rfind('/');
        page->registerAction("Back", brls::BUTTON_B, [p, folder, cut](brls::View*) {
            showFolder(p, folder.substr(0, cut), folder.substr(cut + 1));
            return true;
        });
    }
    return page;
}

void showState(Screen* s, const std::string& folder)
{
    s->setState(folder.empty() ? "SD card" : fit(folder, 20, 600), color::secondary());
}

// With the focus on `row`, or on the first one.
void showFolder(Picked p, const std::string& folder, const std::string& row)
{
    Pane* page = folderPage(p, folder);
    p->screen->replace(page, [page, row] {
        Row* r = page->find(row);
        brls::Application::giveFocus(r ? static_cast<brls::View*>(r) : page);
    });
    showState(p->screen, folder);
}

bool there(const std::string& path)
{
    struct stat st;
    return stat((cardRoot() + path).c_str(), &st) == 0;
}

// The file in use, or "": the chosen one while it is there, else the desktop
// app's copy (scripts/sdftp.py push-keys).
std::string keysPath()
{
    const std::string chosen = appIni().keys;
    if (!chosen.empty() && there(chosen)) {
        return chosen;
    }
    const std::string copied = root().substr(cardRoot().size()) + "/keys/prod.keys";
    return there(copied) ? copied : "";
}
}

bool loadKeys(O2nKeyset& out)
{
    std::string path = keysPath();
    return !path.empty() && o2n_keyset_load((cardRoot() + path).c_str(), &out);
}

std::string keysState(bool& missing)
{
    std::string path = keysPath();
    missing = path.empty() && appIni().keys[0];
    return !path.empty() ? path : missing ? "Missing" : "Not selected";
}

void chooseKeys(std::function<void()> then)
{
    // Where the file in use is, or where dump tools leave it.
    std::string folder, last = keysPath();
    if (!last.empty()) {
        folder = last.substr(0, last.rfind('/'));
    } else if (there("/switch/prod.keys")) {
        folder = "/switch";
    }
    auto p = std::make_shared<Picker>();
    p->then = std::move(then);
    p->screen = openPage(TITLE, folderPage(p, folder));
    showState(p->screen, folder);
}
}
