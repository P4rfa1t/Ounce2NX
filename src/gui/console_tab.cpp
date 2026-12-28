// Console: how this computer reaches the console's SD card, and what goes
// over: the settings app there, the logs back.
#include <memory>
#include <vector>

#include "desk.hpp"
#include "engine.hpp"
#include "install.hpp"
#include "paths.hpp"
#include "pick.hpp"
#include "screens.hpp"
#include "usb_driver.hpp"
#include "widgets.hpp"

namespace o2n::gui
{
namespace
{
using namespace o2n::desk;

struct Way
{
    const char* id;
    const char* label;
};

const std::vector<Way>& ways()
{
    static const std::vector<Way> w = {
        { "ftp", "Wi-Fi (FTP)" },
        { "usb", "USB cable" },
        { "folder", "SD card" },
    };
    return w;
}

// The way "SD card" while no folder is chosen: the engine copies nowhere.
const char* const NO_FOLDER = "folder";

std::string wayId()
{
    const std::string& v = settings().via;
    if (v.empty() || v == "ftp") {
        return "ftp";
    }
    if (v == "usb" || v == "mtp") {
        return "usb";
    }
    return "folder";
}

// The connection a test result is for: a result for another one is not
// shown.
std::string g_testedFor;

std::string connection()
{
    const auto& s = settings();
    return s.via + "\n" + s.host + "\n" + s.port + "\n" + s.user + "\n" + s.pass;
}

void saveAndCheck()
{
    saveSettings();
    refreshDoctor();
}

// The file to install and the way it goes, while the app runs.
std::string g_nsp;
bool g_nspLan = false;
// What a result shown is for: a result for another file or way is not.
std::string g_sent;

std::string nspWay() { return g_nspLan ? "lan" : "usb"; }

// Its title is being built just now, over it.
bool building(const std::string& nsp)
{
    const json::Value& games = task("games").result["games"];
    for (size_t i = 0; i < games.size(); i++) {
        std::string folder = games[i]["folder"].str();
        if (isTitleOf(folder, nsp) &&
            (running("nsp:" + folder) || running("nsp:" + folder + ":dump"))) {
            return true;
        }
    }
    return false;
}

// A pasted address often has a space at its end.
std::string trimmed(const std::string& v)
{
    size_t a = v.find_first_not_of(" \t");
    return a == std::string::npos ? "" : v.substr(a, v.find_last_not_of(" \t") - a + 1);
}

// The source folder's .env (as for the scripts) counts while no address is
// set here.
bool addressFromEnv()
{
    return settings().host.empty() &&
           doctorCheck("console")["detail"].str().find(".env") != std::string::npos;
}

class ConsoleTab : public brls::Box
{
  public:
    // A file dialog answers on its own time: after a tab change this page
    // is gone, and only the settings change.
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    ~ConsoleTab() override { *alive = false; }

