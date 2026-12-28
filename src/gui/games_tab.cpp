#include "i18n.hpp"
// Games: the game profiles of the checkout, and for one game the steps from
// its dump to a title on the console. Every step stays open; the one to do
// now has the page's one primary button.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <sstream>
#include <thread>
#include <vector>

#include <yoga/Yoga.h>

#include "desk.hpp"
#include "engine.hpp"
#include "icon.hpp"
#include "install.hpp"
#include "pick.hpp"
#include "screens.hpp"
#include "usb_driver.hpp"
#include "widgets.hpp"

namespace o2n::gui
{
namespace
{
using namespace o2n::desk;
using ui::tr;
using ui::trf;


std::string folderOf(const std::string& key)
{
    size_t c = key.find(':');
    if (c == std::string::npos) {
        return "";
    }
    std::string rest = key.substr(c + 1);
    size_t c2        = rest.find(':');
    return c2 == std::string::npos ? rest : rest.substr(0, c2);
}

// After a step changed something, the game's state again.
std::function<void(const Task&)> thenRefresh(const std::string& folder)
{
    return [folder](const Task&) { refreshGame(folder); };
}

// The local.ini changes of each game still to save, and the one saving:
// one at a time, since each run reads and writes the whole file.
std::map<std::string, std::vector<std::pair<std::string, std::string>>> g_setQueue;
std::map<std::string, std::string> g_setNow;
// The value last given for each "folder:key", shown by a choice at once
// (shownChoice) while the save and the state read after it run.
std::map<std::string, std::string> g_wanted;

void nextSet(const std::string& folder)
{
    auto& q = g_setQueue[folder];
    if (q.empty() || running(g_setNow[folder])) {
        return;
    }
    auto [key, value] = q.front();
    q.erase(q.begin());
    std::vector<std::string> args = { "set-local", folder, key + "=" + value };
    std::string id                = key;
    if (key == "dump-root") {
        // A dump folder: the engine chooses the exefs of the profile's
        // version in it (it writes local.ini too, so it waits its turn).
        args = { "dump-root", folder, value };
        id   = "exefs";
    }
    // One task per key, shown on its own step (stepTask).
    g_setNow[folder] = "set:" + folder + ":" + id;
    startTask(g_setNow[folder], args,
              [folder](const Task&) {
                  refreshGame(folder);
                  nextSet(folder);
              });
}

// A path or choice of local.ini; an empty one removes it (a cancelled
// picker gives "": callers only pass that for a removal). A newer value of
// a key still waiting replaces it.
void setLocal(const std::string& folder, const std::string& key, const std::string& path)
{
    auto& q = g_setQueue[folder];
    bool queued = false;
    for (auto& kv : q) {
        if (kv.first == key) {
            kv.second = path;
            queued    = true;
        }
    }
    if (!queued) {
        q.emplace_back(key, path);
    }
    g_wanted[folder + ":" + key] = path;
    nextSet(folder);
}

// The value a choice of local.ini shows: the one just given while it is
// saved and the game's state read again after it, else the saved one (also
// after a failed save, which its step explains). A state read that started
// before the save ended may hold the old value, even when it ended after it.
std::string shownChoice(const std::string& folder, const std::string& key, const std::string& saved)
{
    auto it = g_wanted.find(folder + ":" + key);
    if (it == g_wanted.end()) {
        return saved;
    }
    const Task& set   = task("set:" + folder + ":" + key);
    const Task& state = task("state:" + folder);
    bool queued       = false;
    for (const auto& kv : g_setQueue[folder]) {
        queued = queued || kv.first == key;
    }
    if (queued || set.running || (set.ok && state.answered < set.finished)) {
        return it->second;
    }
    g_wanted.erase(it);
    return saved;
}

// A title ID as dump tools show it, in capitals.
std::string upperId(std::string id)
{
    for (char& c : id) {
        c = (char)std::toupper((unsigned char)c);
    }
    return id;
}

// The DLC turned off (local.ini dlc_off) as the tick boxes show them: the
// last choice while it is saved.
std::vector<std::string> dlcOff(const std::string& folder)
{
    const json::Value& st = task("state:" + folder).result;
    std::string s = shownChoice(folder, "dlc_off", st["game"]["local"]["dlc_off"].str());
    std::vector<std::string> out;
    std::istringstream in(s);
    for (std::string w; in >> w;) {
        for (char& c : w) {
            c = (char)std::tolower((unsigned char)c);
        }
        out.push_back(w);
    }
    return out;
}

// A DLC ticked or unticked: the list of those turned off, saved in
// local.ini (an empty one removes the line).
void turnDlc(const std::string& folder, const std::string& id, bool on)
{
    std::vector<std::string> off = dlcOff(folder);
    off.erase(std::remove(off.begin(), off.end(), id), off.end());
    if (!on) {
        off.push_back(id);
    }
    std::sort(off.begin(), off.end());
    std::string value;
    for (const auto& w : off) {
        value += (value.empty() ? "" : " ") + w;
    }
    setLocal(folder, "dlc_off", value);
}

void pickedLocal(const std::string& folder, const std::string& key, const std::string& path)
{
    if (!path.empty()) {
        setLocal(folder, key, path);
    } else {
        refreshGame(folder); // an emptied field clears nothing: it shows the choice again
    }
}

// Where the app keeps the icons it made: <data folder>/icons.
std::string iconDir()
{
    return dataDir() + "/icons";
}

// A picture chosen as the icon: one the title builder takes goes in as it
// is, any other is made into one first (icon.cpp), shown on the title step
// while it runs.
void pickedIcon(const std::string& folder, const std::string& path)
{
    if (path.empty()) {
        refreshGame(folder);
        return;
    }
    std::string key        = "set:" + folder + ":icon";
    unsigned long long run = beginLocalTask(key, o2n::ui::tr("gui/games/convert_icon"), "convert the icon");
    if (!run) {
        return;
    }
    std::string keep = task("state:" + folder).result["game"]["local"]["icon"].str();
    std::string dir  = iconDir();
    std::thread([folder, path, keep, dir, key, run] {
        std::string why;
        std::string file = icon::fileFor(path, dir, folder, keep, why);
        brls::sync([folder, key, run, file, why] {
            if (endLocalTask(key, run, file.empty() ? "bad_icon" : "", why) && !file.empty()) {
                setLocal(folder, "icon", file);
            }
        });
    }).detach();
}

// The dump picked: its dump folder (base/, updates/<version>/) or anything
// in it, from which the engine takes the profile's version; an older engine
// takes only the exefs folder itself.
bool dumpFolders()
{
    return protocolMinor() >= 8;
}

void pickedDump(const std::string& folder, const std::string& path)
{
    pickedLocal(folder, dumpFolders() ? "dump-root" : "exefs", path);
}

// A copy or a title build that reads the dump stops when the dump differs
// from the profile's record (error dump_differs, protocol 1.21): asked,
// `again` runs it with --anyway. False for any other end.
bool askDumpDiffers(const Task& t, const std::string& yes, std::function<void()> again)
{
    if (t.ok || t.code != "dump_differs") {
        return false;
    }
    confirm(o2n::ui::tr("gui/release/the_game_files_differ"), t.error, yes, std::move(again), true);
    return true;
}

std::vector<std::string> withAnyway(std::vector<std::string> args, bool anyway)
{
    if (anyway) {
        args.push_back("--anyway");
    }
    return args;
}

// After a copy: asked to go on with a dump that differs, it runs again.
std::function<void(const Task&)> thenCopied(const std::string& folder,
                                            std::function<void()> again)
{
    return [folder, again](const Task& t) {
        askDumpDiffers(t, o2n::ui::tr("gui/release/copy_anyway"), again);
        refreshGame(folder);
    };
}

// Copies what is not on the card as it is here (the engine's record).
void copyChanged(const std::string& folder, bool anyway = false)
{
    startTask("push:" + folder + ":changed", withAnyway({ "push", folder, "changed" }, anyway),
              thenCopied(folder, [folder] { copyChanged(folder, true); }));
}

// Builds the title (or its module dump NSP): asked to go on with a dump
// that differs, it runs again.
void buildTitle(const std::string& key, const std::vector<std::string>& args, bool anyway = false)
{
    std::string folder = args[1];
    startTask(key, withAnyway(args, anyway), [key, args, folder](const Task& t) {
        askDumpDiffers(t, o2n::ui::tr("gui/release/build_anyway"), [key, args] { buildTitle(key, args, true); });
        refreshGame(folder);
    });
}

// The game has DLC to copy, or DLC copied before (the copy step's "DLC"
// part, protocol 1.14), and its DLC folder is there: a missing one (a
// drive not connected) is left out, as Copy changes leaves it.
bool hasDlcPart(const std::string& folder)
{
    const json::Value& parts = task("state:" + folder).result["copy"]["parts"];
    for (size_t i = 0; i < parts.size(); i++) {
        if (parts[i]["id"].str() == "dlc") {
            return parts[i]["status"].str() != "missing";
        }
    }
    return false;
}

// Copies everything again: the game (code, title, game.ini, packs),
// then its data, then its DLC. Asked to go on with a dump that differs
// from its record, it starts again, with --anyway for each.
void copyAll(const std::string& folder, bool anyway = false)
{
    bool dlc = hasDlcPart(folder);
    // A title with the game's files carries the rest (protocol 1.17).
    if (task("state:" + folder).result["game"]["packed"].truthy()) {
        startTask("push:" + folder + ":game", { "push", folder, "game" }, thenRefresh(folder));
        return;
    }
    auto again = [folder] { copyAll(folder, true); };
    startTask("push:" + folder + ":game", withAnyway({ "push", folder, "game" }, anyway),
              [folder, dlc, anyway, again](const Task& t) {
        if (!t.ok) {
            thenCopied(folder, again)(t);
            return;
        }
        startTask("push:" + folder + ":romfs", withAnyway({ "push", folder, "romfs" }, anyway),
                  [folder, dlc, anyway, again](const Task& r) {
                      if (r.ok && dlc) {
                          startTask("push:" + folder + ":dlc",
                                    withAnyway({ "push", folder, "dlc" }, anyway),
                                    thenCopied(folder, again));
                      } else {
                          thenCopied(folder, again)(r);
                      }
                  });
    });
}

// The copy's tasks: what changed, then everything again (the game, its
// data, its DLC).
std::vector<std::string> copyKeys(const std::string& folder)
{
    return { "push:" + folder + ":changed", "push:" + folder + ":game",
             "push:" + folder + ":romfs", "push:" + folder + ":dlc" };
}

// A packed title installed from this computer straight into the console, open
// at Ounce2NX's Install a title or at another installer (engine protocol
// 1.18, install; 1.29, mtp): over USB, MTP (DBI), or the network.
std::vector<std::string> installKeys(const std::string& folder)
{
    return { "install:" + folder + ":usb", "install:" + folder + ":mtp",
             "install:" + folder + ":lan" };
}

bool installing(const std::string& folder)
{
    return anyRunning("install:" + folder + ":");
}

const json::Value* findStep(const json::Value& st, const std::string& id);

// The title step's update (protocol 1.26, state's "update"): "can": what
// changed since the full title was built fits a small one that installs over
// it; "path": the one that is built; "alone": the console has its title.
const json::Value& titleUpdate(const json::Value& st)
{
    static const json::Value none;
    const json::Value* title = findStep(st, "nsp");
    return title ? (*title)["update"] : none;
}

// The games whose next install brings the full title though its update is
// enough (the install step's choice).
std::set<std::string>& fullInstalls()
{
    static std::set<std::string> all;
    return all;
}

void installTitle(const std::string& folder, const std::string& way)
{
    std::vector<std::string> args = { "install", folder, way };
    if (fullInstalls().count(folder) && titleUpdate(task("state:" + folder).result)["alone"].truthy()) {
        args.push_back("full");
    }
    startTask("install:" + folder + ":" + way, args, [folder](const Task& t) {
        if (t.ok) {
            fullInstalls().erase(folder);
        }
        thenRefresh(folder)(t);
    });
}

// The copy step offers the installs: a title with the game's files, and an
// engine that knows them.
bool canInstall(const json::Value& st)
{
    return protocolMinor() >= 18 && st["game"]["packed"].truthy();
}

// The module dump NSP (engine protocol 1.19): the title for the first run of
// a game that loads modules, before they are fetched. The modules step
// builds it and sends it: a copy with the game's other parts for a title
// of the runtime only, an install for one with the game's files.
std::string dumpBuildKey(const std::string& folder)
{
    return "nsp:" + folder + ":dump";
}

std::vector<std::string> dumpSendKeys(const std::string& folder)
{
    return { "push:" + folder + ":module-dump", "install:" + folder + ":usb:dump",
             "install:" + folder + ":mtp:dump", "install:" + folder + ":lan:dump" };
}

// Copies the module dump NSP and the game's files to the card.
void sendDumpNsp(const std::string& folder, bool anyway = false)
{
    startTask(dumpSendKeys(folder)[0], withAnyway({ "push", folder, "module-dump" }, anyway),
              thenCopied(folder, [folder] { sendDumpNsp(folder, true); }));
}

bool sendingDump(const std::string& folder)
{
    for (const auto& k : dumpSendKeys(folder)) {
        if (running(k)) {
            return true;
        }
    }
    return false;
}

void installDump(const std::string& folder, const std::string& way)
{
    startTask("install:" + folder + ":" + way + ":dump", { "install", folder, way, "module-dump" },
              thenRefresh(folder));
}

// Work of the game that reads its chosen dump while it runs: its title build,
// its copies, its modules fetch, its shader build and its movie re-encode.
bool dumpInUse(const std::string& folder)
{
    bool on = running("nsp:" + folder) || running("shaders:" + folder) ||
              running("watch:" + folder) || running("movies:" + folder) || running("pull:" + folder + ":modules") ||
              running(dumpBuildKey(folder)) || sendingDump(folder);
    for (const auto& k : copyKeys(folder)) {
        on = on || running(k);
    }
    return on;
}

// The running task of `keys`, else the one that ended last.
std::string latest(const std::vector<std::string>& keys)
{
    std::string best = keys.empty() ? "" : keys[0];
    unsigned long long at = 0;
    for (const auto& k : keys) {
        if (running(k)) {
            return k;
        }
        if (task(k).ran && task(k).finished > at) {
            at   = task(k).finished;
            best = k;
        }
    }
    return best;
}

std::string stepName(const std::string& id, const std::string& fallback)
{
    if (id == "dump") {
        return o2n::ui::tr("gui/release/game_files");
    }
    if (id == "nsp") {
        return o2n::ui::tr("gui/release/title");
    }
    if (id == "modules") {
        return o2n::ui::tr("gui/release/modules");
    }
    if (id == "shaders") {
        return o2n::ui::tr("gui/games/shaders");
    }
    if (id == "copy") {
        return o2n::ui::tr("gui/release/copy");
    }
    if (id == "movies") {
        return o2n::ui::tr("gui/release/movies");
    }
    if (id == "framegen") {
        return o2n::ui::tr("gui/release/frame_generation");
    }
    return fallback;
}

std::string dirName(const std::string& p)
{
    std::string s = p;
    while (s.size() > 1 && (s.back() == '/' || s.back() == '\\')) {
        s.pop_back();
    }
    size_t at = s.find_last_of("/\\");
    return at == std::string::npos ? "" : at == 0 ? s.substr(0, 1) : s.substr(0, at);
}

// A version for people: the base game or the number the console knows the
// update by, after the game's own name of it when the profile has one
// (game_version, protocol 1.13): "Version 1.1.1 (update 327680)".
std::string versionLabel(const json::Value& game, long long v)
{
    std::string name = game["version_names"][std::to_string(v)].str();
    std::string num  = v == 0 ? "base game" : "update " + std::to_string(v);
    if (!name.empty()) {
        return o2n::ui::tr("gui/release/version") + name + " (" + num + ")";
    }
    return v == 0 ? o2n::ui::tr("gui/games/base") : o2n::ui::tr("gui/release/update") + std::to_string(v);
}

// A version in a sentence: "Version 1.1.1", else "Update 327680" or "Base
// game" (versionLabel without the number in brackets).
std::string shortVersionLabel(const json::Value& game, long long v)
{
    std::string name = game["version_names"][std::to_string(v)].str();
    if (!name.empty()) {
        return o2n::ui::tr("gui/release/version") + name;
    }
    return v == 0 ? o2n::ui::tr("gui/games/base") : o2n::ui::tr("gui/release/update") + std::to_string(v);
}

// The console starts another version of a game made for several than the
// one chosen here (switched in its settings app), as the last card read
// found it (state's copy.card_version, protocol 1.14): the copy switches it
// back. "" when it starts the chosen one, or it is not known.
std::string consoleRuns(const json::Value& st)
{
    const json::Value& game = st["game"];
    const json::Value& cv   = st["copy"]["card_version"];
    if (!game["several_versions"].truthy() || cv.type != json::Value::Type::Number ||
        game["version"].type != json::Value::Type::Number || game["local"]["exefs"].str().empty()) {
        return "";
    }
    long long on = (long long)cv.num(), chosen = (long long)game["version"].num();
    if (on == chosen) {
        return "";
    }
    return o2n::ui::tr("gui/release/the_console_has") + shortVersionLabel(game, on) + ", a copy switches it to " +
           shortVersionLabel(game, chosen);
}

std::string version(const json::Value& game)
{
    // Of several versions the chosen dump's is built. Before one is chosen:
    // those the profile has, "Version 2.0.1a or 3.0.0".
    if (game["several_versions"].truthy() && game["local"]["exefs"].str().empty()) {
        const json::Value& all = game["versions"];
        std::string names;
        for (size_t i = 0; i < all.size(); i++) {
            std::string v    = std::to_string((long long)all[i].num());
            std::string name = game["version_names"][v].str("update " + v);
            names += (i == 0 ? "" : i + 1 == all.size() ? " or " : ", ") + name;
        }
        return names.empty() ? "" : o2n::ui::tr("gui/release/version") + names;
    }
    // A profile whose version cannot be read.
    if (game["version"].isNull()) {
        return "";
    }
    return versionLabel(game, (long long)game["version"].num());
}

const json::Value* findStep(const json::Value& st, const std::string& id)
{
    for (size_t i = 0; i < st["steps"].size(); i++) {
        if (st["steps"][i]["id"].str() == id) {
            return &st["steps"][i];
        }
    }
    return nullptr;
}

// The dump: its folder, or an exefs that is in none.
std::string dumpPath(const json::Value& st)
{
    std::string root = dumpFolders() ? st["game"]["dump_root"].str() : "";
    return root.empty() ? st["game"]["local"]["exefs"].str() : root;
}

bool stepDone(const json::Value& st, const std::string& id)
{
    const json::Value* s = findStep(st, id);
    return s && (*s)["status"].str() == "done";
}

// The modules step's module dump NSP while the game has not saved its
// modules (protocol 1.19), else null.
const json::Value* dumpNsp(const json::Value& st)
{
    const json::Value* m = findStep(st, "modules");
    return m && m->has("dump_nsp") ? &(*m)["dump_nsp"] : nullptr;
}

// The movie step counts as done: its pack holds every movie that needs it,
// or none needs one (state's "movies", protocol 1.13).
bool moviesDone(const json::Value& st)
{
    std::string ms = st["movies"]["status"].str();
    return ms == "complete" || ms == "not_needed";
}

// The movie step's name: for a game with smaller menu pictures (its profile
// names them, protocol 1.24) the step makes those too.
bool hasPictures(const json::Value& st)
{
    return st["movies"].has("pictures");
}

std::string moviesName(const json::Value& st)
{
    return hasPictures(st) ? o2n::ui::tr("gui/release/movies_and_pictures") : o2n::ui::tr("gui/release/movies");
}

// The dump and the DLC in use.
std::string filesKey(const json::Value& st)
{
    std::string key = st["game"]["local"]["exefs"].str() + "\n" + st["dlc"]["root"].str();
    const json::Value& items = st["dlc"]["items"];
    for (size_t i = 0; i < items.size(); i++) {
        key += "\n" + items[i]["id"].str() + (items[i]["on"].truthy() ? "+" : "-");
    }
    return key;
}

// By game: the files its last check (dump-check) read.
std::map<std::string, std::string>& checkedFiles()
{
    static std::map<std::string, std::string> m;
    return m;
}

// Whether the game has the Frame generation step: its profile offers it
// (state's "frame_generation", protocol 1.23). Optional: never the step to do
// now, not counted, and nothing waits for it.
bool fgStep(const json::Value& st)
{
    return protocolMinor() >= 23 && st["frame_generation"].has("state");
}

// What the movie step lacks here (both are optional): the way goes on
// without it. "" with everything there.
std::string moviesLack(const json::Value& st)
{
    std::string ffmpeg = doctorCheck("ffmpeg")["status"].str();
    std::string astc   = doctorCheck("astc")["status"].str();
    if (!ffmpeg.empty() && ffmpeg != "ok") {
        return o2n::ui::tr("gui/release/needs_ffmpeg_with_vp9");
    }
    if (hasPictures(st) && st["movies"]["pictures"]["status"].str() != "complete" &&
        !astc.empty() && astc != "ok") {
        return o2n::ui::tr("gui/release/needs_the_picture_converter");
    }
    return "";
}

bool moviesHeld(const json::Value& st)
{
    return !moviesDone(st) && !moviesLack(st).empty();
}

// The movie checks started in this session, by game, dump and pack: each
// once (Refresh forgets them, so a pack replaced in place is checked again).
std::map<std::string, bool>& askedChecks()
{
    static std::map<std::string, bool> m;
    return m;
}

// Starts the engine's movie check (movies-check) for a game whose state does
// not know yet whether its movie pack is complete, once it can run: the
// dump, the modules of a game that loads them, ffprobe.
void checkMoviesFor(const std::string& folder, const json::Value& st)
{
    if (protocolMinor() < 13 || st["movies"]["status"].str() != "unknown" || !stepDone(st, "dump")) {
        return;
    }
    const json::Value* mods = findStep(st, "modules");
    if (mods && (*mods)["status"].str() != "done") {
        return;
    }
    // ffmpeg is known only once the doctor answered: before, a check would
    // fail for want of it and not run again.
    if (!task("doctor").ran) {
        return;
    }
    const json::Value& checks = task("doctor").result["checks"];
    for (size_t i = 0; i < checks.size(); i++) {
        if (checks[i]["id"].str() == "ffmpeg" && checks[i]["status"].str() != "ok") {
            return;
        }
    }
    std::string check = "movies-check:" + folder;
    if (running(check) || running("movies:" + folder)) {
        return;
    }
    // The engine's short id of what a check holds for (the pack file, the
    // dump, its RomFS, the tool): a change checks again without Refresh.
    const json::Value& local = st["game"]["local"];
    std::string key = folder + "\n" + local["exefs"].str() + "\n" + local["movie_pack"].str() +
                      "\n" + st["movies"]["check"].str();
    if (askedChecks()[key]) {
        return;
    }
    askedChecks()[key] = true;
    startTask(check, { "movies-check", folder }, thenRefresh(folder));
}

// "5 min ago", "3 hours ago", "on 2026-11-30".
std::string whenText(double t)
{
    if (t <= 0) {
        return "";
    }
    std::time_t now = std::time(nullptr);
    double d        = std::difftime(now, (std::time_t)t);
    if (d < 90) {
        return "just now";
    }
    if (d < 3600) {
        return std::to_string((int)(d / 60)) + " min ago";
    }
    if (d < 86400) {
        int h = (int)(d / 3600);
        return std::to_string(h) + (h == 1 ? " hour ago" : " hours ago");
    }
    std::time_t tt = (std::time_t)t;
    char b[32];
    std::strftime(b, sizeof(b), "%Y-%m-%d", std::localtime(&tt));
    return std::string("on ") + b;
}

// The engine's copy record for the game: each part copied, changed since,
// never copied, or missing (nothing to copy yet).
struct CopyState
{
    bool known = false; // the engine records copies (protocol 1.2)
    bool any = false;   // something was copied from here
    bool all = false;   // every part is on the card as it is here
    bool game = false;  // what a first start needs: code, title, game.ini, data
    // The title is installed from this computer: 4 GiB or more, which the SD
    // card (FAT32) cannot hold (status "pc", protocol 1.17).
    bool pc = false;
    std::vector<std::string> stale; // titles of the parts to copy again
    int sendable = 0;   // parts other than the title that a copy would send now
};

CopyState copyState(const json::Value& st)
{
    CopyState c;
    c.known = st.has("copy");
    const json::Value& parts = st["copy"]["parts"];
    c.all  = c.known && parts.size() > 0;
    c.game = c.known;
    for (size_t i = 0; i < parts.size(); i++) {
        std::string s  = parts[i]["status"].str();
        std::string id = parts[i]["id"].str();
        if (s == "copied" || s == "changed") {
            c.any = true;
        }
        if (s == "pc") {
            c.pc = true;
            // Before protocol 1.18 nothing could install it from here: it
            // counted as done. Since, it is a title not installed yet.
            if (protocolMinor() < 18) {
                continue;
            }
        }
        if (s != "copied") {
            c.all = false;
            if (id == "code" || id == "title" || id == "ini" || id == "romfs") {
                c.game = false;
            }
        }
        if (s == "changed" || s == "removed") {
            c.stale.push_back(parts[i]["title"].str());
        }
        if ((s == "never" || s == "changed" || s == "removed") && id != "title") {
            c.sendable++;
        }
    }
    return c;
}

// The console connection is not set up (Console page).
bool needsConnection(const json::Value& st)
{
    return st["copy"]["needs"].size() > 0;
}

std::string joined(const std::vector<std::string>& items, const std::string& sep)
{
    std::string out;
    for (const auto& s : items) {
        out += (out.empty() ? "" : sep) + s;
    }
    return out;
}

// Remove… on a game's page: the files the app made for the game on this
// computer (engine protocol 1.12, remove-local). The game's dump and profile
// are never offered. Files on the console are removed in the settings app
// (Remove files), or in System Settings for the title: over the network a
// removal of the game's data takes far too long.
void openRemove(const std::string& folder)
{
    const json::Value& st = task("state:" + folder).result;
    const json::Value& rm = st["remove"];
    std::string name      = st["game"]["name"].str(folder);
    // Not while the game's title or packs are made or copied.
    bool here = !running("assets:" + folder) && !running("nup:" + folder) &&
                !running("nsp:" + folder) && !running(dumpBuildKey(folder)) &&
                !running("movies:" + folder) &&
                !anyRunning("push:" + folder + ":") && !installing(folder) &&
                st["job"]["state"].str() != "running";
    struct Choice
    {
        std::string id, title;
        Check* check;
    };
    auto onPc   = std::make_shared<std::vector<Choice>>();
    auto chosen = std::make_shared<std::vector<Choice>>(); // read on close

    auto content = vbox();
    auto head = text(o2n::ui::tr("gui/remove/computer"), size::body, color::text2(), Face::SemiBold);
    head->setMarginBottom(gap::xs);
    content->addView(head);
    for (size_t i = 0; i < rm["local"].size(); i++) {
        const json::Value& p = rm["local"][i];
        auto c               = new Check(p["title"].str(), false);
        std::vector<std::string> paths;
        for (size_t k = 0; k < p["paths"].size(); k++) {
            paths.push_back(homeShort(p["paths"][k].str()));
        }
        c->tip = joined(paths, "\n");
        c->setEnabled(here);
        content->addView(c);
        onPc->push_back({ p["id"].str(), p["title"].str(), c });
    }
    if (rm["profile"].truthy()) {
        std::string title = tr("gui/remove/profile");
        auto c = new Check(title, false);
        c->setEnabled(here);
        c->setMarginTop(gap::s);
        content->addView(c);
        onPc->push_back({ "profile", title, c });
        content->addView(caption(tr("gui/remove/profile_detail")));
    } else {
        content->addView(caption(tr("gui/remove/keep_profile")));
    }
    if (onPc->empty()) {
        auto n = caption(o2n::ui::tr("gui/release/nothing_to_remove"));
        n->setMarginTop(gap::s);
        content->addView(n);
    } else if (!here) {
        auto n = caption(o2n::ui::tr("gui/release/in_use_by_a_running_job"));
        n->setMarginTop(gap::s);
        content->addView(n);
    }
    auto n = caption(o2n::ui::tr("gui/release/for_the_console_use_the_settings_app"));
    n->setMarginTop(gap::s);
    content->addView(n);

    auto collect = [onPc, chosen] {
        chosen->clear();
        for (auto& c : *onPc) {
            if (c.check->isEnabled() && c.check->isChecked()) {
                chosen->push_back({ c.id, c.title, nullptr });
            }
        }
    };
    auto go = [folder, chosen, name] {
        std::vector<std::string> pc;
        for (const auto& c : *chosen) {
            pc.push_back(c.id);
        }
        if (pc.empty()) {
            return;
        }
        auto remove = [folder, pc] {
            startTask("remove-local:" + folder, { "remove-local", folder, joined(pc, ",") },
                      [folder](const Task& t) {
                          if (t.ok && t.result["profile_removed"].truthy()) {
                              gamesForget();
                              refreshGames();
                              return;
                          }
                          refreshGame(folder);
                          if (!t.ok) {
                              alert(tr("gui/release/some_files_were_not_removed"), errorText(t));
                          }
                      });
        };
        if (std::find(pc.begin(), pc.end(), "profile") != pc.end()) {
            std::vector<std::string> names;
            for (const auto& item : *chosen) {
                names.push_back(item.title);
            }
            confirm(trf("gui/remove/confirm", name), joined(names, "\n") + "\n" +
                    tr("gui/remove/profile_detail"), tr("gui/remove/action"), remove, true);
        } else {
            remove();
        }
    };
    form(o2n::ui::tr("gui/release/remove_from") + name, content, 0, o2n::ui::tr("gui/remove/action"), Kind::Danger, collect, go);
}

// A small round status light.
class Dot : public brls::View
{
  public:
    Dot()
    {
        setWidth(8);
        setHeight(8);
        setShrink(0);
    }
    void setColor(NVGcolor c) { col = c; }
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style,
              brls::FrameContext*) override
    {
        nvgBeginPath(vg);
        nvgCircle(vg, x + width / 2, y + height / 2, width / 2);
        nvgFillColor(vg, a(col));
        nvgFill(vg);
    }

