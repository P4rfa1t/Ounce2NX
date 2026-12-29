#include "i18n.hpp"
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
    std::string label;
};

const std::vector<Way>& ways()
{
    static const std::vector<Way> w = {
        { "ftp", o2n::ui::tr("gui/console/wifi_ftp") },
        { "usb", o2n::ui::tr("gui/console/usb_cable") },
        { "folder", o2n::ui::tr("gui/release/sd_card") },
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
int g_nspWay = 0; // 0: usb, 1: mtp (DBI), 2: lan
// What a result shown is for: a result for another file or way is not.
std::string g_sent;

std::string nspWay()
{
    if (g_nspWay == 1) {
        return "mtp";
    }
    if (g_nspWay == 2) {
        return "lan";
    }
    return "usb";
}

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
        pageHead(p.header, o2n::ui::tr("gui/app/console"));
        brls::Box* col = p.column;

        col->addView(groupTitle(o2n::ui::tr("gui/console/connection"), true));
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
        l->addView((new ListRow(o2n::ui::tr("gui/console/copy_over")))->add(way));

        host   = field("", [](const std::string& v) { settings().host = trimmed(v); });
        port   = field("5000", [](const std::string& v) { settings().port = trimmed(v); });
        user   = field("anonymous", [](const std::string& v) { settings().user = trimmed(v); });
        pass   = field(o2n::ui::tr("gui/console/none"), [](const std::string& v) { settings().pass = v; });
        pass->setSecret(true);
        address = pair(o2n::ui::tr("gui/console/address"), host, o2n::ui::tr("gui/console/port"), port);
        login   = pair(o2n::ui::tr("gui/console/user"), user, o2n::ui::tr("gui/console/password"), pass);
        l->addView(address);
        l->addView(login);
        folder = pathField(
            o2n::ui::tr("gui/release/the_sd_card_in_a_card_reader"),
            [this](std::function<void(const std::string&)> done) {
                pickFolder(o2n::ui::tr("gui/console/card_picker"), folderPath, done);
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
        card = (new ListRow(o2n::ui::tr("gui/release/folder")))->fill(folder.box);
        l->addView(card);

        result = new ListRow(" ");
        test   = button(o2n::ui::tr("gui/release/test"), Kind::Primary, [] {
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
        lanHost = field(o2n::ui::tr("gui/release/for_install_over_lan"),
                        [](const std::string& v) { settings().host = trimmed(v); });
        lan     = (new ListRow(o2n::ui::tr("gui/console/address")))->fill(lanHost);
        l->addView(lan);
        col->addView(l);

        col->addView(groupTitle(o2n::ui::tr("gui/remove/console")));
        l   = new List();
        app = new ListRow(o2n::ui::tr("gui/console/settings_app"));
        // Not built yet: Setup builds it.
        openSetup = button(o2n::ui::tr("gui/console/open_setup"), Kind::Secondary, [] { goTo(Screen::Setup); });
        copyApp   = button(o2n::ui::tr("gui/console/copy_to_console"), Kind::Secondary,
                           [] { startTask("push-settings", { "push-settings" }); });
        app->add(openSetup);
        app->add(copyApp);
        copyApp->setMarginLeft(0);
        l->addView(app);
        // For Update title in the settings app.
        keys       = new ListRow(o2n::ui::tr("gui/release/console_keys"));
        chooseKeys = button(o2n::ui::tr("gui/release/choose"), Kind::Secondary, [] { pickKeys(nullptr); });
        copyKeys   = button(o2n::ui::tr("gui/console/copy_to_console"), Kind::Secondary,
                            [] { startTask("push-keys", { "push-keys" }); });
        keys->add(chooseKeys);
        keys->add(copyKeys);
        copyKeys->setMarginLeft(0);
        l->addView(keys);
        logs      = new ListRow(o2n::ui::tr("gui/release/logs_and_crash_reports"));
        fetchLogs = button(o2n::ui::tr("gui/release/fetch"), Kind::Secondary,
                           [] { startTask("pull-logs", { "pull-logs" }); });
        logs->add(fetchLogs);
        l->addView(logs);
        col->addView(l);

        nspTitle = groupTitle(o2n::ui::tr("gui/release/install_an_nsp_file"));
        col->addView(nspTitle);
        nspList = new List();
        nsp     = pathField(
            o2n::ui::tr("gui/release/a_game_an_update_or_dlc"),
            [](std::function<void(const std::string&)> done) {
                pickFile(o2n::ui::tr("gui/release/nsp_file"), g_nsp, { o2n::ui::tr("gui/release/nsp_file"), "*.nsp" }, done);
            },
            [this, a = alive](const std::string& typed) {
                g_nsp = typedPath(typed);
                if (*a) {
                    fill();
                }
            });
        nspList->addView((new ListRow(o2n::ui::tr("gui/release/file")))->fill(nsp.box));
        nspHasMtp = protocolMinor() == 0 || protocolMinor() >= 29;
        if (!nspHasMtp && g_nspWay == 1) {
            g_nspWay = 0;
        }
        std::vector<std::string> nspLabels =
            nspHasMtp ? std::vector<std::string>{ "USB", o2n::ui::tr("gui/release/mtp_dbi"),
                                                  o2n::ui::tr("gui/release/lan") }
                      : std::vector<std::string>{ "USB", o2n::ui::tr("gui/release/lan") };
        int nspSel = nspHasMtp ? g_nspWay : (g_nspWay == 2 ? 1 : 0);
        nspOver    = new Segmented(nspLabels, nspSel, [this](int i) {
            g_nspWay = nspHasMtp ? i : (i == 1 ? 2 : 0);
            fill();
        });
        nspList->addView((new ListRow(o2n::ui::tr("gui/release/install_over")))->add(nspOver));
        nspResult = new ListRow(" ");
        nspStart  = button(o2n::ui::tr("gui/release/install"), Kind::Secondary, [] {
            if (nspWay() == "usb" && wantsDriver(FILE_INSTALL, "file")) {
                installDriver(FILE_INSTALL, "file");
                return;
            }
            g_sent = g_nsp + "\n" + nspWay();
            installFile(g_nsp, nspWay());
        });
        nspStop   = button(o2n::ui::tr("gui/setup/stop"), Kind::Danger, [] { stopTask(fileInstallKey(nspWay())); });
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
    bool nspHasMtp = false;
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
        row->setNote(t.running      ? (progressText(t).empty() ? o2n::ui::tr("gui/games/copying") : progressText(t))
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
        host->setPlaceholder(addressFromEnv() ? o2n::ui::tr("gui/release/from_env") : "192.168.1.20");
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
        std::string lacks = noRepo                                                 ? o2n::ui::tr("gui/release/finish_setup_first")
                            : ftp && settings().host.empty() && !addressFromEnv() ? o2n::ui::tr("gui/release/enter_the_address")
                            : reader && folderPath.empty()                         ? o2n::ui::tr("gui/release/choose_the_folder")
                                                                                   : "";
        bool ready = lacks.empty();
        enable(test, !busy && ready);
        std::string how = noRepo || reader ? ""
                          : ftp            ? o2n::ui::tr("gui/release/the_ftp_app_on_the_console_shows_it")
                                           : o2n::ui::tr("gui/release/on_the_console_open_transfer_files_in_ounce2nx");
        auto say = [this](uint32_t glyph, NVGcolor c, const std::string& title,
                          const std::string& note, NVGcolor nc) {
            result->setMark(glyph, c);
            result->title->setText(title);
            result->setNote(note, nc);
        };
        if (t.running) {
            say(glyph::BUSY, color::accent(), o2n::ui::tr("gui/release/connecting"), "", color::text2());
        } else if (busy) {
            say(glyph::BUSY, color::accent(), anyRunning("install:") ? o2n::ui::tr("gui/release/installing") : o2n::ui::tr("gui/games/copying"), "",
                color::text2());
        } else if (!ready) {
            say(glyph::TODO, color::text3(), lacks, how, color::text2());
        } else if (tested && !t.ok) {
            say(glyph::ERROR, color::bad(), o2n::ui::tr("gui/release/not_connected"), errorText(t), color::bad());
        } else if (tested) {
            const json::Value& games = t.result["games"];
            std::string s;
            for (size_t i = 0; i < games.size(); i++) {
                s += (i ? ", " : "") + games[i].str();
            }
            say(glyph::CHECK, color::ok(), o2n::ui::tr("gui/release/connected"),
                s.empty() ? o2n::ui::tr("gui/release/no_games_on_the_sd_card_yet") : o2n::ui::tr("gui/release/games") + s, color::text2());
        } else {
            say(glyph::TODO, color::text3(), o2n::ui::tr("gui/release/not_tested"), ftp ? "" : how, color::text2());
        }

        const Task& l = task("pull-logs");
        size_t n      = l.result["files"].size();
        enable(fetchLogs, !busy && ready);
        // Where they are now; none is said.
        logs->setPath(l.ok && !l.running && n > 0 ? l.result["dir"].str() : "", openFolder);
        taskNote(logs, l, "", n > 0 ? "" : o2n::ui::tr("gui/release/no_logs_on_the_console"));

        const Task& a = task("push-settings");
        bool built    = !noRepo && doctorCheck("settings_app")["status"].str() != "missing";
        bool building = task("build-app").running;
        enable(copyApp, !busy && built && !building && ready);
        showIf(copyApp, built);
        showIf(openSetup, !built);
        if (!built || building) {
            app->setNote(building ? o2n::ui::tr("gui/release/being_built") : o2n::ui::tr("gui/release/not_built"));
        } else {
            taskNote(app, a, "", o2n::ui::tr("gui/release/copied_start_it_from_the_homebrew_menu"));
        }
        bool chosen = doctorCheck("keys")["status"].str() == "ok";
        showIf(keys, !noRepo && protocolMinor() >= 29);
        showIf(chooseKeys, !chosen);
        showIf(copyKeys, chosen);
        enable(copyKeys, !busy && ready);
        taskNote(keys, task("push-keys"), "", o2n::ui::tr("gui/console/keys_copied"));
        fillNsp();
    }

    void fillNsp()
    {
        bool known = protocolMinor() >= 28;
        showIf(nspTitle, known);
        showIf(nspList, known);
        const std::string way = nspWay();
        bool isUsb         = way == "usb";
        bool isMtp         = way == "mtp";
        bool isLan         = way == "lan";
        const Task& t      = task(fileInstallKey(way));
        const Task& driver = task(driverKey(FILE_INSTALL, "file"));
        bool on            = !installingFile().empty();
        bool wants         = isUsb && wantsDriver(FILE_INSTALL, "file");
        bool allowed       = isUsb && !wants && driver.ran && driver.ok && driver.finished > t.finished;
        bool ours          = t.ran && g_sent == g_nsp + "\n" + way;
        bool made          = building(g_nsp);
        nsp.field->setText(g_nsp);
        nsp.field->setEnabled(!on);
        enable(nsp.browse, !on);
        nspOver->setChosen(nspHasMtp ? g_nspWay : (isLan ? 1 : 0));
        nspOver->setEnabled(!on);
        nspList->setProgress(on, progressFraction(t));

        std::string lacks = settings().repo.empty()    ? o2n::ui::tr("gui/release/finish_setup_first")
                            : g_nsp.empty()            ? o2n::ui::tr("gui/release/choose_the_file")
                            : isLan && !hasAddress()   ? o2n::ui::tr("gui/release/enter_the_address")
                                                       : "";
        auto say = [this](uint32_t glyph, NVGcolor c, const std::string& title,
                          const std::string& note, NVGcolor nc = color::text2()) {
            nspResult->setMark(glyph, c);
            nspResult->title->setText(title);
            nspResult->setNote(note, nc);
        };
        const std::string how =
            isMtp ? o2n::ui::tr("gui/release/on_the_console_open_dbi_run_mtp_responder")
            : isUsb && nspHasMtp
                ? o2n::ui::tr("gui/release/on_the_console_open_install_a_title_or_dbi_mtp")
                : o2n::ui::tr("gui/release/on_the_console_open_ounce2nx_system_install_a_title");
        const json::Value& r  = t.result;
        if (on) {
            say(glyph::BUSY, color::accent(), o2n::ui::tr("gui/release/installing"), progressText(t));
        } else if (driver.running) {
            say(glyph::BUSY, color::accent(), driverWords().row, progressText(driver));
        } else if (!lacks.empty()) {
            say(glyph::TODO, color::text3(), lacks, how);
        } else if (made) {
            say(glyph::TODO, color::text3(), o2n::ui::tr("gui/release/being_built"), "");
        } else if (cardBusy()) {
            say(glyph::TODO, color::text3(), o2n::ui::tr("gui/setup/not_installed"), o2n::ui::tr("gui/release/the_console_is_busy"));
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
            say(glyph::ERROR, color::bad(), o2n::ui::tr("gui/setup/not_installed"), errorText(t), color::bad());
        } else if (ours && t.ok && r["ended"].str() == "exit") {
            say(glyph::CHECK, color::ok(), o2n::ui::tr("gui/release/installed"), "");
        } else if (ours && t.ok) {
            // An installer that does not say how it went.
            bool all = r["complete"].truthy();
            say(all ? glyph::CHECK : glyph::WARN, all ? color::ok() : color::warn(),
                all ? o2n::ui::tr("gui/release/sent") : o2n::ui::tr("gui/release/stopped_early"),
                all ? o2n::ui::tr("gui/release/the_console_shows_the_result") : o2n::ui::tr("gui/release/the_console_shows_why"));
        } else {
            say(glyph::TODO, color::text3(), o2n::ui::tr("gui/setup/not_installed"), how);
        }
        nspStart->setLabel(wants ? driverWords().install : o2n::ui::tr("gui/release/install"));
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