    ConsoleTab()
        : Box(brls::Axis::COLUMN)
        , listener([this](const std::string& key) {
            // A game's copy counts too: the card takes one task at a time.
            // Nor is a title sent while it is built, or without the USB driver.
            if (key.empty() || key == "doctor" || key == "build-app" || isCardTask(key) ||
                key.rfind("nsp:", 0) == 0 || key.rfind(SETUP_DRIVER, 0) == 0) {
                fill();
            }
        })
    {
        Page p = page();
        p.root->setGrow(1);
        addView(p.root);
        pageHead(p.header, "Console");
        brls::Box* col = p.column;

        col->addView(groupTitle("Connection", true));
        auto l     = new List();
        current    = wayId();
        folderPath = current == "folder" && settings().via != NO_FOLDER ? settings().via : "";
        int sel    = 0;
        std::vector<std::string> labels;
        for (size_t i = 0; i < ways().size(); i++) {
            labels.push_back(ways()[i].label);
            if (current == ways()[i].id) {
                sel = (int)i;
            }
        }
        way = new Segmented(labels, sel, [this](int i) {
            current = ways()[i].id;
            settings().via = current == "usb"      ? "usb"
                             : current != "folder" ? ""
                             : folderPath.empty()  ? NO_FOLDER
                                                   : folderPath;
            saveAndCheck();
            fill();
        });
        l->addView((new ListRow("Copy over"))->add(way));

        host   = field("", [](const std::string& v) { settings().host = trimmed(v); });
        port   = field("5000", [](const std::string& v) { settings().port = trimmed(v); });
        user   = field("anonymous", [](const std::string& v) { settings().user = trimmed(v); });
        pass   = field("None", [](const std::string& v) { settings().pass = v; });
        pass->setSecret(true);
        address = pair("Address", host, "Port", port);
        login   = pair("User", user, "Password", pass);
        l->addView(address);
        l->addView(login);
        folder = pathField(
            "The SD card in a card reader",
            [this](std::function<void(const std::string&)> done) {
                pickFolder("The SD card", folderPath, done);
            },
            [this, a = alive](const std::string& typed) {
                std::string p = typedPath(typed);
                if (p.empty()) {
                    return;
                }
                settings().via = p;
                saveAndCheck();
                if (*a) {
                    folderPath = p;
                    fill();
                }
            });
        card = (new ListRow("Folder"))->fill(folder.box);
        l->addView(card);

        result = new ListRow(" ");
        test   = button("Test", Kind::Primary, [] {
            g_testedFor = connection();
            startTask("card", { "card" }, [](const Task& t) {
                // Games with parts removed on the console since the copy,
                // and games whose DLC or version the console changed
                // (protocol 1.14).
                for (const char* k : { "dropped", "followed" }) {
                    const json::Value& games = t.result[k];
                    for (size_t i = 0; i < games.o.size(); i++) {
                        refreshGame(games.o[i].first);
                    }
                }
            });
        });
        result->add(test);
        l->addView(result);
        // Copies need none on these ways, an install over LAN does.
        lanHost = field("For Install over LAN",
                        [](const std::string& v) { settings().host = trimmed(v); });
        lan     = (new ListRow("Address"))->fill(lanHost);
        l->addView(lan);
        col->addView(l);

        col->addView(groupTitle("On the console"));
        l   = new List();
        app = new ListRow("Settings app");
        // Not built yet: Setup builds it.
        openSetup = button("Open Setup", Kind::Secondary, [] { goTo(Screen::Setup); });
        copyApp   = button("Copy to console", Kind::Secondary,
                           [] { startTask("push-settings", { "push-settings" }); });
        app->add(openSetup);
        app->add(copyApp);
        copyApp->setMarginLeft(0);
        l->addView(app);
        // For Update title in the settings app.
        keys       = new ListRow("Console keys");
        chooseKeys = button("Choose…", Kind::Secondary, [] { pickKeys(nullptr); });
        copyKeys   = button("Copy to console", Kind::Secondary,
                            [] { startTask("push-keys", { "push-keys" }); });
        keys->add(chooseKeys);
        keys->add(copyKeys);
        copyKeys->setMarginLeft(0);
        l->addView(keys);
        logs      = new ListRow("Logs and crash reports");
        fetchLogs = button("Fetch", Kind::Secondary,
                           [] { startTask("pull-logs", { "pull-logs" }); });
        logs->add(fetchLogs);
        l->addView(logs);
        col->addView(l);

        nspTitle = groupTitle("Install an NSP file");
        col->addView(nspTitle);
        nspList = new List();
        nsp     = pathField(
            "A game, an update or DLC",
            [](std::function<void(const std::string&)> done) {
                pickFile("NSP file", g_nsp, { "NSP file", "*.nsp" }, done);
            },
            [this, a = alive](const std::string& typed) {
                g_nsp = typedPath(typed);
                if (*a) {
                    fill();
                }
            });
        nspList->addView((new ListRow("File"))->fill(nsp.box));
        nspOver = new Segmented({ "USB", "LAN" }, g_nspLan, [this](int i) {
            g_nspLan = i == 1;
            fill();
        });
        nspList->addView((new ListRow("Install over"))->add(nspOver));
        nspResult = new ListRow(" ");
        nspStart  = button("Install", Kind::Secondary, [] {
            if (!g_nspLan && wantsDriver(FILE_INSTALL, "file")) {
                installDriver(FILE_INSTALL, "file");
                return;
            }
            g_sent = g_nsp + "\n" + nspWay();
            installFile(g_nsp, nspWay());
        });
        nspStop   = button("Stop", Kind::Danger, [] { stopTask(fileInstallKey(nspWay())); });
        nspResult->add(nspStart);
        nspResult->add(nspStop);
        nspStop->setMarginLeft(0);
        nspList->addView(nspResult);
        nspByHand = new ByHand([] { driverDone(FILE_INSTALL, "file"); });
        nspList->addView(nspByHand);
        col->addView(nspList);
        fill();
    }

  private:
    TaskListener listener;
    std::string current; // the way chosen here
    std::string folderPath;
    Segmented* way;
    ListRow* address; // FTP
    ListRow* login;
    ListRow* card;    // a card folder
    ListRow* lan;     // the other ways: the address alone
    TextField* lanHost;
    TextField* host;
    TextField* port;
    TextField* user;
    TextField* pass;
    PathField folder;
    ListRow* result; // how the connection stands
    Button* test;
    ListRow* app;
    Button* openSetup;
    Button* copyApp;
    ListRow* keys;
    Button* chooseKeys;
    Button* copyKeys;
    ListRow* logs;
    Button* fetchLogs;
    Text* nspTitle; // any NSP file into the console
    List* nspList;
    PathField nsp;
    Segmented* nspOver;
    ListRow* nspResult;
    Button* nspStart;
    Button* nspStop;
    ByHand* nspByHand;

