#include "i18n.hpp"
// Install a title: NSPs from Ounce2NX on the computer (or another program
// that sends to an installer), over the cable or the network, whichever comes
// first, and those in install/ on the SD card. What an install does, and what
// happens to the version installed before, is o2n/nsp_install.h.
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include "game_icon.hpp"
#include "games.hpp"
#include "install.h"
#include "kit.hpp"
#include "o2n/packed.h"
#include "screens.hpp"
#include "usb.h"

namespace o2n::ui
{
namespace
{
struct Station
{
    std::atomic<bool> leave{false};   // the page closes
    std::atomic<bool> cancel{false};  // this install stops
    std::atomic<bool> running{false}; // an install runs
    std::atomic<bool> connected{false};
    std::atomic<uint64_t> done{0}, total{0};
    std::mutex lock; // for the two below
    std::string file; // on the SD card, to install next
    std::string address;
    bool usb = false, lan = false; // open; set before the thread starts
    O2nMtpPort port{};
    O2nNspTarget target{};
    O2nLink usbLink{}, lanLink{};
    // The UI thread's.
    bool shown = true; // the page is there
    brls::Dialog* dialog = nullptr;
    brls::Label *head = nullptr, *sizes = nullptr;
    ProgressBar* bar = nullptr;
    std::map<std::string, Row*> rows; // of the NSPs on the SD card, by path
    std::chrono::steady_clock::time_point began;
};
using Stationed = std::shared_ptr<Station>;

Stationed g_station;
std::thread g_thread;

// --- The progress --------------------------------------------------------------

void tick(Stationed s)
{
    brls::delay(200, [s] {
        if (!s->dialog) {
            return;
        }
        uint64_t done = s->done, total = s->total;
        if (total) {
            std::string t = sizeText(done) + " of " + sizeText(total);
            double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                                        s->began).count();
            if (secs > 5 && done && done < total) {
                int left = (int)(secs * (double)(total - done) / (double)done / 60) + 1;
                t += ", " + std::to_string(left) + o2n::ui::tr("o2n/release/min_left");
            }
            s->sizes->setText(t);
            s->bar->set((float)((double)done / (double)total));
        }
        tick(s);
    });
}

void openProgress(Stationed s, const std::string& title)
{
    auto box = column();
    s->head = text(fitName(o2n::ui::tr("o2n/release/installing"), title, "", 24, 560), 24);
    s->head->setHorizontalAlign(brls::HorizontalAlign::CENTER);
    box->addView(s->head);
    s->bar = new ProgressBar();
    s->bar->setMarginTop(24);
    box->addView(s->bar);
    s->sizes = text(" ", 18, color::secondary());
    s->sizes->setHorizontalAlign(brls::HorizontalAlign::CENTER);
    s->sizes->setMarginTop(16);
    box->addView(s->sizes);
    s->began = std::chrono::steady_clock::now();
    s->dialog = workDialog(box, o2n::ui::tr("o2n/release/cancel"), [s] {
        if (!s->cancel) {
            s->cancel = true;
            s->head->setText(o2n::ui::tr("o2n/release/stopping"));
        }
    });
    s->dialog->open();
    tick(s);
}

void showEnd(Stationed s, const std::string& title, const O2nNspEnd& end, const std::string& file)
{
    char what[128], todo[128];
    o2n_nsp_words(&end, what, sizeof(what), todo, sizeof(todo));
    std::string whatTr = trModel(what), todoTr = trModel(todo);
    if (end.kind != O2N_NSP_OK) {
        if (end.kind == O2N_NSP_STOPPED && !end.old_gone) {
            toast(whatTr);
        } else {
            alert(whatTr, todoTr);
        }
        return;
    }
    std::string done = question("", title, " " + o2n::ui::tr("o2n/release/nsp_installed"));
    if (file.empty()) {
        alert(done, todoTr);
        return;
    }
    confirm(done, o2n::ui::tr("o2n/release/the_nsp_on_the_sd_card_is_no_longer_needed"), o2n::ui::tr("o2n/release/delete_nsp"), [s, file] {
        if (unlink(file.c_str())) {
            toast(o2n::ui::tr("o2n/release/couldn_t_delete_the_nsp"));
            return;
        }
        toast(o2n::ui::tr("o2n/release/nsp_deleted"));
        if (s->shown) {
            s->rows[file]->setLocked(o2n::ui::tr("o2n/release/deleted"));
        }
    });
}

// --- The thread ----------------------------------------------------------------

bool go(void* ctx, uint64_t done, uint64_t total)
{
    auto s = static_cast<Station*>(ctx);
    s->done = done;
    s->total = total;
    return !s->cancel && !s->leave;
}

bool stopped(void* ctx)
{
    auto s = static_cast<Station*>(ctx);
    return s->cancel || s->leave;
}

// The games list has a title that holds its game from now on, not only after
// its first start. That does the same, so a failure is only logged.
void enter(uint64_t tid)
{
    char dir[512] = "", err[512] = ""; // the desktop build's stand-in folder can be long
    O2nPacked p;
    struct stat st;
    uint32_t rc = o2n_ui_entry_open(tid, dir, sizeof(dir));
    if (rc) {
        brls::Logger::error("install: the title's entry did not open (0x{:x})", rc);
        return;
    }
    if (stat((std::string(dir) + "/" + O2N_PACKED_NAME).c_str(), &st) == 0 &&
        o2n_packed_enter(dir, root().c_str(), &p, err, sizeof(err)) != 0) {
        brls::Logger::error("install: the title's entry: {}", err);
    }
    o2n_ui_entry_close();
}

O2nNspEnd install(Stationed s, const O2nNspSource& src, const std::string& file)
{
    char name[256];
    o2n_nsp_title(src.name, name, sizeof(name));
    std::string title = name;
    s->done = s->total = 0;
    s->running = true;
    o2n_ui_stay_awake(true);
    brls::sync([s, title] {
        if (s->shown) {
            openProgress(s, title);
        }
    });
    O2nNspEnd end;
    if (o2n_nsp_install(&src, &s->target, go, s.get(), &end) == O2N_NSP_OK) {
        enter(end.title_id);
    }
    o2n_ui_stay_awake(false);
    brls::sync([s, title, end, file] {
        brls::Dialog* d = s->dialog;
        s->dialog = nullptr;
        s->cancel = false;
        if (!d) {
            s->running = false;
            return;
        }
        // The next install waits until the result is up: closing a dialog
        // takes away the one on top, so a progress under a result would stay
        // for good.
        d->close([s, title, end, file] {
            showEnd(s, title, end, file);
            s->running = false;
        });
    });
    return end;
}

// Waits until the UI has shown how the last install ended.
void settle(Stationed s)
{
    while (s->running && !s->leave) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

bool approve(Stationed s, const O2nLink& l, const char* name)
{
    auto answer = std::make_shared<std::atomic<int>>(0);
    std::string title = name;
    std::string detail = std::string(l.peer_name) + "\n" + std::string(l.pairing, 8);
    brls::sync([s, answer, title, detail] {
        if (!s->shown || s->leave) {
            *answer = -1;
            return;
        }
        auto box = column();
        box->setPadding(44, 40, 44, 40);
        box->addView(text(o2n::ui::tr("o2n/release/confirm_install"), 24));
        box->addView(text(fit(title, 20, 560), 20));
        box->addView(text(o2n::ui::tr("o2n/release/compare_pairing"), 18));
        box->addView(text(detail, 18));
        auto d = new brls::Dialog(box);
        d->setCancelable(false);
        d->addButton(o2n::ui::tr("o2n/release/cancel"), [answer] { *answer = -1; });
        d->addButton(o2n::ui::tr("o2n/release/confirm_install_button"), [answer] { *answer = 1; });
        d->open();
    });
    while (!*answer && !s->leave) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return *answer == 1 && !s->leave;
}

void serve(Stationed s, O2nLink& l)
{
    bool good = true;
    for (uint32_t i = 0; good && i < l.titles && !s->leave; i++) {
        O2nNspSource src;
        if (o2n_link_open(&l, i, &src)) {
            brls::sync([s] {
                if (s->shown) {
                    alert(o2n::ui::tr("o2n/release/the_computer_doesn_t_answer"),
                          o2n::ui::tr("o2n/release/allow_ounce2nx_in_its_firewall_then_try_again"));
                }
            });
            return;
        }
        if (l.lan && !approve(s, l, src.name)) {
            O2nNspEnd end{};
            end.kind = O2N_NSP_STOPPED;
            o2n_link_result(&l, &end);
            good = false;
            break;
        }
        O2nNspEnd end = install(s, src, "");
        good = end.kind == O2N_NSP_OK;
        o2n_link_result(&l, &end);
        settle(s);
    }
    o2n_link_done(&l, good);
}

int fileOpen(void* f, uint64_t off, uint64_t)
{
    return fseeko(static_cast<FILE*>(f), (off_t)off, SEEK_SET);
}

int fileRead(void* f, void* buf, size_t n)
{
    return std::fread(buf, 1, n, static_cast<FILE*>(f)) == n ? 0 : -1;
}

void fromCard(Stationed s, const std::string& path)
{
    struct stat st;
    FILE* f = stat(path.c_str(), &st) ? nullptr : std::fopen(path.c_str(), "rb");
    if (!f) {
        brls::sync([] { alert(o2n::ui::tr("o2n/release/couldn_t_read_the_nsp"), o2n::ui::tr("o2n/release/copy_it_to_the_sd_card_again")); });
        return;
    }
    std::setvbuf(f, nullptr, _IONBF, 0); // else newlib reads it 1 KiB at a time
    O2nNspSource src = {f, path.c_str(), (uint64_t)st.st_size, fileOpen, fileRead, nullptr};
    install(s, src, path);
    std::fclose(f);
    settle(s);
}

void work(Stationed s)
{
    while (!s->leave) {
        std::string file;
        char address[16];
        o2n_ui_address(address);
        s->connected = s->usb && o2n_ui_usb_connected();
        {
            std::lock_guard<std::mutex> hold(s->lock);
            s->address = address;
            file.swap(s->file);
        }
        if (!file.empty()) {
            fromCard(s, file);
        } else if (s->usb && o2n_link_wait(&s->usbLink, 100) > 0) {
            serve(s, s->usbLink);
        } else if (s->lan && o2n_link_wait(&s->lanLink, 100) > 0) {
            serve(s, s->lanLink);
        } else if (!s->usb && !s->lan) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}

// --- The page ------------------------------------------------------------------

class InstallPage : public Pane
{
  public:
    explicit InstallPage(Stationed station) : s(std::move(station))
    {
        addResult(o2n::ui::tr("o2n/release/ready"), color::good(), o2n::ui::tr("o2n/release/in_ounce2nx_on_your_computer_click_install"));
        cable = new Row(o2n::ui::tr("o2n/release/usb_cable"), Row::Kind::Fact);
        add(cable);
        network = new Row(o2n::ui::tr("o2n/release/network_address"), Row::Kind::Fact);
        add(network);
        bool first = true;
        std::string dir = root() + "/install";
        if (DIR* d = opendir(dir.c_str())) {
            while (dirent* e = readdir(d)) {
                std::string name = e->d_name, path = dir + "/" + name;
                struct stat st;
                // "._<name>.nsp" is what macOS leaves beside a file it copies.
                if (name.size() < 5 || strcasecmp(name.c_str() + name.size() - 4, ".nsp") ||
                    name[0] == '.' || stat(path.c_str(), &st) || !S_ISREG(st.st_mode)) {
                    continue;
                }
                if (first) {
                    group(o2n::ui::tr("o2n/remove/on_card"));
                    first = false;
                }
                auto r = new Row(fit(name.substr(0, name.size() - 4), 20, 900), Row::Kind::Action);
                r->setValue(sizeText((uint64_t)st.st_size));
                r->setHelp(o2n::ui::tr("o2n/release/installs_it"));
                r->onPress([this, path] {
                    if (!s->running) {
                        std::lock_guard<std::mutex> hold(s->lock);
                        s->file = path;
                    }
                });
                add(r);
                s->rows[path] = r;
            }
            closedir(d);
        }
        refresh();
    }

    ~InstallPage() override
    {
        s->shown = false;
        if (g_station == s) { // not a page opened since
            stopInstall();
        }
        gamesChanged();
        forgetIcons();
    }

  private:
    Stationed s;
    Row *cable, *network;

    // The two facts follow what is plugged in while the page is open.
    void refresh()
    {
        std::string address;
        {
            std::lock_guard<std::mutex> hold(s->lock);
            address = s->address;
        }
        cable->setValue(!s->usb ? o2n::ui::tr("o2n/release/not_available") : s->connected ? o2n::ui::tr("o2n/release/connected") : o2n::ui::tr("o2n/release/not_connected"));
        network->setValue(!s->lan ? o2n::ui::tr("o2n/release/not_available") : address.empty() ? o2n::ui::tr("o2n/release/no_network") : address);
        brls::delay(500, [this, station = s] {
            if (station->shown) {
                refresh();
            }
        });
    }
};
}

void openInstall()
{
    stopInstall();
    stopTransfer(); // one of them has the USB port
    auto s = std::make_shared<Station>();
    uint32_t rc = o2n_ui_install_open(&s->target);
    if (rc) {
        char code[24];
        std::snprintf(code, sizeof(code), "0x%x", (unsigned)rc);
        alert(o2n::ui::trf("o2n/release/sd_no_titles", code),
              o2n::ui::tr("o2n/release/restart_the_console_then_try_again"));
        return;
    }
    s->usb = o2n_ui_usb_open(O2N_USB_INSTALL, &s->port);
    o2n_link_usb(&s->usbLink, &s->port.pipe, stopped, s.get());
    s->lan = o2n_link_lan(&s->lanLink, O2N_LINK_LAN_PORT, stopped, s.get()) == 0;
    g_station = s;
    openPage(o2n::ui::tr("o2n/release/install_a_title"), new InstallPage(s));
    g_thread = std::thread(work, s);
}

void stopInstall()
{
    if (!g_station) {
        return;
    }
    g_station->leave = true;
    if (g_thread.joinable()) {
        g_thread.join();
    }
    o2n_link_close(&g_station->usbLink);
    o2n_link_close(&g_station->lanLink);
    if (g_station->usb) {
        o2n_ui_usb_close();
    }
    o2n_ui_install_close();
    g_station.reset();
}
}
