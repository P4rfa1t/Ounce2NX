#include "i18n.hpp"
// System: Install a title, Transfer files, updates, the last run, what is running (and ending it), the HOME menu's
// icons and the logs. Also About.
#include <cstdio>
#include <iterator>

#include "games.hpp"
#include "kit.hpp"
#include "screens.hpp"

extern "C" {
#include "o2n/settings_model.h"
}

namespace o2n::ui
{
namespace
{
std::string withCode(const std::string& what, uint32_t rc)
{
    char t[16];
    std::snprintf(t, sizeof(t), " (0x%x)", (unsigned)rc);
    return what + t;
}

class SystemPage : public Pane
{
  public:
    SystemPage()
    {
        refreshApp();
        auto language = new Row(tr("o2n/common/language"), Row::Kind::Action);
        language->setHelp(tr("o2n/system/language_restart"));
        language->onPress([] {
            openList(tr("o2n/common/language"), {tr("o2n/common/auto"), tr("o2n/common/english"),
                     tr("o2n/common/chinese")}, languageIndex(loadUiLanguage()), [](int i) {
                if (i >= 0 && i < 3 && !saveUiLanguage(LANGUAGES[i])) {
                    alert(tr("o2n/system/language_failed"), trf("o2n/system/write_failed", root() + "/ui.ini"));
                }
            });
        });
        add(language);
        // Not in a packed title's own settings: the title is open then. An
        // install could not replace it, nor a copy its files.
        if (!startedByTitle()) {
            auto install = new Row(o2n::ui::tr("o2n/release/install_a_title"), Row::Kind::Action);
            install->setHelp(o2n::ui::tr("o2n/release/from_your_computer_or_the_sd_card"));
            install->onPress([] { openInstall(); });
            add(install);
            auto transfer = new Row(o2n::ui::tr("o2n/release/transfer_files"), Row::Kind::Action);
            transfer->setHelp(o2n::ui::tr("o2n/release/shows_the_sd_card_on_your_computer"));
            transfer->onPress([] { openTransfer(); });
            add(transfer);
        }
        if (canUpdate()) {
            update = new Row(ROW_UPDATE, Row::Kind::Action);
            update->onPress([] { openUpdate(); });
            add(update);
            add(looksItselfRow());
            showUpdate();
            onUpdateState([this] { showUpdate(); });
        }
        if (canUpdateTitles()) {
            titles = new Row(tr("o2n/update/titles"), Row::Kind::Action);
            titles->onPress([] { updateTitles(); });
            add(titles);
            keys = new Row(tr("o2n/update/keys"), Row::Kind::Action);
            keys->setHelp(tr("o2n/update/keys_help"));
            keys->onPress([this] { chooseKeys([this] { showKeys(); }); });
            add(keys);
            showKeys();
            onGamesChanged([this] {
                updateGames();
                showTitles();
                showKeys(); // copied while Transfer files was open
                showSpill();
            });
        }
        last = new Row(o2n::ui::tr("o2n/system/last_run"), Row::Kind::Action);
        last->onPress([this] { alert(question("", lastName, " " + lastWords), lastReason); });
        add(last);
        running = new Row(o2n::ui::tr("o2n/game/running"), Row::Kind::Action);
        running->onPress([this] { endGame(); });
        add(running);
        auto icons = new Row(o2n::ui::tr("o2n/release/refresh_home_menu_icons"), Row::Kind::Action);
        icons->setHelp(o2n::ui::tr("o2n/release/for_an_old_icon_or_name_after_a_reinstall"));
        icons->onPress([] { checkIcons(); });
        add(icons);
        logs = new Row(o2n::ui::tr("o2n/system/delete_logs"), Row::Kind::Danger);
        logs->setHelp(o2n::ui::tr("o2n/release/logs_and_glitch_captures_of_all_games"));
        logs->onPress([this] { askDeleteLogs(); });
        add(logs);
        group(tr("o2n/swap/section"));
        spill = new Row(tr("o2n/swap/global_rate"), Row::Kind::Setting);
        spill->setHelp(tr("o2n/swap/help"));
        spill->onPress([this] {
            openList(tr("o2n/swap/global_rate"), rawSpillChoices(), spillChoice,
                     [this](int i) { spillFailed = !o2n_raw_spill_save(spillPath.c_str(), i); },
                     [this](int) {
                         showSpill();
                         if (spillFailed) {
                             spillFailed = false;
                             alert(tr("o2n/release/couldn_t_save_the_settings"),
                                   tr("o2n/release/check_the_free_space_on_the_sd_card"));
                         }
                     });
        });
        add(spill);
        showSpill();
        showTitles();
        showLast();
        showRunning();
    }

