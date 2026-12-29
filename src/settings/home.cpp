#include "i18n.hpp"
// Home: the games on the SD card, System and About. Also the header of each
// screen and the ways between them: a game's screen opens over Home, and
// after a change to its files the screens are made anew from the card.
#include <algorithm>

#include "game_icon.hpp"
#include "games.hpp"
#include "kit.hpp"
#include "screens.hpp"

namespace o2n::ui
{
namespace
{
constexpr float GAME_ROW_HEIGHT = 96;

// An installed title from an older Ounce2NX says from which one, or that
// Update title does not bring all that is new.
bool oldTitle(int index)
{
    const Game& g = games()[index];
    return gameState(index) == GameState::Installed && (g.old || !g.rebuild.empty());
}

std::string stateText(int index)
{
    switch (gameState(index)) {
    case GameState::Running:
        return o2n::ui::tr("o2n/game/running");
    case GameState::Installed:
        return !oldTitle(index)                    ? tr("o2n/game/installed")
               : !games()[index].rebuild.empty() ? tr("o2n/update/rebuild")
                                                 : trf("o2n/update/built", games()[index].built);
    case GameState::NotInstalled:
        return o2n::ui::tr("o2n/release/not_installed");
    case GameState::FilesMissing:
        return o2n::ui::tr("o2n/release/files_missing");
    case GameState::Unknown:
        break;
    }
    return "";
}

NVGcolor stateColor(int index)
{
    GameState s = gameState(index);
    return oldTitle(index)                ? color::warn()
           : s == GameState::Running      ? color::good()
           : s == GameState::FilesMissing ? color::bad()
                                          : color::secondary();
}

// One game of the list. Known by its folder: a change to the card can move
// the games.
class GameRow : public Lined<brls::RecyclerCell>
{
  public:
    explicit GameRow(const Game& g);
    void refresh();

    const std::string folder;

  private:
    brls::Label *name, *state;
};

class GamesPage : public Page
{
  public:
    GamesPage()
    {
        showRows(5, GAME_ROW_HEIGHT);
        for (const Game& g : games()) {
            if (!rows.empty()) {
                rows.back()->setHairline(true);
            }
            rows.push_back(new GameRow(g));
            content->addView(rows.back());
        }
    }

    void refresh()
    {
        for (GameRow* r : rows) {
            r->refresh();
        }
    }

    // The focus on the game at `at`, or on the last one.
    void focus(int at)
    {
        if (!rows.empty()) {
            brls::Application::giveFocus(rows[std::clamp(at, 0, (int)rows.size() - 1)]);
        }
    }

