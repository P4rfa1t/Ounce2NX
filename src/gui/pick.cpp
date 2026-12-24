#include "i18n.hpp"
#include "pick.hpp"

#include <borealis.hpp>

#include "desk.hpp"
#include "paths.hpp"

#include <atomic>
#include <filesystem>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#else
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

#include <portable-file-dialogs.h>

namespace o2n::gui
{
namespace
{
std::atomic<bool> g_open{false};

void runPicker(const std::string& title, const std::string& start,
               std::function<std::string()> ask, std::function<void(const std::string&)> done)
{
    // Without a system file dialog (no zenity, kdialog, ...): the path is
    // typed instead, and made usable the way the engine does (typedPath:
    // quotes, ~, a Windows path in WSL).
    if (!pickersAvailable()) {
        desk::ask(title, "", start, o2n::ui::tr("gui/picker/choose"),
                  [done](const std::string& text) { done(typedPath(text)); });
        return;
    }
    // One picker at a time: a second click while one is open does nothing.
    if (g_open.exchange(true)) {
        return;
    }
    std::thread([ask, done] {
        std::string path = ask();
        g_open = false;
        brls::sync([done, path] { done(path); });
    }).detach();
}

// `path` itself, the folder a file is in, or the nearest one above a folder
// that is not there yet.
std::string folderFor(const std::string& path)
{
    std::error_code ec;
    std::filesystem::path p = std::filesystem::u8path(path);
    while (!std::filesystem::is_directory(p, ec) && p.has_relative_path()) {
        p = p.parent_path();
    }
    return p.u8string();
}

// Where a picker opens. macOS's needs a folder that is there; the others
// take a file's name too.
std::string startIn(const std::string& start)
{
#ifdef __APPLE__
    return start.empty() ? start : folderFor(start);
#else
    return start;
#endif
}
}

bool pickersAvailable()
{
    static const bool there = pfd::settings::available();
    return there;
}

void pickFolder(const std::string& title, const std::string& start,
                std::function<void(const std::string&)> done)
{
    std::string from = startIn(start);
    runPicker(title, start, [title, from] { return pfd::select_folder(title, from).result(); },
              done);
}

void pickFile(const std::string& title, const std::string& start,
              const std::vector<std::string>& filters,
              std::function<void(const std::string&)> done)
{
    std::string from = startIn(start);
    runPicker(
        title, start,
        [title, from, filters] {
            std::vector<std::string> f = filters;
            f.push_back(o2n::ui::tr("gui/picker/all_files"));
            f.push_back("*");
            auto r = pfd::open_file(title, from, f, pfd::opt::none).result();
            return r.empty() ? std::string() : r[0];
        },
        done);
}

void pickSaveFile(const std::string& title, const std::string& start,
                  std::function<void(const std::string&)> done)
{
    runPicker(title, start, [title, start] { return pfd::save_file(title, start).result(); }, done);
}

void openFolder(const std::string& at)
{
    std::string path = folderFor(at);
#ifdef _WIN32
    int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, w.data(), n);
    ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
#ifdef __APPLE__
    const char* opener = "open";
#else
    const char* opener = "xdg-open";
#endif
    // Its output goes nowhere: the file manager it starts may keep running.
    std::string p = path;
    std::thread([opener, p] {
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
        std::string a0 = opener, a1 = p;
        char* argv[] = {a0.data(), a1.data(), nullptr};
        pid_t pid;
        if (posix_spawnp(&pid, opener, &fa, nullptr, argv, environ) == 0) {
            waitpid(pid, nullptr, 0);
        }
        posix_spawn_file_actions_destroy(&fa);
    }).detach();
#endif
}
}
