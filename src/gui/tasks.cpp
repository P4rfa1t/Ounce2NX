#include <cmath>
#include <limits>
#include "i18n.hpp"
#include "tasks.hpp"

#include <map>
#include <memory>
#include <set>

#include "engine.hpp"

namespace o2n::gui
{
namespace
{
std::map<std::string, Task> g_tasks;
std::map<std::string, int> g_ids;
std::map<int, std::function<void(const std::string&)>> g_listeners;
int g_nextListener = 1;
int g_epoch = 0; // resetTasks() drops the answers of commands still running

void changed(const std::string& key)
{
    // A listener may add or remove listeners (a page rebuilt).
    std::vector<int> ids;
    for (const auto& kv : g_listeners) {
        ids.push_back(kv.first);
    }
    for (int id : ids) {
        auto it = g_listeners.find(id);
        if (it != g_listeners.end()) {
            auto f = it->second;
            f(key);
        }
    }
}
}

const Task& task(const std::string& key)
{
    return g_tasks[key];
}

bool running(const std::string& key)
{
    auto it = g_tasks.find(key);
    return it != g_tasks.end() && it->second.running;
}

bool isCardTask(const std::string& k)
{
    // An install from this computer holds the console as a copy does: the
    // installer is open on it, not the FTP or USB file transfer app.
    return k == "card" || k == "pull-logs" || k == "push-settings" || k == "push-keys" ||
           k.rfind("push:", 0) == 0 ||
           k.rfind("pull:", 0) == 0 || k.rfind("install:", 0) == 0;
}

bool cardBusy()
{
    for (const auto& kv : g_tasks) {
        if (kv.second.running && isCardTask(kv.first)) {
            return true;
        }
    }
    return false;
}

std::vector<std::string> runningWork()
{
    // Key prefixes and what they do; a shader pack job runs on its own.
    static const std::pair<const char*, std::string> names[] = {
        { "push:", o2n::ui::tr("gui/work/copy") },
        { "install:", o2n::ui::tr("gui/release/an_install_on_the_console") },
        { "pull:", o2n::ui::tr("gui/work/fetch_modules") },
        { "remove-local:", o2n::ui::tr("gui/release/removing_files") },
        { "nsp:", o2n::ui::tr("gui/work/build_title") },
        { "movies:", o2n::ui::tr("gui/work/movies") },
        { "assets:", o2n::ui::tr("gui/games/assets_busy") },
        { "new-game", o2n::ui::tr("gui/games/new_game") },
        { "nup-info:new", o2n::ui::tr("gui/games/new_game") },
        { "nup:", o2n::ui::tr("gui/work/nup") },
        { "build-app", o2n::ui::tr("gui/work/build_app") },
        { "pull-logs", o2n::ui::tr("gui/work/logs") },
        { "push-settings", o2n::ui::tr("gui/work/copy_settings") },
        { "push-keys", o2n::ui::tr("gui/work/copy_keys") },
        { "card", o2n::ui::tr("gui/work/test_connection") },
        { "setup-python", o2n::ui::tr("gui/release/setting_up_the_shader_extractor") },
        { "bundled", o2n::ui::tr("gui/work/bundled") },
        { "adopt-local", o2n::ui::tr("gui/work/adopt") },
        { "fg-pack", o2n::ui::tr("gui/release/making_the_frame_generation_shaders") },
    };
    std::vector<std::string> out;
    for (const auto& n : names) {
        for (const auto& kv : g_tasks) {
            if (kv.second.running && kv.first.rfind(n.first, 0) == 0) {
                out.push_back(n.second);
                break;
            }
        }
    }
    return out;
}

bool anyRunning(const std::string& prefix)
{
    for (const auto& kv : g_tasks) {
        if (kv.second.running && kv.first.rfind(prefix, 0) == 0) {
            return true;
        }
    }
    return false;
}

namespace
{
// Queries asked for again while they ran: they run once more at the end,
// so an answer never predates the change that asked for it.
std::set<std::string> g_again;
// Starts and ends of tasks so far (Task::started, Task::finished): one
// count, so a start and an end can be told apart in time.
unsigned long long g_order = 0;
// The run of each task the app does itself (beginLocalTask).
std::map<std::string, unsigned long long> g_local;
unsigned long long g_nextLocal = 1;

void begin(Task& t)
{
    t.running = true;
    t.started = ++g_order;
    t.stopAsked = false;
    t.done = t.total = 0;
    t.unit.clear();
    t.text.clear();
    t.phase.clear();
    t.unitKey.clear();
    t.fraction = -1;
    t.etaSec = 0;
    t.left.clear();
    t.code.clear();
    t.error.clear();
    t.fix.clear();
}

void startWith(const std::string& key, const std::vector<std::string>& args,
               std::function<void(const Task&)> then, bool fetch, bool again = false)
{
    Task& t = g_tasks[key];
    if (t.running) {
        if (again) {
            g_again.insert(key);
        }
        return;
    }
    begin(t);
    int epoch = g_epoch;
    Call call;
    call.progress = [key, epoch](const json::Value& v) {
        if (epoch != g_epoch) {
            return;
        }
        Task& t = g_tasks[key];
        t.done = v["done"].num();
        t.total = v["total"].num();
        t.unit = v["unit"].str();
        t.text = v["text"].str();
        t.left = v["left"].str();
        t.phase = v["phase"].str();
        t.unitKey = v["unit_key"].str();
        double fraction = v["fraction"].num(-1);
        t.fraction = fraction >= 0 && fraction <= 1 ? fraction : -1;
        double eta = v["eta_sec"].num(v["eta"].num());
        t.etaSec = eta >= 1 && eta < static_cast<double>(std::numeric_limits<long long>::max()) &&
                   std::floor(eta) == eta ? static_cast<long long>(eta) : 0;
        if (v["task"].str() == "movies" && t.phase.empty()) {
            if (t.text == "Looking for movies") {
                t.phase = "scanning";
            } else if (t.text == "Re-encoding") {
                t.phase = "encoding";
            }
            if (t.unitKey.empty() && t.unit == "movies") {
                t.unitKey = "movies";
            }
        }
        changed(key);
    };
    call.result = [key, epoch](const json::Value& data) {
        if (epoch == g_epoch) {
            Task& t    = g_tasks[key];
            t.result   = data;
            t.answered = t.started;
        }
    };
    call.error = [key, epoch](const std::string& code, const std::string& text,
                              const std::string& fix) {
        if (epoch != g_epoch) {
            return;
        }
        Task& t = g_tasks[key];
        if (t.stopAsked) {
            // However the engine ended, the user stopped it.
            t.code  = "stopped";
            t.error = o2n::ui::tr("gui/console/stopped");
            t.fix.clear();
            return;
        }
        t.code = code;
        t.error = text;
        t.fix = fix;
    };
    call.done = [key, epoch, then, args, fetch, again](bool ok) {
        if (epoch != g_epoch) {
            return;
        }
        Task& t = g_tasks[key];
        t.running = false;
        t.ran = true;
        t.ok = ok;
        t.finished = ++g_order;
        g_ids.erase(key);
        changed(key);
        if (then) {
            then(t);
        }
        if (again && g_again.erase(key)) {
            startWith(key, args, then, fetch, true);
        }
    };
    changed(key);
    g_ids[key] = fetch ? runFetch(args, call) : run(args, call);
}
}

void startTask(const std::string& key, const std::vector<std::string>& args,
               std::function<void(const Task&)> then)
{
    startWith(key, args, std::move(then), false);
}

void startFetchTask(const std::string& key, const std::vector<std::string>& args,
                    std::function<void(const Task&)> then)
{
    startWith(key, args, std::move(then), true);
}

unsigned long long beginLocalTask(const std::string& key, const std::string& text,
                                  const std::string& name)
{
    Task& t = g_tasks[key];
    if (t.running) {
        return 0;
    }
    begin(t);
    t.text = text;
    unsigned long long run = g_nextLocal++;
    g_local[key] = run;
    addLog(LogLevel::Command, name);
    changed(key);
    return run;
}

bool endLocalTask(const std::string& key, unsigned long long run, const std::string& code,
                  const std::string& error, const std::string& fix)
{
    auto it = g_local.find(key);
    if (it == g_local.end() || it->second != run) {
        return false; // forgotten meanwhile (resetTasks)
    }
    g_local.erase(it);
    Task& t = g_tasks[key];
    t.running = false;
    t.ran = true;
    t.ok = code.empty();
    t.code = code;
    t.error = error;
    t.fix = fix;
    t.finished = ++g_order;
    if (t.ok || code == "stopped") {
        addLog(LogLevel::Info, t.ok ? o2n::ui::tr("gui/release/done") : o2n::ui::tr("gui/console/stopped"));
    } else {
        addLog(LogLevel::Error, error);
        if (!fix.empty()) {
            addLog(LogLevel::Fix, fix);
        }
    }
    changed(key);
    return true;
}

void stopTask(const std::string& key)
{
    auto it = g_ids.find(key);
    if (it != g_ids.end()) {
        g_tasks[key].stopAsked = true;
        stop(it->second);
    }
}

void resetTasks()
{
    stopAll();
    g_epoch++;
    g_tasks.clear();
    g_ids.clear();
    g_again.clear();
    g_local.clear();
    changed("");
}

void forgetTasks(const std::string& prefix)
{
    std::vector<std::string> keys;
    for (auto& kv : g_tasks) {
        if (kv.first.rfind(prefix, 0) == 0 && kv.second.ran && !kv.second.running) {
            kv.second = Task();
            keys.push_back(kv.first);
        }
    }
    for (const auto& key : keys) {
        changed(key);
    }
}

TaskListener::TaskListener(std::function<void(const std::string& key)> f)
{
    id = g_nextListener++;
    g_listeners[id] = std::move(f);
}

TaskListener::~TaskListener()
{
    g_listeners.erase(id);
}

void refreshDoctor()
{
    startWith("doctor", {"doctor"}, nullptr, false, true);
}

void runAssets(const std::string& folder, int maxSize)
{
    if (running("nup:" + folder) || (maxSize && cardBusy())) {
        return;
    }
    std::vector<std::string> args = { "audit-assets", folder };
    if (maxSize) {
        args = { "slim-assets", folder, "--max-size", std::to_string(maxSize) };
    }
    startTask("assets:" + folder, args, [folder](const Task& t) {
        if (t.ok && t.result.has("override")) {
            refreshGame(folder);
        }
    });
}

void refreshGames()
{
    startWith("games", {"games"}, [](const Task& t) {
        const json::Value& games = t.result["games"];
        for (size_t i = 0; i < games.size(); i++) {
            std::string folder = games[i]["folder"].str();
            if (!folder.empty() && games[i]["error"].isNull()) {
                refreshGame(folder);
            }
        }
    }, false, true);
}

void watchShaders(const std::string& folder)
{
    startTask("watch:" + folder, {"job-watch", folder},
              [folder](const Task&) { refreshGame(folder); });
}

void buildShaders(const std::string& folder)
{
    // Already running (the follow ended early): follow it again.
    if (task("state:" + folder).result["job"]["state"].str() == "running") {
        watchShaders(folder);
        return;
    }
    startTask("shaders:" + folder, {"shaders", folder}, [folder](const Task& t) {
        if (t.ok) {
            watchShaders(folder);
        }
    });
}

void refreshGame(const std::string& folder)
{
    startWith("state:" + folder, {"state", folder}, [folder](const Task& t) {
        // A build still running (started before the app was): follow it,
        // once per build, so a follow that fails does not loop.
        static std::set<std::string> followed;
        const json::Value& job = t.result["job"];
        std::string id = folder + "/" + job["id"].str();
        if (t.ok && job["state"].str() == "running" && !running("watch:" + folder) &&
            followed.insert(id).second) {
            watchShaders(folder);
        }
    }, false, true);
}
}
