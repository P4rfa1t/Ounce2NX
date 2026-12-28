#include "i18n.hpp"
// Setup: what this computer still needs (the engine's doctor), each with how
// to get it. What is ready folds into one line.
#include <map>
#include <memory>
#include <thread>
#include <vector>

#include "desk.hpp"
#include "engine.hpp"
#include "install.hpp"
#include "pick.hpp"
#include "screens.hpp"
#include "usb_driver.hpp"
#include "widgets.hpp"

namespace o2n::gui
{
using namespace o2n::desk;

void afterTools()
{
    refreshDoctor();
    refreshGames();
}

const json::Value& doctorCheck(const std::string& id)
{
    static const json::Value none;
    const json::Value& c = task("doctor").result["checks"];
    for (size_t i = 0; i < c.size(); i++) {
        if (c[i]["id"].str() == id) {
            return c[i];
        }
    }
    return none;
}

static bool checkOk(const std::string& id) { return doctorCheck(id)["status"].str() == "ok"; }

bool canBuildApp()
{
    return protocolMinor() >= 3 && hello()["platform"].str() != "windows" &&
           checkOk("devkitpro") && checkOk("make") && checkOk("cmake") && checkOk("ninja");
}

void startBuildApp()
{
    // Every button that starts it: not twice, not under a title build
    // (it reads the runtime this rewrites).
    if (running("build-app") || anyRunning("nsp:")) {
        return;
    }
    startTask("build-app", { "build-app" }, [](const Task&) { afterTools(); });
}

void pickKeys(std::function<void()> then)
{
    pickFile(o2n::ui::tr("gui/release/your_console_s_prod_keys"), settings().keys, { o2n::ui::tr("gui/release/keys"), "*.keys" },
             [then](const std::string& p) {
                 if (!p.empty()) {
                     settings().keys = p;
                     saveSettings();
                     refreshDoctor();
                     if (then) {
                         then();
                     }
                 }
             });
}

namespace
{
// The checks as the page lists them; one the engine adds comes after them.
const std::vector<std::string>& listed()
{
    static const std::vector<std::string> ids = {
        "python",       "keys",         "runtime",   "settings_app", "hacbrewpack",
        "switch_tools", "shader_tools", "dotnet",    "shader_python", "memory",
        "work",         "titles",       "output",    "console",      "ffmpeg",
        "usb",
    };
    return ids;
}

// Only for building Ounce2NX from source: one line together.
bool forSource(const std::string& id)
{
    return id == "devkitpro" || id == "make" || id == "cmake" || id == "ninja";
}

NVGcolor checkColor(const std::string& s)
{
    if (s == "ok") {
        return color::ok();
    }
    if (s == "missing") {
        return color::bad();
    }
    if (s == "warn") {
        return color::warn();
    }
    return color::text3();
}

uint32_t checkGlyph(const std::string& s)
{
    if (s == "ok") {
        return glyph::CHECK;
    }
    if (s == "missing") {
        return glyph::ERROR;
    }
    if (s == "warn") {
        return glyph::WARN;
    }
    return glyph::TODO;
}

// "Found version 11, not 10. Install it from dot.net": what is wrong, then
// what to do.
std::string advice(const json::Value& c)
{
    std::string detail = tidy(capital(c["detail"].str()));
    std::string fix    = tidy(capital(c["fix"].str()));
    return detail.empty() || fix.empty() ? detail + fix : detail + ". " + fix;
}

class SetupTab : public brls::Box
{
  public:
    SetupTab()
        : Box(brls::Axis::COLUMN)
        , listener([this](const std::string& key) {
            if (key.empty() || key == "doctor" || key == "setup-python" || key == "build-app" ||
                key == "bundled" || key == "games" || key.rfind("nsp:", 0) == 0) {
                fill();
            } else if (key == SETUP_DRIVER || key == SETUP_DRIVER_REMOVE) {
                if (task(key).ok && !running(key)) {
                    driverThere() = driverOurs() = key == SETUP_DRIVER;
                }
                fill();
                if (!running(key)) {
                    askDriver();
                }
            }
        })
    {
        Page p = page();
        p.root->setGrow(1);
        addView(p.root);
        PageHead h = pageHead(p.header, o2n::ui::tr("gui/app/setup"));
        again      = new IconButton(glyph::REFRESH, o2n::ui::tr("gui/setup/refresh"), [this] {
            refreshDoctor();
            askDriver();
        });
        h.actions->addView(again);
        h.actions->setMarginRight(-ICON_INSET);
        body = vbox();
        p.column->addView(body);
        fill();
        askDriver();
    }

    ~SetupTab() override { *alive = false; }

