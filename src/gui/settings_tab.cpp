// Settings: where files go, how shader packs are built, which games show,
// and the Ounce2NX source in use.
#include <algorithm>
#include <memory>
#include <thread>

#include "desk.hpp"
#include "engine.hpp"
#include "paths.hpp"
#include "pick.hpp"
#include "screens.hpp"
#include "widgets.hpp"

namespace o2n::gui
{
namespace
{
using namespace o2n::desk;

int cpuThreads()
{
    return std::max(1, (int)std::thread::hardware_concurrency());
}

// The builder's default (o2n_shbuild.py default_jobs): every thread but two.
int defaultThreads()
{
    return std::max(1, cpuThreads() - 2);
}

// A whole number from lo to hi, else -1.
int number(const std::string& v, int lo, int hi)
{
    if (v.empty() || v.size() > 6 ||
        !std::all_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        return -1;
    }
    int n = std::stoi(v);
    return n >= lo && n <= hi ? n : -1;
}

class SettingsTab : public brls::Box
{
  public:
    // A file dialog answers on its own time: after a tab change this page
    // is gone, and only the settings change.
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    ~SettingsTab() override { *alive = false; }

    SettingsTab()
        : Box(brls::Axis::COLUMN)
        , listener([this](const std::string& key) {
            if (key.empty() || key == "doctor" || key == "games" || key == "bundled" ||
                key == "build-app" || key.rfind("nsp:", 0) == 0) {
                fill();
            }
        })
    {
        Page p = page();
        p.root->setGrow(1);
        addView(p.root);
        pageHead(p.header, "Settings");
        col = p.column;

        auto l = group("Files");
        keys   = pathRow(l, "Console keys", [](auto done) {
            pickFile("Your console's prod.keys", settings().keys, { "Keys", "*.keys" }, done);
        }, &settings().keys);
        titles = folderRow(l, "Titles", &settings().titles);
        packs  = folderRow(l, "Shader packs", &settings().output);
        work   = folderRow(l, "Work files", &settings().work);

        l        = group("Shader builds");
        int most = cpuThreads();
        numberRow(l, "Threads", std::to_string(defaultThreads()), &settings().threads, 1, most,
                  "From 1 to " + std::to_string(most));
        numberRow(l, "Memory (GiB)", "Auto", &settings().memory, 1, 4096, "Whole GiB only");
        l->addView((new ListRow("Best of two"))
                       ->add(new Toggle(settings().bestOfTwo == "on", [](bool on) {
                           settings().bestOfTwo = on ? "on" : "";
                           saveSettings();
                       })));
        // Full pack: a rebuild writes the whole pack again (less room on the
        // card, a longer copy). Fix pack: only the changed shaders, in a
        // file beside the pack that alone is copied.
        l->addView((new ListRow("Rebuilds"))
                       ->add(new Segmented({ "Full pack", "Fix pack" },
                                           settings().fixPack == "on" ? 1 : 0, [](int i) {
                                               settings().fixPack = i == 1 ? "on" : "";
                                               saveSettings();
                                           })));

        // Games whose profile is still being made.
        l = group("Games");
        l->addView((new ListRow("Show experimental games"))
                       ->add(new Toggle(settings().experimental != "off", [](bool on) {
                           settings().experimental = on ? "on" : "off";
                           saveSettings();
                           gamesChanged();
                       })));

        l      = group("Ounce2NX");
        source = pathRow(
            l, "Source folder",
            [](auto done) { pickFolder("The Ounce2NX folder", settings().repo, done); }, nullptr);
        carried = new ListRow("This app's version");
        carried->setNote("Commit " + payloadCommit().substr(0, 12));
        use = button("Use", Kind::Secondary, [] {
            goTo(Screen::Setup); // it shows how far it is
            useBundled();
        });
        carried->add(use);
        l->addView(carried);
        build = new ListRow("Build from source");
        start = button("Build", Kind::Secondary, [] { startBuildApp(); });
        stop  = button("Stop", Kind::Danger, [] { stopTask("build-app"); });
        build->add(start);
        build->add(stop);
        stop->setMarginLeft(0);
        l->addView(build);
        problem = new Problem();
        problem->setMarginTop(gap::m);
        col->addView(problem);
        fill();
    }

  private:
    struct PathRow
    {
        PathField f;
        ListRow* row; // its note: what is wrong with it, or which version it is
    };
    TaskListener listener;
    brls::Box* col;
    PathRow keys, titles, packs, work, source;
    ListRow* carried;
    ListRow* build;
    Button* use;
    Button* start;
    Button* stop;
    Problem* problem;

    List* group(const std::string& title)
    {
        col->addView(groupTitle(title, col->getChildren().empty()));
        auto l = new List();
        col->addView(l);
        return l;
    }

