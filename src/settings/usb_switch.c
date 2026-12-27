/* The USB port, and the SD card as Transfer files reads it (usb.h). */
#include "usb.h"

#include <stdlib.h>
#include <string.h>
#include <switch.h>

static UsbDsInterface *g_if;
static UsbDsEndpoint *g_in, *g_out, *g_news;
static bool g_opened, g_linked;
static bool g_whole; /* the last transfer ran to its end */
static bool g_brief; /* the last read ended with a packet that was not full */
#define PAGE_ROOM 0x10000u

/* Install a title is the device every installer shows the computer: a Windows
   driver belongs to the IDs and the serial number, so the one installed for
   another installer serves here too. The product name tells Ounce2NX's
   desktop app who this is. Transfer files has the ID of the console's other
   file transfer programs; its class is what Windows' own driver goes by. */
static Result usb_describe(O2nUsbKind kind)
{
    static const u16 langs[] = { 0x0409 };
    struct usb_device_descriptor d = {
        .bLength = USB_DT_DEVICE_SIZE, .bDescriptorType = USB_DT_DEVICE, .bcdUSB = 0x0110,
        .bMaxPacketSize0 = 0x40, .idVendor = 0x057e, .idProduct = kind == O2N_USB_FILES ? 0x201d : 0x3000, .bcdDevice = 0x0100,
        .bNumConfigurations = 1,
    };
    static const u8 bos[] = {
        5, USB_DT_BOS, 0x16, 0, 2,
        7, USB_DT_DEVICE_CAPABILITY, 2, 2, 0, 0, 0,             /* USB 2.0 */
        10, USB_DT_DEVICE_CAPABILITY, 3, 0, 0x0e, 0, 3, 0, 0, 0 /* USB 3.0 */
    };
    Result rc = usbDsAddUsbLanguageStringDescriptor(NULL, langs, 1);
    if (R_SUCCEEDED(rc)) rc = usbDsAddUsbStringDescriptor(&d.iManufacturer, "Nintendo");
    if (R_SUCCEEDED(rc)) rc = usbDsAddUsbStringDescriptor(&d.iProduct, O2N_LINK_NAME);
    if (R_SUCCEEDED(rc)) rc = usbDsAddUsbStringDescriptor(&d.iSerialNumber,
                                                        kind == O2N_USB_FILES ? O2N_LINK_NAME
                                                                              : "SerialNumber");
    if (R_SUCCEEDED(rc)) rc = usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Full, &d);
    d.bcdUSB = 0x0200;
    if (R_SUCCEEDED(rc)) rc = usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_High, &d);
    d.bcdUSB = 0x0300;
    d.bMaxPacketSize0 = 9; /* 512, as a power of two */
    if (R_SUCCEEDED(rc)) rc = usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Super, &d);
    if (R_SUCCEEDED(rc)) rc = usbDsSetBinaryObjectStore(bos, sizeof(bos));
    return rc;
}

