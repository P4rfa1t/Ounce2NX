#include "kit.hpp"

#include <cstdio>

#include <algorithm>
#include <cmath>

namespace o2n::ui
{
// A dark slate palette with one mint accent for what is focused, chosen or
// changed. applyStyle maps borealis's own colours onto it.
namespace color
{
NVGcolor background() { return nvgRGB(22, 24, 29); }
NVGcolor card() { return nvgRGB(31, 34, 41); }
NVGcolor raised() { return nvgRGB(42, 46, 55); }
NVGcolor stroke() { return nvgRGBA(255, 255, 255, 26); }
NVGcolor text() { return nvgRGB(242, 244, 247); }
NVGcolor secondary() { return nvgRGBA(242, 244, 247, 158); }
NVGcolor dimmed() { return nvgRGBA(242, 244, 247, 90); }
NVGcolor accent() { return nvgRGB(61, 220, 180); }
NVGcolor good() { return nvgRGB(72, 199, 116); }
NVGcolor warn() { return nvgRGB(255, 184, 64); }
NVGcolor bad() { return nvgRGB(255, 96, 96); }
}

namespace
{
// Rows, the sidebar's items and the choices of a list stand on one raster,
// ROW_HEIGHT apart from FIRST_ROW under the header's line. Eight fit above
// the footer; a page shows ROWS_SHOWN of them and leaves the rest of its
// height to the help line.
constexpr float FIRST_ROW = 24;
constexpr int ROWS_SHOWN = 7;
constexpr float HELP_HEIGHT = 48;
constexpr float GROUP_GAP = 24;
constexpr float LIST_GAP = 16; // from the line under a list's title to its first choice
// Between the header's and the footer's lines, by borealis's heights.
constexpr float BODY_HEIGHT = 720 - 88 - 73;
constexpr float SIDEBAR_WIDTH = 280;
constexpr float DIALOG_WIDTH = 720; // borealis's
constexpr float DIALOG_SIDE = 56;
constexpr float DIALOG_TEXT = DIALOG_WIDTH - 2 * DIALOG_SIDE;
constexpr float QUESTION_SIZE = 24;
constexpr float DETAIL_SIZE = 20;
const char* const ELLIPSIS = "\u2026";

float textWidth(const std::string& value, float size)
{
    NVGcontext* vg = brls::Application::getNVGContext();
    nvgFontSize(vg, size);
    nvgFontFaceId(vg, brls::Application::getDefaultFont());
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
    float bounds[4];
    nvgTextBounds(vg, 0, 0, value.c_str(), nullptr, bounds);
    return bounds[2] - bounds[0];
}

// Without its last character, which may be several bytes (UTF-8), and the
// spaces before it.
void dropLast(std::string& s)
{
    while (!s.empty() && ((unsigned char)s.back() & 0xc0) == 0x80) {
        s.pop_back();
    }
    if (!s.empty()) {
        s.pop_back();
    }
    while (!s.empty() && s.back() == ' ') {
        s.pop_back();
    }
}
}

void applyStyle()
{
    brls::Style style = brls::getStyle();
    style.addMetric("brls/button/corner_radius", 10);
    style.addMetric("brls/button/text_size", 19);
    // The header's and the footer's lines are as wide as what they hold.
    style.addMetric("brls/applet_frame/padding_sides", EDGE);
    style.addMetric("brls/applet_frame/header_padding_sides", 0);
    style.addMetric("brls/hints/footer_margin_sides", EDGE);
    style.addMetric("brls/hints/footer_padding_sides", 0);
    // The sidebar's items are level with the page's rows, and sit as far
    // from its right edge as from the screen's. Eight of them fit between
    // the header and the footer: it never scrolls.
    style.addMetric("brls/sidebar/item_height", ROW_HEIGHT);
    style.addMetric("brls/sidebar/item_font_size", 20);
    style.addMetric("brls/sidebar/padding_top", FIRST_ROW);
    style.addMetric("brls/sidebar/padding_bottom", 0);
    style.addMetric("brls/sidebar/separator_height", 0);
    style.addMetric("brls/sidebar/padding_left", SIDE);
    style.addMetric("brls/sidebar/padding_right", SIDE);
    style.addMetric("brls/tab_frame/sidebar_width", SIDEBAR_WIDTH);
    style.addMetric("brls/tab_frame/content_padding_sides", 0);
    style.addMetric("brls/tab_frame/content_padding_top_bottom", 0);
    // Text inside the lists' lines starts where text inside rows starts.
    style.addMetric("brls/listitem/descriptionIndent", INSET);
    style.addMetric("brls/dropdown/listItemHeight", ROW_HEIGHT);
    // The list's title takes what its choices leave of the page.
    style.addMetric("brls/dropdown/header_height", FIRST_ROW + ROW_HEIGHT - LIST_GAP);
    style.addMetric("brls/dialog/fontSize", 22);
    style.addMetric("brls/header/font_size", 19);

    NVGcolor accentLight = nvgRGB(140, 240, 214);
    for (brls::Theme* theme : {&brls::Theme::getDarkTheme(), &brls::Theme::getLightTheme()}) {
        theme->addColor("brls/clear", color::background());
        theme->addColor("brls/background", color::card()); // dialogs, dropdowns
        theme->addColor("brls/text", color::text());
        theme->addColor("brls/text_disabled", nvgRGBA(242, 244, 247, 80));
        theme->addColor("brls/backdrop", nvgRGBA(0, 0, 0, 190));
        theme->addColor("brls/accent", color::accent());
        theme->addColor("brls/click_pulse", nvgRGBA(61, 220, 180, 40));

        theme->addColor("brls/highlight/background", color::raised());
        theme->addColor("brls/highlight/color1", color::accent());
        theme->addColor("brls/highlight/color2", accentLight);

        theme->addColor("brls/applet_frame/separator", color::stroke());
        theme->addColor("brls/sidebar/active_item", color::accent());
        theme->addColor("brls/sidebar/separator", color::stroke());
        theme->addColor("brls/header/border", color::stroke());
        theme->addColor("brls/header/rectangle", color::accent());
        theme->addColor("brls/header/subtitle", color::secondary());

        theme->addColor("brls/button/primary_enabled_background", color::accent());
        theme->addColor("brls/button/primary_enabled_text", nvgRGB(10, 26, 22));
        theme->addColor("brls/button/default_enabled_background", color::raised());
        theme->addColor("brls/button/default_enabled_text", color::text());
        theme->addColor("brls/button/enabled_border_color", color::stroke());

        theme->addColor("brls/list/listItem_value_color", color::accent());
        theme->addColor("brls/spinner/bar_color", color::accent());
    }
}

brls::Box* column()
{
    auto b = new brls::Box(brls::Axis::COLUMN);
    b->setAlignItems(brls::AlignItems::STRETCH);
    return b;
}

brls::Box* row()
{
    auto b = new brls::Box(brls::Axis::ROW);
    b->setAlignItems(brls::AlignItems::CENTER);
    return b;
}

brls::Label* text(const std::string& value, float size, NVGcolor c)
{
    auto l = new brls::Label();
    l->setText(value);
    l->setFontSize(size);
    l->setTextColor(c);
    return l;
}

brls::Box* heading(const std::string& name)
{
    auto line = row();
    line->setHeight(ROW_HEIGHT);
    line->setAlignItems(brls::AlignItems::FLEX_END);
    line->setPadding(0, INSET, 12, INSET);
    line->addView(text(name, 18, color::secondary()));
    return line;
}

std::string fit(const std::string& value, float size, float width)
{
    if (textWidth(value, size) <= width) {
        return value;
    }
    std::string s = value;
    while (!s.empty() && textWidth(s + ELLIPSIS, size) > width) {
        dropLast(s);
    }
    return s + ELLIPSIS;
}

std::string fitName(const std::string& before, const std::string& name, const std::string& after,
                    float size, float width)
{
    return before + fit(name, size, width - textWidth(before + after, size)) + after;
}

std::string asSentence(std::string s)
{
    size_t word = 0;
    while (word < s.size() && s[word] >= 'a' && s[word] <= 'z') {
        word++;
    }
    if (word && (word == s.size() || s[word] == ' ')) {
        s[0] = (char)(s[0] - 'a' + 'A');
    }
    return s;
}

std::string inSentence(std::string label)
{
    if (label.size() > 1 && label[0] >= 'A' && label[0] <= 'Z' && label[1] >= 'a' &&
        label[1] <= 'z') {
        label[0] = (char)(label[0] - 'A' + 'a');
    }
    return label;
}

std::string fitList(const std::vector<std::string>& names, float size, float width)
{
    for (size_t shown = names.size(); shown > 0; shown--) {
        std::string s;
        for (size_t k = 0; k < shown; k++) {
            s += (k ? ", " : "") + names[k];
        }
        if (shown < names.size()) {
            s += " and " + std::to_string(names.size() - shown) + " more";
        }
        if (shown == 1 || textWidth(s, size) <= width) {
            return fit(s, size, width);
        }
    }
    return "";
}

// --- Small drawn views -------------------------------------------------------

Chevron::Chevron()
{
    setDimensions(9, 16);
    setShrink(0);
}

void Chevron::draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style,
                   brls::FrameContext*)
{
    nvgBeginPath(vg);
    nvgMoveTo(vg, x + 1, y + 1);
    nvgLineTo(vg, x + width - 1, y + height / 2);
    nvgLineTo(vg, x + 1, y + height - 1);
    nvgStrokeColor(vg, a(color::dimmed()));
    nvgStrokeWidth(vg, 2);
    nvgLineCap(vg, NVG_ROUND);
    nvgLineJoin(vg, NVG_ROUND);
    nvgStroke(vg);
}

