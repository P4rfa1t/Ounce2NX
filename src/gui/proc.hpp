// A child process whose output (stdout and stderr in one pipe) is read
// line by line. Stopping it stops what it started too: its process group on
// Linux and macOS, its job object on Windows.
#pragma once

#include <chrono>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace o2n::gui
{
using EnvList = std::vector<std::pair<std::string, std::string>>;

class Process
{
  public:
    Process() = default;
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
    ~Process();

    // Starts argv[0] (looked up in PATH unless it holds a separator) with
    // this process's environment plus `env` (an empty value removes a key),
    // in folder `cwd` (empty: this process's own). false and the reason in
    // `error` when it could not start.
    bool start(const std::vector<std::string>& argv, const EnvList& env, std::string& error,
               const std::string& cwd = "");
    // The next line without its line break; false at the end of the output.
    bool readLine(std::string& line);
    // Waits for the end; the exit code (-1 if it did not exit normally).
    int wait();
    // Asks it and its children to stop (safe from another thread, including
    // before or during start). A Process represents one start attempt; its
    // owner must join other callers before destruction.
    void stop();

  private:
    std::string buf;
    bool eof = false;
    std::mutex lifecycle;
    bool stopRequested = false;
    std::chrono::steady_clock::time_point stopAt;
    bool cancellationExpired();
#ifdef _WIN32
    void* process = nullptr;
    void* job = nullptr;
    void* out = nullptr;
#else
    int pid = -1; // protected until reaped by lifecycle
    int fd = -1;
#endif
};
}