static Result usb_interface(O2nUsbKind kind)
{
    Result rc = usbDsRegisterInterface(&g_if);
    if (R_FAILED(rc)) {
        return rc;
    }
    const bool files = kind == O2N_USB_FILES;
    struct usb_interface_descriptor i = {
        .bLength = USB_DT_INTERFACE_SIZE, .bDescriptorType = USB_DT_INTERFACE,
        .bInterfaceNumber = g_if->interface_index, .bNumEndpoints = files ? 3 : 2,
        .bInterfaceClass = files ? USB_CLASS_IMAGE : USB_CLASS_VENDOR_SPEC,
        .bInterfaceSubClass = files ? 1 : USB_CLASS_VENDOR_SPEC,
        .bInterfaceProtocol = files ? 1 : USB_CLASS_VENDOR_SPEC,
    };
    struct usb_endpoint_descriptor in = {
        .bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT,
        .bEndpointAddress = (u8)(USB_ENDPOINT_IN + i.bInterfaceNumber + 1),
        .bmAttributes = USB_TRANSFER_TYPE_BULK,
    }, out = in;
    out.bEndpointAddress = (u8)(USB_ENDPOINT_OUT + i.bInterfaceNumber + 1);
    /* MTP's third one, for news from the console: it has none to tell. */
    struct usb_endpoint_descriptor news = {
        .bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT,
        .bEndpointAddress = (u8)(USB_ENDPOINT_IN + i.bInterfaceNumber + 2),
        .bmAttributes = USB_TRANSFER_TYPE_INTERRUPT, .wMaxPacketSize = 0x18, .bInterval = 6,
    };
    const struct usb_ss_endpoint_companion_descriptor more = {
        .bLength = sizeof(more), .bDescriptorType = USB_DT_SS_ENDPOINT_COMPANION,
        .bMaxBurst = 0x0f,
    }, news_more = {
        .bLength = sizeof(news_more), .bDescriptorType = USB_DT_SS_ENDPOINT_COMPANION,
    };
    static const struct {
        UsbDeviceSpeed speed;
        u16 packet;
    } speeds[] = { { UsbDeviceSpeed_Full, 0x40 }, { UsbDeviceSpeed_High, 0x200 },
                   { UsbDeviceSpeed_Super, 0x400 } };
    for (size_t k = 0; R_SUCCEEDED(rc) && k < 3; k++) {
        UsbDeviceSpeed s = speeds[k].speed;
        bool super = s == UsbDeviceSpeed_Super;
        in.wMaxPacketSize = out.wMaxPacketSize = speeds[k].packet;
        rc = usbDsInterface_AppendConfigurationData(g_if, s, &i, sizeof(i));
        if (R_SUCCEEDED(rc)) rc = usbDsInterface_AppendConfigurationData(g_if, s, &in, sizeof(in));
        if (R_SUCCEEDED(rc) && super)
            rc = usbDsInterface_AppendConfigurationData(g_if, s, &more, sizeof(more));
        if (R_SUCCEEDED(rc)) rc = usbDsInterface_AppendConfigurationData(g_if, s, &out, sizeof(out));
        if (R_SUCCEEDED(rc) && super)
            rc = usbDsInterface_AppendConfigurationData(g_if, s, &more, sizeof(more));
        if (R_SUCCEEDED(rc) && files)
            rc = usbDsInterface_AppendConfigurationData(g_if, s, &news, sizeof(news));
        if (R_SUCCEEDED(rc) && files && super)
            rc = usbDsInterface_AppendConfigurationData(g_if, s, &news_more, sizeof(news_more));
    }
    if (R_SUCCEEDED(rc)) rc = usbDsInterface_RegisterEndpoint(g_if, &g_in, in.bEndpointAddress);
    if (R_SUCCEEDED(rc)) rc = usbDsInterface_RegisterEndpoint(g_if, &g_out, out.bEndpointAddress);
    if (R_SUCCEEDED(rc) && files)
        rc = usbDsInterface_RegisterEndpoint(g_if, &g_news, news.bEndpointAddress);
    if (R_SUCCEEDED(rc)) rc = usbDsInterface_EnableInterface(g_if);
    return rc;
}

bool o2n_ui_usb_connected(void)
{
    UsbState s;
    return g_if && R_SUCCEEDED(usbDsGetState(&s)) && s == UsbState_Configured;
}

/* A transfer the system works on. One that takes longer than its caller waits
   stays there, and the caller's next try goes on with it: taking it back can
   lose what has come. */
typedef struct {
    void *buf;
    size_t n;
    u32 urb;
    bool on;
    u8 *page; /* for what is not on whole pages of its own */
} Side;
static Side g_from, g_to;

/* False when it failed: that is not an empty packet. */
static bool finish(UsbDsEndpoint *e, Side *s, u32 *done)
{
    UsbDsReportData report;
    *done = 0;
    s->on = false;
    eventClear(&e->CompletionEvent);
    return R_SUCCEEDED(usbDsEndpoint_GetReportData(e, &report)) &&
           R_SUCCEEDED(usbDsParseReportData(&report, s->urb, NULL, done));
}

static void take_back(UsbDsEndpoint *e, Side *s)
{
    u32 done;
    if (s->on) {
        usbDsEndpoint_Cancel(e);
        eventWait(&e->CompletionEvent, 1000000000ull);
        finish(e, s, &done);
    }
}

/* Bytes, 0 when the time is up, -1 when the computer is gone. */
static int transfer(UsbDsEndpoint *e, Side *s, void *buf, size_t n, unsigned ms)
{
    Result rc = 1;
    g_whole = false;
    if (!o2n_ui_usb_connected()) {
        bool lost = g_linked;
        g_linked = false;
        take_back(e, s);
        svcSleepThread((lost ? 0 : ms) * 1000000ll);
        return lost ? -1 : 0;
    }
    g_linked = true;
    if (s->on && (s->buf != buf || s->n != n)) {
        take_back(e, s);
    }
    if (!s->on) {
        if (R_FAILED(usbDsEndpoint_PostBufferAsync(e, buf, n, &s->urb))) {
            return -1;
        }
        s->buf = buf;
        s->n = n;
        s->on = true;
    }
    for (u64 left = ms; left && R_FAILED(rc);) {
        u64 step = left < 100 ? left : 100;
        rc = eventWait(&e->CompletionEvent, step * 1000000ull);
        left -= step;
        if (R_FAILED(rc) && !o2n_ui_usb_connected()) {
            take_back(e, s);
            g_linked = false;
            return -1;
        }
    }
    if (R_FAILED(rc)) {
        return 0;
    }
    u32 done;
    bool whole = finish(e, s, &done);
    if (!done && !o2n_ui_usb_connected()) {
        g_linked = false;
        return -1;
    }
    g_whole = whole;
    return (int)done;
}