  private:
    NVGcolor col{};
};

enum class Mark
{
    Done,
    Now,
    Later,
    Busy,
    Problem,
};

// The step's circle on the rail: a tick, its number, a spinner, a "!". A
// step without a number (0: a choice, or a step a game may not need) has a
// dot in its place.
class StepMarker : public brls::View
{
  public:
    explicit StepMarker(int n)
        : number(n)
    {
        setWidth(24);
        setHeight(24);
        setShrink(0);
    }
    void set(Mark m) { mark = m; }
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style,
              brls::FrameContext*) override
    {
        float cx = x + width / 2, cy = y + height / 2, r = width / 2;
        auto circle = [&](NVGcolor fill, NVGcolor stroke, float sw) {
            nvgBeginPath(vg);
            nvgCircle(vg, cx, cy, r - sw / 2);
            if (fill.a > 0) {
                nvgFillColor(vg, a(fill));
                nvgFill(vg);
            }
            if (stroke.a > 0) {
                nvgStrokeColor(vg, a(stroke));
                nvgStrokeWidth(vg, sw);
                nvgStroke(vg);
            }
        };
        auto num = [&](NVGcolor c) {
            if (number <= 0) {
                nvgBeginPath(vg);
                nvgCircle(vg, cx, cy, 3);
                nvgFillColor(vg, a(c));
                nvgFill(vg);
                return;
            }
            std::string s = std::to_string(number);
            nvgFontFaceId(vg, fontId(Face::SemiBold));
            nvgFontSize(vg, 12);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, a(c));
            nvgText(vg, cx, cy + 0.5f, s.c_str(), nullptr);
        };
        NVGcolor none = nvgRGBA(0, 0, 0, 0);
        switch (mark) {
        case Mark::Done:
            circle(color::alpha(color::ok(), 0.16f), none, 0);
            drawGlyph(vg, glyph::TICK, cx, cy, 16, a(color::ok()));
            break;
        case Mark::Now:
            circle(color::text(), none, 0);
            num(color::window());
            break;
        case Mark::Later:
            circle(none, nvgRGB(74, 87, 95), 1.5f);
            num(color::text2());
            break;
        case Mark::Problem:
            circle(color::alpha(color::bad(), 0.16f), none, 0);
            drawGlyph(vg, glyph::BANG, cx, cy, 16, a(color::bad()));
            break;
        case Mark::Busy: {
            circle(none, color::line(), 2);
            double t = std::fmod(brls::getCPUTimeUsec() / 1e6, 1.2) / 1.2;
            float a0 = (float)(t * 2 * NVG_PI);
            nvgBeginPath(vg);
            nvgArc(vg, cx, cy, r - 1, a0, a0 + NVG_PI * 0.6f, NVG_CW);
            nvgStrokeColor(vg, a(color::accent()));
            nvgStrokeWidth(vg, 2);
            nvgLineCap(vg, NVG_ROUND);
            nvgStroke(vg);
            num(color::text2());
            brls::Application::setActiveEvent(true);
            break;
        }
        }
    }

  private:
    int number;
    Mark mark = Mark::Later;
};

// A step in the step list: its marker, its name and how it stands.
class StepItem : public Pressable
{
  public:
    static constexpr float HEIGHT = 54;
    StepItem(int n, const std::string& name, std::function<void()> f)
        : Pressable(std::move(f))
    {
        setAxis(brls::Axis::ROW);
        setAlignItems(brls::AlignItems::CENTER);
        setHeight(HEIGHT);
        setPadding(0, gap::m, 0, 0);
        marker = new StepMarker(n);
        addView(marker);
        auto texts = vbox();
        texts->setGrow(1);
        texts->setShrink(1);
        texts->setMinWidth(0);
        texts->setMarginLeft(gap::m);
        title = text(name, size::body, color::text(), Face::SemiBold);
        title->setSingleLine(true);
        texts->addView(title);
        state = text(" ", size::note, color::text3());
        state->setSingleLine(true);
        state->setMarginTop(1);
        texts->addView(state);
        addView(texts);
    }
    void setChosen(bool on) { chosen = on; }
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override
    {
        // The marker stands on the page's edge, the background past it.
        float bx = x - OUTSET, bw = width + OUTSET;
        if (chosen || hovered(this)) {
            nvgBeginPath(vg);
            nvgRoundedRect(vg, bx, y, bw, height, RADIUS);
            nvgFillColor(vg, chosen ? color::field() : color::hover());
            nvgFill(vg);
        }
        Box::draw(vg, x, y, width, height, style, ctx);
        if (isFocused() && focusVisible()) {
            drawRowRing(vg, bx, y, bw, height, RADIUS);
        }
    }
    StepMarker* marker;
    Text* title;
    Text* state;

  private:
    bool chosen = false;
};

// The step list's width; beside it, the labels of a step's rows and three
// columns of the page's grid.
constexpr float STEPS_WIDTH = 232;
constexpr float STEP_LABEL  = PAGE_WIDTH - STEPS_WIDTH - gap::xxl - columns(3);

ListRow* stepRow(const std::string& title) { return new ListRow(title, STEP_LABEL); }

// A row that says how one thing stands: a mark, what it is and its state at
// the right (the modules step's first start, the copy step's parts).
struct ListLine
{
    ListRow* row   = nullptr;
    Text* state    = nullptr;
    Button* button = nullptr;
    Button* stop   = nullptr; // in the button's place while its task runs
    bool beside    = false;   // the state stands beside a button
};

ListLine listLine(const std::string& label)
{
    ListLine l;
    l.row = new ListRow(label, 0);
    l.row->setMark(glyph::TODO, color::text3());
    l.state = text(" ", size::body, color::text2());
    l.state->setSingleLine(true);
    l.state->setHorizontalAlign(brls::HorizontalAlign::RIGHT);
    l.row->add(l.state);
    showIf(l.state, false);
    return l;
}

// The state at the right of a line; an empty label is hidden (borealis
// lays out an empty label badly).
void lineState(ListLine& l, const std::string& s, NVGcolor c)
{
    if (s != l.state->getFullText()) {
        l.state->setText(s);
        l.state->setWidth(textWidth(s));
    }
    l.state->setTextColor(c);
    showIf(l.state, !s.empty());
}

// A line's mark: done, the one to do now, or later.
void markLine(ListLine& l, bool done, bool now)
{
    l.row->setMark(done ? glyph::CHECK : now ? glyph::NEXT : glyph::TODO,
                   done ? color::ok() : now ? color::accent() : color::text3());
    l.row->title->setTextColor(done || now ? color::text() : color::text2());
}

struct StepView
{
    std::string id;
    StepItem* item  = nullptr; // in the step list
    brls::Box* page = nullptr; // the right side while the step is chosen
    Text* title     = nullptr;
    // Beside the title, the main one last. Stop takes the last place while a
    // job runs, Open Setup (or Open Console) while something is missing, Next
    // once the step is done.
    brls::Box* actions = nullptr;
    std::vector<Button*> buttons;
    Button* main     = nullptr;
    Button* stop     = nullptr;
    Button* setup    = nullptr;
    Button* next     = nullptr;
    brls::View* last = nullptr; // the button in the last place
    // Under the title, one of them: how a job goes; how it ended, or what the
    // step waits for; what went wrong.
    StatusLine* status = nullptr;
    Text* said         = nullptr;
    Problem* error     = nullptr;
    // The rows; their first line is the job's progress.
    List* list    = nullptr;
    ListRow* warn = nullptr; // the first row: what the pack or the console lacks
    ByHand* byHand = nullptr; // USB access for a terminal, when the app could not do it
    // Game files
    PathField field{};
    ListRow* nupRow   = nullptr;
    Button* nup       = nullptr;
    Button* nupTo     = nullptr; // another folder, or going on after a stop
    ListRow* checkRow = nullptr;
    Button* check     = nullptr;
    // Modules: the first start, then the folder of what it saved
    std::vector<ListLine> lines;
    Segmented* dumpHolds  = nullptr; // what the module dump NSP holds
    ListRow* dumpHoldsRow = nullptr;
    ListRow* folderRow    = nullptr;
    // Shader pack, movies
    ListRow* packRow = nullptr;
    Segmented* movieSize = nullptr;
    Segmented* movieFps = nullptr;
    Segmented* textureSize = nullptr;
    Button* audit = nullptr;
    ListRow* picsRow = nullptr; // the menu pictures' pack
    Button* forget   = nullptr; // frame generation: stop using the file
    ListRow* workRow = nullptr;
    Button* choose   = nullptr; // a pack, or the title's icon
    Button* work     = nullptr;
    // Title
    Button* full      = nullptr; // the full title, while an update is enough
    Segmented* holds  = nullptr; // the runtime only, or the game's files too
    brls::Image* icon = nullptr;
    std::string iconFor;
    ListRow* iconRow   = nullptr;
    brls::Box* picture = nullptr; // the icon and what takes it off
    Pressable* remove  = nullptr;
    ListRow* outputRow = nullptr;
    Button* output     = nullptr;
    // Copy or install
    List* parts = nullptr;
    std::vector<ListLine> partLines;
    std::string partsFor;
    Button* all = nullptr; // Copy everything
    Button* usb = nullptr;
    Button* mtp = nullptr; // also on the modules step's second line
    Button* lan = nullptr; // also on the modules step's second line
    ListRow* sendsRow = nullptr; // the install: the update alone, or the full title too
    Segmented* sends  = nullptr;
    std::shared_ptr<std::string> stopKey = std::make_shared<std::string>();
    std::string task;     // the task the step's buttons start, for progress
    std::string busyText; // progress text while the engine sends none
};

