// Update title: brings installed titles from an older Ounce2NX to this
// version, without the computer. The update of each is made from the title
// itself (o2n/title_update.h), opened with the player's prod.keys
// (keys_page.cpp), and installed like any NSP.
#include <atomic>
#include <cstdio>
#include <memory>
#include <thread>

#include "i18n.hpp"
#include "games.hpp"
#include "install.h"
#include "kit.hpp"
#include "screens.hpp"

namespace o2n::ui
{
namespace
{
// Making the update takes this part of the bar, installing it the rest.
constexpr float MAKING = 0.4f;

struct Title
{
    std::string name;
    uint64_t tid;
    bool patches; // it gets the app's
    std::string what, todo; // why it was not updated
};

struct Job
{
    std::atomic<bool> cancel{false}, installing{false};
    std::atomic<uint64_t> done{0}, total{0};
    std::atomic<size_t> at{0}; // the title it is at
    std::vector<Title> titles;
    O2nKeyset keys;
    // The worker's until the end.
    size_t updated = 0;
    bool stopped = false;
    // The UI thread's.
    std::string folder; // of the game whose Files page is open, or ""
    size_t shown = (size_t)-1; // the title the dialog names
    brls::Dialog* dialog = nullptr;
    brls::Label *head = nullptr, *line = nullptr;
    ProgressBar* bar = nullptr;
};
using Jobbed = std::shared_ptr<Job>;

Jobbed g_job; // the one that runs
std::thread g_thread;

// --- The progress --------------------------------------------------------------

void show(Jobbed j)
{
    size_t at = j->at;
    uint64_t done = j->done, total = j->total;
    bool installing = j->installing;
    if (at != j->shown && !j->cancel) {
        j->shown = at;
        j->head->setText(fit(trf("o2n/update/updating_title", j->titles[at].name), 24, 560));
    }
    float part = total ? (float)((double)done / (double)total) : 0;
    j->bar->set(installing ? MAKING + (1 - MAKING) * part : MAKING * part);
    std::string t = installing && total ? trf("o2n/update/progress", sizeText(done), sizeText(total)) : tr("o2n/update/preparing");
    if (j->titles.size() > 1) {
        t = trf("o2n/update/title_progress", at + 1, j->titles.size(), t);
    }
    j->line->setText(t);
}

void tick(Jobbed j)
{
    brls::delay(100, [j] {
        if (j->dialog) {
            show(j);
            tick(j);
        }
    });
}

void openProgress(Jobbed j)
{
    auto box = column();
    j->head = text(" ", 24);
    j->head->setHorizontalAlign(brls::HorizontalAlign::CENTER);
    box->addView(j->head);
    j->bar = new ProgressBar();
    j->bar->setMarginTop(24);
    box->addView(j->bar);
    j->line = text(" ", 18, color::secondary());
    j->line->setHorizontalAlign(brls::HorizontalAlign::CENTER);
    j->line->setMarginTop(16);
    box->addView(j->line);
    show(j);
    j->dialog = workDialog(box, tr("o2n/release/cancel"), [j] {
        if (!j->cancel) {
            j->cancel = true;
            j->head->setText(tr("o2n/release/stopping"));
        }
    });
    j->dialog->open();
    tick(j);
}

void showEnd(Jobbed j)
{
    std::vector<std::string> failed;
    const Title* first = nullptr;
    for (const Title& t : j->titles) {
        if (!t.what.empty()) {
            failed.push_back(t.name);
            first = first ? first : &t;
        }
    }
    if (failed.size() > 1) {
        alert(trf("o2n/update/titles_failed", failed.size()),
              dialogList("", failed));
    } else if (first && j->titles.size() > 1) {
        alert(question("", trf("o2n/update/title_failed", first->name), ""), first->what);
    } else if (first) {
        alert(first->what, first->todo);
    } else if (j->stopped) {
        toast(tr("o2n/update/update_cancelled"));
    } else if (j->titles.size() > 1) {
        toast(trf("o2n/update/titles_updated", j->updated));
    } else if (!j->folder.empty()) {
        toast(tr("o2n/update/title_updated")); // under the game's name
    } else {
        toast(fit(trf("o2n/update/named_updated", j->titles[0].name), 20, 600));
    }
}

void ended(Jobbed j)
{
    g_job = nullptr;
    brls::Dialog* d = j->dialog;
    j->dialog = nullptr;
    d->close([j] {
        if (j->folder.empty()) {
            refreshHome();
        } else {
            reloadGame(j->folder, CATEGORY_FILES, j->updated ? ROW_CHECK_FILES : ROW_UPDATE_TITLE);
        }
        showEnd(j);
    });
}

// --- The thread ----------------------------------------------------------------

bool go(void* ctx, uint64_t done, uint64_t total)
{
    auto j = static_cast<Job*>(ctx);
    j->done = done;
    j->total = total;
    return !j->cancel;
}

void words(O2nTupEnd end, Title& t)
{
    const char *what, *todo;
    o2n_tup_words(end, &what, &todo);
    t.what = trModel(what);
    t.todo = trModel(todo);
}

void update(Jobbed j, Title& t, const O2nNspTarget& target)
{
    char why[160] = "";
    O2nNspSource src;
    j->installing = false;
    O2nTupEnd made = o2n_ui_title_update(t.tid, t.patches, &j->keys, appFile().c_str(), go,
                                         j.get(), &src, why, sizeof(why));
    if (made == O2N_TUP_STOPPED) {
        j->stopped = true;
    } else if (made) {
        words(made, t);
        brls::Logger::error("title update {:016x}: {}", t.tid, why);
    } else {
        O2nNspEnd end;
        j->done = j->total = 0;
        j->installing = true;
        o2n_nsp_install(&src, &target, go, j.get(), &end);
        if (end.kind == O2N_NSP_OK) {
            enterTitle(end.title_id);
            j->updated++;
        } else if (end.kind == O2N_NSP_STOPPED) {
            j->stopped = true;
        } else {
            brls::Logger::error("title update {:016x}: {}", t.tid, end.why);
            if (end.kind == O2N_NSP_FULL || end.kind == O2N_NSP_RUNS ||
                end.kind == O2N_NSP_CONSOLE) {
                char what[128], todo[128];
                o2n_nsp_words(&end, what, sizeof(what), todo, sizeof(todo));
                t.what = trModel(what);
                t.todo = trModel(todo);
            } else { // the rest is about an NSP; the player has none
                words(O2N_TUP_CONSOLE, t);
            }
        }
    }
    o2n_ui_title_update_close();
}

void work(Jobbed j)
{
    O2nNspTarget target{};
    o2n_ui_stay_awake(true);
    uint32_t rc = o2n_ui_install_open(&target);
    for (size_t k = 0; k < j->titles.size() && !j->cancel; k++) {
        if (rc) {
            j->titles[k].what = trf("o2n/update/sd_refused", (unsigned)rc);
            j->titles[k].todo = tr("o2n/release/restart_the_console_then_try_again");
            continue;
        }
        j->done = j->total = 0;
        j->at = k;
        update(j, j->titles[k], target);
    }
    if (!rc) {
        o2n_ui_install_close();
    }
    o2n_ui_stay_awake(false);
    brls::sync([j] {
        if (g_thread.joinable()) {
            g_thread.join();
        }
        ended(j);
    });
}

void start(const std::vector<int>& which, const std::string& folder)
{
    if (g_job || which.empty()) {
        return;
    }
    auto j = std::make_shared<Job>();
    if (!loadKeys(j->keys)) {
        chooseKeys([which, folder] { start(which, folder); });
        return;
    }
    stopInstall();
    j->folder = folder;
    for (int k : which) {
        const Game& g = games()[k];
        j->titles.push_back({ g.displayName(), g.info->title_id, g.patches, "", "" });
    }
    openProgress(j);
    g_job = j;
    try {
        g_thread = std::thread(work, j);
    } catch (...) {
        for (Title& t : j->titles) {
            words(O2N_TUP_MEMORY, t);
        }
        ended(j);
    }
}
}

bool canUpdateTitles()
{
    return !startedByTitle();
}

std::vector<int> oldTitles()
{
    std::vector<int> v;
    for (size_t k = 0; canUpdateTitles() && k < games().size(); k++) {
        if (games()[k].installed == 1 && games()[k].old) {
            v.push_back((int)k);
        }
    }
    return v;
}

void updateTitle(int index)
{
    start({ index }, games()[index].folder);
}

void updateTitles(const std::string& before)
{
    std::vector<int> old = oldTitles();
    std::vector<std::string> names;
    for (int k : old) {
        names.push_back(games()[k].displayName());
    }
    if (old.empty()) {
        return;
    }
    std::string ask = before.empty() && old.size() == 1
                          ? question("", trf("o2n/update/confirm_title", names[0]), "")
                          : before + (old.size() == 1 ? tr("o2n/update/confirm_one_more")
                                                      : trf("o2n/update/confirm_titles", old.size()));
    confirm(ask, before.empty() && old.size() == 1 ? "" : dialogList("", names), tr("o2n/update/update_button"),
            [] { start(oldTitles(), ""); });
}

void stopTitleUpdate()
{
    if (g_job) {
        g_job->cancel = true;
    }
    if (g_thread.joinable()) {
        g_thread.join();
    }
}
}