  private:
    TaskListener listener;
    IconButton* again;
    brls::Box* body;
    std::string madeFor; // the answers the rows were made for
    // Rows with work of their own: the build of Ounce2NX, the extractor's
    // Python, the app's own version.
    struct Working
    {
        ListRow* row;
        Button* start;
        Button* stop;
        bool driver = false; // the USB driver: nothing is wrong without it
        ByHand* byHand = nullptr; // under it, when the app could not do it
        std::string task;
        std::string idle; // the note while nothing runs
    };
    std::vector<Working> working;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

    // The console has its USB driver, as the system said last, and one the
    // app can take off.
    static bool& driverThere()
    {
        static bool there = false;
        return there;
    }
    static bool& driverOurs()
    {
        static bool ours = false;
        return ours;
    }

    void askDriver()
    {
        if (driverWords().code.empty()) {
            return;
        }
        std::thread([this, a = alive] {
            bool there = usbDriverThere(), ours = usbDriverOurs();
            brls::sync([this, a, there, ours] {
                driverThere() = there;
                driverOurs()  = ours;
                if (*a) { // the page may be gone
                    fill();
                }
            });
        }).detach();
    }

    static bool& unfolded()
    {
        static bool on = false;
        return on;
    }

    void fill()
    {
        const Task& t           = task("doctor");
        const json::Value& list = t.result["checks"];
        const Task& b           = task("bundled");
        again->setEnabled(!t.running && !settings().repo.empty());
        std::string key = settings().repo + (t.ran && !t.ok ? "!" + t.code + t.error : "");
        for (size_t i = 0; i < list.size(); i++) {
            key += list[i]["id"].str() + "=" + list[i]["status"].str() + list[i]["detail"].str() +
                   ";";
        }
        key += b.running ? "b+" : b.ran && !b.ok ? "b!" : "";
        key += "|p" + std::to_string(protocolMinor());
        if (key != madeFor) {
            madeFor = key;
            build(t, list);
        }
        for (auto& w : working) {
            const Task& gone = task(SETUP_DRIVER_REMOVE);
            bool removing    = w.driver && gone.started > task(w.task).started;
            const Task& r    = removing ? gone : task(w.task);
            bool restart     = r.code == "restart"; // Windows first
            bool there       = w.driver && driverThere() && !restart;
            // What the app could not do and nobody did by hand since.
            bool open   = r.ran && !r.ok && !r.running && (!w.driver || restart || there == removing);
            bool failed = open && r.code != "stopped";
            bool done        = there && !r.running && !(removing && failed);
            if (done || (w.driver && !failed && !r.running)) {
                w.row->setMark(checkGlyph(done ? "ok" : "optional"),
                               checkColor(done ? "ok" : "optional"));
            } else {
                w.row->setMark(r.running ? glyph::BUSY : glyph::ERROR,
                               r.running ? color::accent() : color::bad());
            }
            w.row->setNote(r.running ? (progressText(r).empty() ? o2n::ui::tr("gui/release/working") : progressText(r))
                           : done    ? (w.driver ? driverWords().there : o2n::ui::tr("gui/release/installed"))
                           : failed  ? errorText(r)
                                     : w.idle,
                           failed && !done ? color::bad() : color::text2());
            showIf(w.start, !r.running && !restart && !(there && !driverOurs()));
            if (w.driver) {
                w.start->setLabel(there ? driverWords().remove : driverWords().install);
                // Also after a No: who cannot give the password may ask
                // somebody who can.
                w.byHand->set(open && !restart ? usbByHand(removing) : "", removing);
            }
            // A title build reads the runtime that the build rewrites.
            enable(w.start, w.task != "build-app" || !anyRunning("nsp:"));
            if (w.stop) {
                showIf(w.stop, r.running);
            }
        }
    }

    List* group(const std::string& title)
    {
        body->addView(groupTitle(title, body->getChildren().empty()));
        auto l = new List();
        body->addView(l);
        return l;
    }

    void work(List* l, const std::string& title, const std::string& idle, const std::string& label,
              const std::string& key, std::function<void()> start)
    {
        Working w;
        w.row   = new ListRow(title);
        w.start = button(label, Kind::Secondary, std::move(start));
        w.stop  = button(o2n::ui::tr("gui/setup/stop"), Kind::Danger, [key] { stopTask(key); });
        w.row->add(w.start);
        w.row->add(w.stop);
        w.stop->setMarginLeft(0);
        w.task = key;
        w.idle = idle;
        l->addView(w.row);
        working.push_back(w);
    }