ProgressBar::ProgressBar()
{
    setHeight(8);
}

void ProgressBar::set(float value)
{
    part = std::clamp(value, 0.0f, 1.0f);
    invalidate();
}

void ProgressBar::draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style,
                       brls::FrameContext*)
{
    float r = height / 2;
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x, y, width, height, r);
    nvgFillColor(vg, a(color::raised()));
    nvgFill(vg);
    if (part > 0) {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x, y, std::max(height, width * part), height, r);
        nvgFillColor(vg, a(color::accent()));
        nvgFill(vg);
    }
}

// --- Rows --------------------------------------------------------------------

// The box at the end of a row that can be ticked.
class Row::Tick : public brls::View
{
  public:
    Tick()
    {
        setDimensions(26, 26);
        setShrink(0);
    }

    bool on = false;

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style,
              brls::FrameContext*) override
    {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x + 1, y + 1, width - 2, height - 2, 5);
        if (!on) {
            nvgStrokeColor(vg, a(color::dimmed()));
            nvgStrokeWidth(vg, 2);
            nvgStroke(vg);
            return;
        }
        nvgFillColor(vg, a(color::accent()));
        nvgFill(vg);
        nvgBeginPath(vg);
        nvgMoveTo(vg, x + width * 0.26f, y + height * 0.52f);
        nvgLineTo(vg, x + width * 0.43f, y + height * 0.69f);
        nvgLineTo(vg, x + width * 0.75f, y + height * 0.33f);
        nvgStrokeColor(vg, a(color::background()));
        nvgStrokeWidth(vg, 3);
        nvgLineCap(vg, NVG_ROUND);
        nvgLineJoin(vg, NVG_ROUND);
        nvgStroke(vg);
    }
};

