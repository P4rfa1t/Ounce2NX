#include "i18n.hpp"
// Settings: where files go, how shader packs are built, which games show,
// and the Ounce2NX source in use.
#include <algorithm>
#include <filesystem>
#include <memory>
#include <thread>

#include "desk.hpp"
#include "engine.hpp"
#include "paths.hpp"
#include "pick.hpp"
#include "screens.hpp"
#include "widgets.hpp"

extern "C" {
#include "o2n/dump.h"
#include "o2n/settings_model.h"
}

namespace o2n::gui
{
namespace
{
using namespace o2n::desk;

template <typename T>
void saveChoice(T& value, T next, Segmented* control, int& selected, int nextIndex,
                const std::string& title)
{
    T previous = value;
    value = next;
    std::string error;
    if (!saveSettings(&error)) {
        value = previous;
        control->setChosen(selected);
        alert(title, error);
        return;
    }
    selected = nextIndex;
}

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

// Edit only the selected file. A game row always shows its own override,
// even if the card-wide choice would produce the same rate at launch.
class SpillRow : public ListRow
{
  public:
    SpillRow(const std::string& title, const std::string& folder)
        : ListRow(title, 0)
    {
        const std::string path = folder + "/" O2N_SETTINGS_NAME;
        O2nConfig cfg;
        if (!o2n_config_load(&cfg, path.c_str())) {
            setNote(ui::tr("gui/swap/read_failed"), color::bad());
            return;
        }
        selected = o2n_raw_spill_choice(&cfg);
        control = new Select({ui::tr("gui/swap/default"), ui::tr("gui/swap/auto"),
                              ui::trf("gui/swap/rate", 1), ui::trf("gui/swap/rate", 2),
                              ui::trf("gui/swap/rate", 4), ui::tr("gui/swap/experimental")},
                             selected, [this, path](int i) {
            if (o2n_raw_spill_save(path.c_str(), i)) {
                selected = i;
            } else {
                control->setChosen(selected);
                alert(ui::tr("gui/swap/save_failed"), path);
            }
        });
        add(control);
    }

  private:
    int selected;
    Select* control;
};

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
        pageHead(p.header, o2n::ui::tr("gui/remove/part_settings"));
        col = p.column;

        auto l = group(ui::tr("gui/settings/language"));
        auto language = new Segmented({ ui::tr("gui/settings/auto"), ui::tr("gui/settings/english"),
                                        ui::tr("gui/settings/chinese") },
                                      ui::languageIndex(settings().language), [this, selected = ui::languageIndex(settings().language)](int i) mutable {
            saveChoice(settings().language, std::string(ui::LANGUAGES[i]), languageChoice, selected, i,
                       ui::tr("gui/settings/save_failed"));
        });
        languageChoice = language;
        l->addView((new ListRow(ui::tr("gui/settings/language_restart")))->add(language));
        l = group(o2n::ui::tr("gui/release/files"));
        keys   = pathRow(l, o2n::ui::tr("gui/release/console_keys"), [](auto done) {
            pickFile(o2n::ui::tr("gui/release/your_console_s_prod_keys"), settings().keys, { o2n::ui::tr("gui/release/keys"), "*.keys" }, done);
        }, &settings().keys);
        titles = folderRow(l, o2n::ui::tr("gui/release/titles"), &settings().titles);
        packs  = folderRow(l, o2n::ui::tr("gui/settings/shader_packs"), &settings().output);
        work   = folderRow(l, o2n::ui::tr("gui/release/work_files"), &settings().work);

        l        = group(o2n::ui::tr("gui/release/shader_builds"));
        int most = cpuThreads();
        numberRow(l, o2n::ui::tr("gui/settings/threads"), std::to_string(defaultThreads()), &settings().threads, 1, most,
                  o2n::ui::tr("gui/release/from_1_to") + std::to_string(most));
        numberRow(l, o2n::ui::tr("gui/release/memory_gib"), o2n::ui::tr("gui/games/encoder_auto"), &settings().memory, 1, 4096, o2n::ui::tr("gui/release/whole_gib_only"));
        l->addView((new ListRow(o2n::ui::tr("gui/settings/best_of_two")))
                       ->add(new Toggle(settings().bestOfTwo == "on", [](bool on) {
                           settings().bestOfTwo = on ? "on" : "";
                           saveSettings();
                       })));
        // Full pack: a rebuild writes the whole pack again (less room on the
        // card, a longer copy). Fix pack: only the changed shaders, in a
        // file beside the pack that alone is copied.
        l->addView((new ListRow(o2n::ui::tr("gui/settings/rebuilds")))
                       ->add(new Segmented({ o2n::ui::tr("gui/settings/full_pack"), o2n::ui::tr("gui/settings/fix_pack") },
                                           settings().fixPack == "on" ? 1 : 0, [](int i) {
                                               settings().fixPack = i == 1 ? "on" : "";
                                               saveSettings();
                                           })));