    // Windows assigns no driver to the console's USB device, and Linux lets only
    // root open it. An install over USB that ends for it offers the same
    // (games_tab.cpp). Once it is there the row takes it off again.
    void driver(List* l)
    {
        Working w;
        w.row   = new ListRow(driverWords().row);
        w.start = button(driverWords().install, Kind::Secondary, [] {
            driverThere() ? removeSetupDriver() : installSetupDriver();
        });
        w.stop  = nullptr;
        w.row->add(w.start);
        w.driver = true;
        w.task   = SETUP_DRIVER;
        w.idle   = driverWords().idle;
        l->addView(w.row);
        w.byHand = new ByHand([this] { askDriver(); });
        l->addView(w.byHand);
        working.push_back(w);
    }

    void addCheck(List* l, const json::Value& c)
    {
        std::string id    = c["id"].str();
        std::string st    = c["status"].str();
        std::string title = c["title"].str(id);
        if ((id == "runtime" || id == "settings_app") && canBuildApp()) {
            work(l, title, o2n::ui::tr("gui/release/not_built"), o2n::ui::tr("gui/release/build"), "build-app", [] { startBuildApp(); });
            return;
        }
        if (id == "shader_python") {
            work(l, title, advice(c), o2n::ui::tr("gui/release/set_up"), "setup-python", [] {
                startTask("setup-python", { "setup-python" }, [](const Task&) { afterTools(); });
            });
            return;
        }
        auto r = new ListRow(title);
        r->setMark(checkGlyph(st), checkColor(st));
        r->setNote(id == "console" ? "" : advice(c));
        if (id == "keys") {
            r->add(button(o2n::ui::tr("gui/release/choose"), Kind::Secondary, [] { pickKeys(nullptr); }));
        } else if (id == "work" || id == "titles" || id == "output") {
            r->add(button(o2n::ui::tr("gui/games/open_settings"), Kind::Secondary, [] { goTo(Screen::Settings); }));
        } else if (id == "console") {
            r->add(button(o2n::ui::tr("gui/setup/open_console"), Kind::Secondary, [] { goTo(Screen::Console); }));
        }
        l->addView(r);
    }

    // No answer to list: no source chosen yet, or the check could not run.
    void buildProblem(List* l, const Task& t)
    {
        bool none = settings().repo.empty() || t.code == "no_repo";
        if (none || t.code == "repo_gone" || t.code == "protocol") {
            auto r = new ListRow(o2n::ui::tr("gui/release/source_folder"));
            r->setMark(glyph::ERROR, color::bad());
            r->setNote(none ? o2n::ui::tr("gui/release/choose_the_folder_of_an_ounce2nx_clone") : errorText(t));
            r->add(button(o2n::ui::tr("gui/release/choose"), Kind::Primary, [] {
                pickFolder(o2n::ui::tr("gui/setup/checkout_picker"), settings().repo, [](const std::string& p) {
                    std::string why;
                    if (!p.empty() && !useRepo(p, why)) {
                        alert(o2n::ui::tr("gui/release/not_an_ounce2nx_folder"), tidy(why));
                    }
                });
            }));
            l->addView(r);
            return;
        }
        auto r = new ListRow(t.code == "no_python"   ? "Python"
                             : t.code == "untrusted" ? o2n::ui::tr("gui/release/downloaded_source")
                                                     : o2n::ui::tr("gui/release/the_check_failed"));
        r->setMark(glyph::ERROR, color::bad());
        r->setNote(t.code == "untrusted" ? o2n::ui::tr("gui/release/its_scripts_run_once_you_allow_it") : errorText(t));
        if (t.code == "no_python") {
            r->add(button(o2n::ui::tr("gui/release/choose"), Kind::Primary, [] {
                pickFile("Python 3", settings().python, { "Python", "python*" },
                         [](const std::string& p) {
                             if (!p.empty()) {
                                 settings().python = p;
                                 saveSettings();
                                 afterTools();
                             }
                         });
            }));
        } else if (t.code == "untrusted") {
            r->add(button(o2n::ui::tr("gui/release/allow"), Kind::Primary,
                          [] { askTrust(settings().repo, [] { afterTools(); }); }));
        }
        l->addView(r);
    }