Row::Row(const std::string& name, Kind k) : title(name), kind(k)
{
    setAxis(brls::Axis::ROW);
    setAlignItems(brls::AlignItems::CENTER);
    setHeight(ROW_HEIGHT);
    setPadding(0, INSET, 0, INSET);
    setFocusable(kind != Kind::Fact);

    // The title gives way to a long value; both stay on one line.
    titleLabel = text(title, 20);
    titleLabel->setSingleLine(true);
    titleLabel->setShrink(1);
    addView(titleLabel);
    addView(new brls::Padding());
    valueLabel = text("", 20);
    valueLabel->setSingleLine(true);
    valueLabel->setMaxWidth(VALUE_WIDTH);
    valueLabel->setMarginLeft(24);
    valueLabel->setVisibility(brls::Visibility::GONE);
    addView(valueLabel);
    if (kind == Kind::Action || kind == Kind::Danger) {
        arrow = new Chevron();
        arrow->setMarginLeft(16);
        addView(arrow);
    } else if (kind == Kind::Check) {
        tick = new Tick();
        addView(tick);
    }
    registerClickAction([](brls::View*) { return true; });
    setActionAvailable(brls::BUTTON_A, false); // until onPress
    paint();
}

void Row::setValue(const std::string& value, bool differs)
{
    valueLabel->setText(value);
    valueLabel->setVisibility(value.empty() ? brls::Visibility::GONE
                                            : brls::Visibility::VISIBLE);
    changed = differs;
    paint();
}