  private:
    std::vector<GameRow*> rows;
};

brls::View* noGames()
{
    auto page = new Pane();
    page->addResult(o2n::ui::tr("o2n/system/no_games"), color::text(),
                    o2n::ui::tr("o2n/release/copy_a_game_to_the_sd_card_with_the_desktop_app"));
    return page;
}

Tabs* homeTabs()
{
    auto tabs = new Tabs();
    tabs->add(o2n::ui::tr("o2n/system/games"), [] {
        updateGames();
        return games().empty() ? noGames() : new GamesPage();
    });
    addAppTabs(tabs);
    return tabs;
}

brls::View* appIcon()
{
    auto logo = new brls::Image();
    logo->setDimensions(HEADER_ICON, HEADER_ICON);
    logo->setScalingType(brls::ImageScalingType::FIT);
    logo->setImageFromRes("img/logo.png");
    return logo;
}

void homeHeader(Screen* s)
{
    s->setHeader(appIcon(), "Ounce2NX");
    s->setState("", color::secondary());
}

void gameHeader(Screen* s, int index)
{
    const Game& g = games()[index];
    s->setHeader(new GameIcon(g, HEADER_ICON), g.displayName());
    s->setState(stateText(index), stateColor(index));
}

void openGame(const std::string& folder)
{
    int index = gameIndex(folder);
    if (index < 0) {
        return;
    }
    auto s = new Screen(gameTabs(index, false));
    gameHeader(s, index);
    brls::Application::pushActivity(new brls::Activity(s));
}

GameRow::GameRow(const Game& g) : folder(g.folder)
{
    setAxis(brls::Axis::ROW);
    setAlignItems(brls::AlignItems::CENTER);
    setHeight(GAME_ROW_HEIGHT);
    setPadding(0, INSET, 0, INSET);
    setFocusable(true);
    addView(new GameIcon(g, LIST_ICON));
    auto words = column();
    words->setGrow(1);
    words->setShrink(1);
    words->setMarginLeft(20);
    words->setMarginRight(20);
    name = text("", 22);
    name->setSingleLine(true);
    words->addView(name);
    state = text("", 16);
    state->setSingleLine(true);
    state->setMarginTop(6);
    words->addView(state);
    addView(words);
    addView(new Chevron());
    registerClickAction([this](brls::View*) {
        openGame(folder);
        return true;
    });
    refresh();
}

void GameRow::refresh()
{
    int index = gameIndex(folder);
    if (index < 0) {
        setVisibility(brls::Visibility::GONE);
        return;
    }
    name->setText(games()[index].displayName());
    state->setText(stateText(index));
    state->setTextColor(stateColor(index));
    state->setVisibility(state->getFullText().empty() ? brls::Visibility::GONE
                                                      : brls::Visibility::VISIBLE);
}

Screen* topScreen()
{
    return dynamic_cast<Screen*>(
        brls::Application::getActivitiesStack().back()->getContentView());
}

// The games list on the first screen, or nullptr while that shows another
// page.
GamesPage* gamesPage()
{
    auto s = dynamic_cast<Screen*>(
        brls::Application::getActivitiesStack().front()->getContentView());
    auto tabs = s ? dynamic_cast<Tabs*>(s->content()) : nullptr;
    return tabs ? dynamic_cast<GamesPage*>(tabs->page()) : nullptr;
}

// The screen on top becomes Home, with the focus on the game at `at`.
void showHome(int at)
{
    Screen* s = topScreen();
    Tabs* tabs = homeTabs();
    s->replace(tabs, [tabs, at] {
        brls::Application::giveFocus(tabs); // Games, which makes its page
        if (GamesPage* list = gamesPage()) {
            list->focus(at);
        }
    });
    homeHeader(s);
}
}

void openFirstScreen()
{
    ROW_UPDATE = tr("o2n/update/app");
    ROW_LOOKS_ITSELF = tr("o2n/update/automatic");
    ROW_UPDATE_TITLE = tr("o2n/update/title");
    ROW_CHECK_FILES = tr("o2n/release/check_files");
    CATEGORY_FILES = categoryFiles();

    int only = titleGame();
    auto s = new Screen(only < 0 ? homeTabs() : gameTabs(only, true));
    if (only < 0) {
        homeHeader(s);
    } else {
        gameHeader(s, only);
    }
    brls::Application::pushActivity(new brls::Activity(s));
    if (GamesPage* list = gamesPage()) {
        list->focus(0);
    }
}

void openGamePage(int index, const std::string& title, Pane* page)
{
    const Game& g = games()[index];
    page->standAlone();
    auto s = new Screen(page);
    s->setHeader(new GameIcon(g, HEADER_ICON), title);
    s->setState(fit(g.displayName(), 20, 700), color::secondary());
    brls::Application::pushActivity(new brls::Activity(s));
}

Screen* openPage(const std::string& title, Pane* page)
{
    page->standAlone();
    auto s = new Screen(page);
    s->setHeader(appIcon(), title);
    brls::Application::pushActivity(new brls::Activity(s));
    return s;
}

void reloadGame(const std::string& folder, const std::string& category, const std::string& row)
{
    int at = gameIndex(folder);
    loadGames();
    int index = gameIndex(folder);
    bool first = brls::Application::getActivitiesStack().size() == 1; // opened by its title
    if (index < 0) {
        if (first) {
            showHome(at);
        } else {
            brls::Application::popActivity(brls::TransitionAnimation::NONE, [at] { showHome(at); });
        }
        return;
    }
    Screen* s = topScreen();
    Tabs* tabs = gameTabs(index, first);
    s->replace(tabs, [tabs, category, row] {
        if (!tabs->open(category)) {
            brls::Application::giveFocus(tabs);
            return;
        }
        auto pane = dynamic_cast<Pane*>(tabs->page());
        if (Row* r = pane ? pane->find(row) : nullptr) {
            brls::Application::giveFocus(r);
        }
    });
    gameHeader(s, index);
    if (GamesPage* list = gamesPage()) {
        list->refresh();
    }
}

void refreshHome()
{
    gamesChanged();
    updateGames();
    if (GamesPage* list = gamesPage()) {
        list->refresh();
    }
}

void addAppTabs(Tabs* tabs)
{
    tabs->add(o2n::ui::tr("o2n/system/system"), [] { return makeSystemPage(); });
    tabs->add(o2n::ui::tr("o2n/system/about"), [] { return makeAboutPage(); });
}
}
