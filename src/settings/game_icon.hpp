// A game's icon: the one of its installed title, or a tile with the first
// letter of its name.
#pragma once

#include <borealis.hpp>

#include <string>

#include "games.hpp"

namespace o2n::ui
{
// The sizes icons are shown at, in the games list and in a header.
constexpr float LIST_ICON = 72;
constexpr float HEADER_ICON = 56;

// Reading an icon takes the system a moment and its picture has to be
// decoded: the views get theirs one after the other, once the screen is up,
// and show an empty tile until then. What was read is kept for the next view,
// until forgetIcons().
class GameIcon : public brls::Image
{
  public:
    GameIcon(const Game& game, float size);
    ~GameIcon() override;

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    uint64_t title; // 0: nothing to read
    float size;
    std::string letter;
    bool waiting = false, picture = false;

    bool showRead();
    static void step();
};

// The next views read their icons again: a title was installed.
void forgetIcons();
}