    void build(const Task& t, const json::Value& list)
    {
        clear(body);
        working.clear();
        List* bads     = nullptr;
        auto attention = [&] {
            bads = bads ? bads : group(o2n::ui::tr("gui/release/needs_attention"));
            return bads;
        };
        const Task& b = task("bundled");
        if (b.running || (b.ran && !b.ok)) {
            // The version this app carries goes in by itself; again after a
            // failure. The source used so far goes on.
            work(attention(), "Ounce2NX " + payloadCommit().substr(0, 8), "", o2n::ui::tr("gui/release/try_again"),
                 "bundled", [] { useBundled(); });
            showIf(working.back().stop, false);
            working.back().stop = nullptr;
            if (b.running) {
                return;
            }
        }
        if (settings().repo.empty() || (t.ran && !t.ok)) {
            buildProblem(attention(), t);
            return;
        }
        if (list.size() == 0) {
            return; // the first answer is on its way
        }
        std::map<std::string, const json::Value*> byId;
        std::vector<std::string> ids = listed();
        for (size_t i = 0; i < list.size(); i++) {
            std::string id = list[i]["id"].str();
            byId[id]       = &list[i];
            if (std::find(ids.begin(), ids.end(), id) == ids.end() && !forSource(id)) {
                ids.push_back(id);
            }
        }
        std::vector<const json::Value*> bad, extra, ready;
        for (const auto& id : ids) {
            auto it = byId.find(id);
            if (it != byId.end()) {
                std::string st = (*it->second)["status"].str();
                (st == "ok" ? ready : st == "optional" ? extra : bad).push_back(it->second);
            }
        }
        std::string lacks; // for a build from source
        for (const char* id : { "devkitpro", "make", "cmake", "ninja" }) {
            auto it = byId.find(id);
            if (it != byId.end() && (*it->second)["status"].str() != "ok") {
                lacks += (lacks.empty() ? "" : ", ") + (*it->second)["title"].str();
            } else if (it != byId.end()) {
                ready.push_back(it->second);
            }
        }
        for (auto* c : bad) {
            addCheck(attention(), *c);
        }
        buildReady(ready, !bads);
        // Windows has no build from source.
        bool source = !lacks.empty() && hello()["platform"].str() != "windows";
        bool usb    = !driverWords().code.empty();
        bool repair = usingBundled() && !b.running && (!b.ran || b.ok);
        if (!extra.empty() || source || usb || repair) {
            auto l = group(o2n::ui::tr("gui/release/optional"));
            if (repair) {
                auto row = new ListRow(o2n::ui::tr("gui/release/this_app_s_version"));
                row->add(button(o2n::ui::tr("gui/setup/repair_bundled"), Kind::Secondary, [] { useBundled(); }));
                l->addView(row);
            }
            if (usb) {
                driver(l);
            }
            for (auto* c : extra) {
                addCheck(l, *c);
            }
            if (source) {
                auto r = new ListRow(o2n::ui::tr("gui/release/build_from_source"));
                r->setMark(glyph::TODO, color::text3());
                // The packages of the one that is not in every system's own.
                std::string dkp = doctorCheck("devkitpro")["fix"].str();
                r->setNote(o2n::ui::tr("gui/release/missing") + lacks + (dkp.empty() ? "" : ". " + dkp));
                l->addView(r);
            }
        }
    }

    // One line; a click shows what is ready, and where it was found.
    void buildReady(const std::vector<const json::Value*>& ready, bool all)
    {
        if (ready.empty()) {
            return;
        }
        auto found = vbox();
        auto arrow = new Icon(glyph::EXPAND, 20, color::text2());
        auto open  = [found, arrow] {
            showIf(found, unfolded());
            arrow->setIcon(unfolded() ? glyph::COLLAPSE : glyph::EXPAND, color::text2());
        };
        auto r = new Row([open] {
            unfolded() = !unfolded();
            open();
        }, OUTSET);
        r->setHeight(CONTROL_HEIGHT);
        r->setMarginTop(all ? 0 : gap::xl);
        r->addView(new Icon(glyph::CHECK, 18, color::ok()));
        auto name = text(all ? o2n::ui::tr("gui/release/everything_is_ready") : std::to_string(ready.size()) + " ready",
                         size::lead, color::text(), Face::SemiBold);
        name->setSingleLine(true);
        name->setMarginLeft(gap::m);
        name->setGrow(1);
        r->addView(name);
        r->addView(arrow);
        body->addView(r);
        // The names under the line's own, the rest in the values' column.
        float in = 18 + gap::m;
        found->setPadding(gap::s, 0, 0, in);
        for (auto* c : ready) {
            auto line = hbox();
            line->setHeight(28);
            auto t = text((*c)["title"].str(), size::note, color::text2());
            t->setSingleLine(true);
            t->setHeight(28); // its middle is the row's
            t->setWidth(LABEL_WIDTH - in);
            t->setShrink(0);
            line->addView(t);
            line->addView(new PathText(capital((*c)["detail"].str()), size::note, color::text3()));
            found->addView(line);
        }
        body->addView(found);
        open();
    }
};
} // namespace

brls::View* makeSetupTab()
{
    return new SetupTab();
}
} // namespace o2n::gui