    // Two fields in a row, the second with its label before it, each in a
    // column of the grid.
    static ListRow* pair(const std::string& title, TextField* a, const std::string& second,
                         TextField* b)
    {
        auto t = text(second, size::body, color::text());
        t->setSingleLine(true);
        t->setWidth(BUTTON_WIDTH - gap::s);
        t->setMarginLeft(gap::s);
        a->setMarginRight(gap::s);
        b->setGrow(0);
        b->setWidth(BUTTON_WIDTH);
        return (new ListRow(title))->fill(a)->add(t)->add(b);
    }

    TextField* field(const std::string& placeholder, std::function<void(const std::string&)> set)
    {
        auto f = new TextField(placeholder);
        f->onCommit([this, set](const std::string& v) {
            set(v);
            saveAndCheck();
            fill();
        });
        return f;
    }

    // A task's progress, result or failure in the note of its row.
    static void taskNote(ListRow* row, const Task& t, const std::string& idle,
                         const std::string& done)
    {
        bool failed = t.ran && !t.ok && !t.running && t.code != "stopped";
        row->setNote(t.running      ? (progressText(t).empty() ? "Copying" : progressText(t))
                     : failed       ? errorText(t)
                     : t.ran && t.ok ? done
                                    : idle,
                     failed                          ? color::bad()
                     : t.ran && t.ok && !t.running ? color::ok()
                                                   : color::text2());
    }

    void fill()
    {
        bool ftp    = current == "ftp";
        bool reader = current == "folder";
        showIf(address, ftp);
        showIf(login, ftp);
        showIf(card, reader);
        showIf(lan, !ftp && protocolMinor() >= 18);
        folder.field->setText(folderPath);
        host->setText(settings().host);
        lanHost->setText(settings().host);
        host->setPlaceholder(addressFromEnv() ? "From .env" : "192.168.1.20");
        port->setText(settings().port);
        user->setText(settings().user);
        pass->setText(settings().pass);

        const Task& t = task("card");
        bool busy     = cardBusy();
        // While a copy runs, its connection stays as it is.
        way->setEnabled(!busy);
        for (TextField* f : { host, port, user, pass, lanHost, folder.field }) {
            f->setEnabled(!busy);
        }
        enable(folder.browse, !busy);
        bool tested = t.ran && g_testedFor == connection();
        bool noRepo = settings().repo.empty();
        // What the connection still needs (every card action waits for it).
        std::string lacks = noRepo                                                 ? "Finish Setup first"
                            : ftp && settings().host.empty() && !addressFromEnv() ? "Enter the address"
                            : reader && folderPath.empty()                         ? "Choose the folder"
                                                                                   : "";
        bool ready = lacks.empty();
        enable(test, !busy && ready);
        std::string how = noRepo || reader ? ""
                          : ftp            ? "The FTP app on the console shows it"
                                           : "On the console, open Transfer files in Ounce2NX";
        auto say = [this](uint32_t glyph, NVGcolor c, const std::string& title,
                          const std::string& note, NVGcolor nc) {
            result->setMark(glyph, c);
            result->title->setText(title);
            result->setNote(note, nc);
        };
        if (t.running) {
            say(glyph::BUSY, color::accent(), "Connecting", "", color::text2());
        } else if (busy) {
            say(glyph::BUSY, color::accent(), anyRunning("install:") ? "Installing" : "Copying", "",
                color::text2());
        } else if (!ready) {
            say(glyph::TODO, color::text3(), lacks, how, color::text2());
        } else if (tested && !t.ok) {
            say(glyph::ERROR, color::bad(), "Not connected", errorText(t), color::bad());
        } else if (tested) {
            const json::Value& games = t.result["games"];
            std::string s;
            for (size_t i = 0; i < games.size(); i++) {
                s += (i ? ", " : "") + games[i].str();
            }
            say(glyph::CHECK, color::ok(), "Connected",
                s.empty() ? "No games on the SD card yet" : "Games: " + s, color::text2());
        } else {
            say(glyph::TODO, color::text3(), "Not tested", ftp ? "" : how, color::text2());
        }

        const Task& l = task("pull-logs");
        size_t n      = l.result["files"].size();
        enable(fetchLogs, !busy && ready);
        // Where they are now; none is said.
        logs->setPath(l.ok && !l.running && n > 0 ? l.result["dir"].str() : "", openFolder);
        taskNote(logs, l, "", n > 0 ? "" : "No logs on the console");

        const Task& a = task("push-settings");
        bool built    = !noRepo && doctorCheck("settings_app")["status"].str() != "missing";
        bool building = task("build-app").running;
        enable(copyApp, !busy && built && !building && ready);
        showIf(copyApp, built);
        showIf(openSetup, !built);
        if (!built || building) {
            app->setNote(building ? "Being built" : "Not built");
        } else {
            taskNote(app, a, "", "Copied, start it from the homebrew menu");
        }
        bool chosen = doctorCheck("keys")["status"].str() == "ok";
        showIf(keys, !noRepo && protocolMinor() >= 29);
        showIf(chooseKeys, !chosen);
        showIf(copyKeys, chosen);
        enable(copyKeys, !busy && ready);
        taskNote(keys, task("push-keys"), "", "Copied");
        fillNsp();
    }

