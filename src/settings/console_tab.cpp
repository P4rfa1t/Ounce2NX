// The System tab: the last run, what is running (and ending it), and the
// HOME menu's icon cache. Also the About tab and the tab shown without games.
#include "i18n.hpp"

#include <cstdio>

#include "games.hpp"
#include "kit.hpp"
#include "screens.hpp"

namespace o2n::ui
{
namespace
{
std::string code(uint32_t rc)
{
    char t[16];
    std::snprintf(t, sizeof(t), "0x%x", rc);
    return t;
}

class ConsoleTab : public Page
{
  public:
    ConsoleTab()
    {
        content->addView(section(tr("o2n/common/language")));
        content->addView(languageCard());
        content->addView(section(tr("o2n/system/last_run")));
        content->addView(lastRun());
        content->addView(section(tr("o2n/system/running_now")));
        appCard = card();
        content->addView(appCard);
        buildApp();
        fillApp();
        content->addView(section(tr("o2n/system/home_icons")));
        content->addView(icons());
        content->addView(section(tr("o2n/system/logs_heading")));
        content->addView(logs());
    }

  private:
    brls::Box* appCard;

    brls::View* languageCard()
    {
        auto c = card();
        auto cell = new brls::SelectorCell();
        cell->init(tr("o2n/common/language"),
                   {tr("o2n/common/auto"), tr("o2n/common/english"), tr("o2n/common/chinese")},
                   languageIndex(loadUiLanguage()), [cell](int choice) {
            if (saveUiLanguage(LANGUAGES[choice])) {
                toast(tr("o2n/system/language_restart"));
            } else {
                cell->setSelection(languageIndex(loadUiLanguage()), true);
                alert(tr("o2n/system/language_failed"),
                      trf("o2n/system/write_failed", root() + "/ui.ini"));
            }
        });
        c->addView(cell);
        c->addView(note(tr("o2n/system/language_restart")));
        return c;
    }

    brls::Label* lastLine;
    brls::Label* lastLog;

    brls::View* lastRun()
    {
        auto c = card();
        lastLine = text("", 19);
        c->addView(lastLine);
        lastLog = note("", 16);
        lastLog->setMarginTop(4);
        c->addView(lastLog);
        showLastRun();
        return c;
    }

    // Read again after Delete logs.
    void showLastRun()
    {
        std::string s, dir, game;
        if (!o2n::ui::lastRun(s, dir, game) || s.empty()) {
            lastLine->setText(tr("o2n/system/never_run"));
            lastLog->setVisibility(brls::Visibility::GONE);
            return;
        }
        lastLine->setText(game.empty() ? s : trf("o2n/system/last_game", game, s));
        lastLog->setText(trf("o2n/system/log", dir));
        lastLog->setVisibility(brls::Visibility::VISIBLE);
    }

    brls::View* logs()
    {
        auto c = card();
        c->addView(note(tr("o2n/system/logs_location"), 17));
        auto buttons = row();
        buttons->setMarginTop(14);
        auto b = button(tr("o2n/system/delete_logs"), ButtonKind::Danger, [this] {
            confirm(tr("o2n/system/delete_logs_confirm"), tr("o2n/system/delete"), [this] {
                int left = deleteLogs();
                showLastRun();
                if (left) {
                    alert(tr("o2n/system/delete_logs_failed"),
                          trf("o2n/system/logs_delete_count", left));
                } else {
                    toast(tr("o2n/system/logs_deleted"));
                }
            }, true);
        });
        b->setWidth(240);
        buttons->addView(b);
        c->addView(buttons);
        return c;
    }

    // The card's views are made once and updated in place: a dialog gives
    // focus back to the button that opened it, so none may be deleted.
    brls::Label* appLine = nullptr;
    brls::Label* appSub = nullptr;
    brls::Button* appEnd = nullptr;
    brls::Button* appRefresh = nullptr;

    void buildApp()
    {
        appLine = text("", 20);
        appCard->addView(appLine);
        appSub = note("", 16);
        appSub->setMarginTop(4);
        appCard->addView(appSub);
        auto buttons = row();
        buttons->setMarginTop(16);
        appEnd = button(tr("o2n/system/end_game"), ButtonKind::Danger, [this] { endGame(); });
        appEnd->setWidth(240);
        appEnd->setMarginRight(16);
        buttons->addView(appEnd);
        appRefresh = button(tr("o2n/system/refresh"), ButtonKind::Plain, [this] {
            refreshApp();
            fillApp();
        });
        appRefresh->setWidth(240);
        buttons->addView(appRefresh);
        appCard->addView(buttons);
    }

    void fillApp()
    {
        const O2nUiApp& a = runningApp();
        int g = runningGame();
        if (!a.pid) {
            appLine->setText(tr("o2n/system/nothing"));
            appSub->setText(tr("o2n/system/no_app"));
        } else if (a.self) {
            appLine->setText(tr("o2n/system/this_app"));
            appSub->setText(trf("o2n/system/self_title", hex16(a.tid)));
        } else if (g >= 0) {
            appLine->setText(games()[g].displayName());
            appSub->setText(tr("o2n/system/restart_game"));
        } else {
            appLine->setText(tr("o2n/system/other_app"));
            appSub->setText(trf("o2n/system/other_title", hex16(a.tid)));
        }
        bool canEnd = g >= 0;
        if (!canEnd && brls::Application::getCurrentFocus() == appEnd) {
            brls::Application::giveFocus(appRefresh);
        }
        appEnd->setVisibility(canEnd ? brls::Visibility::VISIBLE : brls::Visibility::GONE);
    }