    // A path to type or to pick; empty is the default, which the field
    // shows. `value` is null for the source, which is checked first.
    PathRow pathRow(List* l, const std::string& title,
                    std::function<void(std::function<void(const std::string&)>)> pick,
                    std::string* value)
    {
        PathRow r;
        r.f = pathField("", std::move(pick), [this, value, a = alive](const std::string& typed) {
            // Quoted, as Windows' Copy as path gives it, or with ~.
            std::string p = typedPath(typed);
            if (value) {
                *value = p;
                saveSettings();
                afterTools();
                return;
            }
            std::string why;
            bool ok = p.empty() || useRepo(p, why);
            if (*a) {
                fill(); // the field shows the source in use
                if (!ok) {
                    say(source, tidy(why), color::bad());
                }
            }
        });
        r.row = (new ListRow(title))->fill(r.f.box);
        l->addView(r.row);
        return r;
    }

    PathRow folderRow(List* l, const std::string& title, std::string* value)
    {
        return pathRow(l, title, [title, value](auto done) {
            pickFolder(title, *value, [done](const std::string& p) {
                if (!p.empty()) {
                    done(p);
                }
            });
        }, value);
    }

    static void say(PathRow& r, const std::string& what, NVGcolor c)
    {
        r.row->setNote(what, c);
    }

    void numberRow(List* l, const std::string& title, const std::string& placeholder,
                   std::string* value, int lo, int hi, const std::string& rule)
    {
        auto f = new TextField(placeholder);
        f->setGrow(0);
        f->setWidth(BUTTON_WIDTH);
        f->setText(*value);
        auto row = new ListRow(title);
        row->add(f);
        f->onCommit([f, row, value, lo, hi, rule](const std::string& v) {
            bool ok = v.empty() || number(v, lo, hi) >= 0;
            row->setNote(ok ? "" : rule, color::bad());
            if (ok) {
                *value = v;
                saveSettings();
            } else {
                f->setText(*value);
            }
        });
        l->addView(row);
    }

    static void fillPath(PathRow& r, const std::string& value, const std::string& check)
    {
        const json::Value& c = doctorCheck(check);
        r.f.field->setText(value);
        std::string path = c["path"].str();
        r.f.field->setPlaceholder(path.empty() ? "Default" : homeShort(path));
        std::string st = c["status"].str();
        say(r, st.empty() || st == "ok" ? "" : tidy(capital(c["detail"].str())),
            st == "warn" ? color::warn() : color::bad());
    }

    void fill()
    {
        fillPath(keys, settings().keys, "keys");
        fillPath(titles, settings().titles, "titles");
        fillPath(packs, settings().output, "output");
        fillPath(work, settings().work, "work");

        source.f.field->setText(settings().repo);
        source.f.field->setPlaceholder("An Ounce2NX clone");
        const json::Value& h   = hello();
        const json::Value& src = h["source"];
        std::string s;
        if (!h["repo"].str().empty()) {
            std::string commit = src.isNull() ? h["commit"].str() : src["commit"].str();
            s = "Version " + h["version"].str("?") +
                (commit.empty() ? "" : ", commit " + commit.substr(0, 12));
            if (!src.isNull() && src["origin"].str() != "app") {
                s += ", from " + src["owner"].str("?") + "/" + src["repo"].str("?");
            }
        }
        say(source, s, color::text2());
        showIf(carried, !payloadCommit().empty() && !usingBundled());
        enable(use, !running("bundled"));

        const Task& t = task("build-app");
        // A title build reads the runtime that this build rewrites.
        bool titleBuild = anyRunning("nsp:");
        bool can        = canBuildApp();
        std::string lacks;
        for (const char* id : { "devkitpro", "make", "cmake", "ninja" }) {
            const json::Value& c = doctorCheck(id);
            if (!c["status"].str().empty() && c["status"].str() != "ok") {
                lacks += (lacks.empty() ? "" : ", ") + c["title"].str();
            }
        }
        showIf(build, protocolMinor() >= 3 && h["platform"].str() != "windows");
        build->setNote(t.running            ? (progressText(t).empty() ? "Starting" : progressText(t))
                       : !lacks.empty()     ? "Missing: " + lacks
                       : titleBuild         ? "Waits for the title build"
                       : t.ran && t.ok      ? "Built"
                       : t.code == "stopped" ? "Stopped"
                                            : "",
                       t.ran && t.ok && !t.running ? color::ok() : color::text2());
        enable(start, can && !titleBuild);
        showIf(start, !t.running);
        showIf(stop, t.running);
        if (!t.running) { // a failure stays until the next result
            problem->set(t.ran && !t.ok && t.code != "stopped" ? &t : nullptr);
        }
    }
};
} // namespace

brls::View* makeSettingsTab()
{
    return new SettingsTab();
}
} // namespace o2n::gui
