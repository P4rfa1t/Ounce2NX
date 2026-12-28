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
        // Not in a packed title's own settings: the title is open then. An
        // install could not replace it, nor a copy its files.
        if (!startedByTitle()) {
            auto install = new Row(ROW_INSTALL, Row::Kind::Action);
            install->setHelp("From your computer or the SD card");
            install->onPress([] { openInstall(); });
            add(install);
            auto transfer = new Row(ROW_TRANSFER, Row::Kind::Action);
            transfer->setHelp("Shows the SD card on your computer");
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
            titles = new Row(ROW_UPDATE_TITLES, Row::Kind::Action);
            titles->onPress([] { updateTitles(); });
            add(titles);
            keys = new Row(ROW_KEYS, Row::Kind::Action);
            keys->setHelp("For updating titles");
            keys->onPress([this] { chooseKeys([this] { showKeys(); }); });
            add(keys);
            showKeys();
            onGamesChanged([this] {
                updateGames();
                showTitles();
                showKeys(); // copied while Transfer files was open
            });
        }
        last = new Row("Last run", Row::Kind::Action);
        last->onPress([this] { alert(question("", lastName, " " + lastWords), lastReason); });
        add(last);
        running = new Row("Running", Row::Kind::Action);
        running->onPress([this] { endGame(); });
        add(running);
        auto icons = new Row("Refresh HOME menu icons", Row::Kind::Action);
        icons->setHelp("For an old icon or name after a reinstall");
        icons->onPress([] { checkIcons(); });
        add(icons);
        logs = new Row("Delete logs", Row::Kind::Danger);
        logs->setHelp("Logs and glitch captures of all games");
        logs->onPress([this] { askDeleteLogs(); });
        add(logs);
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
        titles->setValue(n ? std::to_string(n) + " available" : "Up to date", n != 0);
        titles->setPress(n != 0);
    }

    void showKeys()
    {
        bool missing = false;
        keys->setValue(keysState(missing));
        keys->setWarning(missing);
    }

    // Read again after Delete logs.
    void showLast()
    {
        std::string summary, dir;
        if (!lastRun(summary, dir, lastName) || summary.empty()) {
            last->setValue("None");
            last->setHelp("");
            last->setPress(false);
            return;
        }
        if (lastName.empty()) {
            lastName = "Unknown game"; // the shared logs do not say
        }
        char words[96], reason[256];
        o2n_run_words(summary.c_str(), words, sizeof(words), reason, sizeof(reason));
        lastWords = words;
        lastReason = reason;
        last->setValue(fitName("", lastName, lastWords.empty() ? "" : ", " + lastWords, 20,
                               VALUE_WIDTH - 8));
        last->setHelp(lastReason.empty() ? "Log in " + cardPath(dir) : "Shows why");
        last->setPress(!lastReason.empty());
    }

    void showRunning()
    {
        // The app in place of a game (title takeover, or a packed title's
        // own settings) is no game to end.
        const O2nUiApp& a = runningApp();
        int g = runningGame();
        running->setValue(g >= 0                 ? games()[g].displayName()
                          : !a.pid || a.self ? "Nothing"
                                             : "Another game");
        running->setHelp(g >= 0             ? "Ends the game"
                         : a.pid && !a.self ? "Title ID " + hex16(a.tid)
                                            : "");
        running->setPress(g >= 0);
        logs->setLocked(g >= 0 ? CLOSE_FIRST : ""); // the game's log is open
        if (titles) {
            titles->setLocked(g >= 0 ? CLOSE_FIRST : "");
        }
    }

    void endGame()
    {
        int g = runningGame();
        if (g < 0) {
            return;
        }
        confirm(question("End ", games()[g].displayName()), "Unsaved progress is lost.",
                "End game",
                [this] {
                    uint32_t rc = o2n_ui_end_app(runningApp().pid);
                    refreshApp();
                    showRunning();
                    if (rc) {
                        alert(withCode("Couldn't end the game", rc), "Restart the console.");
                    } else {
                        toast("Game ended");
                    }
                },
                true);
    }

    void askDeleteLogs()
    {
        confirm("Delete all logs?", "", "Delete",
                [this] {
                    int left = deleteLogs();
                    showLast();
                    if (left) {
                        alert("Couldn't delete " + std::to_string(left) +
                                  (left == 1 ? " file" : " files"),
                              "Check the SD card, then try again.");
                    } else {
                        toast("Logs deleted");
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
        std::string what = "Refresh the HOME menu icons?", detail;
        if (!old.empty()) {
            detail = dialogList("Old icon: ", old);
        } else if (compared && unknown.empty()) {
            what = "All icons are up to date";
            detail = "Refresh anyway if a name or version is old.";
        } else if (!unknown.empty()) {
            detail = dialogList("Couldn't check: ", unknown);
        }
        confirm(what, detail, "Refresh", [] {
            uint32_t rc = o2n_ui_icon_cache_clear();
            if (rc) {
                alert(withCode("Couldn't refresh the icons", rc),
                      "Restart the console, then try again.");
            } else {
                alert("Icons refreshed", "Restart the console to see them.");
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
        auto what = text("Switch 2 games on a Switch 1", 18, color::secondary());
        what->setMarginTop(12);
        name->addView(what);
        content->addView(name);
        content->addView(heading("Licences"));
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
