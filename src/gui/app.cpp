#include "i18n.hpp"
// The window: a sidebar with the pages (Games, Setup, Console, Activity,
// Settings) and the page shown beside it. The sidebar stays; a page exists
// only while it is shown and draws from the tasks.
#include "desk.hpp"
#include "engine.hpp"
#include "screens.hpp"
#include "tasks.hpp"

namespace o2n::gui
{
namespace
{
using namespace o2n::desk;

NVGcolor sideColor()
{
    return nvgRGB(23, 29, 32);
}

// The app's symbol, drawn: the icon's picture is too fine for this size.
class Logo : public brls::View
{
  public:
    static constexpr float WIDTH = 28;

    Logo()
    {
        setDimensions(WIDTH, WIDTH);
        setShrink(0);
    }

    void draw(NVGcontext* vg, float x, float y, float, float height, brls::Style,
              brls::FrameContext*) override
    {
        y += (height - 21) / 2;
        console(vg, x, y, "2", color::text());
        console(vg, x + WIDTH - W, y + 21 - H, "1", color::accent());
    }

  private:
    static constexpr float W = 18, H = 12, LINE = 1.5f;

    void console(NVGcontext* vg, float x, float y, const char* digit, NVGcolor ink)
    {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x + LINE / 2, y + LINE / 2, W - LINE, H - LINE, 2.5f);
        nvgFillColor(vg, a(sideColor())); // covers the one behind it
        nvgFill(vg);
        nvgStrokeColor(vg, a(ink));
        nvgStrokeWidth(vg, LINE);
        nvgStroke(vg);
        int face = brls::Application::getFont("o2n-semibold");
        nvgFontFaceId(vg, face >= 0 ? face : brls::Application::getDefaultFont());
        nvgFontSize(vg, 9);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, a(ink));
        nvgText(vg, x + W / 2, y + H / 2, digit, nullptr);
    }
};

class NavItem : public Pressable
{
  public:
    static constexpr float PADDING = 10, ICON = 18;

    NavItem(uint32_t glyph, const std::string& label, std::function<void()> f)
        : Pressable(std::move(f))
    {
        setAxis(brls::Axis::ROW);
        setAlignItems(brls::AlignItems::CENTER);
        setHeight(CONTROL_HEIGHT);
        setPadding(0, PADDING, 0, PADDING);
        icon = new Icon(glyph, ICON, color::text3());
        addView(icon);
        name = text(label, size::body, color::text2());
        name->setMarginLeft(gap::m);
        addView(name);
    }

    void setCurrent(bool on)
    {
        current = on;
        icon->setIcon(iconGlyph(), on ? color::accent() : color::text3());
        name->setTextColor(on ? color::text() : color::text2());
        name->setFace(on ? Face::SemiBold : Face::Regular);
    }

    void setBadge(bool on, NVGcolor c)
    {
        badge      = on;
        badgeColor = c;
    }

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override
    {
        if (current || hovered(this)) {
            nvgBeginPath(vg);
            nvgRoundedRect(vg, x, y, width, height, CONTROL_RADIUS);
            nvgFillColor(vg, current ? color::field() : color::hover());
            nvgFill(vg);
        }
        Box::draw(vg, x, y, width, height, style, ctx);
        if (badge) {
            nvgBeginPath(vg);
            nvgCircle(vg, x + width - 16, y + height / 2, 4);
            nvgFillColor(vg, badgeColor);
            nvgFill(vg);
        }
        if (isFocused() && focusVisible()) {
            drawRowRing(vg, x, y, width, height, CONTROL_RADIUS);
        }
    }

    uint32_t glyph = 0;

  private:
    uint32_t iconGlyph() const { return glyph; }
    Icon* icon;
    Text* name;
    bool current = false;
    bool badge   = false;
    NVGcolor badgeColor{};
};

