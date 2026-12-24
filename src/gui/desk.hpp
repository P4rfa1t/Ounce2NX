// The desktop app's look and its desktop behaviour, on top of borealis.
//
// borealis was made for a console: it scales one 1280x720 layout to the
// window, turns Enter and Escape into the A and B buttons, edits text in a
// full-screen overlay and draws a focus frame on every view. This file
// gives the app what a desktop program has instead: the interface keeps
// its size and a larger window shows more, text is edited in place, the
// pointer gets hover states and a hand or text cursor, the focus ring shows
// only after keyboard navigation (Tab, arrows), and dialogs are small
// windows with their buttons at the right. None of it changes the Switch
// settings app (src/settings), which shares borealis.
#pragma once

#include <borealis.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

union SDL_Event;

namespace o2n::desk
{
// --- tokens --------------------------------------------------------------

namespace color
{
NVGcolor window(); // the window behind everything
NVGcolor panel();  // dialogs
NVGcolor field();  // text fields, secondary buttons
NVGcolor hover();  // a hovered row or button
NVGcolor line();   // borders and dividers
NVGcolor text();   // primary text
NVGcolor text2();  // secondary text
NVGcolor text3();  // hints, disabled
NVGcolor accent(); // the one next action, the current page
NVGcolor accentHover();
NVGcolor onAccent(); // text on the accent
NVGcolor ok();
NVGcolor warn();
NVGcolor bad();
NVGcolor alpha(NVGcolor c, float a);
} // namespace color

// Spacing: steps of 4.
namespace gap
{
constexpr float xs = 4, s = 8, m = 12, l = 16, xl = 24, xxl = 32;
}
// Type sizes.
namespace size
{
constexpr float caption = 12, note = 13, body = 14, lead = 16, pane = 18, title = 22;
}
constexpr float RADIUS         = 8; // dialogs, a chosen step
constexpr float CONTROL_RADIUS = 6; // buttons, fields
// Every button, field and choice control is this tall.
constexpr float CONTROL_HEIGHT = 34;
// Every button is this wide (its label centred); a label that does not fit
// takes two widths and the gap between them.
constexpr float BUTTON_PAD   = gap::m;
constexpr float BUTTON_WIDTH = 160;
constexpr float HEAD_HEIGHT  = 48; // a page header's row
// The grid of every page: columns of a button's width, gap::s apart,
// counted from the right edge; what is left beside them holds the labels.
// A field spans whole columns and a row of options one for each choice, so
// their edges are those of the buttons above and below.
constexpr float columns(int n) { return n * BUTTON_WIDTH + (n - 1) * gap::s; }
constexpr float BUTTON_WIDTH_WIDE = columns(2);
constexpr float PAGE_WIDTH        = 880; // the labels and four columns
constexpr float PAGE_WIDTH_SMALL  = 712; // and three, in a small window
constexpr float LABEL_WIDTH       = PAGE_WIDTH - columns(4);
// Icons and texts stand on the page's edges: what is drawn behind a row
// under the pointer reaches this far past them, on both sides.
constexpr float OUTSET = gap::m;
// One line of body text, and where a text (it is as tall as its size) stands
// in it.
constexpr float LINE_HEIGHT = 20;
constexpr float LINE_INSET  = (LINE_HEIGHT - size::body) / 2;
// A tick box (Check): its square, and where its label starts.
constexpr float CHECK_SIZE   = 18;
constexpr float CHECK_INDENT = CHECK_SIZE + gap::s + 2;

// Once, after the window exists: the fonts, the window sizing, the keyboard
// and pointer handling.
void install();
// Asked when the window is to close: true holds the close (the app asks
// first, then calls closeWindow()).
void setCloseGuard(std::function<bool()> guard);
// Closes the window, past the guard.
void closeWindow();
// A dialog is open.
bool dialogOpen(); // a question; a menu is none
// Escape with no dialog open and no field edited (going back a level).
void setEscapeHandler(std::function<void()> f);

// The focus ring shows only after keyboard navigation (Tab, the arrows).
bool focusVisible();
// No control takes a click for a moment: what a second click of a double one
// would hit on the page the first one opened.
void holdClicks(double seconds = 0.4);
// The pointer is over `v`, in the top activity (call it while drawing).
bool hovered(brls::View* v);
// Each root view (the window's, a dialog's) calls it first in its draw:
// what is under the pointer, the cursor, the tooltip.
void beginFrame(brls::View* root);
// Draws the tooltip; each root view (the window's, a dialog's) calls it
// after its children.
void drawOverlay(NVGcontext* vg, brls::View* root);
// borealis gives the focus back to the view that had it when a dialog
// closes: dialogs park it on this view first, one that is never deleted.
void setParkingFocus(brls::View* v);
// Draws the keyboard focus ring around a control.
void drawFocusRing(NVGcontext* vg, float x, float y, float w, float h, float radius);
// The same inside a row, for rows that stand close together.
void drawRowRing(NVGcontext* vg, float x, float y, float w, float h, float radius);

// A column of controls beside the page's own (the sidebar, a game's steps):
// the up and down arrow keys stay in it.
class Pane : public brls::Box
{
  public:
    Pane()
        : Box(brls::Axis::COLUMN)
    {
        setAlignItems(brls::AlignItems::STRETCH);
    }
};

// A view with a tooltip: the text shows when the pointer rests on it.
struct Tipped
{
    virtual ~Tipped() = default;
    std::string tip;
};

// --- text ------------------------------------------------------------------

enum class Face
{
    Regular,
    SemiBold,
    Mono,
};

// The font of a face, for drawing with nanovg.
int fontId(Face f);
// Draws a Material icon centred at (cx, cy).
void drawGlyph(NVGcontext* vg, uint32_t codepoint, float cx, float cy, float size, NVGcolor c);

class Text : public brls::Label
{
  public:
    Text(const std::string& value, float size, NVGcolor c, Face face);
    void setFace(Face face);
    // The same text again does not lay the page out again.
    void setText(const std::string& value) override;
};

Text* text(const std::string& value, float size = size::body, NVGcolor c = color::text(),
           Face face = Face::Regular);
// The width of a line of text, in whole pixels: a text of this width leaves
// what stands beside it on the grid.
float textWidth(const std::string& value, float size = size::body);
Text* pageTitle(const std::string& value); // 22, semibold
Text* heading(const std::string& value);   // 16, semibold
Text* body(const std::string& value);      // 14, secondary, wraps
Text* caption(const std::string& value);   // 12, tertiary

// "~/…/updates/655360/exefs": one line, the home folder as ~, the middle cut
// to fit; the whole path in a tooltip where that shortened it.
class PathText : public brls::View, public Tipped
{
  public:
    explicit PathText(const std::string& path = "", float size = size::body,
                      NVGcolor c = color::text2());
    void setPath(const std::string& path);
    void setColor(NVGcolor c);
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    std::string path;
    float fontSize;
    NVGcolor textColor;
};
std::string homeShort(const std::string& path); // the home folder as ~

// A Material icon.
namespace glyph
{
constexpr uint32_t CHECK = 0xe86c;  // check_circle
constexpr uint32_t ERROR = 0xe000;  // error
constexpr uint32_t WARN  = 0xe002;  // warning
constexpr uint32_t TODO  = 0xe836;  // radio_button_unchecked
constexpr uint32_t NEXT  = 0xe837;  // radio_button_checked
constexpr uint32_t BUSY  = 0xe627;  // sync
constexpr uint32_t BACK  = 0xe5c4;  // arrow_back
constexpr uint32_t EXPAND = 0xe5cf;  // expand_more
constexpr uint32_t COLLAPSE = 0xe5ce; // expand_less
constexpr uint32_t GAMES = 0xe338;  // videogame_asset
constexpr uint32_t SETUP = 0xe869;  // build
constexpr uint32_t CONSOLE = 0xe1e0; // usb
constexpr uint32_t ACTIVITY = 0xe896; // list
constexpr uint32_t SETTINGS = 0xe8b8; // settings
constexpr uint32_t DOWNLOAD = 0xe2c4; // file_download (the font has no 0xf090)
constexpr uint32_t TICK = 0xe5ca;    // check
constexpr uint32_t BANG = 0xe645;    // priority_high
constexpr uint32_t REFRESH = 0xe5d5; // refresh
constexpr uint32_t MORE = 0xe5d4;    // more_vert
constexpr uint32_t CLOSE = 0xe5cd;   // close
constexpr uint32_t OPEN  = 0xe89e;   // open_in_new
} // namespace glyph

class Icon : public brls::View, public Tipped
{
  public:
    Icon(uint32_t codepoint, float size, NVGcolor c);
    void setIcon(uint32_t codepoint, NVGcolor c);
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    uint32_t codepoint;
    float iconSize;
    NVGcolor iconColor;
};

// --- controls ----------------------------------------------------------------

// A box that the pointer and the keyboard press: hover and pressed states,
// a hand cursor, Enter or Space while it has the keyboard focus.
class Pressable : public brls::Box, public Tipped
{
  public:
    explicit Pressable(std::function<void()> onClick = {});
    ~Pressable() override;
    void setOnClick(std::function<void()> f) { onClick = std::move(f); }
    virtual void setEnabled(bool on);
    bool isEnabled() const { return enabled; }
    void click();
    // Ignores clicks for a moment: a button that just took another's place
    // (Stop where Start was) does not catch the second click of a double
    // click.
    void hold(double seconds);

