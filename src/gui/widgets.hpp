// Text the pages make from the tasks (the controls are in desk.hpp).
#pragma once

#include <string>
#include <string_view>

#include "desk.hpp"
#include "tasks.hpp"

namespace o2n::gui
{
// "1.25 GB", "120 MB", "3 KB".
std::string sizeText(double bytes);
// "120 of 900 MB", "Extracting: 1 of 3".
std::string progressText(const Task& t, const std::string& fallback = {});
// 0..1; below 0 when the length is unknown.
float progressFraction(const Task& t);
// The home folder as ~ wherever a path in `text` starts with it.
std::string checkTitle(const std::string& id, const std::string& fallback);
std::string checkName(const std::string& title);
std::string backendDetail(std::string_view text);
std::string tidy(const std::string& text);
// A task's error and how to fix it, on two lines.
std::string errorText(const Task& t);
// Starts with a capital and ends with a full stop.
std::string sentence(const std::string& s);
// A status fragment ("not set", "no keyset at ~/x") with a capital, when
// its first word is a plain lower-case word (not "lz4" or "python3.12").
std::string capital(const std::string& s);

// A failed task: what went wrong (red) and how to fix it (plain), or
// nothing (hidden) while there is no failure.
class Problem : public brls::Box
{
  public:
    Problem();
    void set(const Task* failed);
    void setText(const std::string& what, const std::string& fix);

  private:
    o2n::desk::Text* what;
    o2n::desk::Text* fix;
};
}