class Shell : public brls::Box
{
  public:
    Shell()
        : Box(brls::Axis::ROW)
        , listener([this](const std::string& key) {
            if (key.empty() || key == "doctor" || key == "games" || key == "bundled") {
                fillSide();
            }
        })
    {
        setBackgroundColor(color::window());
        auto side = new Pane();
        // A button's width beside its padding.
        side->setWidth(BUTTON_WIDTH + 2 * gap::m);
        side->setShrink(0);
        side->setBackgroundColor(sideColor());
        side->setPadding(gap::l, gap::m, gap::l, gap::m);

        // The symbol above the pages' icons, the name above their names.
        auto brand       = hbox();
        const float left = NavItem::PADDING + NavItem::ICON / 2 - Logo::WIDTH / 2;
        brand->setPadding(gap::xs, gap::s, gap::l, left);
        brand->addView(new Logo());
        auto name = text("Ounce2NX", 15, color::text(), Face::SemiBold);
        name->setMarginLeft(NavItem::PADDING + NavItem::ICON + gap::m - left - Logo::WIDTH);
        brand->addView(name);
        side->addView(brand);

        struct Item
        {
            uint32_t glyph;
            std::string label;
        };
        const Item items[] = {
            { glyph::GAMES, o2n::ui::tr("gui/app/games") },
            { glyph::SETUP, o2n::ui::tr("gui/app/setup") },
            { glyph::CONSOLE, o2n::ui::tr("gui/app/console") },
            { glyph::ACTIVITY, o2n::ui::tr("gui/app/activity") },
            { glyph::SETTINGS, o2n::ui::tr("gui/remove/part_settings") },
        };
        for (int i = 0; i < (int)(sizeof(items) / sizeof(items[0])); i++) {
            auto n   = new NavItem(items[i].glyph, items[i].label, [i] { goTo((Screen)i); });
            n->glyph = items[i].glyph;
            n->setCurrent(false);
            n->setMarginTop(2);
            side->addView(n);
            nav.push_back(n);
        }
        side->addView(spacer());
        version = text("", size::caption, color::text3());
        version->setMarginLeft(NavItem::PADDING);
        side->addView(version);
        addView(side);

        auto edge = new brls::Box();
        edge->setWidth(1);
        edge->setBackgroundColor(color::line());
        addView(edge);

        content = vbox();
        content->setGrow(1);
        content->setShrink(1);
        content->setMinWidth(0);
        addView(content);
        fillSide();
    }

    void open(Screen s)
    {
        int i = (int)s;
        if (i == current) {
            // Games again while a game is open: its list.
            if (s == Screen::Games) {
                gamesShowList();
            }
            return;
        }
        current = i;
        setParkingFocus(nav[i]);
        clear(content, nav[i]);
        for (int k = 0; k < (int)nav.size(); k++) {
            nav[k]->setCurrent(k == i);
        }
        brls::View* page = nullptr;
        switch (s) {
        case Screen::Games:
            page = makeGamesTab();
            break;
        case Screen::Setup:
            page = makeSetupTab();
            break;
        case Screen::Console:
            page = makeConsoleTab();
            break;
        case Screen::Activity:
            page = makeLogTab();
            break;
        case Screen::Settings:
            page = makeSettingsTab();
            break;
        }
        page->setGrow(1);
        addPage(content, page);
    }

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override
    {
        beginFrame(this);
        Box::draw(vg, x, y, width, height, style, ctx);
        drawOverlay(vg, this);
    }

  private:
    TaskListener listener;
    std::vector<NavItem*> nav;
    brls::Box* content;
    Text* version;
    int current = -1;

    void fillSide()
    {
        // The source in use; its folder and commit are under Settings.
        std::string v = hello()["version"].str();
        version->setText(v.empty() ? " " : o2n::ui::tr("gui/release/version") + v);
        // Setup gets a dot while something is missing.
        const Task& d   = task("doctor");
        const Task& own = task("bundled");
        bool missing    = (d.ran && !d.ok) || (own.ran && !own.running && !own.ok);
        const json::Value& checks = d.result["checks"];
        for (size_t i = 0; i < checks.size(); i++) {
            missing = missing || checks[i]["status"].str() == "missing";
        }
        nav[(int)Screen::Setup]->setBadge(missing, color::warn());
    }
};

Shell* g_shell = nullptr;

void switchRepo(const std::string& path)
{
    std::string old = settings().repo;
    settings().repo = path;
    saveSettings();
    resetTasks();
    forgetHello();
    gamesForget();
    refreshDoctor();
    // The games' paths (local.ini) come along from the checkout before.
    if (!old.empty() && old != path && !enginePath(old).empty()) {
        startTask("adopt-local", { "adopt-local", old }, [](const Task&) { refreshGames(); });
    } else {
        refreshGames();
    }
}
} // namespace