  protected:
    bool enabled = true;
    bool pressed = false;
    std::function<void()> onClick;
    double heldUntil = 0;
};

enum class Kind
{
    Primary,   // the one next action of a screen
    Secondary, // every other action
    Ghost,     // the choices inside a Segmented only
    Danger,    // Stop
};

class Button : public Pressable
{
  public:
    // BUTTON_WIDTH by CONTROL_HEIGHT whatever its kind, state or label
    // (BUTTON_WIDTH_WIDE for a label that does not fit); the label's
    // weight stays the same.
    Button(const std::string& label, Kind kind, std::function<void()> onClick);
    void setLabel(const std::string& label);
    void setKind(Kind kind);
    // Disabled keeps its box, with a dim label.
    void setEnabled(bool on) override;
    // In a Segmented: the chosen one.
    void setSelected(bool on);
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    friend class Segmented;
    void restyle();
    // The width for the label (BUTTON_WIDTH or BUTTON_WIDTH_WIDE).
    void fit();
    Text* label;
    Kind kind;
    bool selected = false;
    bool fixed    = true; // false in a Segmented: the row sets the width
};

Button* button(const std::string& label, Kind kind, std::function<void()> onClick);
// Disables (or enables) a button; null is allowed.
void enable(Pressable* b, bool on);
// Shown, or gone with its room; null does nothing.
void showIf(brls::View* v, bool on);

// A square button with a glyph instead of a label; its tooltip names it.
// Its glyph is this far inside it: moved out by as much, the glyph stands on
// the page's edge.
constexpr float ICON_INSET = (CONTROL_HEIGHT - 20) / 2;
class IconButton : public Pressable
{
  public:
    IconButton(uint32_t glyph, const std::string& tip, std::function<void()> onClick);
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;
};

struct MenuItem
{
    std::string label;
    std::function<void()> act;
    bool enabled = true;
    bool danger  = false;
    bool checked = false; // the chosen one of a Select
};
// A menu at `anchor`: under it, above it where the window ends, their right
// edges in line (or the menu's `inset` further in). A click beside it and
// Escape close it.
void openMenu(brls::View* anchor, const std::vector<MenuItem>& items, float width = 0,
              float inset = 0);

// One choice of several with long names: shows the chosen one, a press
// opens the others.
class Select : public Pressable
{
  public:
    Select(const std::vector<std::string>& labels, int chosen, std::function<void(int)> onChange);
    void setChosen(int i);
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    std::vector<std::string> labels;
    int chosen;
    std::function<void(int)> onChange;
    std::shared_ptr<int> self = std::make_shared<int>(0); // gone with it
    Text* shown;
};

// On or off. A click, Enter or Space turns it over.
class Toggle : public Pressable
{
  public:
    Toggle(bool on, std::function<void(bool)> onChange = {});
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    bool on;
    std::function<void(bool)> onChange;
};

// A choice that is on or off: a box with a tick, then its label. A click,
// Enter or Space turns it over.
class Check : public Pressable
{
  public:
    Check(const std::string& label, bool on, std::function<void(bool)> onChange = {});
    void setChecked(bool on);
    bool isChecked() const { return checked; }
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    bool checked;
    std::function<void(bool)> onChange;
};

// A whole row that opens something: hover background, hand cursor.
class Row : public Pressable
{
  public:
    // outset: how far the background reaches past the row (OUTSET on a
    // page).
    explicit Row(std::function<void()> onClick, float outset = 0);
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    float outset;
};

// A line of text edited in place: click it (or Enter on it) and type. Enter
// or leaving it keeps the text, Escape restores the old one. Ctrl+A, Ctrl+C,
// Ctrl+V, Home, End and the arrows work as everywhere.
class TextField : public brls::View
{
  public:
    explicit TextField(const std::string& placeholder = "");
    ~TextField() override;
    void setText(const std::string& value);
    const std::string& getText() const { return value; }
    void setSecret(bool secret);
    void setPlaceholder(const std::string& text);
    // After Enter or leaving it, when the text changed.
    void onCommit(std::function<void(const std::string&)> f);
    // After Enter (also when the text did not change).
    void onEnter(std::function<void()> f);
    void setEnabled(bool on);
    void beginEdit(float clickX = -1);
    void endEdit(bool keep);
    bool isEditing() const;
    bool handleKey(const SDL_Event& e);
    void handleText(const char* utf8);
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    std::string shown() const;
    size_t caretFromX(float x);
    std::string value, before, placeholder;
    size_t caret = 0; // byte offset
    bool selectAll = false;
    bool secret = false;
    bool enabled = true;
    float scroll = 0;
    float lastX = 0, lastW = 0;
    std::function<void(const std::string&)> commit;
    std::function<void()> enter;
};

// A path field with a Browse button beside it.
struct PathField
{
    brls::Box* box;
    TextField* field;
    Button* browse;
};
PathField pathField(const std::string& placeholder,
                    std::function<void(std::function<void(const std::string&)>)> pick,
                    std::function<void(const std::string&)> commit);

// Choices side by side, one of them chosen: a column of the grid for each.
class Segmented : public brls::Box
{
  public:
    Segmented(const std::vector<std::string>& labels, int chosen,
              std::function<void(int)> onChange);
    void setChosen(int i);
    void setEnabled(bool on);
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    std::vector<Button*> buttons;
    int chosen;
    std::function<void(int)> onChange;
};

// --- layout -------------------------------------------------------------------

brls::Box* vbox();
brls::Box* hbox(); // items centred vertically
brls::View* spacer(); // takes the free room in a row or column

// Rows, a hairline over each one that shows. The first line can show how far
// a job is.
class List : public brls::Box
{
  public:
    List();
    // on: the first line is a bar, `fraction` of it filled (below 0: a step
    // of unknown length).
    void setProgress(bool on, float fraction = 0);
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    bool progress  = false;
    float fraction = 0;
};

// A path that opens where it leads.
class PathLink : public Pressable
{
  public:
    explicit PathLink(std::function<void(const std::string&)> open);
    void setPath(const std::string& path);
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    std::string path;
    PathText* shown;
    Icon* icon;
};

// A row of a List on the page's grid: the title in the label column, then
// its value (a field, a path, a text), then the controls in the last
// columns.
class ListRow : public brls::Box
{
  public:
    // label: the label column's width; 0: the title takes all of the room
    // the controls leave.
    explicit ListRow(const std::string& title, float label = LABEL_WIDTH);
    ListRow* add(brls::View* control);
    ListRow* fill(brls::View* value);
    // A text as the value, or under it.
    void setNote(const std::string& text, NVGcolor c = color::text2());
    // A path as the value; a click calls `open`.
    void setPath(const std::string& path, std::function<void(const std::string&)> open);
    void setMark(uint32_t glyph, NVGcolor c);
    Text* title;

