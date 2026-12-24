#include "i18n.hpp"
// Transfer files: the SD card shows up on the computer at the other end of
// the USB cable (o2n/mtp.h), as long as the page is open.
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

#include "install.h"
#include "kit.hpp"
#include "screens.hpp"
#include "usb.h"

namespace o2n::ui
{
namespace
{
struct Transfer
{
    std::atomic<bool> leave{false}; // the page closes
    std::mutex lock;                // for now
    O2nMtpNow now{};
    O2nMtpPort port{};
    O2nMtpCard card{};
    bool usb = false;
    bool shown = true; // the page is there; the UI thread's
};
using Transferring = std::shared_ptr<Transfer>;

Transferring g_transfer;
std::thread g_thread;

bool left(void* ctx)
{
    return static_cast<Transfer*>(ctx)->leave;
}

void take(void* ctx, const O2nMtpNow* now)
{
    auto t = static_cast<Transfer*>(ctx);
    std::lock_guard<std::mutex> hold(t->lock);
    t->now = *now;
}

class TransferPage : public Pane
{
  public:
    explicit TransferPage(Transferring transfer) : t(std::move(transfer))
    {
        addResult(o2n::ui::tr("o2n/release/ready"), color::good(), o2n::ui::tr("o2n/release/the_sd_card_shows_up_on_your_computer_as_ounce2nx"));
        cable = fact(o2n::ui::tr("o2n/release/usb_cable"));
        file = fact(o2n::ui::tr("o2n/release/copying"));
        progress = fact(o2n::ui::tr("o2n/release/progress"));
        files = fact(o2n::ui::tr("o2n/release/files_copied"));
        refresh();
    }

    ~TransferPage() override
    {
        t->shown = false;
        stopTransfer();
        gamesChanged();
    }

  private:
    Transferring t;
    Row *cable, *file, *progress, *files;

    Row* fact(const std::string& name)
    {
        auto r = new Row(name, Row::Kind::Fact);
        add(r);
        return r;
    }

    void refresh()
    {
        O2nMtpNow now;
        {
            std::lock_guard<std::mutex> hold(t->lock);
            now = t->now;
        }
        cable->setValue(!t->usb                   ? o2n::ui::tr("o2n/release/not_available")
                        : o2n_ui_usb_connected() ? o2n::ui::tr("o2n/release/connected")
                                                 : o2n::ui::tr("o2n/release/not_connected"));
        file->setValue(now.name[0] ? fit(now.name, 20, 700) : o2n::ui::tr("o2n/system/nothing"));
        progress->setValue(!now.name[0] ? o2n::ui::tr("o2n/game/none")
                           : now.total  ? sizeText(now.done) + " of " + sizeText(now.total)
                                        : sizeText(now.done));
        files->setValue(std::to_string(now.files));
        brls::delay(500, [this, transfer = t] {
            if (transfer->shown) {
                refresh();
            }
        });
    }
};
}

void openTransfer()
{
    stopTransfer();
    auto t = std::make_shared<Transfer>();
    t->usb = o2n_ui_usb_open(O2N_USB_FILES, &t->port);
    o2n_ui_card(&t->card);
    g_transfer = t;
    openPage(o2n::ui::tr("o2n/release/transfer_files"), new TransferPage(t));
    if (t->usb) {
        o2n_ui_stay_awake(true);
        g_thread = std::thread([t] {
            O2nMtpWatch watch = {left, take, t.get()};
            o2n_mtp_serve(&t->port, &t->card, &watch);
        });
    }
}

void stopTransfer()
{
    if (!g_transfer) {
        return;
    }
    g_transfer->leave = true;
    if (g_thread.joinable()) {
        g_thread.join();
    }
    if (g_transfer->usb) {
        o2n_ui_usb_close();
        o2n_ui_stay_awake(false);
    }
    g_transfer.reset();
}
}