// The DLC: a row of the game files, with a tick box under it for each DLC
// found that can be copied (made again when they change).
struct DlcView
{
    struct Line
    {
        std::string id;
        Check* check = nullptr;
    };
    ListRow* row = nullptr;
    PathField field{};
    brls::Box* list = nullptr;
    std::vector<Line> lines;
    std::string linesFor;
};

// The game shown, kept while another tab is open (a tab's page is made
// again each time it is shown).
std::string g_shown;

// A home-screen icon into `img`, read again when the file changes (`stamp`
// remembers which); without one the image is hidden but keeps its place.
void loadIcon(brls::Image* img, const std::string& path, std::string& stamp)
{
    std::string now;
    std::error_code ec;
    if (!path.empty()) {
        auto sz = std::filesystem::file_size(path, ec);
        auto mt = std::filesystem::last_write_time(path, ec);
        if (!ec) {
            now = path + ":" + std::to_string(sz) + ":" +
                  std::to_string((long long)mt.time_since_epoch().count());
        }
    }
    if (now != stamp) {
        stamp = now;
        if (!now.empty()) {
            std::ifstream f(path, std::ios::binary);
            std::vector<unsigned char> data((std::istreambuf_iterator<char>(f)),
                                            std::istreambuf_iterator<char>());
            img->setImageFromMem(data.data(), (int)data.size());
        } else {
            img->clear();
        }
    }
    img->setVisibility(now.empty() ? brls::Visibility::INVISIBLE : brls::Visibility::VISIBLE);
}

// A game's steps in the list, as small bars: done, the one to do now,
// later (the copy last).
class StepTrack : public brls::View
{
  public:
    static constexpr float BAR = 18, GAP = 4;
    std::vector<NVGcolor> marks;
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style,
              brls::FrameContext*) override
    {
        float h  = 6;
        float by = y + std::floor((height - h) / 2);
        for (size_t i = 0; i < marks.size(); i++) {
            nvgBeginPath(vg);
            nvgRoundedRect(vg, x + i * (BAR + GAP), by, BAR, h, h / 2);
            nvgFillColor(vg, a(marks[i]));
            nvgFill(vg);
        }
    }
};

struct GameRow
{
    std::string folder;
    brls::View* row = nullptr;
    brls::Image* icon = nullptr;
    std::string iconFor;
    Text* sub = nullptr;
    StepTrack* track = nullptr;
    Dot* dot = nullptr;
    Text* status = nullptr;
};

bool canAddGames()
{
    return hello().has("new_game") ? hello()["new_game"].truthy() : protocolMinor() >= 10;
}

std::string baseName(const std::string& path)
{
    size_t end = path.find_last_not_of("/\\");
    if (end == std::string::npos) {
        return "";
    }
    size_t start = path.find_last_of("/\\", end) + 1;
    return path.substr(start, end - start + 1);
}

std::string nameFor(const std::string& path)
{
    std::string p = path;
    for (int i = 0; i < 3; i++) {
        std::string n = baseName(p), up = baseName(dirName(p));
        bool digits   = !n.empty() && n.find_first_not_of("0123456789") == std::string::npos;
        if (n == "exefs" || n == "base" || n == "updates" || (digits && up == "updates")) {
            p = dirName(p);
        }
    }
    std::string n = baseName(p);
    if (!n.empty() && n[0] >= 'a' && n[0] <= 'z') {
        n[0] = (char)(n[0] - 'a' + 'A');
    }
    return n;
}