void Row::setWarning(bool value)
{
    warning = value;
    paint();
}

void Row::setHelp(const std::string& value)
{
    help = value;
    paint();
}

void Row::setInactive(bool value)
{
    inactive = value;
    paint();
}

void Row::setLocked(const std::string& reason)
{
    locked = reason;
    setActionAvailable(brls::BUTTON_A, reason.empty());
    paint();
}

void Row::setPress(bool takesPress)
{
    setActionAvailable(brls::BUTTON_A, takesPress);
    if (arrow) {
        arrow->setVisibility(takesPress ? brls::Visibility::VISIBLE : brls::Visibility::GONE);
    }
}

void Row::setTicked(bool ticked)
{
    if (tick) {
        tick->on = ticked;
    }
}

void Row::onPress(std::function<void()> press)
{
    registerClickAction([press](brls::View*) {
        press();
        return true;
    });
}

void Row::paint()
{
    bool dim = helpIsWarning();
    titleLabel->setTextColor(dim                    ? color::dimmed()
                             : kind == Kind::Danger ? color::bad()
                                                    : color::text());
    valueLabel->setTextColor(dim       ? color::dimmed()
                             : warning ? color::warn()
                             : changed ? color::accent()
                                       : color::secondary());
    if (!isFocused()) {
        return;
    }
    for (brls::View* v = getParent(); v; v = v->getParent()) {
        if (auto pane = dynamic_cast<Pane*>(v)) {
            pane->showHelp(this);
            return;
        }
    }
}

// --- Pages -------------------------------------------------------------------

Page::Page()
{
    content = column();
    content->setPadding(0, SIDE, 0, SIDE);
    setContentView(content);
    setMarginTop(FIRST_ROW);
    // Every press moves focus and scrolls to it, as in the system settings
    // (NATURAL scrolls only while a direction is held and skips rows that
    // are not fully on screen).
    setScrollingBehavior(brls::ScrollingBehavior::CENTERED);
    // A page with nothing to focus takes the focus itself (getDefaultFocus),
    // without a frame, so that up and down can scroll it.
    setFocusable(true);
    setHideHighlight(true);
    setHideClickAnimation(true);
    registerAction(
        "", brls::BUTTON_NAV_DOWN, [this](brls::View*) { return move(brls::FocusDirection::DOWN); },
        true, true);
    registerAction(
        "", brls::BUTTON_NAV_UP, [this](brls::View*) { return move(brls::FocusDirection::UP); },
        true, true);
}

void Page::showRows(int count, float height)
{
    setHeight((float)count * height);
    setShrink(0);
}

void Page::toTop()
{
    content->setLastFocusedView(nullptr);
    setContentOffsetY(0, true);
}

brls::View* Page::getNextFocus(brls::FocusDirection direction, brls::View* currentView)
{
    bool vertical = direction == brls::FocusDirection::UP || direction == brls::FocusDirection::DOWN;
    if (vertical && (currentView == content || currentView == this)) {
        // Nothing on the page can take the focus further that way.
        if (probing) {
            atEdge = true;
            return nullptr;
        }
        // ScrollingFrame answers the page itself here while it can scroll,
        // which sends the focus back to the page's first view.
        if (currentView == content) {
            return brls::Box::getNextFocus(direction, currentView);
        }
    }
    if (currentView == this) {
        return hasParent() ? getParent()->getNextFocus(direction, this) : nullptr;
    }
    return brls::ScrollingFrame::getNextFocus(direction, currentView);
}

brls::View* Page::getDefaultFocus()
{
    if (brls::View* v = content->getDefaultFocus()) {
        return v;
    }
    return alone || getContentHeight() > getScrollingAreaHeight() + 1 ? this : nullptr;
}

