#include "i18n.hpp"
// Check files: a game's files against the lists of its last copy from the
// PC, and the checks that need no list (o2n/filecheck.h). The check runs on
// a thread of its own under a dialog with its progress and Cancel; the
// result opens as a page. Every exit of the app (+, B at the top, HOME)
// goes through borealis's exit event first: stopFileCheck there stops the
// thread and waits for it, so no check outlives the app. Inside a packed
// title that matters most: the title starts again right after the app.
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "games.hpp"
#include "kit.hpp"
#include "screens.hpp"

extern "C" {
#include "o2n/filecheck.h"
}

namespace o2n::ui
{
namespace
{
struct CheckJob
{
    // Set before the thread starts, read by it.
    std::string files, card, titlePacked;
    O2nFilesCheck in{};
    std::unique_ptr<O2nFilesResult> result;
    // The thread's answer, read once it finished.
    int rc = 0;
    char err[160] = "";
    // Shared while it runs.
    std::atomic<bool> cancel{false};
    std::atomic<bool> finished{false};
    std::atomic<uint64_t> done{0}, total{0};
    // The check's own thread's: the file it reads.
    std::string path;
    // The UI thread's.
    std::string folder;
    bool packed = false;
    bool own = false;     // the app runs inside this packed game's title
    bool mounted = false; // the title's files are open
    uint32_t mountRc = 0;
    brls::Dialog* dialog = nullptr;
    brls::Label *head = nullptr, *sizes = nullptr;
    ProgressBar* bar = nullptr;
};

std::shared_ptr<CheckJob> g_job;
std::thread g_thread;

std::string plural(uint64_t n, const char* one, const char* many)
{
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

bool progress(void* ctx, uint64_t done, uint64_t total, const char* path)
{
    auto j = static_cast<CheckJob*>(ctx);
    j->done = done;
    j->total = total;
    if (j->path != path) {
        j->path = path;
        if (path[0]) {
            o2n_ui_check_pause();
        }
    }
    return !j->cancel;
}

void closeTitle(CheckJob& j)
{
    if (j.mounted) {
        o2n_ui_title_unmount();
        j.mounted = false;
    }
}

void showResult(std::shared_ptr<CheckJob> j);

// On the UI thread, once the thread posted its end.
void finish(std::shared_ptr<CheckJob> j)
{
    if (j == g_job && g_thread.joinable()) {
        g_thread.join(); // it has returned or is about to
    }
    closeTitle(*j);
    brls::Dialog* d = j->dialog;
    j->dialog = nullptr;
    d->close([j] {
        if (j->rc != 0) {
            alert(o2n::ui::tr("o2n/release/couldn_t_check_the_files"), asSentence(j->err) + ".");
        } else if (j->result->cancelled) {
            toast(o2n::ui::tr("o2n/release/check_stopped"));
        } else {
            showResult(j);
        }
    });
}

void work(std::shared_ptr<CheckJob> j)
{
    j->rc = o2n_files_check(&j->in, j->result.get(), j->err, sizeof(j->err));
    j->finished = true;
    brls::sync([j] { finish(j); });
}

// The progress, every 200 ms while the check runs (delays run on the UI
// thread: the dialog is still open while `finished` is false).
void tick(std::shared_ptr<CheckJob> j)
{
    brls::delay(200, [j] {
        if (j->finished || !j->dialog) {
            return;
        }
        uint64_t done = j->done, total = j->total;
        if (total) {
            j->sizes->setText(sizeText(done) + " of " + sizeText(total));
            j->bar->set((float)((double)done / (double)total));
        }
        tick(j);
    });
}

// Only asks the check to stop: the dialog closes when the thread has ended,
// never under it.
void stop(std::shared_ptr<CheckJob> j)
{
    if (!j->cancel) {
        j->cancel = true;
        j->head->setText(o2n::ui::tr("o2n/release/stopping"));
    }
}

void openProgress(std::shared_ptr<CheckJob> j)
{
    auto box = column();
    j->head = text(o2n::ui::tr("o2n/release/checking_files"), 24);
    j->head->setHorizontalAlign(brls::HorizontalAlign::CENTER);
    box->addView(j->head);
    j->bar = new ProgressBar();
    j->bar->setMarginTop(24);
    box->addView(j->bar);
    j->sizes = text(" ", 18, color::secondary());
    j->sizes->setHorizontalAlign(brls::HorizontalAlign::CENTER);
    j->sizes->setMarginTop(16);
    box->addView(j->sizes);
    j->dialog = workDialog(box, o2n::ui::tr("o2n/release/cancel"), [j] { stop(j); });
    j->dialog->open();
}

// --- The result ----------------------------------------------------------------

std::string what(const O2nFilesProblem& p)
{
    switch (p.kind) {
    case O2N_FILES_MISSING:
        return o2n::ui::tr("o2n/release/missing");
    case O2N_FILES_SIZE:
    case O2N_FILES_DIFFERS:
        return o2n::ui::tr("o2n/release/damaged"); // not what the copy sent
    case O2N_FILES_BAD:
    case O2N_FILES_LIST_BAD:
        return o2n::ui::tr("o2n/release/invalid"); // fails a check of its own content
    case O2N_FILES_UNREADABLE:
        return o2n::ui::tr("o2n/release/unreadable");
    case O2N_FILES_NOT_CHECKED:
        return o2n::ui::tr("o2n/release/not_checked");
    }
    return "";
}

// More about a problem, where that says something its name does not.
std::string details(const O2nFilesProblem& p)
{
    if (p.kind == O2N_FILES_NOT_CHECKED) {
        return o2n::ui::tr("o2n/release/not_enough_memory");
    }
    if (p.kind != O2N_FILES_SIZE) {
        return asSentence(p.why);
    }
    std::string is = sizeText(p.size), was = sizeText(p.expect);
    if (is == was) {
        is = o2n::ui::trf("o2n/release/bytes_count", p.size);
        was = o2n::ui::trf("o2n/release/bytes_count", p.expect);
    }
    return o2n::ui::trf("o2n/release/size_should_be", is, was);
}

// A path from the game's folder on one line: folders at its start give way
// to the file's name.
std::string fitPath(const std::string& path, float size, float width)
{
    std::string shown = path;
    for (size_t at = 0; fit(shown, size, width) != shown;) {
        at = path.find('/', at);
        if (at == std::string::npos) {
            return fit(shown, size, width);
        }
        shown = "\u2026" + path.substr(at++);
    }
    return shown;
}

class ResultPage : public Pane
{
  public:
    explicit ResultPage(std::shared_ptr<CheckJob> job) : j(job)
    {
        const O2nFilesResult& r = *j->result;
        uint32_t found = r.count + r.more;
        // A packed game whose title's files were not opened: its card files only.
        bool cardOnly = j->packed && j->files.empty();
        // Every file could be compared with a list.
        bool all = r.units && r.listed_units == r.units && !r.unlisted;
        std::string closed;
        if (cardOnly && j->own) {
            char code[24];
            std::snprintf(code, sizeof(code), "0x%x", (unsigned)j->mountRc);
            closed = o2n::ui::trf("o2n/release/open_title_failed", code);
        }
        std::string partly = !closed.empty() ? o2n::ui::trf("o2n/release/card_only_suffix", closed)
                             : cardOnly      ? o2n::ui::tr("o2n/release/only_the_sd_card_was_checked")
                             : !all          ? o2n::ui::tr("o2n/release/only_some_files_could_be_checked")
                                             : "";
        if (!found) {
            addResult(o2n::ui::tr("o2n/release/no_problems_found"), all || cardOnly ? color::good() : color::text(),
                      !closed.empty() ? partly
                      : cardOnly      ? o2n::ui::trf("o2n/release/start_screen_tip", partly)
                      : !all          ? o2n::ui::trf("o2n/release/copy_all_tip", partly)
                                      : o2n::ui::trf("o2n/release/files_checked", r.files_hashed,
                                                     sizeText(r.bytes_read)));
            return;
        }
        // Not damaged as the list has it, so Remove damaged files leaves them,
        // but a copy may pass over them too: their size can be right.
        uint32_t inTitle = 0, kept = 0;
        std::vector<std::string> damaged;
        for (uint32_t k = 0; k < r.count; k++) {
            const O2nFilesProblem& p = r.problem[k];
            inTitle += p.title;
            kept += !p.title && (p.kind == O2N_FILES_BAD || p.kind == O2N_FILES_UNREADABLE);
            if (!p.title && o2n_files_damaged(&p)) {
                damaged.push_back(p.path);
            }
        }
        addResult(o2n::ui::trf("o2n/release/problems_found", found), color::bad(),
                  j->packed ? packedAdvice(inTitle)
                  : damaged.empty()
                      ? o2n::ui::tr("o2n/release/copy_again")
                      : o2n::ui::tr("o2n/release/remove_the_damaged_files_then_copy_everything_again_wi"));
        bool both = inTitle && inTitle < r.count;
        for (bool title : {true, false}) {
            if (both) {
                group(title ? o2n::ui::tr("o2n/release/in_the_installed_title") : o2n::ui::tr("o2n/remove/on_card"));
            }
            addProblems(title);
        }
        if (found > listed) {
            addText(o2n::ui::tr("o2n/release/and") + std::to_string(found - listed) + " more");
        }
        if (!j->packed && kept) {
            addText(o2n::ui::tr("o2n/release/if_a_problem_stays_use_remove_files_on_that_part_then"));
        }
        if (!partly.empty()) {
            addText(partly);
        }
        // A copy keeps a file of the right size: a damaged one goes first.
        if (!j->packed && !damaged.empty()) {
            group("");
            auto b = new Row(o2n::ui::tr("o2n/release/remove_damaged_files"), Row::Kind::Danger);
            b->onPress([this, damaged] {
                auto job = j;
                confirm(o2n::ui::tr("o2n/release/remove") + plural(damaged.size(), o2n::ui::tr("o2n/release/damaged_file").c_str(), o2n::ui::tr("o2n/release/damaged_files").c_str()) + "?",
                        dialogList("", damaged), o2n::ui::tr("o2n/remove/confirm_btn"), [job] { removeDamaged(job); }, true);
            });
            add(b);
        }
    }

  private:
    // More than this is nothing to page through: what to do comes after it.
    static constexpr uint32_t SHOWN = 30;

    std::shared_ptr<CheckJob> j;
    uint32_t listed = 0;

    void addProblems(bool inTitle)
    {
        const O2nFilesResult& r = *j->result;
        for (uint32_t k = 0; k < r.count && listed < SHOWN; k++) {
            const O2nFilesProblem& p = r.problem[k];
            if (p.title != inTitle) {
                continue;
            }
            auto row = new Row(fitPath(p.path, 20, 960), Row::Kind::Setting);
            row->setValue(what(p));
            row->setHelp(details(p));
            add(row);
            listed++;
        }
    }

    // A packed game's data is in its title, which only an installation
    // changes. The title puts game.ini and packed.ini on the card when either
    // is missing or packed.ini is another pack's; a game.ini there that does
    // not load stays.
    std::string packedAdvice(uint32_t inTitle)
    {
        const O2nFilesResult& r = *j->result;
        bool iniBad = false, packedOk = true;
        for (uint32_t k = 0; k < r.count; k++) {
            const O2nFilesProblem& p = r.problem[k];
            if (!p.title) {
                iniBad |= std::string(p.path) == "game.ini" && p.kind == O2N_FILES_BAD;
                packedOk &= std::string(p.path) != "packed.ini";
            }
        }
        bool reset = iniBad && packedOk;
        if (inTitle == r.count) {
            return o2n::ui::tr("o2n/release/install_the_game_again");
        }
        if (inTitle || r.more) {
            return reset ? o2n::ui::tr("o2n/release/install_the_game_again_use_remove_all_then_start_the_g")
                         : o2n::ui::tr("o2n/release/install_the_game_again_then_start_it_once");
        }
        return reset ? o2n::ui::tr("o2n/release/use_remove_all_then_start_the_game") : o2n::ui::tr("o2n/release/start_the_game_once");
    }

    static void removeDamaged(std::shared_ptr<CheckJob> j)
    {
        uint32_t removed = 0;
        char err[200] = "";
        bool ok = o2n_files_remove_damaged(j->files.c_str(), j->result.get(), &removed, err,
                                           sizeof(err)) == 0;
        // Back to the game's screen: what this one showed is out of date. On
        // the next frame: this runs while the question's dialog is still
        // being closed.
        brls::sync([ok, removed, folder = j->folder] {
            brls::Application::popActivity(brls::TransitionAnimation::FADE, [ok, removed, folder] {
                reloadGame(folder, categoryFiles(), o2n::ui::tr("o2n/release/check_files")); // what is missing now
                if (ok) {
                    alert(o2n::ui::trf("o2n/release/files_removed", removed),
                          o2n::ui::tr("o2n/release/copy_again"));
                } else {
                    alert(o2n::ui::tr("o2n/release/couldn_t_remove_every_damaged_file"),
                          o2n::ui::tr("o2n/release/check_the_files_again_to_see_what_is_left"));
                }
            });
        });
    }
};

void showResult(std::shared_ptr<CheckJob> j)
{
    openGamePage(gameIndex(j->folder), o2n::ui::tr("o2n/release/check_files"), new ResultPage(j));
}
}

void startCheck(int index)
{
    if (g_job && !g_job->finished) {
        return; // one at a time
    }
    if (g_thread.joinable()) {
        g_thread.join();
    }
    Game& g = games()[index];
    auto j = std::make_shared<CheckJob>();
    j->folder = g.folder;
    j->packed = g.packed;
    j->result.reset(new (std::nothrow) O2nFilesResult);
    if (!j->result) {
        alert(o2n::ui::tr("o2n/release/not_enough_memory_to_check_the_files"), o2n::ui::tr("o2n/release/close_the_app_then_try_again"));
        return;
    }
    if (g.packed) {
        // A packed game's own files can be opened only from inside its
        // title; elsewhere only its files on the card are checked.
        j->card = g.dir();
        j->own = startedByTitle() && titleGame() == index;
        if (j->own) {
            char root[512] = ""; // the desktop build's stand-in folder can be long
            j->mountRc = o2n_ui_title_mount(g.hasInfo ? g.info->title_id : 0, true, root,
                                            sizeof(root));
            if (j->mountRc == 0) {
                j->mounted = true;
                j->files = std::string(root) + "/game";
                j->titlePacked = std::string(root) + "/" + "packed.ini";
            } else {
                brls::Logger::error("file check: the title's files did not open (0x{:x})",
                                    j->mountRc);
            }
        }
    } else {
        j->files = g.dir();
    }
    j->in.files = j->files.empty() ? nullptr : j->files.c_str();
    j->in.card = j->card.empty() ? nullptr : j->card.c_str();
    j->in.title_packed = j->titlePacked.empty() ? nullptr : j->titlePacked.c_str();
    j->in.progress = progress;
    j->in.ctx = j.get();
    openProgress(j);
    try {
        g_thread = std::thread(work, j);
    } catch (...) {
        closeTitle(*j);
        brls::Dialog* d = j->dialog;
        j->dialog = nullptr;
        d->close([] { alert(o2n::ui::tr("o2n/release/couldn_t_start_the_check"), o2n::ui::tr("o2n/release/close_the_app_then_try_again")); });
        return;
    }
    g_job = j;
    tick(j);
}

void stopFileCheck()
{
    if (g_job) {
        g_job->cancel = true;
    }
    if (g_thread.joinable()) {
        brls::Logger::info("file check: stopping it before the app exits");
        g_thread.join();
        brls::Logger::info("file check: stopped");
    }
    if (g_job) {
        closeTitle(*g_job);
    }
}
}