std::string nameForNup(const std::string& path)
{
    std::string n = baseName(path), out;
    if (n.size() > 4 && (n.compare(n.size() - 4, 4, ".nup") == 0 || n.compare(n.size() - 4, 4, ".NUP") == 0)) {
        n.resize(n.size() - 4);
    }
    int depth = 0;
    for (char c : n) {
        depth += c == '[' ? 1 : 0;
        if (!depth) {
            out += c;
        }
        depth -= c == ']' && depth ? 1 : 0;
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out.empty() ? n : out;
}

class GamesTab;
GamesTab* g_live = nullptr; // the Games page while it is shown

class GamesTab : public brls::Box
{
  public:
    GamesTab()
        : Box(brls::Axis::COLUMN)
        , listener([this](const std::string& key) { changed(key); })
    {
        Page p = page();
        p.root->setGrow(1);
        addView(p.root);
        header   = p.header;
        col      = p.column;
        scroller = p.scroller;
        showGame(g_shown);
        g_live = this;
    }
    ~GamesTab() override
    {
        if (g_live == this) {
            g_live = nullptr;
        }
    }

    void showList()
    {
        if (!open.empty()) {
            showGame("");
        }
    }

    // The Settings page changed which games are listed.
    void listChanged()
    {
        rowsFor.clear();
        if (open.empty()) {
            fillList();
        }
    }

  private:
    TaskListener listener;
    brls::Box* header;
    brls::Box* col;
    brls::ScrollingFrame* scroller = nullptr;
    std::string open; // the game shown; empty: the list
    IconButton* refresh = nullptr;
    Button* addGameButton = nullptr;
    brls::Image* headIcon = nullptr; // the game's icon in the header
    std::string headIconFor;
    List* dumpList      = nullptr; // the game files' rows, the DLC's too
    brls::Box* stepList = nullptr; // a game: its steps at the left,
    brls::Box* pane     = nullptr; // the chosen one's page at the right
    std::string chosen;            // that step
    // Kept while another tab is open; a game opened from the list starts
    // on the step to do now.
    static std::string& chosenBefore()
    {
        static std::string id;
        return id;
    }
    brls::Box* body = nullptr;
    std::vector<GameRow> rows;
    std::string rowsFor;
    std::vector<StepView> steps;
    std::string stepsFor;
    // The step whose button started each game's last copy: its progress
    // shows there (the modules step copies for the first start, the last
    // step after). Kept when the page is left and opened again.
    static std::map<std::string, std::string>& copyFroms()
    {
        static std::map<std::string, std::string> m;
        return m;
    }
    // The NUP file and the folder it went into, last chosen per game: for
    // another folder after a failure, or going on after a stop.
    struct NupRun {
        std::string nup, parent;
    };
    static std::map<std::string, NupRun>& lastNups()
    {
        static std::map<std::string, NupRun> m;
        return m;
    }
    // Writes the profile's update out of a NUP as a dump folder named like
    // the file (beside it, or in `parent`), which becomes the game's dump.
    static void extractNup(const std::string& folder, const std::string& nup,
                           const std::string& parent)
    {
        lastNups()[folder] = { nup, parent };
        std::vector<std::string> args = { "nup", folder, nup };
        if (!parent.empty()) {
            args.push_back(parent);
        }
        startTask("nup:" + folder, args, thenRefresh(folder));
    }
    static bool nupStopped(const std::string& folder)
    {
        const Task& t = task("nup:" + folder);
        return t.ran && !t.ok && !t.running && t.code == "stopped";
    }
    Text* title = nullptr;
    Text* meta  = nullptr;
    // The versions of a profile of several that the dump folder holds, one
    // choice each (rebuilt when they change).
    brls::Box* versionBox  = nullptr; // its row in the list
    brls::Box* versionHold = nullptr;
    Select* versionRow     = nullptr;
    std::string versionKey;
    DlcView dlc;

    static void addGame(const std::string& path, const std::string& guess, bool nup)
    {
        ask(tr("gui/games/new_game"), tr("gui/games/game_name_prompt"), guess, tr("gui/games/add"), [path, nup](const std::string& name) {
            startTask("new-game", { "new-game", path, name }, [path, nup](const Task& t) {
                if (!t.ok) {
                    std::string message = errorText(t);
                    if (t.code == "exists") {
                        message = tr("gui/games/add_exists") + "\n" + message;
                    } else if (t.code == "gone") {
                        message = tr("gui/games/add_gone");
                    }
                    alert(tr("gui/games/add_failed"), message);
                    return;
                }
                std::string folder = t.result["folder"].str();
                if (folder.empty()) {
                    alert(tr("gui/games/add_failed"), tr("gui/games/missing_folder"));
                    return;
                }
                g_shown = folder;
                chosenBefore().clear();
                refreshGames();
                if (g_live) {
                    g_live->showGame(folder);
                }
                if (nup) {
                    extractNup(folder, path, "");
                }
            });
        });
    }

    // A game without a profile: from its dump folder or a NUP file.
    static void startNewGame()
    {
        // Opens beside the dump folders chosen so far.
        std::string at;
        const json::Value& games = task("games").result["games"];
        for (size_t i = 0; i < games.size() && at.empty(); i++) {
            std::string root = task("state:" + games[i]["folder"].str()).result["game"]["dump_root"].str();
            at               = root.empty() ? "" : dirName(root);
        }
        auto folder = [at] {
            pickFolder(tr("gui/games/new_dump_picker"), at, [](const std::string& path) {
                if (!path.empty()) {
                    addGame(path, nameFor(path), false);
                }
            });
        };
        if (protocolMinor() < 11) { // an engine without NUPs in new-game
            folder();
            return;
        }
        choose(
            tr("gui/games/new_game"), tr("gui/games/dump_location_prompt"), tr("gui/games/nup_choice"),
            [at] {
                pickFile(tr("gui/games/new_nup_picker"), at, { tr("gui/games/nup_file"), "*.nup" }, [](const std::string& path) {
                    if (path.empty()) {
                        return;
                    }
                    // The name the NUP gives, else the file's.
                    startTask("nup-info:new", { "nup-info", path }, [path](const Task& t) {
                        if (!t.ok) {
                            alert(tr("gui/games/add_failed"), errorText(t));
                            return;
                        }
                        std::string name = t.result["name"].str();
                        addGame(path, name.empty() ? nameForNup(path) : name, true);
                    });
                });
            },
            tr("gui/games/folder_choice"), folder);
    }

    void showGame(const std::string& folder)
    {
        std::string from = open;
        open    = folder;
        g_shown = folder;
        holdClicks();
        rows.clear();
        rowsFor.clear();
        steps.clear();
        stepsFor.clear();
        forgetSections();
        clear(col);
        clear(header);
        // A new page starts at its top (the list was blank below a long
        // game page's offset).
        if (scroller) {
            scroller->setContentOffsetY(0, false);
        }
        // The name from the list until the game's state is read.
        std::string name = folder.empty() ? o2n::ui::tr("gui/app/games") : folder;
        const json::Value& games = task("games").result["games"];
        for (size_t i = 0; i < games.size(); i++) {
            if (games[i]["folder"].str() == folder) {
                name = games[i]["name"].str(folder);
            }
        }
        std::function<void()> goBack;
        if (!folder.empty()) {
            goBack = [this] { showGame(""); };
        }
        PageHead h = pageHead(header, name, !folder.empty(), goBack, o2n::ui::tr("gui/app/games"));
        title      = h.title;
        meta       = h.meta;
        brls::View* back = h.back;
        headIcon   = h.icon;
        headIconFor.clear();
        auto again = [this] {
            // The tools too: a page waits on Setup's checks (ffmpeg for
            // the movies, the keyset for the title).
            refreshDoctor();
            askedChecks().clear();
            if (open.empty()) {
                refreshGames();
            } else {
                refreshGame(open);
            }
        };
        refresh = new IconButton(glyph::REFRESH, o2n::ui::tr("gui/setup/refresh"), again);
        addGameButton = nullptr;
        if (folder.empty()) {
            addGameButton = button(tr("gui/games/new_game_button"), Kind::Secondary, startNewGame);
            addGameButton->setMarginRight(gap::s);
            h.actions->addView(addGameButton);
        }
        h.actions->addView(refresh);
        h.actions->setMarginRight(-ICON_INSET);
        if (!folder.empty() && protocolMinor() >= 12) {
            IconButton* more = new IconButton(glyph::MORE, o2n::ui::tr("gui/release/more"), {});
            more->setOnClick([this, more] {
                const json::Value& st = task("state:" + open).result;
                std::string dump      = dumpPath(st);
                std::string titles    = stepDone(st, "nsp") ? dirName(st["nsp"].str()) : "";
                bool can = st.has("remove") && !running("remove-local:" + open);
                openMenu(more,
                         { { o2n::ui::tr("gui/release/open_game_files"), [dump] { openFolder(dump); }, !dump.empty() },
                           { o2n::ui::tr("gui/release/open_title_folder"), [titles] { openFolder(titles); },
                             !titles.empty() },
                           { o2n::ui::tr("gui/release/remove_files"), [folder = open] { openRemove(folder); }, can,
                             true } },
                         0, ICON_INSET + gap::s);
            });
            more->setMarginLeft(gap::xs);
            more->setMarginRight(-gap::s); // its dots are narrow: on the edge
            h.actions->addView(more);
        }
        body = vbox();
        col->addView(body);
        if (folder.empty()) {
            fillList();
        } else {
            fillGame();
            // Read again: a drive may have been connected since.
            if (!running("state:" + folder)) {
                refreshGame(folder);
            }
        }
        // The keyboard goes on in the page: at the back button after opening
        // a game, at the game's row after coming back.
        brls::View* to = back;
        for (const auto& r : rows) {
            if (!to && r.folder == from) {
                to = r.row;
            }
        }
        if (to) {
            brls::Application::giveFocus(to);
        }
    }

    void changed(const std::string& key)
    {
        if (key.empty()) {
            // Another checkout: its games.
            showGame("");
            return;
        }
        if (open.empty()) {
            if (key == "new-game" || key == "nup-info:new" || key == "games" || key == "doctor" || key.rfind("state:", 0) == 0 ||
                key.rfind("watch:", 0) == 0 ||
                key.rfind("push:", 0) == 0 || key.rfind("pull:", 0) == 0 ||
                key.rfind("install:", 0) == 0) {
                fillList();
            }
        } else if (folderOf(key) == open || key == "doctor" || key == "build-app" ||
                   key == "fg-pack" || key == "fg-forget" || isCardTask(key)) {
            // Another game's copy, or a card task of the Console page:
            // the card is busy, so this game's card buttons wait. The frame
            // generation file is one for all games: its task names none.
            fillGame();
        }
    }

    // --- the list -----------------------------------------------------

    void notice(const std::string& head, const std::string& text_, NVGcolor c,
                Button* action = nullptr)
    {
        auto p = vbox();
        p->addView(text(head, size::lead, c, Face::SemiBold));
        if (!text_.empty()) {
            auto b = o2n::desk::body(text_);
            b->setMarginTop(gap::xs);
            p->addView(b);
        }
        if (action) {
            action->setAlignSelf(brls::AlignSelf::FLEX_START);
            action->setMarginTop(gap::l);
            p->addView(action);
        }
        body->addView(p);
    }

    void fillList()
    {
        const Task& t = task("games");
        showIf(addGameButton, canAddGames());
        enable(addGameButton, t.ran && t.ok && !t.running && !running("new-game") && !running("nup-info:new"));
        refresh->setEnabled(!t.running);
        const json::Value& games = t.result["games"];
        // "ok:" first: an empty list must differ from the reset value
        // (showGame clears rowsFor), or the page would stay blank.
        std::string ids = showExperimental() ? "ok:+," : "ok:";
        for (size_t i = 0; i < games.size(); i++) {
            if (listed(games[i])) {
                ids += games[i]["folder"].str() + (games[i]["experimental"].truthy() ? "~" : "") +
                       (games[i]["overclocking"].truthy() ? "!," : ",");
            }
        }
        ids += protocolMinor() >= 13 ? "13" : "";
        if (t.ran && !t.ok) {
            ids = "!" + t.error;
        } else if (!t.ran) {
            ids = "?";
        }
        if (ids != rowsFor) {
            buildList(t, games);
            rowsFor = ids;
        }
        for (auto& r : rows) {
            const Task& s       = task("state:" + r.folder);
            const json::Value& st = s.result;
            if (s.ok) {
                checkMoviesFor(r.folder, st);
            }
            // The engine's steps, and the movie pack after the shader pack
            // (protocol 1.13), as the game's page numbers them.
            struct Bar
            {
                std::string name;
                bool done, held; // held: not counted
            };
            std::vector<Bar> seq;
            for (size_t i = 0; i < st["steps"].size(); i++) {
                const json::Value& step = st["steps"][i];
                seq.push_back({ stepName(step["id"].str(), step["title"].str()),
                                step["status"].str() == "done", false });
                if (step["id"].str() == "shaders" && st.has("movies")) {
                    seq.push_back({ moviesName(st), moviesDone(st), moviesHeld(st) });
                }
            }
            int done = 0, total = 0;
            std::string next;
            for (const auto& q : seq) {
                total += q.held ? 0 : 1;
                if (q.done) {
                    done++;
                } else if (next.empty() && !q.held) {
                    // Short enough for its column: "Movies and pictures" is not.
                    next = q.name == "Copy" && canInstall(st) ? o2n::ui::tr("gui/release/install")
                           : q.name == moviesName(st)         ? stepName("movies", "")
                                                              : q.name;
                }
            }
            CopyState copy = copyState(st);
            const Task& watch = task("watch:" + r.folder);
            bool copying = running("pull:" + r.folder + ":modules") ||
                           running(dumpSendKeys(r.folder)[0]);
            for (const auto& k : copyKeys(r.folder)) {
                copying = copying || running(k);
            }
            std::string line  = st.has("game") ? version(st["game"]) : "";
            // The steps' bars: done (a quiet green), the one to do now (the
            // bright accent), later; the copy last, amber when something
            // changed since it.
            NVGcolor doneBar = color::alpha(color::ok(), 0.55f);
            r.track->marks.clear();
            if (s.ok) {
                bool nowSeen = false;
                for (const auto& q : seq) {
                    bool isNow = !q.done && !q.held && !nowSeen;
                    r.track->marks.push_back(q.done  ? doneBar
                                             : isNow ? color::accent()
                                                     : color::line());
                    nowSeen = nowSeen || isNow;
                }
                if (total) {
                    r.track->marks.push_back(copy.all    ? doneBar
                                             : copy.any  ? color::warn()
                                             : !nowSeen  ? color::accent()
                                                         : color::line());
                }
            }
            loadIcon(r.icon, st["game"]["local"]["icon"].str(), r.iconFor);
            auto status = [&](bool dot, NVGcolor c, const std::string& s, NVGcolor tc) {
                r.dot->setVisibility(dot ? brls::Visibility::VISIBLE : brls::Visibility::INVISIBLE);
                r.dot->setColor(c);
                r.status->setText(s);
                r.status->setTextColor(tc);
            };
            // A title with the game's files is installed, not copied.
            bool inst = canInstall(st);
            if (s.running && !s.ran) {
                status(false, color::text3(), o2n::ui::tr("gui/setup/checking"), color::text3());
            } else if (installing(r.folder)) {
                status(true, color::accent(), o2n::ui::tr("gui/release/installing"), color::text());
            } else if (copying) {
                status(true, color::accent(), o2n::ui::tr("gui/games/copying"), color::text());
            } else if (watch.running) {
                status(true, color::accent(), o2n::ui::tr("gui/games/building_shaders"), color::text());
                // The row is narrow: with the time left, only that (the
                // game's page has the count).
                std::string p =
                    watch.left.empty() ? progressText(watch)
                    : (watch.text.find("translating") != std::string::npos ? o2n::ui::tr("gui/release/translating")
                                                                           : o2n::ui::tr("gui/release/compiling")) +
                          watch.left;
                line += (line.empty() || p.empty() ? "" : ". ") + p;
            } else if (s.ran && !s.ok) {
                status(true, color::bad(), o2n::ui::tr("gui/games/problem"), color::text());
                line = tidy(sentence(s.error));
            } else if (total && done == total && copy.all && copy.pc) {
                status(true, color::ok(), o2n::ui::tr("gui/release/install_from_pc"), color::text());
            } else if (total && done == total && copy.all) {
                status(true, color::ok(), inst ? o2n::ui::tr("gui/release/installed") : o2n::ui::tr("gui/games/copied"), color::text());
            } else if (total && done == total && copy.any) {
                status(true, color::warn(), inst ? o2n::ui::tr("gui/release/install_again") : o2n::ui::tr("gui/games/copy_again"), color::text());
                std::string what;
                for (const auto& p : copy.stale) {
                    what += (what.empty() ? "" : ", ") + p;
                }
                line += what.empty() ? ""
                                     : std::string(line.empty() ? "" : ". ") + o2n::ui::tr("gui/release/changed") + what;
            } else if (total && done == total) {
                status(true, color::accent(), inst ? o2n::ui::tr("gui/release/ready_to_install") : o2n::ui::tr("gui/games/ready_to_copy"),
                       color::text());
            } else if (total) {
                // The copy is the last step of each game.
                status(false, color::text3(), o2n::ui::tr("gui/release/next") + next, color::text2());
            }
            if (s.ran || watch.running) {
                // A space keeps the line's height (and the row's).
                r.sub->setText(line.empty() ? " " : line);
            }
        }
    }

    // Experimental games (profiles still being made) are listed unless
    // Settings hides them (shown by default).
    static bool showExperimental()
    {
        return settings().experimental != "off";
    }
    static bool listed(const json::Value& g)
    {
        return showExperimental() || !g["experimental"].truthy();
    }

    void buildList(const Task& t, const json::Value& games)
    {
        rows.clear();
        clear(body);
        if (t.ran && !t.ok && t.code == "no_repo") {
            // The first start: not an error.
            notice(o2n::ui::tr("gui/release/setup_needed"), o2n::ui::tr("gui/release/choose_the_ounce2nx_folder_first"),
                   color::text(), button(o2n::ui::tr("gui/console/open_setup"), Kind::Primary, [] { goTo(Screen::Setup); }));
            return;
        }
        if (t.ran && !t.ok) {
            notice(o2n::ui::tr("gui/games/list_failed"), errorText(t), color::bad(),
                   button(o2n::ui::tr("gui/console/open_setup"), Kind::Secondary, [] { goTo(Screen::Setup); }));
            return;
        }
        size_t shown = 0;
        for (size_t i = 0; i < games.size(); i++) {
            shown += listed(games[i]) ? 1 : 0;
        }
        if (games.size() > 0 && shown == 0) {
            notice(o2n::ui::tr("gui/games/no_games"), o2n::ui::tr("gui/release/settings_hides_the_experimental_ones"),
                   color::text(), button(o2n::ui::tr("gui/games/open_settings"), Kind::Secondary, [] { goTo(Screen::Settings); }));
            return;
        }
        if (games.size() == 0) {
            if (t.running || !t.ran) {
                notice(o2n::ui::tr("gui/games/reading_games"), "", color::text2());
            } else {
                notice(o2n::ui::tr("gui/games/no_games"), o2n::ui::tr("gui/release/the_source_folder_has_no_game_profiles"),
                       color::text());
            }
            return;
        }
        // By name (the engine sorts by folder), the experimental ones below
        // the others under a heading.
        std::vector<const json::Value*> order;
        for (size_t i = 0; i < games.size(); i++) {
            if (listed(games[i])) {
                order.push_back(&games[i]);
            }
        }
        auto name = [](const json::Value* g) {
            std::string n = (*g)["name"].str((*g)["folder"].str());
            for (char& c : n) {
                c = (char)std::tolower((unsigned char)c);
            }
            return n;
        };
        std::stable_sort(order.begin(), order.end(),
                         [&](const json::Value* a, const json::Value* b) {
                             bool ea = (*a)["experimental"].truthy();
                             bool eb = (*b)["experimental"].truthy();
                             return ea != eb ? eb : name(a) < name(b);
                         });
        List* list = nullptr;
        bool below = false; // among the experimental ones
        for (const json::Value* game : order) {
            const json::Value& g = *game;
            if (!list || g["experimental"].truthy() != below) {
                below = g["experimental"].truthy();
                if (below) {
                    body->addView(groupTitle(o2n::ui::tr("gui/games/experimental"), rows.empty()));
                }
                list = new List();
                body->addView(list);
            }
            std::string folder   = g["folder"].str();
            auto r = new Row([this, folder] {
                chosenBefore().clear();
                showGame(folder);
            }, OUTSET);
            r->setPadding(gap::m, 0, gap::m, 0);
            GameRow gr;
            gr.folder = folder;
            gr.row    = r;
            // The home-screen icon chosen for the title.
            GameIcon icon = gameIcon();
            gr.icon       = icon.picture;
            r->addView(icon.tile);
            auto texts = vbox();
            texts->setGrow(1);
            texts->setShrink(1);
            texts->setMinWidth(0);
            texts->setMarginLeft(gap::l);
            auto nameRow = hbox();
            nameRow->setAlignItems(brls::AlignItems::CENTER);
            auto called = text(g["name"].str(folder), size::lead, color::text(), Face::SemiBold);
            called->setSingleLine(true);
            called->setShrink(1);
            nameRow->addView(called);
            // The profile's overclocking = required (protocol 1.13).
            if (g["overclocking"].truthy()) {
                auto tag = text(o2n::ui::tr("gui/games/needs_overclock"), size::note, color::warn());
                tag->setSingleLine(true);
                tag->setShrink(0);
                tag->setMarginLeft(gap::s);
                nameRow->addView(tag);
            }
            texts->addView(nameRow);
            // The second line has its height before the game's state is
            // read, so the rows never grow.
            std::string err = tidy(g["error"].str());
            gr.sub          = caption(err.empty() ? " " : err);
            gr.sub->setTextColor(color::text3());
            gr.sub->setSingleLine(true);
            gr.sub->setMarginTop(2);
            texts->addView(gr.sub);
            r->addView(texts);
            // The steps, then the state, each in a column of the grid:
            // nothing in the row moves when they fill.
            gr.track = new StepTrack();
            gr.track->setWidth(BUTTON_WIDTH);
            gr.track->setHeight(LINE_HEIGHT);
            gr.track->setShrink(0);
            gr.track->setMarginLeft(gap::s);
            r->addView(gr.track);
            auto state = hbox();
            state->setWidth(BUTTON_WIDTH);
            state->setShrink(0);
            state->setMarginLeft(gap::s);
            gr.dot = new Dot();
            gr.dot->setVisibility(brls::Visibility::INVISIBLE);
            state->addView(gr.dot);
            gr.status = text(" ", size::body, color::text2());
            gr.status->setMarginLeft(gap::s);
            gr.status->setSingleLine(true);
            gr.status->setShrink(1);
            state->addView(gr.status);
            r->addView(state);
            list->addView(r);
            rows.push_back(gr);
        }
    }

    // --- one game -----------------------------------------------------

    std::string currentStep(const json::Value& st)
    {
        std::string n = st["next"].str();
        // The movie pack (after the shader pack, protocol 1.13) is not one
        // of the engine's steps: it is next when the engine's next step
        // comes after it, as the list counts it.
        if (protocolMinor() >= 13 && st.has("movies") && !moviesDone(st) && !moviesHeld(st)) {
            if (n.empty()) {
                return st["steps"].size() ? "movies" : n;
            }
            bool afterShaders = false;
            for (size_t i = 0; i < st["steps"].size(); i++) {
                std::string id = st["steps"][i]["id"].str();
                if (id == n) {
                    return afterShaders ? "movies" : n;
                }
                afterShaders = afterShaders || id == "shaders";
            }
        }
        return n.empty() && st["steps"].size() ? "copy" : n;
    }

    // The modules step shows the copy while the game has never run.
    bool copyInModules(const json::Value& st)
    {
        if (dumpNsp(st)) {
            return false; // the module dump NSP's own copy and installs
        }
        const std::string& from = copyFroms()[open];
        if (!from.empty()) {
            return from == "modules";
        }
        return findStep(st, "modules") && !stepDone(st, "modules");
    }

    void fillGame()
    {
        const Task& t = task("state:" + open);
        refresh->setEnabled(!t.running);
        const json::Value& st = t.result;
        std::string ids;
        for (size_t i = 0; i < st["steps"].size(); i++) {
            ids += st["steps"][i]["id"].str() + ",";
        }
        if (st["steps"].size()) {
            ids += std::string(protocolMinor() >= 5 ? moviesName(st) + "," : "") + (fgStep(st) ? "fg," : "") +
                   (dlcStep(st) ? "dlc," : "");
        }
        if (t.ran && !t.ok) {
            ids = "!" + errorText(t);
        }
        if (ids != stepsFor) {
            buildGame(t, st);
            stepsFor = ids;
        }
        if (st.has("game")) {
            title->setText(st["game"]["name"].str(open));
            std::string ver = version(st["game"]);
            meta->setText(ver.empty() ? " " : ver);
            loadIcon(headIcon, st["game"]["local"]["icon"].str(), headIconFor);
        }
        std::string now = currentStep(st);
        for (auto& s : steps) {
            fillStep(s, st, s.id == now);
        }
        fillDlc(st);
        if (chosen.empty() && !steps.empty()) {
            bool kept = false;
            for (auto& s : steps) {
                kept = kept || s.id == chosenBefore();
            }
            showStep(kept ? chosenBefore() : now.empty() ? steps[0].id : now);
        }
    }

    // Shows a step's page at the right.
    void showStep(const std::string& id)
    {
        chosen         = id;
        chosenBefore() = id;
        for (auto& s : steps) {
            s.item->setChosen(s.id == id);
            showIf(s.page, s.id == id);
        }
        scroller->setContentOffsetY(0, false);
    }

    // The DLC step: after the dump, for every game (state "dlc", protocol
    // 1.14).
    static bool dlcStep(const json::Value& st)
    {
        return protocolMinor() >= 14 && st.has("dlc");
    }

    // The DLC's row: the folder of the DLC dumps, and a line for each DLC
    // found in it: a tick box with its size for one that can be copied
    // (ticked unless local.ini's dlc_off names it), why not for the others.
    // The choices wait while the game's work reads the dump, as the dump's
    // version does.
    void fillDlc(const json::Value& st)
    {
        if (!dlc.row) {
            return;
        }
        const json::Value& d     = st["dlc"];
        const json::Value& items = d["items"];
        std::string status       = d["status"].str();
        std::string root         = d["root"].str();
        bool held                = dumpInUse(open);
        std::string folderChosen = shownChoice(open, "dlc", d["chosen"].str());
        dlc.field.field->setText(folderChosen.empty() ? root : folderChosen);
        dlc.field.field->setEnabled(!held);
        enable(dlc.field.browse, !held);
        std::string key;
        for (size_t i = 0; i < items.size(); i++) {
            key += items[i]["id"].str() + " " + items[i]["kind"].str() + " " +
                   items[i]["why"].str() + " " + std::to_string(items[i]["bytes"].num()) + "\n";
        }
        if (key != dlc.linesFor) {
            dlc.linesFor = key;
            clear(dlc.list);
            dlc.lines.clear();
            for (size_t i = 0; i < items.size(); i++) {
                addDlcLine(items[i]);
            }
        }
        std::vector<std::string> off = dlcOff(open);
        // A connection test can take over a DLC turned on or off on the
        // console (local.ini's dlc_off): the boxes wait for it.
        bool ticksHeld = held || running("card");
        for (auto& l : dlc.lines) {
            if (l.check) {
                l.check->setChecked(std::find(off.begin(), off.end(), l.id) == off.end());
                l.check->setEnabled(!ticksHeld);
            }
        }
        showIf(dlc.list, items.size() > 0);
        // A folder or a tick that was refused, else what the folder lacks.
        const Task& t = task(latest({ "set:" + open + ":dlc", "set:" + open + ":dlc_off" }));
        if (t.ran && !t.ok && !t.running && t.code != "stopped") {
            dlc.row->setNote(errorText(t), color::bad());
        } else if (status == "missing") {
            dlc.row->setNote(o2n::ui::tr("gui/release/folder_not_found_connect_its_drive_then_refresh"), color::warn());
        } else if (status != "found" && d["packages"].num() > 0) {
            // NSP files where DLC folders were looked for.
            dlc.row->setNote(o2n::ui::tr("gui/release/nsp_files_don_t_work_dump_the_dlc_as_folders"), color::warn());
        } else if (status != "found" && !d["chosen"].str().empty()) {
            dlc.row->setNote(o2n::ui::tr("gui/release/no_dlc_in_this_folder"));
        } else {
            dlc.row->setNote(held && !dlc.lines.empty() ? o2n::ui::tr("gui/release/in_use_by_a_running_job") : "");
        }
    }

    void addDlcLine(const json::Value& it)
    {
        DlcView::Line l;
        l.id = it["id"].str();
        // The game's own, with data or only unlocking content inside the
        // game: copied when ticked. One that is refused has no tick box, and
        // its ID (another game's index says nothing).
        bool refused = it["kind"].str() == "refused";
        auto row     = hbox();
        row->setMinHeight(32);
        if (refused) {
            auto t = text("DLC " + upperId(l.id), size::body, color::text3());
            t->setSingleLine(true);
            t->setMarginLeft(CHECK_INDENT);
            t->setShrink(0);
            row->addView(t);
        } else {
            l.check = new Check("DLC " + std::to_string((long long)it["index"].num()),
                                it["on"].truthy(), [folder = open, id = l.id](bool on) {
                                    turnDlc(folder, id, on);
                                });
            l.check->setAlignSelf(brls::AlignSelf::CENTER);
            row->addView(l.check);
        }
        row->addView(spacer());
        std::string say = refused ? it["why"].str() : sizeText(it["bytes"].num());
        auto state      = text(say, size::body, color::text3());
        state->setMarginLeft(gap::l);
        state->setShrink(1);
        state->setWidth(textWidth(say));
        state->setHorizontalAlign(brls::HorizontalAlign::RIGHT);
        row->addView(state);
        dlc.list->addView(row);
        dlc.lines.push_back(l);
    }

    // The version choices are gone with the page body: a failed state read
    // rebuilds it without them, and later fills must not reach the freed
    // views.
    void forgetSections()
    {
        versionBox = nullptr;
        versionRow = nullptr;
        versionKey.clear();
        versionHold = nullptr;
        dlc         = DlcView();
        chosen.clear();
    }

    // The versions of a profile of several that the dump folder holds: one
    // choice each, the chosen dump's lit; choosing one makes its exefs the
    // dump. Hidden for fewer than two.
    void fillVersions(const json::Value& st, const std::string& exefs, bool busy)
    {
        if (!versionBox) {
            return;
        }
        const json::Value& ch = st["dump_choices"];
        std::vector<std::string> labels, paths;
        std::string key;
        for (size_t i = 0; i < ch.size(); i++) {
            long long v = (long long)ch[i]["version"].num();
            labels.push_back(versionLabel(st["game"], v));
            paths.push_back(ch[i]["exefs"].str());
            key += paths.back() + "\n";
        }
        if (labels.size() < 2) {
            versionBox->setVisibility(brls::Visibility::GONE);
            return;
        }
        if (key != versionKey || !versionRow) {
            clear(versionHold);
            std::string folder = open;
            versionRow = new Select(labels, -1, [folder, paths](int i) {
                setLocal(folder, "exefs", paths[i]);
            });
            versionRow->setGrow(1);
            versionHold->addView(versionRow);
            versionKey = key;
        }
        // The one just chosen shows while it is saved and read again.
        std::string shown = shownChoice(open, "exefs", exefs);
        int at            = -1;
        for (size_t i = 0; i < paths.size(); i++) {
            if (paths[i] == shown) {
                at = (int)i;
            }
        }
        versionRow->setChosen(at);
        versionRow->setEnabled(!busy);
        versionBox->setVisibility(brls::Visibility::VISIBLE);
    }

    void buildGame(const Task& t, const json::Value& st)
    {
        steps.clear();
        forgetSections();
        clear(body);
        if (t.ran && !t.ok) {
            notice(o2n::ui::tr("gui/release/the_game_could_not_be_read"), errorText(t), color::bad());
            return;
        }
        if (!st["steps"].size()) {
            notice(o2n::ui::tr("gui/games/reading_game"), "", color::text2());
            return;
        }
        // The steps at the left, the chosen one's page at the right: every
        // step's state stays in view, and nothing moves when one changes.
        auto split = new brls::Box(brls::Axis::ROW);
        split->setAlignItems(brls::AlignItems::FLEX_START);
        stepList = new Pane();
        stepList->setWidth(STEPS_WIDTH);
        stepList->setShrink(0);
        split->addView(stepList);
        pane = vbox();
        pane->setGrow(1);
        pane->setShrink(1);
        pane->setMinWidth(0);
        pane->setMarginLeft(gap::xxl);
        split->addView(pane);
        // The engine's steps, the movies after the shader pack, the console
        // last. An older checkout's engine knows no movies.
        std::vector<std::pair<std::string, std::string>> order; // id, name
        bool moviesStep = protocolMinor() >= 5;
        for (size_t i = 0; i < st["steps"].size(); i++) {
            std::string id = st["steps"][i]["id"].str();
            order.push_back({ id, stepName(id, st["steps"][i]["title"].str()) });
            if (id == "shaders" && moviesStep) {
                order.push_back({ "movies", moviesName(st) });
                moviesStep = false;
                if (fgStep(st)) {
                    // Before the title, which carries what it makes.
                    order.push_back({ "framegen", stepName("framegen", "") });
                }
            }
        }
        if (moviesStep) {
            order.push_back({ "movies", moviesName(st) });
        }
        if (protocolMinor() >= 14) {
            order.push_back({ "assets", tr("gui/games/assets") });
        }
        order.push_back({ "copy", stepName("copy", "") });
        int n = 0;
        for (const auto& o : order) {
            // The movie pack is needed as the shader pack is (protocol
            // 1.13): numbered.
            bool numbered = o.first != "framegen" && o.first != "assets" &&
                            (o.first != "movies" || protocolMinor() >= 13);
            addStep(numbered ? ++n : 0, o.first, o.second, st);
        }
        body->addView(split);
    }

    // A button beside the step's title.
    static Button* headButton(StepView& s, const std::string& label, Kind kind,
                              std::function<void()> f)
    {
        auto b = button(label, kind, std::move(f));
        b->setMarginLeft(gap::s);
        s.actions->addView(b);
        return b;
    }

    // One of the step's own actions there; the main one is added last.
    static Button* addAction(StepView& s, const std::string& label, std::function<void()> f)
    {
        s.buttons.push_back(headButton(s, label, Kind::Secondary, std::move(f)));
        return s.buttons.back();
    }

    // Stops the task a step shows (`stopKey`); the shader pack build runs
    // on its own, so the engine is asked to stop it.
    static std::function<void()> stopFor(std::shared_ptr<std::string> stopKey,
                                         const std::string& folder)
    {
        return [stopKey, folder] {
            if (stopKey->rfind("watch:", 0) == 0) {
                startTask("stop:" + folder, { "job-stop", folder });
            } else {
                stopTask(*stopKey);
            }
        };
    }

    // A step: its line in the list and its page. Every page is made alike:
    // the title with the actions beside it, what the step has to say, then
    // its rows.
    static const std::vector<std::string>& movieSizes()
    {
        // At most 1280x720 (scripts/o2n_profile.py MOVIE_MAX).
        static const std::vector<std::string> ids = { "1280x720", "960x540", "640x360" };
        return ids;
    }

    void addStep(int n, const std::string& id, const std::string& name, const json::Value& st)
    {
        StepView s;
        s.id = id;
        std::string folder = open;
        s.item = new StepItem(n, name, [this, id] { showStep(id); });
        s.item->setMarginTop(stepList->getChildren().empty() ? 0 : 2);
        stepList->addView(s.item);
        s.page    = vbox();
        auto head = hbox();
        head->setHeight(StepItem::HEIGHT); // level with the list's first line
        s.title = text(name, size::pane, color::text(), Face::SemiBold);
        s.title->setSingleLine(true);
        s.title->setGrow(1);
        s.title->setShrink(1);
        head->addView(s.title);
        s.actions = hbox();
        s.actions->setShrink(0);
        head->addView(s.actions);
        s.page->addView(head);
        auto says = vbox();
        says->setMinHeight(LINE_HEIGHT);
        s.status = new StatusLine();
        says->addView(s.status);
        s.said = text(" ");
        s.said->setMarginTop(LINE_INSET);
        s.said->setMarginBottom(LINE_INSET);
        says->addView(s.said);
        s.error = new Problem();
        s.error->setMarginTop(LINE_INSET);
        s.error->setMarginBottom(LINE_INSET);
        says->addView(s.error);
        s.page->addView(says);
        s.list = new List();
        s.list->setMarginTop(gap::m);
        s.page->addView(s.list);
        if (id == "movies" || id == "copy") {
            s.warn = new ListRow(" ", 0);
            s.warn->setMark(glyph::WARN, color::warn());
            s.list->addView(s.warn);
            showIf(s.warn, false);
        }
        if (id == "copy" || id == "modules") {
            s.byHand = new ByHand([folder, id] { driverDone(folder, id); });
            s.list->addView(s.byHand);
        }
        if (id == "dump") {
            addDumpRows(s, folder, st);
        } else if (id == "modules") {
            addModuleRows(s, folder);
        } else if (id == "shaders") {
            addShaderRows(s, folder);
        } else if (id == "movies") {
            if (protocolMinor() >= 6) {
                s.movieSize = new Segmented(movieSizes(), 0, [folder](int i) {
                    setLocal(folder, "movie_size", movieSizes()[i]);
                });
                s.movieFps = new Segmented({ trf("gui/games/fps", 30), tr("gui/games/original_rate") }, 0,
                                           [folder](int i) {
                    setLocal(folder, "movie_fps", i == 0 ? "30" : "original");
                });
                s.list->addView(stepRow(tr("gui/games/movie_size"))->add(s.movieSize));
                s.list->addView(stepRow(tr("gui/games/movie_fps"))->add(s.movieFps));
            }
            s.packRow = stepRow(hasPictures(st) ? o2n::ui::tr("gui/release/movies") : o2n::ui::tr("gui/release/pack"));
            s.list->addView(s.packRow);
            if (hasPictures(st)) {
                s.picsRow = stepRow(o2n::ui::tr("gui/release/pictures"));
                s.list->addView(s.picsRow);
            }
            s.main = addAction(s, o2n::ui::tr("gui/release/re_encode"), [folder] {
                startTask("movies:" + folder, { "movies", folder, "--hwaccel", settings().movieEncoder }, thenRefresh(folder));
            });
            s.task = "movies:" + folder;
        } else if (id == "assets") {
            auto maxSize = std::make_shared<int>(512);
            s.textureSize = new Segmented({ "256", "512", "1024" }, 1, [maxSize](int i) {
                *maxSize = 256 << i;
            });
            s.list->addView(stepRow(tr("gui/games/texture_size"))->add(s.textureSize));
            s.audit = addAction(s, tr("gui/games/audit_assets"), [folder] { runAssets(folder); });
            s.main = addAction(s, tr("gui/games/slim_assets"), [folder, maxSize] {
                runAssets(folder, *maxSize);
            });
            s.task = "assets:" + folder;
            s.busyText = tr("gui/games/assets_busy");
        } else if (id == "framegen") {
            addFrameGenRows(s, folder);
        } else if (id == "nsp") {
            addTitleRows(s, folder);
        } else if (id == "copy") {
            s.parts = new List();
            s.list->addView(s.parts);
            s.sends = new Segmented({ o2n::ui::tr("gui/release/update_only"), o2n::ui::tr("gui/release/full_title") }, 0, [folder](int i) {
                if (i == 1) {
                    fullInstalls().insert(folder);
                } else {
                    fullInstalls().erase(folder);
                }
            });
            s.sendsRow = stepRow(o2n::ui::tr("gui/release/install"));
            s.sendsRow->add(s.sends);
            showIf(s.sendsRow, false);
            s.list->addView(s.sendsRow);
            s.all = addAction(s, o2n::ui::tr("gui/release/copy_everything"), [this, folder] {
                copyFroms()[folder] = "copy";
                copyAll(folder);
            });
            s.main = addAction(s, o2n::ui::tr("gui/release/copy_changes"), [this, folder] {
                copyFroms()[folder] = "copy";
                copyChanged(folder);
            });
            if (protocolMinor() >= 18) {
                // Straight into the installer on the console, no copy to the
                // SD card (its progress shows here, not on the modules step).
                s.lan = addAction(s, o2n::ui::tr("gui/release/install_over_lan"), [this, folder] {
                    if (!hasAddress()) {
                        goTo(Screen::Console);
                        return;
                    }
                    copyFroms()[folder] = "copy";
                    installTitle(folder, "lan");
                });
                if (protocolMinor() >= 29) {
                    s.mtp = addAction(s, o2n::ui::tr("gui/release/install_over_mtp"), [this, folder] {
                        copyFroms()[folder] = "copy";
                        installTitle(folder, "mtp");
                    });
                }
                s.usb = addAction(s, o2n::ui::tr("gui/release/install_over_usb"), [this, folder] {
                    if (wantsDriver(folder, "copy")) {
                        installDriver(folder, "copy");
                        return;
                    }
                    copyFroms()[folder] = "copy";
                    installTitle(folder, "usb");
                });
            }
            s.task     = "push:" + folder;
            s.busyText = o2n::ui::tr("gui/games/copying");
        }
        bool console = id == "copy";
        s.setup = headButton(s, console ? o2n::ui::tr("gui/setup/open_console") : o2n::ui::tr("gui/console/open_setup"), Kind::Secondary,
                             [console] { goTo(console ? Screen::Console : Screen::Setup); });
        s.next = headButton(s, o2n::ui::tr("gui/release/next_2"), Kind::Primary, [this] {
            showStep(currentStep(task("state:" + open).result));
            holdClicks(); // the next page's main button is in the same place
        });
        s.stop = headButton(s, o2n::ui::tr("gui/setup/stop"), Kind::Danger, stopFor(s.stopKey, folder));
        for (Button* b : { s.setup, s.next, s.stop }) {
            showIf(b, false);
        }
        pane->addView(s.page);
        steps.push_back(s);
    }

    void addDumpRows(StepView& s, const std::string& folder, const json::Value& st)
    {
        s.field = pathField(
            dumpFolders() ? o2n::ui::tr("gui/release/folder_of_your_dump") : o2n::ui::tr("gui/release/exefs_folder_of_your_dump"),
            [this](std::function<void(const std::string&)> done) {
                // Opens where the dump chosen now is.
                pickFolder(dumpFolders() ? o2n::ui::tr("gui/release/folder_of_your_dump") : o2n::ui::tr("gui/release/exefs_folder_of_your_dump"),
                           dumpPath(task("state:" + open).result), done);
            },
            [folder](const std::string& p) { pickedDump(folder, p); });
        s.list->addView(stepRow(o2n::ui::tr("gui/release/folder"))->fill(s.field.box));
        // The versions the dump folder holds, for a profile of several.
        versionHold = hbox();
        versionBox  = stepRow(o2n::ui::tr("gui/release/version_2"))->fill(versionHold);
        showIf(versionBox, false);
        s.list->addView(versionBox);
        if (dlcStep(st)) {
            // Where the DLC dumps are: local.ini dlc, else the dump
            // folder's dlc/ (the engine's choice, shown in the field).
            dlc.field = pathField(
                o2n::ui::tr("gui/release/optional"),
                [this](std::function<void(const std::string&)> done) {
                    const json::Value& st = task("state:" + open).result;
                    std::string at        = st["dlc"]["root"].str();
                    if (at.empty()) {
                        at = st["game"]["dump_root"].str();
                    }
                    pickFolder(o2n::ui::tr("gui/release/folder_of_your_dlc_dumps"), at, done);
                },
                [folder](const std::string& p) { pickedLocal(folder, "dlc", p); });
            dlc.row = stepRow("DLC")->fill(dlc.field.box);
            dlc.row->setNote("");
            dlc.list = vbox();
            dlc.list->setMarginTop(gap::s);
            dlc.row->fill(dlc.list);
            s.list->addView(dlc.row);
        }
        if (protocolMinor() >= 7) {
            // After a stop it goes on; after a failure another folder may
            // help (no room, one there, or one that cannot be written).
            s.nupTo = button(o2n::ui::tr("gui/games/extract_to"), Kind::Secondary, [folder] {
                NupRun last = lastNups()[folder];
                if (last.nup.empty()) {
                    return;
                }
                if (nupStopped(folder)) {
                    extractNup(folder, last.nup, last.parent);
                    return;
                }
                pickFolder(o2n::ui::tr("gui/release/extract_the_nup_to"), dirName(last.nup),
                           [folder, last](const std::string& p) {
                               if (!p.empty()) {
                                   extractNup(folder, last.nup, p);
                               }
                           });
            });
            s.nup = button(o2n::ui::tr("gui/release/extract"), Kind::Secondary, [this, folder] {
                // Where the last NUP was, else next to the dump.
                const std::string& last = lastNups()[folder].nup;
                std::string at = dirName(
                    last.empty() ? task("state:" + open).result["game"]["local"]["exefs"].str()
                                 : last);
                pickFile(o2n::ui::tr("gui/release/nup_file_of_the_update"), at, { o2n::ui::tr("gui/games/nup_file"), "*.nup" },
                         [folder](const std::string& p) {
                             if (!p.empty()) {
                                 extractNup(folder, p, "");
                             }
                         });
            });
            s.nupRow = stepRow(o2n::ui::tr("gui/games/nup_file"))->add(s.nupTo)->add(s.nup);
            showIf(s.nupTo, false);
            s.list->addView(s.nupRow);
        }
        if (protocolMinor() >= 21) {
            // Every file read again against the profile's record. The
            // record comes with the profile: the app writes none.
            s.check = button(o2n::ui::tr("gui/release/check"), Kind::Secondary, [folder] {
                checkedFiles()[folder] = filesKey(task("state:" + folder).result);
                startTask("dump-check:" + folder, { "dump-check", folder }, thenRefresh(folder));
            });
            s.checkRow = stepRow(o2n::ui::tr("gui/release/check_files"))->add(s.check);
            showIf(s.checkRow, false);
            s.list->addView(s.checkRow);
        }
        s.task     = "set:" + folder + ":exefs";
        s.busyText = o2n::ui::tr("gui/release/checking_the_dump");
    }

    // The game's first start: build the module dump NSP, send it, run the
    // game, fetch its modules (an engine before 1.19: its own title sent on
    // the second line, the first hidden). Once they are here, their folder.
    void addModuleRows(StepView& s, const std::string& folder)
    {
        // What the module dump NSP holds (local.ini module_dump_packed;
        // unset: as the title): the runtime only, the game's files going to
        // the SD card (a later title of the runtime only uses them); or the
        // game's files too, installed from this computer.
        s.dumpHolds = new Segmented({ o2n::ui::tr("gui/release/runtime_only"), o2n::ui::tr("gui/release/with_game_files") }, 0, [folder](int i) {
            setLocal(folder, "module_dump_packed", i == 1 ? "on" : "off");
        });
        s.dumpHoldsRow = stepRow("Game files")->add(s.dumpHolds);
        showIf(s.dumpHoldsRow, false);
        s.list->addView(s.dumpHoldsRow);
        for (int i = 0; i < 4; i++) {
            s.lines.push_back(listLine(" "));
            s.list->addView(s.lines.back().row);
        }
        s.lines[0].button = button(o2n::ui::tr("gui/release/build"), Kind::Secondary, [folder] {
            const json::Value& st = task("state:" + folder).result;
            const json::Value* title = findStep(st, "nsp");
            if (title && (*title)["needs"].size() > 0) {
                goTo(Screen::Setup); // the title tools
                return;
            }
            buildTitle(dumpBuildKey(folder), { "build-nsp", folder, "module-dump" });
        });
        s.lines[1].button = button(o2n::ui::tr("gui/release/copy"), Kind::Secondary, [this, folder] {
            const json::Value& st = task("state:" + folder).result;
            const json::Value* dn = dumpNsp(st);
            if (dn ? (*dn)["packed"].truthy() : canInstall(st)) {
                // A title with the game's files is installed, not copied
                // (over USB: no console connection needed).
                if (wantsDriver(folder, "modules")) {
                    installDriver(folder, "modules");
                } else if (dn) {
                    installDump(folder, "usb");
                } else {
                    copyFroms()[folder] = "modules";
                    installTitle(folder, "usb");
                }
                return;
            }
            if (needsConnection(st)) {
                goTo(Screen::Console);
                return;
            }
            if (dumpNsp(st)) {
                sendDumpNsp(folder);
                return;
            }
            copyFroms()[folder] = "modules";
            if (copyState(st).known) {
                copyChanged(folder);
            } else {
                copyAll(folder); // an engine from before the copy record
            }
        });
        s.lines[3].button = button(o2n::ui::tr("gui/release/fetch"), Kind::Secondary, [folder] {
            if (needsConnection(task("state:" + folder).result)) {
                goTo(Screen::Console);
                return;
            }
            startTask("pull:" + folder + ":modules", { "pull", folder, "modules" },
                      thenRefresh(folder));
        });
        s.lan = button(o2n::ui::tr("gui/release/install_over_lan"), Kind::Secondary, [folder] {
            if (!hasAddress()) {
                goTo(Screen::Console);
                return;
            }
            if (dumpNsp(task("state:" + folder).result)) {
                installDump(folder, "lan");
                return;
            }
            copyFroms()[folder] = "modules";
            installTitle(folder, "lan");
        });
        s.lines[1].row->add(s.lan);
        showIf(s.lan, false);
        if (protocolMinor() >= 29) {
            s.mtp = button(o2n::ui::tr("gui/release/install_over_mtp"), Kind::Secondary, [folder] {
                if (dumpNsp(task("state:" + folder).result)) {
                    installDump(folder, "mtp");
                    return;
                }
                copyFroms()[folder] = "modules";
                installTitle(folder, "mtp");
            });
            s.lines[1].row->add(s.mtp);
            showIf(s.mtp, false);
        }
        for (int i : { 0, 1, 3 }) {
            ListLine& l = s.lines[i];
            l.stop      = button(o2n::ui::tr("gui/setup/stop"), Kind::Danger, stopFor(s.stopKey, folder));
            l.row->add(l.button);
            l.row->add(l.stop);
            showIf(l.stop, false);
        }
        s.folderRow = stepRow(o2n::ui::tr("gui/release/folder"));
        showIf(s.folderRow, false);
        s.list->addView(s.folderRow);
        s.main = addAction(s, o2n::ui::tr("gui/games/fetch_again"), [folder] {
            startTask("pull:" + folder + ":modules", { "pull", folder, "modules" },
                      thenRefresh(folder));
        });
        s.task     = "pull:" + folder + ":modules";
        s.busyText = o2n::ui::tr("gui/release/fetching");
    }

    void addShaderRows(StepView& s, const std::string& folder)
    {
        s.choose = button(o2n::ui::tr("gui/release/choose"), Kind::Secondary, [this, folder] {
            const json::Value& st = task("state:" + open).result;
            std::string at        = st["game"]["local"]["shader_pack"].str();
            pickFile(o2n::ui::tr("gui/games/shaders"), at.empty() ? st["work"].str() : at,
                     { o2n::ui::tr("gui/games/shaders"), "*.pack" },
                     [folder](const std::string& p) { pickedLocal(folder, "shader_pack", p); });
        });
        s.packRow = stepRow(o2n::ui::tr("gui/release/pack"))->add(s.choose);
        s.list->addView(s.packRow);
        // Where the pack is built: a roomy drive.
        s.work = button(o2n::ui::tr("gui/release/change"), Kind::Secondary, [folder] {
            std::string at = settings().work.empty()
                                 ? dirName(task("state:" + folder).result["work"].str())
                                 : settings().work;
            pickFolder(o2n::ui::tr("gui/release/work_folder"), at, [folder](const std::string& p) {
                if (!p.empty()) {
                    settings().work = p;
                    saveSettings();
                    refreshDoctor();
                    refreshGame(folder);
                }
            });
        });
        s.workRow = stepRow(o2n::ui::tr("gui/release/work_folder"))->add(s.work);
        s.list->addView(s.workRow);
        s.main     = addAction(s, o2n::ui::tr("gui/release/build"), [folder] { buildShaders(folder); });
        s.task     = "watch:" + folder;
        s.busyText = o2n::ui::tr("gui/release/building");
    }

    void addTitleRows(StepView& s, const std::string& folder)
    {
        if (protocolMinor() >= 17) {
            // What the title holds (local.ini packed, protocol 1.17): the
            // runtime alone, the game's files going to the SD card; or the
            // game's files too, one title to install.
            s.holds = new Segmented({ o2n::ui::tr("gui/release/runtime_only"), o2n::ui::tr("gui/release/with_game_files") }, 0, [folder](int i) {
                // Written either way: unset is off.
                setLocal(folder, "packed", i == 1 ? "on" : "off");
            });
            s.list->addView(stepRow("Game files")->add(s.holds));
        }
        // The HOME menu's picture of it, and what takes it off again.
        s.icon = new brls::Image();
        s.icon->setWidth(CONTROL_HEIGHT);
        s.icon->setHeight(CONTROL_HEIGHT);
        s.icon->setCornerRadius(4);
        s.icon->setVisibility(brls::Visibility::INVISIBLE);
        s.remove = new IconButton(glyph::CLOSE, o2n::ui::tr("gui/remove/action"),
                                  [folder] { setLocal(folder, "icon", ""); });
        s.remove->setMarginLeft(gap::xs);
        s.picture = hbox();
        s.picture->addView(s.icon);
        s.picture->addView(s.remove);
        s.choose = button(o2n::ui::tr("gui/release/choose"), Kind::Secondary, [this, folder] {
            // Opens where the icon chosen now is; for one the app made, at
            // the dump's folder (where a dump's own icon often is).
            const json::Value& st = task("state:" + open).result;
            std::string at        = st["game"]["local"]["icon"].str();
            if (at.empty() || at.rfind(iconDir(), 0) == 0) {
                at = dumpPath(st);
            }
            pickFile(o2n::ui::tr("gui/release/icon_for_the_home_menu"), at,
                     { o2n::ui::tr("gui/games/picture"), "*.jpg *.jpeg *.png *.bmp *.gif *.psd *.JPG *.JPEG *.PNG *.BMP "
                                  "*.GIF *.PSD" },
                     [folder](const std::string& p) { pickedIcon(folder, p); });
        });
        s.iconRow = stepRow(o2n::ui::tr("gui/release/icon"))->add(s.choose);
        s.iconRow->setNote(o2n::ui::tr("gui/console/none"), color::text3());
        s.iconRow->fill(s.picture);
        s.list->addView(s.iconRow);
        if (protocolMinor() >= 17) {
            // Where titles go (one with the game's files is large): their
            // own folder (protocol 1.20); before, the output folder, which
            // holds the shader packs too.
            s.output = button(o2n::ui::tr("gui/release/change"), Kind::Secondary, [folder] {
                bool own = protocolMinor() >= 20;
                std::string* value = own ? &settings().titles : &settings().output;
                std::string at = value->empty()
                                     ? dirName(task("state:" + folder).result["nsp"].str())
                                     : *value;
                pickFolder(own ? o2n::ui::tr("gui/release/titles_folder") : o2n::ui::tr("gui/release/folder_for_titles_and_shader_packs"), at,
                           [value](const std::string& p) {
                               if (!p.empty()) {
                                   *value = p;
                                   saveSettings();
                                   refreshDoctor();
                                   refreshGames();
                               }
                           });
            });
            s.outputRow = stepRow(o2n::ui::tr("gui/release/folder"))->add(s.output);
            s.list->addView(s.outputRow);
        }
        s.full = addAction(s, o2n::ui::tr("gui/release/build_full_title"), [folder] {
            buildTitle("nsp:" + folder, { "build-nsp", folder });
        });
        s.main = addAction(s, o2n::ui::tr("gui/release/build"), [folder] {
            std::vector<std::string> args = { "build-nsp", folder };
            const json::Value& st         = task("state:" + folder).result;
            if (!stepDone(st, "nsp") && titleUpdate(st)["can"].truthy()) {
                args.push_back("update");
            }
            buildTitle("nsp:" + folder, args);
        });
        s.task     = "nsp:" + folder;
        s.busyText = o2n::ui::tr("gui/release/building");
    }

    // The task a step shows: its own, or for copying whichever part runs.
    std::string stepTask(const StepView& s, const json::Value& st)
    {
        // A path chosen on this step (the icon, a pack) that was refused
        // shows until the step's own task ends again.
        // The step's own task, while it runs, comes first (its last end is
        // older than the refused path's).
        std::vector<std::string> paths;
        if (s.id == "nsp") {
            paths = { "icon" };
        } else if (s.id == "movies") {
            paths = { "movie_size", "movie_fps" };
        } else if (s.id == "shaders") {
            paths = { "shader_pack" };
        }
        bool choice = s.id == "movies";
        for (const auto& path : paths) {
            std::string set = "set:" + open + ":" + path;
            const Task& t   = task(set);
            bool refused    = t.ran && !t.ok && t.finished > task(s.task).finished;
            if (!running(s.task) &&
                (choice ? refused && !running(set) : running(set) || refused)) {
                return set;
            }
        }
        if (s.id == "shaders") {
            // Starting (a moment), then following the build; a refused
            // start shows until the next follow ends.
            std::string start = "shaders:" + open;
            const Task& t     = task(start);
            return running(start) || (t.ran && !t.ok && t.finished > task(s.task).finished)
                       ? start
                       : s.task;
        }
        if (s.id == "modules") {
            std::vector<std::string> keys = { s.task, driverKey(open, s.id) };
            if (dumpNsp(st)) {
                keys.push_back(dumpBuildKey(open));
                for (const auto& k : dumpSendKeys(open)) {
                    keys.push_back(k);
                }
            }
            if (copyInModules(st)) {
                for (const auto& k : copyKeys(open)) {
                    keys.push_back(k);
                }
                for (const auto& k : installKeys(open)) {
                    keys.push_back(k);
                }
            }
            return latest(keys);
        }
        if (s.id == "copy") {
            // An install shows here too.
            std::vector<std::string> keys = copyKeys(open);
            for (const auto& k : installKeys(open)) {
                keys.push_back(k);
            }
            keys.push_back(driverKey(open, s.id));
            return latest(keys);
        }
        if (s.id == "dump") {
            return latest({ s.task, "nup:" + open, "dump-check:" + open });
        }
        return s.task;
    }

    // After a copy: what to do on the console.
    std::string copiedText(const std::string& key, const std::string& nsp)
    {
        const json::Value& r = task(key).result;
        if (r.has("pushed") && r["pushed"].size() == 0) {
            return o2n::ui::tr("gui/release/nothing_to_copy");
        }
        // Copy everything ends with the game data or its DLC; the title
        // went with the game before.
        const json::Value& g = task(copyKeys(open)[1]).result;
        bool chain = key == copyKeys(open)[2] || key == copyKeys(open)[3];
        std::string s = o2n::ui::tr("gui/games/copied");
        if (r["reinstall"].truthy() || (chain && g["reinstall"].truthy())) {
            bool first = r["first_title"].truthy() || (chain && g["first_title"].truthy());
            s += ". On the console, install " + nsp + (first ? "" : " again") +
                 " from /switch/ounce2nx/install";
        }
        if (r["icon_changed"].truthy() || (chain && g["icon_changed"].truthy())) {
            s += ". For the new icon, refresh the HOME menu icons in the settings app";
        }
        return s;
    }

    // After an install from this computer. Over USB the installer ends only
    // when every install worked; over the network it says it is done either
    // way, and the console shows which.
    static std::string installedText(const Task& t, NVGcolor& c)
    {
        const json::Value& r = t.result;
        std::string s;
        if (r["ended"].str() == "exit") {
            s = o2n::ui::tr("gui/release/installed");
        } else if (r["complete"].truthy()) {
            s = o2n::ui::tr("gui/release/sent_the_console_shows_the_result");
        } else {
            s = o2n::ui::tr("gui/release/the_console_stopped_early_and_shows_why");
            c = color::warn();
        }
        if (r["icon_changed"].truthy()) {
            s += ". For the new icon, refresh the HOME menu icons in the settings app";
        }
        return s;
    }

    // What a step's page says and offers, worked out by the step and shown
    // in one go at the end (a change lays the page out again).
    struct StepNow
    {
        const json::Value& st;
        const json::Value* step; // the engine's; null for the movies and the copy
        const std::string& key;  // the task shown
        const Task& t;
        bool isNow, busy, stopped, failed;
        bool done    = false;
        bool blocked = false; // something is missing: Open Setup or Console
        bool waiting = false; // for another step, or for what is missing
        bool built   = false; // once, whether it still counts or not
        // Under the title, from the most to the least urgent: a wait that
        // passes, or how the job ended; then what the step needs or holds.
        std::string waits, note, detail;
        std::string warning; // after the progress
        NVGcolor noteColor = color::ok(), detailColor = color::text2();
        Button* primary = nullptr;  // the page's one main button
        std::set<Button*> hide;     // of the step's actions
    };

    void fillStep(StepView& s, const json::Value& st, bool isNow)
    {
        const json::Value* step = findStep(st, s.id);
        std::string key         = stepTask(s, st);
        const Task& t           = task(key);
        // The copy shows on the modules step while the game never ran.
        bool hidden = s.id == "copy" && copyInModules(st);
        StepNow n{ st, step, key, t, isNow };
        n.busy = t.running && !hidden;
        // A stop asked for is no failure (the shader step says it stopped).
        n.stopped = t.ran && !t.ok && !n.busy && !hidden && t.code == "stopped";
        n.failed  = t.ran && !t.ok && !n.busy && !hidden && t.code != "job_stopped" && !n.stopped;
        std::string status = step ? (*step)["status"].str() : "";
        n.done    = status == "done";
        n.blocked = status == "blocked";
        // A step done before whose tools are gone since (a keyset moved):
        // building it again waits, and says for what.
        bool rebuildBlocked = n.done && step && (*step)["needs"].size() > 0;
        n.primary = isNow && !n.done && !n.blocked ? s.main : nullptr;
        if (step) {
            n.detail = tidy((*step)["detail"].str());
            const std::string none = o2n::ui::tr("gui/games/not_built"); // the step list says it
            n.built                = n.detail.rfind(none, 0) != 0;
            if (!n.built) {
                size_t rest = n.detail.find_first_not_of("\n", none.size());
                n.detail    = rest == std::string::npos ? "" : n.detail.substr(rest);
            }
        }
        if (s.id == "copy") {
            fillCopy(s, n, hidden);
        } else if (s.id == "movies") {
            fillMovies(s, n);
        } else if (s.id == "assets") {
            fillAssets(s, n);
        } else if (s.id == "framegen") {
            fillFrameGen(s, n);
        } else if (s.id == "dump" && step) {
            fillDump(s, n);
        } else if (s.id == "nsp" && step) {
            fillTitle(s, n, rebuildBlocked);
        } else if (s.id == "modules" && step) {
            fillModules(s, n);
        } else if (s.id == "shaders" && step) {
            fillShaders(s, n, n.blocked || rebuildBlocked);
        }
        if (step && (n.blocked || rebuildBlocked)) {
            std::string needs;
            for (size_t i = 0; i < (*step)["needs"].size(); i++) {
                needs += (needs.empty() ? "" : ", ") + (*step)["needs"][i].str();
            }
            n.detail      = o2n::ui::tr("gui/release/missing") + needs;
            n.detailColor = color::warn();
            n.waiting     = true;
        }
        if ((s.id == "nsp" || s.id == "copy") && !n.busy && n.t.ran && n.t.ok &&
            n.t.result["network_pack"].str() == "failed") {
            n.note = std::string(s.id == "nsp" ? o2n::ui::tr("gui/release/built") : o2n::ui::tr("gui/games/copied")) + o2n::ui::tr("gui/release/without_frame_generation");
            n.noteColor = color::warn();
        }
        if (s.id == "copy" || s.id == "modules") {
            sayDriver(s, n);
            s.byHand->set(driverByHand(open, s.id));
        }
        fillItem(s, n);
        fillSaid(s, n);
        fillActions(s, n);
        *s.stopKey = key;
    }

    // The driver for the console: a step on the way, no failure. What went
    // wrong with it shows as any other error.
    void sayDriver(const StepView& s, StepNow& n)
    {
        bool own = n.key == driverKey(open, s.id);
        if (n.busy || !(own || (n.failed && driverMissing(n.t)))) {
            return;
        }
        if (own && n.t.ran && n.t.ok) {
            n.note      = driverWords().done;
            n.noteColor = color::ok();
        } else if (own && n.stopped) {
            n.note      = driverWords().refused;
            n.noteColor = color::warn();
            n.stopped   = false;
        } else if (!own) {
            n.failed    = false;
            n.note      = driverWords().needed;
            n.noteColor = color::warn();
        }
    }

    // The step's first row: something its pack or the console lacks.
    static void warn(StepView& s, const std::string& what)
    {
        if (!what.empty()) {
            s.warn->title->setText(what);
        }
        showIf(s.warn, !what.empty());
    }

    // The step's line in the list.
    void fillItem(StepView& s, const StepNow& n)
    {
        const json::Value& st = n.st;
        s.item->marker->set(n.busy     ? Mark::Busy
                            : n.failed ? Mark::Problem
                            : n.done   ? Mark::Done
                            : n.isNow  ? Mark::Now
                                       : Mark::Later);
        float f = progressFraction(n.t);
        // A file or folder that was there: on a drive not connected now.
        bool gone = n.step && !n.done &&
                    (*n.step)["detail"].str().find(" not found") != std::string::npos;
        bool changed = s.id == "copy" && copyState(st).any;
        std::string brief =
            n.busy                 ? (f > 0 ? std::to_string((int)(f * 100)) + "%" : o2n::ui::tr("gui/release/working"))
            : n.failed             ? o2n::ui::tr("gui/release/failed")
            : n.stopped && !n.done ? o2n::ui::tr("gui/release/stopped")
            : n.blocked            ? o2n::ui::tr("gui/release/setup_needed")
            : gone                 ? o2n::ui::tr("gui/release/not_found")
            : s.id == "dump"       ? (n.done ? o2n::ui::tr("gui/setup/ready")
                                      : st["game"]["local"]["exefs"].str().empty()
                                          ? o2n::ui::tr("gui/release/choose_the_folder")
                                          : o2n::ui::tr("gui/release/check_the_folder"))
            : s.id == "modules"    ? (n.done ? o2n::ui::tr("gui/setup/ready") : o2n::ui::tr("gui/release/not_fetched"))
            : s.id == "shaders"    ? (n.done ? o2n::ui::tr("gui/setup/ready") : n.built ? o2n::ui::tr("gui/release/outdated") : o2n::ui::tr("gui/release/not_built"))
            : s.id == "movies"     ? (st["movies"]["status"].str() == "not_needed" ? o2n::ui::tr("gui/release/not_needed")
                                      : n.done                                    ? o2n::ui::tr("gui/setup/ready")
                                                                                  : o2n::ui::tr("gui/release/not_ready"))
            : s.id == "assets"     ? (n.done ? tr("gui/setup/ready") : tr("gui/release/optional"))
            : s.id == "framegen"   ? frameGenState(st)
            : s.id == "nsp"        ? (n.done ? o2n::ui::tr("gui/release/built") : n.built ? o2n::ui::tr("gui/release/outdated") : o2n::ui::tr("gui/release/not_built"))
            : canInstall(st)       ? (n.done ? o2n::ui::tr("gui/release/installed") : changed ? o2n::ui::tr("gui/release/changed_2") : o2n::ui::tr("gui/setup/not_installed"))
                                   : (n.done ? o2n::ui::tr("gui/games/copied") : changed ? o2n::ui::tr("gui/release/changed_2") : o2n::ui::tr("gui/release/not_copied"));
        if (s.id == "movies" && running("movies-check:" + open)) {
            brief = o2n::ui::tr("gui/release/checking");
        }
        s.item->state->setText(brief);
        s.item->state->setTextColor(n.busy                 ? color::accent()
                                    : n.failed             ? color::bad()
                                    : n.blocked && n.isNow ? color::warn()
                                                           : color::text3());
    }

    // Under the step's title: the job's progress, else what went wrong, else
    // how it ended and what the step waits for. The rows' first line is the
    // progress bar.
    void fillSaid(StepView& s, StepNow& n)
    {
        s.list->setProgress(n.busy, progressFraction(n.t));
        if (n.stopped && n.note.empty()) {
            n.note      = o2n::ui::tr("gui/release/stopped");
            n.noteColor = color::text2();
        }
        if (s.id == "shaders" && n.busy) {
            // A stop the engine could not do (the build goes on).
            const Task& stp = task("stop:" + open);
            if (stp.ran && !stp.ok && !stp.running &&
                stp.finished > task("shaders:" + open).finished) {
                n.note      = errorText(stp);
                n.noteColor = color::bad();
            }
        }
        s.error->set(n.failed ? &n.t : nullptr);
        showIf(s.status, n.busy);
        if (n.busy) {
            std::string p = progressText(n.t);
            bool noted    = !n.note.empty();
            s.status->setText(noted ? n.note : (p.empty() ? s.busyText : p) + n.warning,
                              noted ? n.noteColor : color::text());
        }
        std::string say = !n.note.empty()    ? n.note
                          : n.waits.empty()  ? n.detail
                          : n.detail.empty() ? n.waits
                                             : n.waits + ". " + n.detail;
        s.said->setText(say);
        s.said->setTextColor(!n.note.empty() ? n.noteColor : n.detailColor);
        // After a failure only why the button waits.
        showIf(s.said, !n.busy && !say.empty() && (!n.failed || n.waiting));
    }

    // The buttons beside the step's title. The last place is the main one's:
    // Stop takes it while a job runs, Open Setup while something is missing,
    // and once the step is done the way on to the one to do now.
    void fillActions(StepView& s, const StepNow& n)
    {
        // Not while a pack build is starting: stopping the starter would
        // leave the build itself running.
        // Nor Windows' own work on a driver.
        bool canStop = n.busy && n.key.rfind("set:", 0) != 0 &&
                       n.key.rfind("shaders:", 0) != 0 && n.key.rfind("usb-driver:", 0) != 0;
        bool onLines = s.id == "modules" && !n.done; // the first start: on its lines
        bool stops   = canStop && !onLines;
        bool setup   = n.blocked && !stops;
        std::string now = currentStep(n.st);
        // Past the movies too when they cannot be re-encoded.
        // And past the optional step while it has nothing to make.
        bool past = n.done || (s.id == "movies" && n.blocked) ||
                    (s.id == "framegen" && !n.busy && !n.primary);
        bool next = s.id != "assets" && past && !stops && !n.failed && now != s.id && !now.empty() &&
                    !(now == "copy" && copyState(n.st).all);
        for (Button* b : s.buttons) {
            b->setKind(b == n.primary ? Kind::Primary : Kind::Secondary);
            if (n.busy) {
                enable(b, false);
            }
            showIf(b, !stops && !setup && !onLines && !n.hide.count(b));
        }
        s.setup->setKind(n.isNow ? Kind::Primary : Kind::Secondary);
        showIf(s.setup, setup);
        if (next) {
            s.next->setLabel(o2n::ui::tr("gui/release/next") +
                             (now == "copy" && canInstall(n.st) ? o2n::ui::tr("gui/release/install")
                              : now == "movies"                  ? moviesName(n.st)
                                                                 : stepName(now, "")));
        }
        showIf(s.next, next);
        bool stopping = s.id == "shaders" && running("stop:" + open);
        enable(s.stop, !stopping);
        s.stop->setLabel(stopping ? o2n::ui::tr("gui/games/stopping") : o2n::ui::tr("gui/setup/stop"));
        showIf(s.stop, stops);
        // A button new in the last place waits a moment for clicks.
        Pressable* last = nullptr;
        for (auto* v : s.actions->getChildren()) {
            if (v->getVisibility() == brls::Visibility::VISIBLE) {
                last = dynamic_cast<Pressable*>(v);
            }
        }
        if (last && last != s.last) {
            if (s.last) {
                last->hold(0.4);
            }
            s.last = last;
        }
        if (onLines) {
            // A state stands a little off the button after it.
            for (auto& l : s.lines) {
                bool beside = false;
                for (brls::View* v : { (brls::View*)l.button, (brls::View*)l.stop }) {
                    beside = beside || (v && v->getVisibility() == brls::Visibility::VISIBLE);
                }
                if (beside != l.beside) {
                    l.beside = beside;
                    l.state->setMarginRight(beside ? gap::s : 0);
                }
            }
            // The module dump NSP's build runs on the first line, the copy or
            // install on the second, the fetch on the fourth.
            for (int i : { 0, 1, 3 }) {
                ListLine& l = s.lines[i];
                bool runs   = canStop && (i == 0   ? n.key == dumpBuildKey(open)
                                          : i == 1 ? n.key.rfind("push:", 0) == 0 ||
                                                         n.key.rfind("install:", 0) == 0
                                                   : n.key.rfind("pull:", 0) == 0);
                bool was    = l.stop->getVisibility() == brls::Visibility::VISIBLE;
                if (i == 3) {
                    showIf(l.button, !runs); // the others': fillModules
                }
                showIf(l.stop, runs);
                if (runs != was) {
                    (runs ? (Pressable*)l.stop : l.button)->hold(0.4);
                }
            }
        }
        // Focus on a button that went away goes to the one in its place
        // (Enter on Build: then Stop), not off the page with the next Tab.
        brls::View* focus = brls::Application::getCurrentFocus();
        auto refocus      = [focus](brls::View* gone, brls::View* to) {
            if (focus == gone && to && gone->getVisibility() == brls::Visibility::GONE &&
                to->getVisibility() == brls::Visibility::VISIBLE) {
                brls::Application::giveFocus(to);
            }
        };
        for (auto* v : s.actions->getChildren()) {
            refocus(v, last);
        }
        if (s.lines.size() == 4) {
            for (int i : { 0, 1, 3 }) {
                ListLine& l = s.lines[i];
                // After a build or a copy the line's button may stay hidden:
                // then the next line's is next.
                brls::View* back = l.button->getVisibility() == brls::Visibility::VISIBLE
                                       ? (brls::View*)l.button
                                   : i == 0 ? (brls::View*)s.lines[1].button
                                            : (brls::View*)s.lines[3].button;
                refocus(l.button, onLines ? (brls::View*)l.stop : last);
                refocus(l.stop, onLines ? back : last);
            }
        }
    }

    void fillCopy(StepView& s, StepNow& n, bool hidden)
    {
        const json::Value& st = n.st;
        CopyState copy        = copyState(st);
        std::string nsp       = st["game"]["name"].str(open) + ".nsp";
        // A built title is enough for a copy (a new title or game.ini needs
        // no dump); all of it needs the dump as well, unless the title
        // carries the game's files.
        bool packed    = st["game"]["packed"].truthy();
        bool canCopy   = stepDone(st, "nsp");
        bool canAll    = canCopy && (packed || stepDone(st, "dump"));
        bool noConsole = needsConnection(st);
        bool card      = cardBusy() || running("assets:" + open);
        // A title with the game's files is installed from this computer, not
        // copied to the SD card: over USB with no console connection, over
        // the network to the console's address.
        bool installs  = canInstall(st) && s.usb;
        bool toInstall = installs && copy.pc;
        s.title->setText(installs ? o2n::ui::tr("gui/release/install") : o2n::ui::tr("gui/release/copy"));
        s.item->title->setText(installs ? o2n::ui::tr("gui/release/install") : o2n::ui::tr("gui/release/copy"));
        n.done    = copy.all && !toInstall;
        n.blocked = noConsole && !installs;
        if (n.blocked) {
            n.detail = o2n::ui::tr("gui/games/connect_first");
        } else if (!copy.known) {
            n.detail = o2n::ui::tr("gui/release/not_known_what_is_on_the_console");
        } else if (!canCopy && (installs || (!copy.any && !copy.sendable))) {
            n.detail = o2n::ui::tr("gui/release/build_the_title_first");
        } else if (!canCopy && copy.any) {
            // What changed can go; all of it waits (the dim button).
            n.detail = o2n::ui::tr("gui/release/copying_everything_needs_the_title");
        } else if (canCopy && !packed && !stepDone(st, "dump")) {
            n.detail = o2n::ui::tr("gui/release/needs_the_game_files");
        } else if (copy.pc && !installs) {
            // FAT32 holds no file of 4 GiB or more.
            n.detail = o2n::ui::tr("gui/release/too_large_for_the_sd_card_4_gib_install") + nsp + o2n::ui::tr("gui/release/from_this_computer");
        } else if (installs) {
            n.detail = protocolMinor() >= 29
                           ? o2n::ui::tr("gui/release/on_the_console_open_install_a_title_or_dbi_mtp")
                           : o2n::ui::tr("gui/release/on_the_console_open_ounce2nx_system_install_a_title");
        }
        if (card && !n.busy && !n.blocked) {
            n.waits = o2n::ui::tr("gui/release/the_console_is_busy");
        }
        fillParts(s, st);
        showIf(s.sendsRow, installs && titleUpdate(st)["alone"].truthy());
        s.sends->setChosen(fullInstalls().count(open) ? 1 : 0);
        s.sends->setEnabled(!n.busy);
        // Another version on the console (its code and game.ini are due: the
        // engine counts them as changed), and a pack the game does not run
        // right without.
        std::string lack;
        for (size_t i = 0; i < st["warnings"].size(); i++) {
            std::string id = st["warnings"][i]["id"].str();
            lack += (lack.empty() ? o2n::ui::tr("gui/release/not_ready_2") : ", ") +
                    std::string(id == "shaders" ? o2n::ui::tr("gui/release/shader_pack") : id);
        }
        std::string runs = consoleRuns(st);
        warn(s, runs + (runs.empty() || lack.empty() ? "" : "\n") + lack);
        s.main->setLabel(copy.any ? o2n::ui::tr("gui/release/copy_changes") : o2n::ui::tr("gui/release/copy"));
        // A new pack or game.ini can go without a title. With everything
        // copied it stays on: another SD card gets it all (the engine finds
        // out), the same one hears "Nothing to copy". A title of 4 GiB or
        // more not installed yet is all there is: it goes no way but an
        // install.
        enable(s.main, (canCopy || copy.sendable > 0 || copy.any) && copy.known && !card &&
                           !noConsole && !toInstall);
        // All of it needs the dump; a title too large for the card goes no
        // way, also once it was installed from here (state's nsp_size,
        // protocol 1.17).
        bool tooBig = st["nsp_size"].num() >= 4294967296.0;
        enable(s.all, canAll && !card && !noConsole && !copy.pc && !tooBig);
        s.all->setLabel(copy.known ? o2n::ui::tr("gui/release/copy_everything") : o2n::ui::tr("gui/release/copy"));
        // A title with the game's files: no copy, only the installs.
        if (installs) {
            n.hide = { s.main, s.all };
            bool driver = wantsDriver(open, s.id);
            s.usb->setLabel(driver ? driverWords().install : o2n::ui::tr("gui/release/install_over_usb"));
            enable(s.usb, canCopy && !card);
            if (s.mtp) {
                enable(s.mtp, canCopy && !card);
            }
            enable(s.lan, canCopy && !card);
            s.lan->tip = hasAddress() ? "" : o2n::ui::tr("gui/release/needs_the_console_s_address");
            n.primary = n.isNow && !n.done && canCopy ? s.usb : nullptr;
        } else {
            n.hide = { s.usb, s.lan };
            if (s.mtp) {
                n.hide.insert(s.mtp);
            }
            n.hide.insert(!copy.known ? s.main : copy.any ? nullptr : s.all);
            n.primary = !n.isNow || n.done || n.blocked ? nullptr : copy.known ? s.main : s.all;
        }
        if (n.t.ran && n.t.ok && !n.busy && !hidden) {
            n.note = n.key.rfind("install:", 0) == 0 ? installedText(n.t, n.noteColor)
                                                     : copiedText(n.key, nsp);
        }
    }

    void fillDump(StepView& s, StepNow& n)
    {
        const json::Value& st = n.st;
        const Task& t         = n.t;
        std::string exefs     = st["game"]["local"]["exefs"].str();
        std::string root      = dumpFolders() ? st["game"]["dump_root"].str() : "";
        // An extraction's dump shows at once, before the state is read again.
        const Task& nt = task("nup:" + open);
        if (nt.ran && nt.ok && nt.finished > task("state:" + open).answered &&
            nt.result.has("exefs")) {
            exefs = nt.result["exefs"].str();
            root  = dumpFolders() ? nt.result["root"].str() : "";
        }
        // A profile of several versions: the dump (and with it the version)
        // waits while the game's work reads it, so a copy or a pack is all
        // of one version and its step shows it.
        bool held = running("assets:" + open) ||
                    (st["game"]["several_versions"].truthy() && dumpInUse(open));
        bool wait = n.busy || held;
        s.field.field->setText(root.empty() ? exefs : root);
        s.field.field->setEnabled(!held);
        enable(s.field.browse, !wait);
        // Browse is the step's main button; a NUP is the other way.
        s.field.browse->setKind(n.isNow && !n.done ? Kind::Primary : Kind::Secondary);
        fillVersions(st, exefs, wait);
        if (n.done) {
            // Its version is under the game's name; several: in their row.
            n.detail = "";
        }
        if (s.nup) {
            bool nup    = n.key.rfind("nup:", 0) == 0;
            bool known  = !lastNups()[open].nup.empty();
            bool goOn   = nup && n.stopped && known;
            bool moveTo = nup && n.failed && known &&
                          (t.code == "no_room" || t.code == "exists" || t.code == "no_write" ||
                           t.code == "io");
            enable(s.nup, !wait);
            enable(s.nupTo, !wait);
            s.nupTo->setLabel(goOn ? o2n::ui::tr("gui/games/continue") : o2n::ui::tr("gui/games/extract_to"));
            showIf(s.nupTo, goOn || moveTo);
            if (nup && t.ran && t.ok && !n.busy && n.done) {
                n.note = o2n::ui::tr("gui/release/extracted");
            }
        }
        if (s.check) {
            // The profile's record of this version's dump: the dump checked
            // against it. No button without one.
            const json::Value& rec = (*n.step)["record"];
            showIf(s.checkRow, n.done && rec["parts"].num() > 0);
            enable(s.check, !wait);
            if (!rec["error"].str().empty()) {
                n.detail      = tidy(rec["error"].str());
                n.detailColor = color::bad();
            }
            // What differs, else a match and the parts without a record (a
            // DLC recorded by no one).
            const Task& c = task("dump-check:" + open);
            std::string differs, none;
            const json::Value& parts = c.result["parts"];
            for (size_t i = 0; i < parts.size(); i++) {
                std::string is  = parts[i]["status"].str();
                std::string& to = is == "unrecorded" ? none : differs;
                if (is != "ok") {
                    to += (to.empty() ? "" : "\n") + parts[i]["text"].str();
                }
            }
            // Not for a dump or DLC chosen since.
            bool said = c.ran && c.ok && !c.running && checkedFiles()[open] == filesKey(st);
            s.checkRow->setNote(!said              ? ""
                                : !differs.empty() ? differs
                                                   : o2n::ui::tr("gui/release/all_files_match") + (none.empty() ? "" : "\n" + none),
                                !differs.empty() ? color::bad()
                                : none.empty()   ? color::ok()
                                                 : color::text2());
        }
    }

    void fillTitle(StepView& s, StepNow& n, bool rebuildBlocked)
    {
        const json::Value& st = n.st;
        std::string icon      = st["game"]["local"]["icon"].str();
        // Building Ounce2NX itself rewrites the runtime the title holds.
        bool building = task("build-app").running;
        // The install reads the title's file (the Console page's too).
        bool sending = installing(open) || isTitleOf(open, installingFile());
        // A title with the game's files waits for the dump, the shader pack
        // and menu pictures to make again (the step says so).
        bool waiting = (*n.step)["waits"].size() > 0;
        // So does a copy: Windows does not replace a file that is open.
        bool copying = false;
        for (const auto& k : copyKeys(open)) {
            copying = copying || running(k);
        }
        const json::Value& up = titleUpdate(st);
        bool update           = !n.done && up["can"].truthy();
        bool can = !n.busy && !n.blocked && !rebuildBlocked && !building && !sending && !copying &&
                   !running("assets:" + open);
        enable(s.main, can && (update || !waiting));
        enable(s.full, can && !waiting);
        bool made = !up["path"].str().empty(); // the update; once built, only the full title is left
        s.main->setLabel(n.done ? (made ? o2n::ui::tr("gui/release/build_full_title") : o2n::ui::tr("gui/games/build_again"))
                                : update ? o2n::ui::tr("gui/release/build_update")
                                         : o2n::ui::tr("gui/release/build"));
        if (!update) {
            n.hide.insert(s.full);
        }
        if (waiting && !update) {
            n.primary = nullptr;
            n.waiting = true;
        }
        if (building) {
            n.waits = o2n::ui::tr("gui/release/waits_for_the_ounce2nx_build");
        } else if (sending) {
            n.waits = o2n::ui::tr("gui/release/being_installed");
        } else if (copying) {
            n.waits = o2n::ui::tr("gui/release/being_copied");
        }
        if (s.holds) {
            // Until it is built, the module dump NSP takes this choice
            // (unless chosen on its own).
            copying = copying || sending || sendingDump(open) || running(dumpBuildKey(open));
            // The engine's answer (unset local.ini packed is off).
            std::string saved = st["game"]["packed"].truthy() ? "on" : "off";
            s.holds->setChosen(shownChoice(open, "packed", saved) == "on" ? 1 : 0);
            s.holds->setEnabled(!n.busy && !copying);
            enable(s.output, !n.busy && !copying);
        }
        enable(s.choose, !n.busy); // an icon needs no tools
        s.choose->setLabel(icon.empty() ? o2n::ui::tr("gui/release/choose") : o2n::ui::tr("gui/release/change"));
        s.iconRow->setNote(icon.empty() ? o2n::ui::tr("gui/console/none") : "", color::text3());
        showIf(s.picture, !icon.empty());
        enable(s.remove, !n.busy);
        loadIcon(s.icon, icon, s.iconFor);
        if (s.outputRow) {
            s.outputRow->setPath(dirName(st["nsp"].str()), openFolder);
        }
        if (n.done) {
            double size = made ? up["size"].num() : st["nsp_size"].num();
            n.detail    = st["game"]["name"].str(open) + (made ? " Update.nsp" : ".nsp") +
                       (size > 0 ? ", " + sizeText(size) : "");
        }
    }

    // The game's first start, for its modules: build and send the module
    // dump NSP, run the game on the console, fetch what it saved. An engine
    // before 1.19 has no module dump NSP: the game's own title goes from the
    // second line, the first is hidden.
    // Once they are fetched, their folder.
    void fillModules(StepView& s, StepNow& n)
    {
        const json::Value& st = n.st;
        const json::Value* dn = dumpNsp(st);
        CopyState copy        = copyState(st);
        std::string nsp       = st["game"]["name"].str(open) + ".nsp";
        bool noConsole        = needsConnection(st);
        bool card             = cardBusy() || running("assets:" + open);
        bool isNow            = n.isNow;
        bool busy             = n.busy;
        const Task& t         = n.t;
        const std::string& key = n.key;
        for (auto& l : s.lines) {
            showIf(l.row, !n.done);
        }
        showIf(s.lines[0].row, !n.done && dn);
        showIf(s.dumpHoldsRow, !n.done && dn);
        showIf(s.folderRow, n.done);
        enable(s.main, !card && !noConsole);
        // While the game never ran, the actions are on the lines.
        n.primary = nullptr;
        if (n.done) {
            s.folderRow->setPath((*n.step)["detail"].str(), openFolder);
            n.detail = noConsole ? o2n::ui::tr("gui/release/connect_the_console_to_fetch_again") : "";
        } else {
            n.detail = o2n::ui::tr("gui/release/run_the_game_once_on_the_console_to_get_them");
        }
        if (t.ran && t.ok && !busy) {
            if (key == s.task) {
                long long count = (long long)t.result["count"].num();
                n.note = o2n::ui::tr("gui/release/fetched") + std::to_string(count) + (count == 1 ? " module" : " modules");
                if (t.result["removed"].size() > 0) {
                    n.note += o2n::ui::tr("gui/release/deleted_the_module_dump");
                }
            } else if (key == dumpBuildKey(open)) {
                n.note = o2n::ui::tr("gui/release/built");
            } else if (key.rfind("install:", 0) == 0) {
                n.note = installedText(t, n.noteColor);
            } else {
                n.note = copiedText(key, nsp);
            }
        }
        if (n.done) {
            return;
        }
        ListLine& b = s.lines[0];
        ListLine& c = s.lines[1];
        ListLine& r = s.lines[2];
        ListLine& f = s.lines[3];
        // A title with the game's files is installed from this computer
        // into the installer on the console, not copied to the SD card. The
        // module dump NSP has its own choice.
        bool installs = dn ? (*dn)["packed"].truthy() : canInstall(st);
        bool building = busy && key == dumpBuildKey(open);
        bool copying  = busy && (key.rfind("push:", 0) == 0 || key.rfind("install:", 0) == 0);
        bool copied   = false;
        // What the second line sends is built, and the dump is here (a title
        // with the game's files needs none).
        bool ready  = stepDone(st, "nsp") &&
                     (st["game"]["packed"].truthy() || stepDone(st, "dump"));
        bool noDump = false; // the module dump NSP waits for the dump
        bool stale  = copy.stale.size() > 0;
        if (dn) {
            const json::Value& d = *dn;
            bool built = d["done"].truthy();
            // The title tools (Setup), as the title step needs them.
            const json::Value* title = findStep(st, "nsp");
            bool tools     = title && (*title)["needs"].size() > 0;
            bool waitsDump = d["waits"].size() > 0;
            bool appBuild  = task("build-app").running;
            b.row->title->setText(o2n::ui::tr("gui/release/build_the_module_dump"));
            markLine(b, built, isNow && !built);
            std::string bs = built       ? o2n::ui::tr("gui/release/built")
                             : tools     ? o2n::ui::tr("gui/release/setup_needed")
                             : waitsDump ? o2n::ui::tr("gui/release/needs_the_game_files")
                             : appBuild  ? o2n::ui::tr("gui/release/waits_for_the_ounce2nx_build")
                             : d["detail"].str().rfind(o2n::ui::tr("gui/games/not_built"), 0) == 0 ? ""
                             : d["detail"].str().rfind(o2n::ui::tr("gui/release/built_with"), 0) == 0
                                 ? o2n::ui::tr("gui/release/contents_changed")
                                 : o2n::ui::tr("gui/release/changed_2");
            lineState(b, bs, built ? color::ok() : color::text3());
            b.button->setLabel(tools ? o2n::ui::tr("gui/console/open_setup") : o2n::ui::tr("gui/release/build"));
            b.button->setKind(isNow && !built && !waitsDump ? Kind::Primary : Kind::Secondary);
            enable(b.button, tools || (!busy && !waitsDump && !appBuild));
            showIf(b.button, !built && !building);
            // Sent while it is the same file; one of the runtime only with
            // the game's other parts as they are now.
            bool others = d["changed"].size() > 0;
            bool sent   = built && !d["installed"].str().empty();
            std::string saved = st["game"]["local"]["module_dump_packed"].str();
            if (saved.empty()) {
                saved = installs ? "on" : "off"; // as the title
            }
            s.dumpHolds->setChosen(shownChoice(open, "module_dump_packed", saved) == "on" ? 1 : 0);
            // Not while it is built or sent; nor while the title is made or
            // sent (its choice can change this one).
            s.dumpHolds->setEnabled(!busy && !running("nsp:" + open) && !installing(open));
            copied    = sent && !others;
            stale     = sent && others;
            // A copy of the runtime only sends the game's code and data too.
            ready     = built && (installs || stepDone(st, "dump"));
            noDump    = built && !ready;
            c.row->title->setText(installs ? o2n::ui::tr("gui/release/install_it") : o2n::ui::tr("gui/release/copy_it_and_the_game"));
        } else {
            copied = copy.known && copy.game;
            c.row->title->setText(installs ? o2n::ui::tr("gui/release/install_the_title") : o2n::ui::tr("gui/release/copy_the_game"));
        }
        r.row->title->setText(installs ? o2n::ui::tr("gui/release/start_the_game_on_the_console_and_wait_for_done")
                                       : o2n::ui::tr("gui/release/install_and_start_it_on_the_console_wait_for_done"));
        f.row->title->setText(o2n::ui::tr("gui/games/fetch_modules"));
        markLine(c, copied, isNow && ready && !copied);
        markLine(r, false, isNow && copied);
        markLine(f, false, false);
        std::string cs = copied                   ? (installs ? o2n::ui::tr("gui/release/installed") : o2n::ui::tr("gui/games/copied"))
                         : noDump                 ? o2n::ui::tr("gui/release/needs_the_game_files")
                         : !ready                 ? ""
                         : noConsole && !installs ? o2n::ui::tr("gui/release/not_connected")
                         : stale                  ? o2n::ui::tr("gui/release/changed_2")
                                                  : "";
        lineState(c, cs, copied ? color::ok() : color::text3());
        c.button->setLabel(installs && wantsDriver(open, s.id) ? driverWords().install
                           : installs  ? o2n::ui::tr("gui/release/install_over_usb")
                           : noConsole ? o2n::ui::tr("gui/setup/open_console")
                           : copied || stale ? o2n::ui::tr("gui/games/copy_again")
                                             : o2n::ui::tr("gui/release/copy"));
        c.button->setKind(isNow && !copied && ready ? Kind::Primary : Kind::Secondary);
        enable(c.button, ready && ((noConsole && !installs) || (!card && !busy)));
        // The module dump NSP can go again (an install the console said
        // failed); an older engine's copy line hides once all of it is there.
        bool shown = !copying && (dn || !copied || stale || !copy.known);
        showIf(c.button, shown);
        showIf(s.lan, installs && shown);
        enable(s.lan, ready && !card && !busy);
        if (s.mtp) {
            showIf(s.mtp, installs && shown);
            enable(s.mtp, ready && !card && !busy);
        }
        s.lan->tip = hasAddress() ? "" : o2n::ui::tr("gui/release/needs_the_console_s_address");
        // The fetch reads the SD card: the console connection. A title
        // with the game's files installs without it, so it is said here.
        bool fetchSetup = installs && noConsole;
        lineState(f, fetchSetup ? o2n::ui::tr("gui/release/not_connected") : "", color::text3());
        f.button->setLabel(fetchSetup ? o2n::ui::tr("gui/setup/open_console") : o2n::ui::tr("gui/release/fetch"));
        f.button->setKind(isNow && copied ? Kind::Primary : Kind::Secondary);
        enable(f.button, fetchSetup || (!card && !noConsole && !busy && stepDone(st, "dump")));
    }

    void fillShaders(StepView& s, StepNow& n, bool blocked)
    {
        const json::Value& st   = n.st;
        const json::Value& step = *n.step;
        const json::Value& job  = st["job"];
        std::string js          = job["state"].str();
        bool waits              = step["waits"].size() > 0;
        s.main->setLabel(js == "stopped" || js == "failed" ? o2n::ui::tr("gui/games/continue")
                         : n.done                          ? o2n::ui::tr("gui/games/build_again")
                                                           : o2n::ui::tr("gui/release/build"));
        enable(s.main, !n.busy && !blocked && !waits);
        enable(s.choose, !n.busy); // a ready pack needs no tools
        enable(s.work, !n.busy);
        if (n.done) {
            n.detail = ""; // the pack: in its row
        } else if (waits) {
            n.detail = o2n::ui::tr("gui/release/needs_the_modules");
        }
        if (waits) {
            n.primary = nullptr;
            n.waiting = true;
        }
        if (!n.busy && js == "stopped") {
            n.waits = o2n::ui::tr("gui/release/stopped");
        } else if (!n.busy && js == "failed" && !task(s.task).ran) {
            n.detail = o2n::ui::tr("gui/release/the_last_build_failed") + tidy(job["error"].str());
        }
        if (job["skipped"].num() > 0) {
            n.waits = std::to_string((long long)job["skipped"].num()) + o2n::ui::tr("gui/release/shaders_could_not_be_read");
        } else if (job["unsupported"].num() > 0 && n.waits.empty()) {
            n.waits = std::to_string((long long)job["unsupported"].num()) +
                      o2n::ui::tr("gui/release/shaders_not_supported_on_switch_1");
        }
        // The pack in use, else where a new one goes (the work folder, or
        // the shader pack folder of Settings).
        std::string target  = st["pack_target"].str();
        std::string current = st["game"]["local"]["shader_pack"].str();
        s.packRow->setPath(current.empty() ? target : current, openFolder);
        s.workRow->setPath(st["work"].str(), openFolder);
        // Found when the build starts: said after its progress.
        const Task& start = task("shaders:" + open);
        if (start.ok && start.result["low_space"].truthy()) {
            n.warning += o2n::ui::tr("gui/release/little_free_space");
        }
        if (start.ok && start.result["low_memory"].truthy()) {
            n.warning += o2n::ui::tr("gui/release/little_memory");
        }
    }

    // --- Frame generation: its shaders, made from the player's own
    // Lossless.dll (the engine's fg-pack). One file for all games; nothing of
    // it is read before it is chosen here.

    static std::string frameGenState(const json::Value& st)
    {
        std::string is = st["frame_generation"]["state"].str();
        return is == "ready"     ? o2n::ui::tr("gui/setup/ready")
               : is == "stale"   ? o2n::ui::tr("gui/release/outdated")
               : is == "missing" ? o2n::ui::tr("gui/release/not_made")
               : is == "no_dll"  ? o2n::ui::tr("gui/release/not_found")
                                 : o2n::ui::tr("gui/release/optional");
    }

    void addFrameGenRows(StepView& s, const std::string& folder)
    {
        s.task    = "fg-pack";
        s.packRow = stepRow("Lossless.dll");
        s.choose = button(o2n::ui::tr("gui/release/choose"), Kind::Secondary, [folder] {
            pickFile("Lossless.dll", settings().losslessDll, { "Lossless.dll", "*.dll" },
                     [folder](const std::string& p) {
                         if (p.empty()) {
                             return;
                         }
                         settings().losslessDll = p;
                         saveSettings();
                         startTask("fg-pack", { "fg-pack" }, thenRefresh(folder));
                     });
        });
        s.packRow->add(s.choose);
        s.forget = button(o2n::ui::tr("gui/release/stop_using_it"), Kind::Secondary, [folder] {
            settings().losslessDll.clear();
            saveSettings();
            startTask("fg-forget", { "fg-pack", "--forget" }, thenRefresh(folder));
        });
        s.packRow->add(s.forget);
        s.list->addView(s.packRow);
        s.main = addAction(s, o2n::ui::tr("gui/release/make"), [folder] {
            startTask("fg-pack", { "fg-pack" }, thenRefresh(folder));
        });
    }

    void fillFrameGen(StepView& s, StepNow& n)
    {
        const std::string& dll = settings().losslessDll;
        std::string is         = n.st["frame_generation"]["state"].str();
        n.done                 = is == "ready";
        n.failed               = n.failed && !dll.empty() && !n.done;
        n.primary              = is == "missing" || is == "stale" ? s.main : nullptr;
        if (!n.primary) {
            n.hide.insert(s.main);
        }
        s.main->setLabel(is == "stale" ? o2n::ui::tr("gui/release/make_again") : o2n::ui::tr("gui/release/make"));
        s.packRow->setPath(dll, openFolder);
        // Which ones work, beside Choose (protocol 1.25).
        std::string works;
        const json::Value& versions = n.st["frame_generation"]["versions"];
        for (size_t i = 0; i < versions.size(); i++) {
            works += (i == 0 ? "" : i + 1 < versions.size() ? ", " : " and ") + versions[i].str();
        }
        works = works.empty() ? o2n::ui::tr("gui/release/not_chosen") : o2n::ui::tr("gui/release/supported_versions") + works;
        s.packRow->setNote(dll.empty() ? works : "", color::text3());
        showIf(s.forget, !dll.empty());
        for (Button* b : { s.main, s.choose, s.forget }) {
            enable(b, !n.busy && !running("fg-forget"));
        }
        if (n.done) {
            n.detail = n.st["game"]["packed"].truthy() ? o2n::ui::tr("gui/release/goes_into_the_title")
                                                       : o2n::ui::tr("gui/release/goes_with_the_next_copy");
        } else if (is == "stale") {
            n.detail      = o2n::ui::tr("gui/release/made_from_another_file_or_for_another_version");
            n.detailColor = color::warn();
        } else if (is == "missing") {
            n.detail = o2n::ui::tr("gui/release/not_made_yet");
        } else if (is == "no_dll") {
            n.detail      = o2n::ui::tr("gui/release/lossless_dll_is_not_there_any_more");
            n.detailColor = color::warn();
        } else {
            n.detail = o2n::ui::tr("gui/release/optional_needs_lossless_dll_from_lossless_scaling");
        }
    }

    void fillAssets(StepView& s, StepNow& n)
    {
        bool ready = stepDone(n.st, "dump") && !running("nup:" + open);
        n.primary = nullptr;
        enable(s.audit, ready && !n.busy);
        enable(s.main, ready && !n.busy && !cardBusy());
        s.textureSize->setEnabled(ready && !n.busy);
        n.detail = tr("gui/games/assets_help");
        if (!stepDone(n.st, "dump")) {
            n.waits = tr("gui/release/needs_the_game_files");
        }
        n.done = n.t.ran && n.t.ok && !n.busy;
        const json::Value& result = n.t.result;
        if (n.done && result.has("override")) {
            n.note = trf("gui/games/assets_saved", (long long)result["count"].num(),
                         (long long)result["max_size"].num(), result["saved_mib"].num());
        } else if (n.done) {
            n.note = trf("gui/games/assets_report", result["total_mib"].num(),
                         (long long)result["candidate_count"].num(),
                         (long long)result["protected_count"].num(), result["estimated_savings_mib"].num());
        }
    }

    // The movie pack step: the game's movies larger than 1280x720 or faster
    // than 30 fps, re-encoded. The engine checks a pack against the dump
    // (movies-check, protocol 1.13): it runs here by itself once for each
    // pack and dump while the state does not know yet. The step's task is
    // the re-encode.
    void fillMovies(StepView& s, StepNow& n)
    {
        const json::Value& st = n.st;
        const json::Value& mv = st["movies"];
        std::string status    = mv["status"].str();
        std::string pack      = st["game"]["local"]["movie_pack"].str();
        const json::Value& local = st["game"]["local"];
        bool saving = false;
        if (s.movieSize) {
            std::string size = shownChoice(open, "movie_size", local["movie_size"].str());
            std::string fps = shownChoice(open, "movie_fps", local["movie_fps"].str());
            if (size.empty()) {
                size = "1280x720";
            }
            auto pos = std::find(movieSizes().begin(), movieSizes().end(), size);
            s.movieSize->setChosen(pos == movieSizes().end() ? -1 : (int)(pos - movieSizes().begin()));
            s.movieFps->setChosen(fps.empty() || fps == "30" ? 0 : fps == "original" ? 1 : -1);
            bool editable = !n.busy && !running("movies-check:" + open);
            s.movieSize->setEnabled(editable);
            s.movieFps->setEnabled(editable);
            saving = g_wanted.count(open + ":movie_size") || g_wanted.count(open + ":movie_fps");
        }
        // Checked: all in the pack, or none needs it; an engine before the
        // check: a pack chosen.
        n.done = st.has("movies") ? moviesDone(st) : !pack.empty();
        if (n.done) {
            n.primary = nullptr;
        }
        const json::Value* mods = findStep(st, "modules");
        // What the re-encode waits for.
        std::string why = !stepDone(st, "dump")                       ? o2n::ui::tr("gui/release/needs_the_game_files")
                          : mods && (*mods)["status"].str() != "done" ? o2n::ui::tr("gui/release/needs_the_modules")
                                                                      : "";
        if (why.empty() && moviesHeld(st)) {
            why       = moviesLack(st);
            n.blocked = true;
        }
        n.waiting = !why.empty();
        std::string check = "movies-check:" + open;
        const Task& ct    = task(check);
        // The check, once for each pack and dump the state does not know.
        if (why.empty() && !n.busy && !saving) {
            checkMoviesFor(open, st);
        }
        // After a stop the next run keeps the movies already done: it goes
        // on where it stopped.
        // A run the app was closed on (or that stopped earlier) says so in
        // the state: "unfinished".
        bool unfinished = n.stopped || mv["unfinished"].truthy();
        // With pictures, a row for each of the two packs.
        bool both        = s.picsRow != nullptr;
        std::string movies = both ? mv["movies_status"].str() : status;
        bool again       = both ? status == "complete" : !pack.empty() && status != "incomplete";
        std::string verb = both ? o2n::ui::tr("gui/release/convert") : o2n::ui::tr("gui/release/re_encode");
        s.main->setLabel(unfinished ? o2n::ui::tr("gui/games/continue") : again ? verb + " again" : verb);
        enable(s.main, !n.busy && !saving && why.empty() && !running(check));
        s.packRow->setPath(pack, openFolder);
        s.packRow->setNote(!pack.empty()           ? ""
                           : movies == "not_needed" ? o2n::ui::tr("gui/release/not_needed")
                           : movies == "unknown"    ? o2n::ui::tr("gui/release/not_checked_yet")
                                                  : o2n::ui::tr("gui/release/not_made_yet"),
                           color::text3());
        const json::Value& made = st["game"]["movie_pack_made"];
        if (!pack.empty() && made.has("size")) {
            std::string rate = made["fps"].str();
            s.packRow->setNote(trf("gui/games/movie_pack_info", tr("gui/games/pack_made"),
                                   made["size"].str(), rate == "original" ? tr("gui/games/original_fps")
                                                                           : trf("gui/games/fps", rate)));
        }
        showIf(s.packRow, both || status != "not_needed" || !pack.empty());
        if (both) {
            std::string pics = st["game"]["local"]["pictures"].str();
            s.picsRow->setPath(pics, openFolder);
            s.picsRow->setNote(pics.empty() ? o2n::ui::tr("gui/release/not_made_yet") : "", color::text3());
        }
        if (status == "not_needed") {
            n.hide.insert(s.main);
        }
        bool own = &n.t == &task(s.task); // the re-encode's result
        if (!why.empty()) {
            n.detail = why;
        } else if (running(check)) {
            n.detail = o2n::ui::tr("gui/release/checking");
        } else if (status == "unknown" && ct.ran && !ct.ok) {
            n.detail      = o2n::ui::tr("gui/release/check_failed") + tidy(sentence(errorText(ct)));
            n.detailColor = color::bad();
        } else if (status == "missing" || status == "incomplete") {
            n.detail      = mv["text"].str();
            n.detailColor = color::warn();
        } else if (status == "no_file") {
            n.detail      = mv["text"].str();
            n.detailColor = color::bad();
        } else if (status == "not_needed" || status == "complete") {
            n.detail = mv["text"].str();
        } else if (own && n.t.ran && n.t.ok && !both && n.t.result["count"].num() == 0) {
            n.detail = o2n::ui::tr("gui/release/no_movie_needs_re_encoding");
        }
        // The DLC's movies, which the pack does not hold.
        warn(s, mv["dlc_text"].str());
    }

    // The copy step's list: each part and whether the card has it as here.
    void fillParts(StepView& s, const json::Value& st)
    {
        const json::Value& parts = st["copy"]["parts"];
        std::string ids;
        for (size_t i = 0; i < parts.size(); i++) {
            ids += parts[i]["id"].str() + ",";
        }
        if (ids != s.partsFor) {
            s.partsFor = ids;
            clear(s.parts);
            s.partLines.clear();
            for (size_t i = 0; i < parts.size(); i++) {
                s.partLines.push_back(listLine(parts[i]["title"].str()));
                s.parts->addView(s.partLines.back().row);
            }
        }
        for (size_t i = 0; i < parts.size() && i < s.partLines.size(); i++) {
            ListLine& l      = s.partLines[i];
            std::string stat = parts[i]["status"].str();
            std::string id   = parts[i]["id"].str();
            std::string say;
            NVGcolor c = color::text3();
            std::string way = parts[i]["installed"].str();
            if (stat == "copied" && (way == "usb" || way == "lan")) {
                // Installed from this computer (protocol 1.18).
                say = std::string(o2n::ui::tr("gui/release/installed_2")) +
                      whenText(parts[i]["time"].num());
                l.row->setMark(glyph::CHECK, color::ok());
            } else if (stat == "copied") {
                say = o2n::ui::tr("gui/release/copied") + whenText(parts[i]["time"].num());
                l.row->setMark(glyph::CHECK, color::ok());
            } else if (stat == "changed" || stat == "removed") {
                bool inst = way == "usb" || way == "lan";
                say = stat == "changed" ? (inst ? o2n::ui::tr("gui/release/changed_install_again") : o2n::ui::tr("gui/release/changed_2")) : o2n::ui::tr("gui/release/removed");
                c    = color::warn();
                l.row->setMark(glyph::WARN, color::warn());
            } else if (stat == "pc" && canInstall(st)) {
                // A title with the game's files only installs.
                say = o2n::ui::tr("gui/setup/not_installed");
                l.row->setMark(glyph::TODO, color::text3());
            } else if (stat == "pc") {
                // 4 GiB or more: not for the SD card.
                say = o2n::ui::tr("gui/release/install_from_pc");
                c   = color::text2();
                l.row->setMark(glyph::DOWNLOAD, color::text2());
            } else {
                bool dumpSet = !st["game"]["local"]["exefs"].str().empty();
                say = stat == "never" && canInstall(st) ? o2n::ui::tr("gui/setup/not_installed")
                       : stat == "never" ? o2n::ui::tr("gui/release/not_copied")
                       : id == "title"   ? o2n::ui::tr("gui/release/not_built")
                       : id == "ini"     ? o2n::ui::tr("gui/release/profile_unreadable")
                       : !dumpSet        ? o2n::ui::tr("gui/release/no_dump")
                       : id == "dlc"     ? o2n::ui::tr("gui/release/dlc_not_found")
                                         : o2n::ui::tr("gui/games/dump_missing");
                l.row->setMark(glyph::TODO, color::text3());
            }
            l.row->title->setTextColor(stat == "missing" ? color::text2() : color::text());
            lineState(l, say, c);
        }
        showIf(s.parts, parts.size() > 0);
    }
};

} // namespace

brls::View* makeGamesTab()
{
    return new GamesTab();
}

void gamesShowList()
{
    if (g_live) {
        g_live->showList();
    }
}

void gamesChanged()
{
    if (g_live) {
        g_live->listChanged();
    }
}

void gamesForget()
{
    g_shown.clear();
    gamesShowList();
}
} // namespace o2n::gui