// Runs before borealis navigates (an action on an ancestor of the focus).
// False lets the focus move as usual.
bool Page::move(brls::FocusDirection direction)
{
    brls::View* cur = brls::Application::getCurrentFocus();
    if (!cur) {
        return false;
    }
    bool down = direction == brls::FocusDirection::DOWN;
    if (cur != this) {
        // A focused view scrolled out of sight that way is scrolled back to
        // first; else the focus moves if anything on the page can take it.
        brls::Rect f = cur->getFrame();
        float top = getY(), bottom = top + getScrollingAreaHeight();
        bool hidden = down ? f.getMinY() >= bottom : f.getMaxY() <= top;
        if (!hidden) {
            probing = true;
            atEdge = false;
            brls::View* next = cur->getNextFocus(direction, cur);
            probing = false;
            if (next && !atEdge) {
                return false;
            }
        }
    }
    return scrollBy(down ? 3 * ROW_HEIGHT : -3 * ROW_HEIGHT);
}

bool Page::scrollBy(float dy)
{
    float max = std::max(0.0f, getContentHeight() - getScrollingAreaHeight());
    float from = getContentOffsetY();
    float to = std::clamp(from + dy, 0.0f, max);
    if (std::fabs(to - from) < 0.5f) {
        return false;
    }
    setContentOffsetY(to, true);
    return true;
}

Pane::Pane()
{
    setAxis(brls::Axis::COLUMN);
    setAlignItems(brls::AlignItems::STRETCH);
    page = new Page();
    page->showRows(ROWS_SHOWN, ROW_HEIGHT);
    addView(page);

    // Just above the footer, clear of the rows.
    auto line = row();
    line->setHeight(HELP_HEIGHT);
    line->setMarginTop(BODY_HEIGHT - FIRST_ROW - ROWS_SHOWN * ROW_HEIGHT - HELP_HEIGHT);
    line->setPadding(0, EDGE, 0, EDGE);
    help = text("", 18, color::secondary());
    help->setLineHeight(1.2f); // two lines of a long note fit
    line->addView(help);
    addView(line);

    focusChange = brls::Application::getGlobalFocusChangeEvent()->subscribe(
        [this](brls::View* v) { focusMoved(v); });
}

Pane::~Pane()
{
    brls::Application::getGlobalFocusChangeEvent()->unsubscribe(focusChange);
}

// Adds a view at the page's end and fills the page up to a whole number of
// rows, so that they are on the raster at the end of a long page too.
void Pane::put(brls::View* view, float height)
{
    view->setHeight(height);
    page->content->addView(view);
    length += height;
    float over = std::fmod(length, ROW_HEIGHT);
    page->content->setPaddingBottom(over > 0 ? ROW_HEIGHT - over : 0);
    joined = false;
}

void Pane::add(Row* r)
{
    if (joined) {
        rows.back()->setHairline(true);
    }
    put(r, ROW_HEIGHT);
    rows.push_back(r);
    joined = true;
}

void Pane::group(const std::string& name)
{
    if (!name.empty()) {
        put(heading(name), ROW_HEIGHT);
    } else if (length > 0) {
        auto space = new brls::Padding();
        space->setGrow(0);
        put(space, GROUP_GAP);
    }
}

void Pane::addText(const std::string& value, NVGcolor c)
{
    auto line = row();
    line->setPadding(0, INSET, 0, INSET);
    line->addView(text(value, 18, c));
    put(line, ROW_HEIGHT);
}

std::string sizeText(uint64_t b)
{
    if (b < 1024) {
        return std::to_string(b) + (b == 1 ? " byte" : " bytes");
    }
    static const char* const unit[] = {"KiB", "MiB", "GiB", "TiB"};
    double v = (double)b;
    int k = -1;
    while (v >= 1024 && k < 3) {
        v /= 1024;
        k++;
    }
    char t[32];
    std::snprintf(t, sizeof(t), v < 100 ? "%.1f %s" : "%.0f %s", v, unit[k]);
    return t;
}

