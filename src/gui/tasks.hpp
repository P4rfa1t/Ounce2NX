// What the app knows and is doing: one task per engine command and its
// subject ("doctor", "games", "state:<folder>", "nsp:<folder>", ...), with
// its progress and its last answer. Pages come and go (a tab's page exists
// only while it is shown); they draw from the tasks and listen for changes.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "json.hpp"

namespace o2n::gui
{
struct Task
{
    bool running = false;
    bool ran = false;  // has finished at least once
    bool ok = false;   // the last run succeeded
    unsigned long long started = 0;  // order of the last start, on the count of `finished`
    unsigned long long finished = 0; // order of the last ends, across tasks
    unsigned long long answered = 0; // `started` of the run that gave `result`
    double done = 0;   // progress of the running command
    double total = 0;
    std::string unit;
    std::string text;
    std::string phase;
    std::string unitKey;
    double fraction = -1;
    long long etaSec = 0;
    std::string left;  // the time left, when the engine judges it ("about 1 h left")
    bool stopAsked = false; // Stop was pressed: its end is no failure
    std::string code;  // the last failure ("stopped" after a Stop)
    std::string error;
    std::string fix;
    json::Value result; // the last answer
};

const Task& task(const std::string& key);
bool running(const std::string& key);
// Runs `args` as task `key` unless it runs already. `then` runs on the UI
// thread when it has ended; it must not hold views.
void startTask(const std::string& key, const std::vector<std::string>& args,
               std::function<void(const Task&)> then = {});
// The same with the app's download helper (o2n_fetch.py) instead of the
// checkout's engine.
void startFetchTask(const std::string& key, const std::vector<std::string>& args,
                    std::function<void(const Task&)> then = {});
// Work the app does itself (an icon's conversion), shown as task `key` like
// an engine command, with `text` as its progress and `name` as its line in
// Activity: 0 when that task runs already, else the run to end. endLocalTask
// ends it, failed when `code` is given; false when the run was forgotten
// meanwhile (resetTasks).
unsigned long long beginLocalTask(const std::string& key, const std::string& text,
                                  const std::string& name);
bool endLocalTask(const std::string& key, unsigned long long run, const std::string& code = "",
                  const std::string& error = "", const std::string& fix = "");
void stopTask(const std::string& key);
// A task that uses the console's SD card runs ("card", "push:...",
// "pull:...", "pull-logs", "push-settings", "push-keys"): one at a time.
bool cardBusy();
// What runs that closing the app or switching the checkout would stop
// ("A copy to the console", ...); the background queries do not count.
std::vector<std::string> runningWork();
// A task whose key starts with `prefix` runs.
bool anyRunning(const std::string& prefix);
bool isCardTask(const std::string& key);
// Forgets every answer (another checkout was chosen).
void resetTasks();
// Forgets how the tasks whose key starts with `prefix` ended; one that runs
// goes on.
void forgetTasks(const std::string& prefix);

// Calls `f` with the task's key whenever a task changed, while it lives.
class TaskListener
{
  public:
    explicit TaskListener(std::function<void(const std::string& key)> f);
    ~TaskListener();
    TaskListener(const TaskListener&) = delete;
    TaskListener& operator=(const TaskListener&) = delete;

  private:
    int id;
};

// The usual refreshes.
void refreshDoctor();
void runAssets(const std::string& folder, int maxSize = 0);
void refreshGames(); // also each game's state
void refreshGame(const std::string& folder);
// The game's shader pack: built in the background by the engine; it goes on
// when the app closes, and the app follows it again when it starts.
void buildShaders(const std::string& folder);
void watchShaders(const std::string& folder);
}