static int usb_read(void *c, void *buf, size_t n, unsigned ms)
{
    (void)c;
    if (!buf) {
        take_back(g_out, &g_from);
        return 0;
    }
    bool own = ((uintptr_t)buf & 0xfff) == 0;
    size_t ask = own || n < PAGE_ROOM ? n : PAGE_ROOM;
    int k = transfer(g_out, &g_from, own ? buf : g_from.page, ask, ms);
    if (k > 0 && !own) {
        memcpy(buf, g_from.page, (size_t)k);
    }
    g_brief = k >= 0 && g_whole && (size_t)k < ask;
    return k;
}

static int usb_write(void *c, const void *buf, size_t n, unsigned ms)
{
    (void)c;
    if (!buf) {
        take_back(g_in, &g_to);
        return 0;
    }
    if (((uintptr_t)buf & 0xfff) == 0) {
        /* The empty packet is not tried again: it gets more time. */
        return transfer(g_in, &g_to, (void *)(uintptr_t)buf, n, n ? ms : 5000);
    }
    n = n < PAGE_ROOM ? n : PAGE_ROOM;
    if (!g_to.on) {
        memcpy(g_to.page, buf, n);
    } else if (g_to.buf != g_to.page || g_to.n != n || memcmp(g_to.page, buf, n)) {
        take_back(g_in, &g_to);
        memcpy(g_to.page, buf, n);
    }
    return transfer(g_in, &g_to, g_to.page, n, ms);
}

static void usb_drop(void *c)
{
    (void)c;
    take_back(g_out, &g_from);
    take_back(g_in, &g_to);
}

static bool usb_ended(void *c)
{
    (void)c;
    return g_brief;
}

static unsigned usb_packet(void *c)
{
    UsbDeviceSpeed s = UsbDeviceSpeed_High;
    (void)c;
    if (hosversionAtLeast(8, 0, 0)) {
        usbDsGetSpeed(&s);
    }
    return s == UsbDeviceSpeed_Super ? 0x400 : s == UsbDeviceSpeed_Full ? 0x40 : 0x200;
}

bool o2n_ui_usb_open(O2nUsbKind kind, O2nMtpPort *out)
{
    *out = (O2nMtpPort){ { NULL, usb_read, usb_write }, usb_packet, usb_ended, usb_drop };
    /* Before 5.0.0 the port is described another way. */
    if (!hosversionAtLeast(5, 0, 0) || R_FAILED(usbDsInitialize())) {
        return false;
    }
    g_from = (Side){ .page = aligned_alloc(0x1000, PAGE_ROOM) };
    g_to = (Side){ .page = aligned_alloc(0x1000, PAGE_ROOM) };
    g_linked = false;
    g_opened = true;
    if (!g_from.page || !g_to.page || R_FAILED(usb_describe(kind)) || R_FAILED(usb_interface(kind)) ||
        R_FAILED(usbDsEnable())) {
        o2n_ui_usb_close();
        return false;
    }
    return true;
}

void o2n_ui_usb_close(void)
{
    if (!g_opened) {
        return;
    }
    if (g_in && g_out) {
        take_back(g_out, &g_from);
        take_back(g_in, &g_to);
    }
    usbDsExit();
    free(g_from.page);
    free(g_to.page);
    g_from = g_to = (Side){ 0 };
    g_opened = false;
    g_if = NULL;
    g_in = g_out = g_news = NULL;
}

/* --- The card ------------------------------------------------------------- */

/* With the sizes the folder itself names: asking each file takes much longer. */
static int card_list(const char *path, O2nMtpEntry each, void *to)
{
    enum { STEP = 32 };
    char p[FS_MAX_PATH];
    FsFileSystem *fs = NULL;
    FsDir d;
    if (fsdevTranslatePath(path, &fs, p) ||
        R_FAILED(fsFsOpenDirectory(fs, p, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &d))) {
        return -1;
    }
    FsDirectoryEntry *e = malloc(STEP * sizeof(*e));
    s64 n = 0;
    while (e && R_SUCCEEDED(fsDirRead(&d, &n, STEP, e)) && n > 0) {
        for (s64 i = 0; i < n; i++) {
            bool folder = e[i].type == FsDirEntryType_Dir;
            each(to, e[i].name, folder ? 0 : (uint64_t)e[i].file_size, folder);
        }
    }
    fsDirClose(&d);
    free(e);
    return e ? 0 : -1;
}

/* A FAT32 card takes a file of 4 GiB and more only when it is made so. */
static int card_create(const char *path, bool big)
{
    char p[FS_MAX_PATH];
    FsFileSystem *fs = NULL;
    if (fsdevTranslatePath(path, &fs, p)) {
        return -1;
    }
    fsFsDeleteFile(fs, p);
    return R_SUCCEEDED(fsFsCreateFile(fs, p, 0, big ? FsCreateOption_BigFile : 0)) ? 0 : -1;
}

void o2n_ui_card(O2nMtpCard *out)
{
    *out = (O2nMtpCard){ "sdmc:", "SD card", card_list, card_create };
}