void Pane::addParagraph(const std::string& value, bool item)
{
    constexpr float SIZE = 18, INDENT = 22;
    auto put_line = [&](const std::string& words, bool first) {
        auto line = row();
        line->setPadding(0, INSET, 0, INSET);
        if (item) {
            auto mark = text(first ? "•" : "", SIZE, color::secondary());
            mark->setWidth(INDENT);
            line->addView(mark);
        }
        line->addView(text(words, SIZE));
        put(line, ROW_HEIGHT / 2);
    };
    const float width = 1280 - 2 * EDGE - (item ? INDENT : 0);
    std::string line;
    bool first = true;
    for (size_t at = 0; at < value.size();) {
        size_t end = std::min(value.find(' ', at), value.size());
        std::string more = line + (line.empty() ? "" : " ") + value.substr(at, end - at);
        if (!line.empty() && textWidth(more, SIZE) > width) {
            put_line(line, first);
            first = false;
            more = value.substr(at, end - at);
        }
        line = more;
        at = end + 1;
    }
    put_line(fit(line, SIZE, width), first);
}

void Pane::addResult(const std::string& result, NVGcolor c, const std::string& more)
{
    auto block = column();
    block->setPadding(0, INSET, 0, INSET);
    auto line = row();
    line->setHeight(ROW_HEIGHT);
    line->addView(text(result, 26, c));
    block->addView(line);
    if (!more.empty()) {
        auto l = text(more, 18, color::secondary());
        l->setMarginTop(-7); // close to the result
        block->addView(l);
    }
    put(block, more.empty() ? ROW_HEIGHT : 2 * ROW_HEIGHT);
}

Row* Pane::find(const std::string& title)
{
    for (Row* r : rows) {
        if (r->name() == title) {
            return r;
        }
    }
    return nullptr;
}

brls::View* Pane::getDefaultFocus()
{
    return page->getDefaultFocus();
}

void Pane::showHelp(brls::View* focused)
{
    auto r = dynamic_cast<Row*>(focused);
    help->setText(r ? r->helpText() : "");
    help->setTextColor(r && r->helpIsWarning() ? color::warn() : color::secondary());
}

void Pane::focusMoved(brls::View* focused)
{
    if (!focused) {
        return;
    }
    for (brls::View* v = focused; v; v = v->getParent()) {
        if (v == this) {
            showHelp(focused);
            return;
        }
    }
    // A list or a dialog opened over the page leaves it as it is: the focus
    // comes back to the same row.
    if (focused->getParentActivity() == getParentActivity()) {
        help->setText("");
        page->toTop();
    }
}

// --- Screens -----------------------------------------------------------------

namespace
{
// The toast on show. Every screen draws it, so it stays when the screen on
// top changes.
struct Toast
{
    std::string message;
    brls::Time since = 0; // microseconds
};
Toast g_toast;

// 0 while there is none, 1 while it is all there.
float toastAlpha()
{
    constexpr float FADE = 0.15f, STAY = 2.5f; // seconds
    if (g_toast.message.empty()) {
        return 0;
    }
    float age = (float)(brls::getCPUTimeUsec() - g_toast.since) / 1e6f;
    return std::clamp(std::min(age, STAY + 2 * FADE - age) / FADE, 0.0f, 1.0f);
}

// The footers in `view` say what the buttons do and nothing else (no clock,
// battery or signal), and end where everything ends.
void trimFooters(brls::View* view)
{
    auto box = dynamic_cast<brls::Box*>(view);
    if (!box) {
        return;
    }
    if (!dynamic_cast<brls::BottomBar*>(view)) {
        for (brls::View* v : box->getChildren()) {
            trimFooters(v);
        }
        return;
    }
    brls::Box* status = box->getView("brls/hints/time")->getParent();
    status->setVisibility(brls::Visibility::GONE);
    // borealis's space at the end of a hint, and the font's after "OK".
    status->getParent()->getChildren().front()->setTranslationX(16 + 3);
}
}

void toast(const std::string& message)
{
    g_toast = {message, brls::getCPUTimeUsec()};
}

Tabs::Tabs()
{
    // One surface for the whole screen.
    getView("brls/tab_frame/sidebar")->setBackground(brls::ViewBackground::NONE);
}

void Tabs::add(const std::string& label, brls::TabViewCreator creator)
{
    addTab(label, creator);
    labels.push_back(label);
}