    void endGame()
    {
        int g = runningGame();
        if (g < 0) {
            return;
        }
        confirm(trf("o2n/system/end_confirm", games()[g].displayName()), tr("o2n/system/end_game"),
                [this] {
                    uint32_t rc = o2n_ui_end_app(runningApp().pid);
                    refreshApp();
                    if (rc) {
                        alert(tr("o2n/system/end_failed"), trf("o2n/system/shell_error", code(rc)));
                    } else {
                        toast(tr("o2n/system/ended"));
                    }
                    fillApp();
                },
                true);
    }

    brls::View* icons()
    {
        auto c = card();
        c->addView(note(tr("o2n/system/icon_help"),
                        17));
        auto buttons = row();
        buttons->setMarginTop(14);
        auto b = button(tr("o2n/system/check_icons"), ButtonKind::Plain, [] { checkIcons(); });
        b->setWidth(240);
        buttons->addView(b);
        c->addView(buttons);
        return c;
    }

    static void checkIcons()
    {
        std::string report;
        for (Game& g : games()) {
            if (!g.hasInfo) {
                continue;
            }
            O2nUiIcon ic;
            uint32_t rc = o2n_ui_icon_compare(g.info->title_id, &ic);
            std::string status;
            if (rc) {
                status = trf("o2n/system/icon_check_failed", code(rc));
            } else if (!ic.cache_bytes || !ic.storage_bytes) {
                status = tr("o2n/system/missing_icon");
            } else {
                status = ic.same ? tr("o2n/system/current_icon") : tr("o2n/system/old_icon");
            }
            report += trf("o2n/system/icon_entry", g.displayName(), status) + '\n';
        }
        if (report.empty()) {
            report = tr("o2n/system/no_installed_games");
        }
        confirm(report + '\n' + tr("o2n/system/clear_confirm"),
                tr("o2n/system/clear_cache"), [] {
                    uint32_t rc = o2n_ui_icon_cache_clear();
                    if (rc) {
                        alert(tr("o2n/system/clear_failed"), trf("o2n/system/ns_error", code(rc)));
                    } else {
                        alert(tr("o2n/system/cache_cleared"), tr("o2n/system/restart_console"));
                    }
                });
    }
};

class AboutTab : public Page
{
  public:
    AboutTab()
    {
        auto c = card();
        c->addView(text(trf("o2n/system/about_version", O2N_UI_VERSION), 28));
        auto n = note(tr("o2n/system/about_app"),
                      18);
        n->setMarginTop(4);
        c->addView(n);
        content->addView(c);
        content->addView(section(tr("o2n/system/files")));
        auto f = card();
        f->addView(note(trf("o2n/system/file_locations", root()),
                        17));
        content->addView(f);
        content->addView(section(tr("o2n/system/open_source")));
        auto l = card();
        l->addView(note(tr("o2n/system/licenses"),
                        17));
        content->addView(l);
    }
};

class NoGamesTab : public Page
{
  public:
    NoGamesTab()
    {
        auto c = card();
        c->addView(text(tr("o2n/system/no_games"), 26));
        auto n = note(trf("o2n/system/add_games", root()),
                      18);
        n->setMarginTop(4);
        c->addView(n);
        content->addView(c);
    }
};
}

brls::View* makeConsoleTab()
{
    return new ConsoleTab();
}

brls::View* makeAboutTab()
{
    return new AboutTab();
}

brls::View* makeNoGamesTab()
{
    return new NoGamesTab();
}

namespace
{
brls::TabFrame* g_tabs = nullptr;

void fillTabs(brls::TabFrame* tabs)
{
    if (games().empty()) {
        tabs->addTab(tr("o2n/system/games"), [] { return makeNoGamesTab(); });
    }
    for (size_t k = 0; k < games().size(); k++) {
        tabs->addTab(games()[k].displayName(), [k] { return makeGameTab((int)k); });
    }
    tabs->addSeparator();
    tabs->addTab(tr("o2n/system/system"), [] { return makeConsoleTab(); });
    tabs->addTab(tr("o2n/system/about"), [] { return makeAboutTab(); });
}
}

void reloadTabs(int focus)
{
    loadGames();
    refreshApp();
    g_tabs->clearTabs();
    fillTabs(g_tabs);
    int last = games().empty() ? 0 : (int)games().size() - 1;
    g_tabs->focusTab(focus < 0 ? 0 : focus > last ? last : focus);
}

brls::Activity* mainActivity()
{
    auto tabs = new brls::TabFrame();
    g_tabs = tabs;
    fillTabs(tabs);
    tabs->getAppletFrameItem()->title = "Ounce2NX";
    tabs->getAppletFrameItem()->setIconFromRes("img/o2n_icon.png");
    auto frame = new brls::AppletFrame(tabs);
    return new brls::Activity(frame);
}
}
