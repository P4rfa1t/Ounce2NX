// The system's own file and folder pickers (portable-file-dialogs: zenity
// or kdialog on Linux, the Windows and macOS dialogs). They run beside the
// UI; the answer comes on the UI thread, empty when cancelled.
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace o2n::gui
{
// false when this system has no picker (Linux without zenity or kdialog):
// paths are then typed in.
bool pickersAvailable();
void pickFolder(const std::string& title, const std::string& start,
                std::function<void(const std::string&)> done);
// filters: pairs of a name and patterns, e.g. {"Shader pack", "*.pack"}.
void pickFile(const std::string& title, const std::string& start,
              const std::vector<std::string>& filters,
              std::function<void(const std::string&)> done);
void pickSaveFile(const std::string& title, const std::string& start,
                  std::function<void(const std::string&)> done);
// Shows a folder in the system's file manager: `path`, the one a file is in, or
// the nearest one above a folder that is not there yet.
void openFolder(const std::string& path);
}