void Tabs::separate()
{
    addSeparator();
    labels.push_back("");
    // It takes no room, so that the items stay level with the rows, and
    // draws its line on the last pixels of the item above, as rows do.
    auto sidebar = dynamic_cast<brls::Sidebar*>(getView("brls/tab_frame/sidebar"));
    sidebar->getItem(0)->getParent()->getChildren().back()->setMargins(-1, INSET, 1, INSET);
}

bool Tabs::open(const std::string& label)
{
    for (size_t k = 0; k < labels.size(); k++) {
        if (labels[k] == label) {
            focusTab((int)k);
            return true;
        }
    }
    return false;
}

brls::View* Tabs::page()
{
    return getChildren().size() > 1 ? getChildren()[1] : nullptr;
}

Screen::Screen(brls::View* content) : brls::AppletFrame(content)
{
    // borealis's own title and hint views stay, unused: its header has no
    // place for a state, and a long title would push it out.
    brls::Box* header = getHeader();
    header->getView("brls/applet_frame/title_label")
        ->getParent()
        ->setVisibility(brls::Visibility::GONE);
    header->getView("brls/applet_frame/hint_box")->setVisibility(brls::Visibility::GONE);

    auto line = row();
    line->setGrow(1);
    line->setShrink(1);
    iconBox = row();
    iconBox->setShrink(0);
    line->addView(iconBox);
    titleLabel = text("", 28);
    titleLabel->setSingleLine(true);
    titleLabel->setShrink(1);
    titleLabel->setMarginLeft(20);
    line->addView(titleLabel);
    line->addView(new brls::Padding());
    stateLabel = text("", 20, color::secondary());
    stateLabel->setSingleLine(true);
    stateLabel->setShrink(0);
    stateLabel->setMarginLeft(32);
    stateLabel->setVisibility(brls::Visibility::GONE);
    line->addView(stateLabel);
    header->addView(line, 0);
    trimFooters(this);
}

void Screen::setHeader(brls::View* icon, const std::string& title)
{
    iconBox->clearViews();
    iconBox->addView(icon);
    titleLabel->setText(title);
}

void Screen::setState(const std::string& state, NVGcolor c)
{
    stateLabel->setText(state);
    stateLabel->setTextColor(c);
    stateLabel->setVisibility(state.empty() ? brls::Visibility::GONE : brls::Visibility::VISIBLE);
}

void Screen::draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
                  brls::FrameContext* ctx)
{
    constexpr float SIZE = 20, HEIGHT = 48;
    float shown = toastAlpha();
    stateLabel->setAlpha(1 - shown);
    // On the console borealis clears the screen with the colour of its lists
    // and dialogs.
    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillColor(vg, a(color::background()));
    nvgFill(vg);
    brls::AppletFrame::draw(vg, x, y, width, height, style, ctx);
    if (shown <= 0) {
        return;
    }
    // On the middle line of the header.
    float w = textWidth(g_toast.message, SIZE) + 2 * 24;
    float left = x + width - EDGE - w, middle = getHeader()->getY() + getHeader()->getHeight() / 2;
    NVGcolor back = a(color::raised()), front = a(color::text());
    back.a *= shown;
    front.a *= shown;
    nvgBeginPath(vg);
    nvgRoundedRect(vg, left, middle - HEIGHT / 2, w, HEIGHT, 10);
    nvgFillColor(vg, back);
    nvgFill(vg);
    nvgFontSize(vg, SIZE);
    nvgFontFaceId(vg, brls::Application::getDefaultFont());
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, front);
    nvgText(vg, left + 24, middle, g_toast.message.c_str(), nullptr);
}

void Screen::replace(brls::View* next, std::function<void()> focus)
{
    brls::View* old = contentView;
    setContentView(next); // takes the old one out without freeing it
    contentViewStack.back() = next;
    focus();
    old->freeView(); // no longer in focus
}

// --- Lists, messages and dialogs ---------------------------------------------