brls::Activity* mainActivity()
{
    g_shell = new Shell();
    // The version this app carries goes in by itself when no checkout works
    // yet, or when the one in use came with an older copy of the app.
    std::string cur = settings().repo;
    std::string commit;
    bool olderApp = !cur.empty() && !checkoutSource(cur, &commit).empty() &&
                    checkoutOrigin(cur) == "app" && commit != payloadCommit();
    if (!payloadCommit().empty() && (enginePath(cur).empty() || olderApp || (usingBundled() && !bundledToolsReady()))) {
        g_shell->open(Screen::Setup);
        useBundled();
    } else {
        g_shell->open(Screen::Games);
    }
    return new brls::Activity(g_shell);
}

bool usingBundled()
{
    std::string mine = payloadCheckout();
    return !mine.empty() && settings().repo == mine;
}

void useBundled()
{
    if (payloadDir().empty() || running("bundled")) {
        return;
    }
    startFetchTask("bundled", { "bundled", payloadDir(), dataDir() }, [](const Task& t) {
        if (!t.ok) {
            return;
        }
        // resetTasks (in useRepo) frees `t`: copy first.
        std::string dir = t.result["dir"].str();
        std::string py  = t.result["python"].str();
        if (!py.empty()) {
            settings().python = py;
        }
        saveSettings();
        trustCheckout(dir);
        // Put back where the app's checkout was (its folder had gone): the
        // same path, so useRepo would change nothing; read it all again.
        std::string bare = dir, cur = settings().repo;
        while (bare.size() > 1 && (bare.back() == '/' || bare.back() == '\\')) {
            bare.pop_back();
        }
        while (cur.size() > 1 && (cur.back() == '/' || cur.back() == '\\')) {
            cur.pop_back();
        }
        if (bare == cur) {
            switchRepo(dir);
            return;
        }
        std::string why;
        useRepo(dir, why);
    });
}

void goTo(Screen s)
{
    if (g_shell) {
        g_shell->open(s);
    }
}

void askTrust(const std::string& path, std::function<void()> then)
{
    std::string from = checkoutSource(path);
    desk::confirm(o2n::ui::tr("gui/app/use_download"),
                  from + "\n\nIts scripts run on this computer and can read your console keys. " +
                         o2n::ui::tr("gui/release/use_it_only_if_you_trust_it"),
                  o2n::ui::tr("gui/app/use_it"),
                  [path, then] {
                      trustCheckout(path);
                      if (then) {
                          then();
                      }
                  },
                  false, false);
}

std::string joinAnd(const std::vector<std::string>& items)
{
    std::string s;
    for (size_t i = 0; i < items.size(); i++) {
        // Names start a sentence on their own ("Fetching the logs"): inside
        // one they start small, unless they start with a short form (NUP).
        std::string item = items[i];
        if (i > 0 && item.size() > 1 && item[0] >= 'A' && item[0] <= 'Z' &&
            !(item[1] >= 'A' && item[1] <= 'Z')) {
            item[0] = (char)(item[0] - 'A' + 'a');
        }
        s += (i == 0 ? "" : i + 1 == items.size() ? " and " : ", ") + item;
    }
    return s;
}

bool useRepo(const std::string& path, std::string& why, std::function<void()> after)
{
    if (enginePath(path).empty()) {
        why = "No tools/engine/o2n_engine.py in " + path;
        return false;
    }
    // The checkout in use already: nothing to switch, nothing to stop.
    auto bare = [](std::string p) {
        while (p.size() > 1 && (p.back() == '/' || p.back() == '\\')) {
            p.pop_back();
        }
        return p;
    };
    if (bare(path) == bare(settings().repo) && checkoutTrusted(settings().repo)) {
        if (after) {
            after();
        }
        return true;
    }
    auto go = [path, after] {
        auto use = [path, after] {
            switchRepo(path);
            if (after) {
                after();
            }
        };
        if (!checkoutTrusted(path)) {
            askTrust(path, use);
        } else {
            use();
        }
    };
    // Switching stops what runs for the checkout now: ask first.
    std::vector<std::string> work = runningWork();
    if (!work.empty()) {
        desk::confirm(o2n::ui::tr("gui/release/switch_the_source_folder"),
                      joinAnd(work) + " would stop",
                      o2n::ui::tr("gui/app/stop_switch"), go, true);
        return true;
    }
    go();
    return true;
}
} // namespace o2n::gui
