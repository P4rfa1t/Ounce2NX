// The settings app's look and its building blocks: one palette, the screen
// with its header, pages of rows with one help line under them, and dialogs.
// The desktop app takes the palette from here (applyStyle), so this file
// knows nothing of games.
#pragma once

#include <borealis.hpp>

#include <functional>
#include <string>
#include <vector>

namespace o2n::ui
{
namespace color
{
NVGcolor background();
NVGcolor card();
NVGcolor raised();
NVGcolor stroke();
NVGcolor text();
NVGcolor secondary();
NVGcolor dimmed();
NVGcolor accent();
NVGcolor good();
NVGcolor warn();
NVGcolor bad();
}

// Everything starts and ends where the texts do, EDGE in from the page's
// sides: header, footer, rows and the hairlines between them. Only the frame
// around the row in focus reaches past them: a row sits SIDE in from the
// page's sides, its text INSET in from the row's.
constexpr float SIDE = 45;
constexpr float INSET = 20;
constexpr float EDGE = SIDE + INSET;
constexpr float ROW_HEIGHT = 64;
constexpr float VALUE_WIDTH = 600; // the most a row's value takes

// borealis colours and metrics mapped onto the palette. Once, after the
// window exists and before the first view.
void applyStyle();

brls::Box* column();
brls::Box* row();
brls::Label* text(const std::string& value, float size = 20, NVGcolor c = color::text());
// The name of a group of rows, a row high: in its lower part, close to them.
brls::Box* heading(const std::string& name);
// `value` cut to fit `width` pixels at font size `size`, with "…" when it
// lost something.
std::string fit(const std::string& value, float size, float width);
// `before` + `name` + `after` in that width: only the name is cut.
std::string fitName(const std::string& before, const std::string& name, const std::string& after,
                    float size, float width);
// A message of the C code as a line of its own: with a capital, but not when
// it starts with a file's name.
std::string asSentence(std::string s);
// A label inside a sentence: "Shader pack" as "shader pack", "DLC 1" as it is.
std::string inSentence(std::string label);
// `names` with commas, as many as fit, then "and 3 more".
std::string fitList(const std::vector<std::string>& names, float size, float width);

// The arrow at the end of a row that opens something.
class Chevron : public brls::View
{
  public:
    Chevron();
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;
};

// A line of a list, for borealis's kinds of cell. borealis draws a line under
// a cell as wide as the cell; this one is as wide as the cell's text.
template <typename Cell> class Lined : public Cell
{
  public:
    // A hairline under it, which its own focus hides.
    void setHairline(bool on) { hairline = on; }

    void frame(brls::FrameContext* ctx) override
    {
        this->setLineColor(brls::TRANSPARENT); // the cell's focus sets it again
        Cell::frame(ctx);
    }

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override
    {
        bool framed = this->isFocused() &&
                      brls::Application::getInputType() != brls::InputType::TOUCH;
        if (hairline && !framed) {
            nvgBeginPath(vg);
            nvgRect(vg, x + INSET, y + height - 1, width - 2 * INSET, 1);
            nvgFillColor(vg, this->a(color::stroke()));
            nvgFill(vg);
        }
        Cell::draw(vg, x, y, width, height, style, ctx);
    }

  private:
    bool hairline = false;
};

// How far something is, 0 to 1.
class ProgressBar : public brls::View
{
  public:
    ProgressBar();
    void set(float part);
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    float part = 0;
};

// One line of a page: its title on the left, its value on the right.
class Row : public Lined<brls::RecyclerCell>
{
  public:
    enum class Kind {
        Setting, // a press changes the value
        Action,  // a press opens or does something: an arrow at its end
        Danger,  // the same for something that deletes: a red title
        Check,   // a press ticks it
        Fact,    // no press, no focus
    };
    Row(const std::string& title, Kind kind);

    // `changed`: it differs from its default, which the accent colour shows.
    void setValue(const std::string& value, bool changed = false);
    // The value in the warning colour.
    void setWarning(bool warning);
    // What the page's help line says while the row has the focus.
    void setHelp(const std::string& help);
    // What it sets has no effect now: dimmed, its help in the warning colour.
    void setInactive(bool inactive);
    // Takes no press, for `reason`; "" takes presses again.
    void setLocked(const std::string& reason);
    // Takes no press, with nothing to say about it: no arrow either.
    void setPress(bool takesPress);
    void setTicked(bool ticked);
    void onPress(std::function<void()> press);

    const std::string& name() const { return title; }
    const std::string& helpText() const { return locked.empty() ? help : locked; }
    bool helpIsWarning() const { return inactive || !locked.empty(); }

  private:
    std::string title, help, locked;
    Kind kind;
    bool inactive = false, changed = false, warning = false;
    brls::Label *titleLabel, *valueLabel;
    Chevron* arrow = nullptr;
    class Tick;
    Tick* tick = nullptr;