namespace
{
using Choice = Lined<brls::RadioCell>;

// borealis's list, with its choices where the page under it has its rows. It
// shows as many of them as a page does, and then reaches up to the header.
class ChoiceList : public brls::Dropdown
{
  public:
    ChoiceList(const std::string& title, const std::vector<std::string>& names, int current,
               std::function<void(int)> picked, std::function<void(int)> closed)
        : brls::Dropdown(title, names, picked, current, closed), values(names), selected(current)
    {
        auto list = dynamic_cast<brls::RecyclerFrame*>(getView("brls/dropdown/recycler"));
        list->registerCell("Choice", [] { return new Choice(); });
        list->setPadding(0, SIDE, 0, SIDEBAR_WIDTH + SIDE);
        list->setMarginTop(LIST_GAP);
        // The last choice shown stands on the raster's last row.
        list->setMarginBottom(BODY_HEIGHT - FIRST_ROW - 8 * ROW_HEIGHT);
        float hidden = (float)std::max(0, ROWS_SHOWN - (int)values.size()) * ROW_HEIGHT;
        getView("brls/dropdown/content")->setHeight(BODY_HEIGHT - hidden);
        trimFooters(this);
    }

  private:
    std::vector<std::string> values;
    int selected;

    brls::RecyclerCell* cellForRow(brls::RecyclerFrame* list, brls::IndexPath index) override
    {
        auto c = static_cast<Choice*>(list->dequeueReusableCell("Choice"));
        c->title->setText(values[index.row]);
        c->setSelected((int)index.row == selected);
        c->setHairline((size_t)index.row + 1 < values.size());
        return c;
    }
};
}

void openList(const std::string& title, const std::vector<std::string>& values, int selected,
              std::function<void(int)> picked, std::function<void(int)> closed)
{
    brls::Application::pushActivity(
        new brls::Activity(new ChoiceList(title, values, selected, picked, closed)));
}

namespace
{
brls::Dialog* dialog(const std::string& first, const std::string& second)
{
    auto box = column();
    box->setAlignItems(brls::AlignItems::CENTER);
    box->setPadding(48, DIALOG_SIDE, 48, DIALOG_SIDE);
    auto l = text(first, QUESTION_SIZE);
    l->setHorizontalAlign(brls::HorizontalAlign::CENTER);
    l->setLineHeight(1.3f);
    box->addView(l);
    if (!second.empty()) {
        l = text(second, DETAIL_SIZE, color::secondary());
        l->setHorizontalAlign(brls::HorizontalAlign::CENTER);
        l->setLineHeight(1.35f);
        l->setMarginTop(14);
        box->addView(l);
    }
    return new brls::Dialog(box);
}
}

void alert(const std::string& what, const std::string& todo)
{
    auto d = dialog(what, todo);
    d->addButton("OK", [] {});
    d->open();
}

void confirm(const std::string& what, const std::string& detail, const std::string& yes,
             std::function<void()> onYes, bool destructive)
{
    auto d = dialog(what, detail);
    d->addButton("Cancel", [] {});
    d->addButton(yes, [onYes] { onYes(); });
    if (destructive) {
        if (auto b = dynamic_cast<brls::Button*>(d->getView("brls/dialog/button2"))) {
            b->setTextColor(color::bad());
        }
    }
    d->open();
}

std::string question(const std::string& before, const std::string& name, const std::string& after)
{
    return fitName(before, name, after, QUESTION_SIZE, DIALOG_TEXT - 8);
}

std::string dialogList(const std::string& before, const std::vector<std::string>& names)
{
    return before +
           fitList(names, DETAIL_SIZE, DIALOG_TEXT - 8 - textWidth(before, DETAIL_SIZE));
}

brls::Dialog* workDialog(brls::Box* content, const std::string& button,
                         std::function<void()> press)
{
    content->setPadding(44, DIALOG_SIDE, 44, DIALOG_SIDE);
    auto d = new brls::Dialog(content);
    d->setCancelable(false);
    if (button.empty()) {
        return d;
    }
    // borealis's button closes the dialog first and then answers. This one
    // stays open until the work it stands for has ended.
    d->addButton(button, [] {});
    if (brls::View* b = d->getView("brls/dialog/button1")) {
        b->registerClickAction([press](brls::View*) {
            press();
            return true;
        });
        b->registerAction(
            button, brls::BUTTON_B,
            [press](brls::View*) {
                press();
                return true;
            },
            true);
    }
    return d;
}
}