  private:
    void place();
    float label;
    brls::Box* name;
    brls::Box* value;
    brls::Box* controls = nullptr;
    Text* note     = nullptr;
    bool noteUnder = false; // under a value, else on the title's line
    PathLink* path = nullptr;
    Icon* mark     = nullptr;
};
// The heading over a List.
Text* groupTitle(const std::string& value, bool first = false);
// Adds `v` to `box` after a gap (none before the first child).
void add(brls::Box* box, brls::View* v, float before = 0);
// Removes a box's children; the focus moves to `keep` first if it is
// inside (null: to the parking view, setParkingFocus).
void clear(brls::Box* box, brls::View* keep = nullptr);
// Adds a page that was filled before it stood in the window. Its texts are
// measured again there: the layout keeps their sizes from before, when the
// page had no width yet, and would show them cut off.
void addPage(brls::Box* box, brls::View* page);

// A page: a header that stays (title, actions) above the part that
// scrolls. Both keep the same left edge and width on every page.
struct Page
{
    brls::View* root;      // the page, for the tab to add
    brls::Box* header;     // stays at the top (fill it with pageHead)
    brls::Box* column;     // the content, scrolls
    brls::ScrollingFrame* scroller;
};
// stickToEnd: opens at the end and follows what is added there (a log).
Page page(bool stickToEnd = false);

// A game's icon: a plain tile with a symbol, and the picture over it, hidden
// until there is one.
struct GameIcon
{
    brls::Box* tile;
    brls::Image* picture;
};
GameIcon gameIcon();

// The header's line: an optional back button, the title, the actions at
// the right; with a meta line under the title and a picture beside both,
// these keep their room from the start (they fill when the page's data
// comes).
struct PageHead
{
    brls::View* back;   // null without one
    brls::Image* icon;  // null without a meta line
    Text* title;
    brls::Box* actions; // add buttons here, left to right
    Text* meta;         // null without one
};
PageHead pageHead(brls::Box* header, const std::string& title, bool withMeta = false,
                  std::function<void()> back = {}, const std::string& backTip = "");

// One line that says how something stands. It keeps its height whatever it
// says, so nothing below it moves. A text too long ends in "…" and shows
// whole in a tooltip.
class StatusLine : public brls::View, public Tipped
{
  public:
    explicit StatusLine(bool right = false); // right: the text ends at its edge
    void setText(const std::string& text, NVGcolor c);
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    bool right;
    std::string value;
    NVGcolor textColor{};
};

// --- dialogs ----------------------------------------------------------------------

// A danger question (and one with enterYes false) starts on Cancel, and
// Enter cancels.
void confirm(const std::string& title, const std::string& message, const std::string& yes,
             std::function<void()> onYes, bool danger = false, bool enterYes = true);
// Two answers and Cancel: `yes` on the right (Enter), `other` beside it.
void choose(const std::string& title, const std::string& message, const std::string& other,
            std::function<void()> onOther, const std::string& yes, std::function<void()> onYes);
void alert(const std::string& title, const std::string& message);
// A text field in a dialog (for a value without a field of its own).
void ask(const std::string& title, const std::string& message, const std::string& current,
         const std::string& ok, std::function<void(const std::string&)> done);
// A dialog around `content` (choices to make), `width` wide; `collect`
// reads them before it closes, `onYes` after. A danger one starts on
// Cancel.
void form(const std::string& title, brls::View* content, float width, const std::string& yes,
          Kind yesKind, std::function<void()> collect, std::function<void()> onYes);
} // namespace o2n::desk