    void paint();
};

// What scrolls on a screen; add views to `content`. Up and down move the
// focus and scroll to it. Where nothing more can take focus that way (text
// or facts below the last row), they scroll the page instead. The first view
// starts level with the sidebar's first item. A page whose height shows a
// whole number of its rows never cuts one: the row in focus stands in the
// middle.
class Page : public brls::ScrollingFrame
{
  public:
    Page();
    brls::Box* content;

    // The page is as high as `count` rows of this height.
    void showRows(int count, float height);
    // Back to the first view, scrolled to the top.
    void toTop();
    // The page is a screen of its own and takes the focus even with nothing
    // to press on it: else the focus stays on the screen below.
    void standAlone() { alone = true; }

    brls::View* getNextFocus(brls::FocusDirection direction, brls::View* currentView) override;
    brls::View* getDefaultFocus() override;

  private:
    bool alone = false;
    bool probing = false;
    bool atEdge = false;
    bool move(brls::FocusDirection direction);
    bool scrollBy(float dy);
};

// A file's size: "212 MiB", "4.7 GiB".
std::string sizeText(uint64_t bytes);

// A page of rows, and under it the help line: one place that says what the
// row with the focus does. Rows never move when it changes. A heading and a
// line of text take a row's height each, so that the rows stay level with
// the sidebar's items. Leaving the page for the sidebar brings it back to
// its first row.
class Pane : public brls::Box
{
  public:
    Pane();
    ~Pane() override;

    // Under the last row, with a hairline between them.
    void add(Row* row);
    // The next rows are another group, under `heading` ("": only a gap).
    void group(const std::string& heading);
    // A line of text across the page.
    void addText(const std::string& value, NVGcolor c = color::secondary());
    // A text of any length, in lines of half a row; `item`: a point of a
    // list.
    void addParagraph(const std::string& value, bool item);
    // What the page has found, in large letters, and more about it or what
    // to do in a line under it.
    void addResult(const std::string& result, NVGcolor c, const std::string& more = "");

    // The row with this title, or nullptr.
    Row* find(const std::string& title);
    bool empty() const { return rows.empty(); }
    void standAlone() { page->standAlone(); }

    brls::View* getDefaultFocus() override;

  private:
    Page* page;
    brls::Label* help;
    std::vector<Row*> rows;
    float length = 0;    // of what the page holds
    bool joined = false; // the next row goes right under the last one
    brls::GenericEvent::Subscription focusChange;

    friend class Row;
    void put(brls::View* view, float height);
    void showHelp(brls::View* focused);
    void focusMoved(brls::View* focused);
};

// A sidebar and the page of its item in focus.
class Tabs : public brls::TabFrame
{
  public:
    Tabs();
    void add(const std::string& label, brls::TabViewCreator page);
    // A hairline: the next items are another group.
    void separate();
    // The focus on `label` in the sidebar, which shows its page. False
    // without such an item.
    bool open(const std::string& label);
    // The page on show.
    brls::View* page();

  private:
    std::vector<std::string> labels; // of the sidebar's items, "" for a hairline
};

// A whole screen: the header (an icon, a title, a state on the right), the
// content, and the footer with what the buttons do. A toast takes the place
// of the state while it is there.
class Screen : public brls::AppletFrame
{
  public:
    explicit Screen(brls::View* content);

    // `icon`: 56 px wide, taken over.
    void setHeader(brls::View* icon, const std::string& title);
    void setState(const std::string& state, NVGcolor c);
    // Puts `next` in place of the content; `focus` then gives the focus to
    // a view of it. The old content is freed after this frame.
    void replace(brls::View* next, std::function<void()> focus);
    brls::View* content() { return contentView; }

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    brls::Box* iconBox;
    brls::Label *titleLabel, *stateLabel;
};

// Opens borealis's list of `values`. `picked` runs at the press, `closed`
// once the list has closed: a dialog opened before that would close with it.
void openList(const std::string& title, const std::vector<std::string>& values, int selected,
              std::function<void(int)> picked, std::function<void(int)> closed = [](int) {});

// A few words in the header of the screen on top, gone after a moment.
void toast(const std::string& message);
// One line, and at most a second one with what to do.
void alert(const std::string& what, const std::string& todo = "");
void confirm(const std::string& what, const std::string& detail, const std::string& yes,
             std::function<void()> onYes, bool destructive = false);
// "Remove all files of <name>?" on one line of a dialog, whatever the name's length.
std::string question(const std::string& before, const std::string& name,
                     const std::string& after = "?");
// "<before>A, B and 3 more" on a dialog's second line.
std::string dialogList(const std::string& before, const std::vector<std::string>& names);
// A dialog that stays until it is closed: `press` runs for `button` and B.
brls::Dialog* workDialog(brls::Box* content, const std::string& button,
                         std::function<void()> press);
}