    ~SystemPage() override
    {
        if (titles) {
            onGamesChanged(nullptr);
        }
        if (update) {
            onUpdateState(nullptr);
        }
    }

  private:
    Row *last, *running, *logs, *update = nullptr, *titles = nullptr, *keys = nullptr;
    std::string lastName, lastWords, lastReason;

    Row* spill;
    const std::string spillPath = root() + "/" O2N_SETTINGS_NAME;
    int spillChoice = 0;
    bool spillFailed = false;

    void showSpill()
    {
        O2nConfig cfg;
        bool ok = o2n_config_load(&cfg, spillPath.c_str());
        spillChoice = (int)o2n_raw_spill_choice(&cfg);
        spill->setValue(ok ? rawSpillChoices()[spillChoice] : "", spillChoice != 0);
        spill->setLocked(ok ? "" : tr("o2n/release/settings_read_failed"));
    }

    void showUpdate()
    {
        bool newer = false;
        std::string state = updateState(newer);
        update->setValue(state, newer);
    }

    void showTitles()
    {
        if (!titles) {
            return;
        }
        size_t n = oldTitles().size();
        titles->setValue(n ? trf("o2n/update/titles_available", n) : tr("o2n/update/current"), n != 0);
        titles->setPress(n != 0);
    }

    void showKeys()
    {
        bool missing = false;
        std::string state = keysState(missing);
        keys->setValue(missing ? tr("o2n/update/missing")
                       : state == "Not selected" ? tr("o2n/update/not_selected") : state);
        keys->setWarning(missing);
    }

    // Read again after Delete logs.
    void showLast()
    {
        std::string summary, dir;
        if (!lastRun(summary, dir, lastName) || summary.empty()) {
            last->setValue(o2n::ui::tr("o2n/game/none"));
            last->setHelp("");
            last->setPress(false);
            return;
        }
        if (lastName.empty()) {
            lastName = o2n::ui::tr("o2n/release/unknown_game"); // the shared logs do not say
        }
        char words[96], reason[256];
        o2n_run_words(summary.c_str(), words, sizeof(words), reason, sizeof(reason));
        lastWords = trModel(words);
        lastReason = reason;
        last->setValue(fitName("", lastName, lastWords.empty() ? "" : ", " + lastWords, 20,
                               VALUE_WIDTH - 8));
        last->setHelp(lastReason.empty() ? o2n::ui::tr("o2n/release/log_in") + cardPath(dir) : o2n::ui::tr("o2n/release/shows_why"));
        last->setPress(!lastReason.empty());
    }

    void showRunning()
    {
        // The app in place of a game (title takeover, or a packed title's
        // own settings) is no game to end.
        const O2nUiApp& a = runningApp();
        int g = runningGame();
        running->setValue(g >= 0                 ? games()[g].displayName()
                          : !a.pid || a.self ? o2n::ui::tr("o2n/system/nothing")
                                             : o2n::ui::tr("o2n/release/another_game"));
        running->setHelp(g >= 0             ? o2n::ui::tr("o2n/release/ends_the_game")
                         : a.pid && !a.self ? tr("o2n/release/title_id") + " " + hex16(a.tid)
                                            : "");
        running->setPress(g >= 0);
        logs->setLocked(g >= 0 ? tr("o2n/release/close_the_game_first") : ""); // the game's log is open
        if (titles) {
            titles->setLocked(g >= 0 ? tr("o2n/release/close_the_game_first") : "");
        }
    }

    void endGame()
    {
        int g = runningGame();
        if (g < 0) {
            return;
        }
        confirm(question(o2n::ui::tr("o2n/release/end"), games()[g].displayName()), o2n::ui::tr("o2n/release/unsaved_progress_is_lost"),
                o2n::ui::tr("o2n/system/end_game"),
                [this] {
                    uint32_t rc = o2n_ui_end_app(runningApp().pid);
                    refreshApp();
                    showRunning();
                    if (rc) {
                        alert(withCode(o2n::ui::tr("o2n/system/end_failed"), rc), o2n::ui::tr("o2n/release/restart_the_console"));
                    } else {
                        toast(o2n::ui::tr("o2n/system/ended"));
                    }
                },
                true);
    }