        l = group(o2n::ui::tr("gui/release/movies"));
        auto* speedRow = new ListRow(o2n::ui::tr("gui/settings/movie_speed"));
        speedRow->setNote(o2n::ui::tr("gui/settings/movie_speed_note"));
        int speedIdx = settings().movieSpeed == 4 ? 2 : (settings().movieSpeed == 3 ? 1 : 0);
        speedChoice = new Segmented({ o2n::ui::tr("gui/settings/movie_speed_quality"),
                                      o2n::ui::tr("gui/settings/movie_speed_balanced"),
                                      o2n::ui::tr("gui/settings/movie_speed_fast") },
                                    speedIdx, [this, selected = speedIdx](int i) mutable {
            saveChoice(settings().movieSpeed, i == 2 ? 4 : (i == 1 ? 3 : 2), speedChoice, selected, i,
                       ui::tr("gui/settings/movie_speed_save_failed"));
        });
        speedRow->add(speedChoice);
        l->addView(speedRow);

        l = group(ui::tr("gui/swap/section"));
        card = pathField(ui::tr("gui/swap/card"), [this](auto done) {
            pickFolder(ui::tr("gui/console/card_picker"), cardRoot, done);
        }, [this, a = alive](const std::string& typed) {
            if (*a) {
                showCard(typedPath(typed));
            }
        });
        cardRow = (new ListRow(ui::tr("gui/release/sd_card")))->fill(card.box);
        l->addView(cardRow);
        rates = new List();
        col->addView(rates);
        // Start with the card selected in Console, without changing the transfer method.
        if (std::filesystem::u8path(settings().via).is_absolute()) {
            showCard(settings().via);
        }

        // Games whose profile is still being made.
        l = group(o2n::ui::tr("gui/app/games"));
        l->addView((new ListRow(o2n::ui::tr("gui/release/show_experimental_games")))
                       ->add(new Toggle(settings().experimental != "off", [](bool on) {
                           settings().experimental = on ? "on" : "off";
                           saveSettings();
                           gamesChanged();
                       })));

        l      = group("Ounce2NX");
        source = pathRow(
            l, o2n::ui::tr("gui/release/source_folder"),
            [](auto done) { pickFolder(o2n::ui::tr("gui/setup/checkout_picker"), settings().repo, done); }, nullptr);
        carried = new ListRow(o2n::ui::tr("gui/release/this_app_s_version"));
        carried->setNote(o2n::ui::tr("gui/release/commit") + payloadCommit().substr(0, 12));
        use = button(o2n::ui::tr("gui/release/use"), Kind::Secondary, [] {
            goTo(Screen::Setup); // it shows how far it is
            useBundled();
        });
        carried->add(use);
        l->addView(carried);
        build = new ListRow(o2n::ui::tr("gui/release/build_from_source"));
        start = button(o2n::ui::tr("gui/release/build"), Kind::Secondary, [] { startBuildApp(); });
        stop  = button(o2n::ui::tr("gui/setup/stop"), Kind::Danger, [] { stopTask("build-app"); });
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
    Segmented* languageChoice = nullptr;
    Segmented* speedChoice = nullptr;
    TaskListener listener;
    brls::Box* col;
    PathRow keys, titles, packs, work, source;
    ListRow* carried;
    ListRow* build;
    Button* use;
    Button* start;
    Button* stop;
    Problem* problem;
    std::string cardRoot;
    PathField card;
    ListRow* cardRow;
    List* rates;

    void showCard(const std::string& path)
    {
        namespace fs = std::filesystem;
        clear(rates, card.field);
        cardRoot = path;
        card.field->setText(path);
        cardRow->setNote("");
        if (path.empty()) {
            return;
        }
        std::error_code ec;
        auto root = fs::u8path(path) / "switch" / "ounce2nx";
        if (!fs::is_directory(root, ec)) {
            cardRow->setNote(ui::tr("gui/swap/missing"), color::bad());
            return;
        }
        cardRow->setNote(ui::tr("gui/swap/help"));
        rates->addView(new SpillRow(ui::tr("gui/swap/global_rate"), root.generic_u8string()));
        const std::string games = (root / "games").generic_u8string();
        char names[128][O2N_NAME_MAX];
        int count = o2n_dump_list(games.c_str(), names, 128);
        for (int i = 0; i < count; ++i) {
            rates->addView(new SpillRow(names[i], games + "/" + names[i]));
        }
    }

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
        r.f.field->setPlaceholder(path.empty() ? o2n::ui::tr("gui/release/default") : homeShort(path));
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
        source.f.field->setPlaceholder(o2n::ui::tr("gui/release/an_ounce2nx_clone"));
        const json::Value& h   = hello();
        const json::Value& src = h["source"];
        std::string s;
        if (!h["repo"].str().empty()) {
            std::string commit = src.isNull() ? h["commit"].str() : src["commit"].str();
            s = o2n::ui::tr("gui/release/version") + h["version"].str("?") +
                (commit.empty() ? "" : ", commit " + commit.substr(0, 12));
            if (!src.isNull() && src["origin"].str() != "app") {
                s += ", from " + src["owner"].str("?") + "/" + src["repo"].str("?");
            }
        }
        say(source, s, color::text2());
        showIf(carried, !payloadCommit().empty());
        use->setLabel(usingBundled() ? ui::tr("gui/setup/repair_bundled") : ui::tr("gui/release/use"));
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
        build->setNote(t.running            ? (progressText(t).empty() ? o2n::ui::tr("gui/release/starting") : progressText(t))
                       : !lacks.empty()     ? o2n::ui::tr("gui/release/missing") + lacks
                       : titleBuild         ? o2n::ui::tr("gui/release/waits_for_the_title_build")
                       : t.ran && t.ok      ? o2n::ui::tr("gui/release/built")
                       : t.code == "stopped" ? o2n::ui::tr("gui/release/stopped")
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
