// Settings for the app language, shader pack builds and movie encodes.
#include "i18n.hpp"

#include <algorithm>
#include <string>
#include <thread>

#include "desk.hpp"
#include "engine.hpp"
#include "screens.hpp"
#include "widgets.hpp"

namespace o2n::gui
{
using ui::tr;
using ui::trf;
namespace
{
using namespace o2n::desk;

const float LABEL_W = 152;

brls::Box* formRow(const std::string& label, brls::View* v)
{
    auto r = hbox();
    r->setMarginTop(gap::m);
    auto l = text(label, size::body, color::text2());
    l->setWidth(LABEL_W);
    l->setShrink(0);
    r->addView(l);
    r->addView(v);
    return r;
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

class SettingsTab : public brls::Box
{
  public:
    SettingsTab()
        : Box(brls::Axis::COLUMN)
    {
        Page p = page();
        p.root->setGrow(1);
        addView(p.root);
        pageHead(p.header, tr("gui/app/settings"));

        auto languagePanel = panel();
        auto languageNote = body(tr("gui/settings/language_restart"));
        languageNote->setMarginTop(gap::s);
        language = new Segmented(
            {tr("gui/settings/auto"), tr("gui/settings/english"), tr("gui/settings/chinese")},
            ui::languageIndex(settings().language), [this, languageNote](int i) {
                auto previous = settings().language;
                settings().language = ui::LANGUAGES[i];
                if (saveSettings()) {
                    languageNote->setText(tr("gui/settings/language_restart"));
                } else {
                    settings().language = previous;
                    language->setChosen(ui::languageIndex(previous));
                    languageNote->setText(tr("gui/settings/save_failed"));
                }
            });
        auto languageRow = formRow(tr("gui/settings/language"), language);
        languageRow->setMarginTop(0);
        languagePanel->addView(languageRow);
        languagePanel->addView(languageNote);
        p.column->addView(languagePanel);

        auto t = heading(tr("gui/settings/shader_packs"));
        t->setMarginTop(gap::xxl);
        t->setMarginBottom(gap::m);
        p.column->addView(t);
        auto c = panel();

        int most = cpuThreads();
        threads  = numberRow(c, tr("gui/settings/threads"), std::to_string(defaultThreads()), "", &settings().threads,
                             1, most, trf("gui/settings/threads_range", most));
        memory   = numberRow(c, tr("gui/settings/memory"), tr("gui/settings/auto"), "GiB", &settings().memory, 1, 4096, tr("gui/settings/whole_gib"));

        bestOfTwo = new Segmented({ tr("gui/settings/on"), tr("gui/settings/off") }, settings().bestOfTwo == "on" ? 0 : 1, [](int i) {
            settings().bestOfTwo = i == 0 ? "on" : "";
            saveSettings();
        });
        c->addView(formRow(tr("gui/settings/best_of_two"), bestOfTwo));

        // Full pack: a rebuild writes the whole pack again (less room on the
        // card, a longer copy). Fix pack: only the changed shaders, in a
        // file beside the pack that alone is copied.
        rebuilds = new Segmented({ tr("gui/settings/full_pack"), tr("gui/settings/fix_pack") }, settings().fixPack == "on" ? 1 : 0,
                                 [](int i) {
                                     settings().fixPack = i == 1 ? "on" : "";
                                     saveSettings();
                                 });
        c->addView(formRow(tr("gui/settings/rebuilds"), rebuilds));
        p.column->addView(c);

        auto movieTitle = heading(tr("gui/settings/movie_pack"));
        movieTitle->setMarginTop(gap::xxl);
        movieTitle->setMarginBottom(gap::m);
        p.column->addView(movieTitle);

        auto moviePanel = panel();
        auto speedNote = body(tr("gui/settings/movie_speed_note"));
        speedNote->setMarginTop(gap::s);
        movieSpeed = new Segmented(
            {tr("gui/settings/movie_speed_quality"), tr("gui/settings/movie_speed_balanced"),
             tr("gui/settings/movie_speed_fast")},
            settings().movieSpeed - 2, [this, speedNote](int i) {
                int previous = settings().movieSpeed;
                settings().movieSpeed = i + 2;
                if (saveSettings()) {
                    speedNote->setText(tr("gui/settings/movie_speed_note"));
                } else {
                    settings().movieSpeed = previous;
                    movieSpeed->setChosen(previous - 2);
                    speedNote->setText(tr("gui/settings/movie_speed_save_failed"));
                }
            });
        auto speedRow = formRow(tr("gui/settings/movie_speed"), movieSpeed);
        speedRow->setMarginTop(0);
        moviePanel->addView(speedRow);
        moviePanel->addView(speedNote);
        p.column->addView(moviePanel);

        // Experimental profiles are visible by default.
        auto g = heading(tr("gui/app/games"));
        g->setMarginTop(gap::xl);
        g->setMarginBottom(gap::m);
        p.column->addView(g);
        auto gp = panel();
        experimental = new Segmented({ tr("gui/settings/hidden"), tr("gui/settings/shown") }, settings().experimental == "off" ? 0 : 1,
                                     [](int i) {
                                         settings().experimental = i == 1 ? "on" : "off";
                                         saveSettings();
                                         gamesChanged();
                                     });
        auto er = formRow(tr("gui/settings/experimental"), experimental);
        er->setMarginTop(0);
        gp->addView(er);
        p.column->addView(gp);
    }

  private:
    Segmented* language;
    TextField* threads;
    TextField* memory;
    Segmented* bestOfTwo;
    Segmented* rebuilds;
    Segmented* movieSpeed;
    Segmented* experimental;

    // A row with a number field (empty: the default the placeholder shows),
    // an optional unit, and beside them what a refused value should be.
    TextField* numberRow(brls::Box* panel, const std::string& label, const std::string& placeholder,
                         const std::string& unit, std::string* value, int lo, int hi,
                         const std::string& rule)
    {
        auto f = new TextField(placeholder);
        f->setGrow(0);
        f->setWidth(FIELD_WIDTH_SMALL);
        f->setText(*value);
        auto row = hbox();
        row->addView(f);
        if (!unit.empty()) {
            auto u = text(unit, size::body, color::text2());
            u->setMarginLeft(gap::s);
            u->setShrink(0);
            row->addView(u);
        }
        auto why = text("", size::body, color::bad());
        why->setMarginLeft(gap::m);
        why->setShrink(0);
        row->addView(why);
        f->onCommit([f, why, value, lo, hi, rule](const std::string& v) {
            if (!v.empty() && number(v, lo, hi) < 0) {
                why->setText(rule);
                f->setText(*value);
                return;
            }
            why->setText("");
            *value = v;
            saveSettings();
        });
        auto r = formRow(label, row);
        if (panel->getChildren().empty()) {
            r->setMarginTop(0);
        }
        panel->addView(r);
        return f;
    }
};
} // namespace

brls::View* makeSettingsTab()
{
    return new SettingsTab();
}
} // namespace o2n::gui