    void askDeleteLogs()
    {
        confirm(o2n::ui::tr("o2n/release/delete_all_logs"), "", o2n::ui::tr("o2n/system/delete"),
                [this] {
                    int left = deleteLogs();
                    showLast();
                    if (left) {
                        alert(trf("o2n/update/delete_failed", left),
                              o2n::ui::tr("o2n/release/check_the_sd_card_then_try_again"));
                    } else {
                        toast(o2n::ui::tr("o2n/system/logs_deleted"));
                    }
                },
                true);
    }

    // Which games the HOME menu shows with an old icon, and the way to make
    // it read all of them again. It compares icons only: a name or a version
    // can be old with the right icon, so refreshing is offered either way.
    static void checkIcons()
    {
        std::vector<std::string> old, unknown;
        bool compared = false;
        updateGames();
        for (const Game& g : games()) {
            if (!g.hasInfo || g.installed == 0) {
                continue;
            }
            O2nUiIcon icon;
            if (o2n_ui_icon_compare(g.info->title_id, &icon) || !icon.cache_bytes ||
                !icon.storage_bytes) {
                unknown.push_back(g.displayName());
            } else if (icon.same) {
                compared = true;
            } else {
                old.push_back(g.displayName());
            }
        }
        std::string what = o2n::ui::tr("o2n/release/refresh_the_home_menu_icons"), detail;
        if (!old.empty()) {
            detail = dialogList(o2n::ui::tr("o2n/release/old_icon"), old);
        } else if (compared && unknown.empty()) {
            what = o2n::ui::tr("o2n/release/all_icons_are_up_to_date");
            detail = o2n::ui::tr("o2n/release/refresh_anyway_if_a_name_or_version_is_old");
        } else if (!unknown.empty()) {
            detail = dialogList(o2n::ui::tr("o2n/release/couldn_t_check"), unknown);
        }
        confirm(what, detail, o2n::ui::tr("o2n/system/refresh"), [] {
            uint32_t rc = o2n_ui_icon_cache_clear();
            if (rc) {
                alert(withCode(o2n::ui::tr("o2n/release/couldn_t_refresh_the_icons"), rc),
                      o2n::ui::tr("o2n/release/restart_the_console_then_try_again"));
            } else {
                alert(o2n::ui::tr("o2n/release/icons_refreshed"), o2n::ui::tr("o2n/release/restart_the_console_to_see_them"));
            }
        });
    }
};

struct Licence
{
    const char *name, *licence;
};
const Licence LICENCES[] = {
    {"Ounce2NX", "MIT"},        {"borealis", "Apache 2.0"},       {"nanovg", "zlib"},
    {"yoga", "MIT"},            {"fmt", "MIT"},                   {"tinyxml2", "zlib"},
    {"tweeny", "MIT"},          {"libpulsar", "MIT"},             {"Material icons", "Apache 2.0"},
    {"libnx", "ISC"},           {"deko3d", "zlib"},
};

class AboutPage : public Page
{
  public:
    AboutPage()
    {
        auto name = column();
        name->setHeight(ROW_HEIGHT);
        name->setJustifyContent(brls::JustifyContent::CENTER);
        name->setPadding(0, INSET, 0, INSET);
        name->addView(text("Ounce2NX " O2N_UI_VERSION, 26));
        auto what = text(o2n::ui::tr("o2n/release/switch_2_games_on_a_switch_1"), 18, color::secondary());
        what->setMarginTop(12);
        name->addView(what);
        content->addView(name);
        content->addView(heading(o2n::ui::tr("o2n/release/licences")));
        for (const Licence& k : LICENCES) {
            auto line = row();
            line->setHeight(ROW_HEIGHT / 2);
            line->setMargins(0, INSET, 0, INSET);
            line->setJustifyContent(brls::JustifyContent::SPACE_BETWEEN);
            line->setLineBottom(&k == std::end(LICENCES) - 1 ? 0 : 1);
            line->setLineColor(color::stroke());
            line->addView(text(k.name, 18));
            line->addView(text(k.licence, 18, color::secondary()));
            content->addView(line);
        }
    }
};
}

brls::View* makeSystemPage()
{
    return new SystemPage();
}

brls::View* makeAboutPage()
{
    return new AboutPage();
}
}