    void fillNsp()
    {
        bool known = protocolMinor() >= 28;
        showIf(nspTitle, known);
        showIf(nspList, known);
        const Task& t      = task(fileInstallKey(nspWay()));
        const Task& driver = task(driverKey(FILE_INSTALL, "file"));
        bool on            = !installingFile().empty();
        bool wants         = !g_nspLan && wantsDriver(FILE_INSTALL, "file");
        bool allowed       = !g_nspLan && !wants && driver.ran && driver.ok && driver.finished > t.finished;
        bool ours          = t.ran && g_sent == g_nsp + "\n" + nspWay();
        bool made          = building(g_nsp);
        nsp.field->setText(g_nsp);
        nsp.field->setEnabled(!on);
        enable(nsp.browse, !on);
        nspOver->setChosen(g_nspLan);
        nspOver->setEnabled(!on);
        nspList->setProgress(on, progressFraction(t));

        std::string lacks = settings().repo.empty()       ? "Finish Setup first"
                            : g_nsp.empty()               ? "Choose the file"
                            : g_nspLan && !hasAddress() ? "Enter the address"
                                                          : "";
        auto say = [this](uint32_t glyph, NVGcolor c, const std::string& title,
                          const std::string& note, NVGcolor nc = color::text2()) {
            nspResult->setMark(glyph, c);
            nspResult->title->setText(title);
            nspResult->setNote(note, nc);
        };
        const std::string how = "On the console, open Ounce2NX, System, Install a title";
        const json::Value& r  = t.result;
        if (on) {
            say(glyph::BUSY, color::accent(), "Installing", progressText(t));
        } else if (driver.running) {
            say(glyph::BUSY, color::accent(), driverWords().row, progressText(driver));
        } else if (!lacks.empty()) {
            say(glyph::TODO, color::text3(), lacks, how);
        } else if (made) {
            say(glyph::TODO, color::text3(), "Being built", "");
        } else if (cardBusy()) {
            say(glyph::TODO, color::text3(), "Not installed", "The console is busy");
        } else if (wants) {
            bool failed = driver.ran && !driver.ok && driver.finished > t.finished;
            bool no     = driver.code == "stopped";
            say(failed && !no ? glyph::ERROR : glyph::WARN, failed && !no ? color::bad() : color::warn(),
                driverWords().row,
                !failed ? driverWords().needed : no ? driverWords().refused : errorText(driver),
                failed && !no ? color::bad() : color::text2());
        } else if (allowed) {
            say(glyph::CHECK, color::ok(), driverWords().row, driverWords().done);
        } else if (ours && !t.ok && t.code != "stopped") {
            say(glyph::ERROR, color::bad(), "Not installed", errorText(t), color::bad());
        } else if (ours && t.ok && r["ended"].str() == "exit") {
            say(glyph::CHECK, color::ok(), "Installed", "");
        } else if (ours && t.ok) {
            // An installer that does not say how it went.
            bool all = r["complete"].truthy();
            say(all ? glyph::CHECK : glyph::WARN, all ? color::ok() : color::warn(),
                all ? "Sent" : "Stopped early",
                all ? "The console shows the result" : "The console shows why");
        } else {
            say(glyph::TODO, color::text3(), "Not installed", how);
        }
        nspStart->setLabel(wants ? driverWords().install : "Install");
        showIf(nspStart, !on);
        showIf(nspStop, on);
        enable(nspStart, lacks.empty() && !made && !cardBusy() && !driver.running);
        nspByHand->set(wants ? driverByHand(FILE_INSTALL, "file") : "");
    }
};
} // namespace

bool hasAddress() { return !settings().host.empty() || addressFromEnv(); }

brls::View* makeConsoleTab()
{
    return new ConsoleTab();
}
} // namespace o2n::gui
