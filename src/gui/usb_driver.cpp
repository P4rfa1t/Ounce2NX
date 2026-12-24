#include "i18n.hpp"
#include "usb_driver.hpp"

#ifdef _WIN32
// clang-format off: windows.h comes first
#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <shellapi.h>
// clang-format on

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <vector>

namespace o2n::gui
{
namespace
{
// The ID of the console's USB device while an installer (or another homebrew
// program) is open; its USB screen opens only with a driver.
const wchar_t HARDWARE_ID[] = L"USB\\VID_057E&PID_3000";
// "Universal Serial Bus devices", the class of Windows' WinUSB driver.
const GUID USB_DEVICE_CLASS = { 0x88bae032, 0x5a81, 0x49f0,
                                { 0xbc, 0x3d, 0xa4, 0xff, 0x13, 0x82, 0x16, 0xd6 } };
// The interface WinUSB offers the device under. libusb takes any and finds it
// by this entry.
const wchar_t GUIDS_NAME[] = L"DeviceInterfaceGUIDs";
const wchar_t GUIDS[]      = L"{1F0A4C52-7B0E-4C57-9D0B-6E1D2A3C8F41}\0";

// Not in every newdev.h.
using DiInstallDeviceFn = BOOL(WINAPI*)(HWND, HDEVINFO, PSP_DEVINFO_DATA, PSP_DRVINFO_DATA_W,
                                        DWORD, PBOOL);
constexpr DWORD NO_WIZARD = 0x2; // DIIDFLAG_NOFINISHINSTALLUI

struct Device
{
    HDEVINFO set         = INVALID_HANDLE_VALUE;
    SP_DEVINFO_DATA data = {};
    DWORD at             = 0; // the next one in the list

    Device() = default;
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;
    ~Device()
    {
        if (set != INVALID_HANDLE_VALUE) {
            SetupDiDestroyDeviceInfoList(set);
        }
    }
    // Lists the devices connected now, or `all` that Windows knows.
    void list(bool all)
    {
        set = SetupDiGetClassDevsW(nullptr, nullptr, nullptr,
                                   DIGCF_ALLCLASSES | (all ? 0 : DIGCF_PRESENT));
        data.cbSize = sizeof(data);
    }
    // Goes to the next of them that is the console.
    bool next()
    {
        while (set != INVALID_HANDLE_VALUE && SetupDiEnumDeviceInfo(set, at, &data)) {
            at++;
            for (const auto& id : strings(SPDRP_HARDWAREID)) {
                if (_wcsicmp(id.c_str(), HARDWARE_ID) == 0) {
                    return true;
                }
            }
        }
        return false;
    }
    // Finds the console among the devices connected now; `before`: among all
    // that Windows knows, one with its driver.
    bool find(bool before = false)
    {
        list(before);
        while (next()) {
            if (!before || isSetUp()) {
                return true;
            }
        }
        return false;
    }
    // It has its driver and the entry libusb finds it by.
    bool isSetUp() { return hasDriver() && interfaceNamed(); }
    // And Windows runs it: only for a connected one.
    bool ready() { return isSetUp() && !problem(); }
    std::vector<std::wstring> strings(DWORD property)
    {
        std::vector<std::wstring> out;
        wchar_t text[2048] = {};
        if (SetupDiGetDeviceRegistryPropertyW(set, &data, property, nullptr, (BYTE*)text,
                                              sizeof(text) - 2 * sizeof(wchar_t), nullptr)) {
            for (const wchar_t* p = text; *p; p += wcslen(p) + 1) {
                out.push_back(p);
            }
        }
        return out;
    }
    // One of the drivers libusb reads a device through is on it already.
    bool hasDriver()
    {
        for (const auto& s : strings(SPDRP_SERVICE)) {
            for (const wchar_t* known : { L"WinUSB", L"libusbK", L"libusb0" }) {
                if (_wcsicmp(s.c_str(), known) == 0) {
                    return true;
                }
            }
        }
        return false;
    }
    // Names the interface; `added`: it was not there.
    DWORD nameInterface(bool& added)
    {
        added    = false;
        HKEY key = SetupDiCreateDevRegKeyW(set, &data, DICS_FLAG_GLOBAL, 0, DIREG_DEV, nullptr,
                                           nullptr);
        if (key == INVALID_HANDLE_VALUE) {
            return GetLastError();
        }
        LSTATUS e = ERROR_SUCCESS;
        if (!interfaceNamed()) {
            e     = RegSetValueExW(key, GUIDS_NAME, 0, REG_MULTI_SZ, (const BYTE*)GUIDS, sizeof(GUIDS));
            added = e == ERROR_SUCCESS;
        }
        RegCloseKey(key);
        return (DWORD)e;
    }
    // Whether the entry is there.
    bool interfaceNamed()
    {
        HKEY key = SetupDiOpenDevRegKey(set, &data, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (key == INVALID_HANDLE_VALUE) {
            return false;
        }
        bool named = false;
        for (const wchar_t* name : { GUIDS_NAME, L"DeviceInterfaceGUID" }) {
            named = named ||
                    RegQueryValueExW(key, name, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
        }
        RegCloseKey(key);
        return named;
    }
    // Stops and starts it, so its driver reads its settings again.
    DWORD restart()
    {
        SP_PROPCHANGE_PARAMS p         = {};
        p.ClassInstallHeader.cbSize    = sizeof(p.ClassInstallHeader);
        p.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
        p.StateChange                  = DICS_PROPCHANGE;
        p.Scope                        = DICS_FLAG_GLOBAL;
        return SetupDiSetClassInstallParamsW(set, &data, &p.ClassInstallHeader, sizeof(p)) &&
                       SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, set, &data)
                   ? ERROR_SUCCESS
                   : GetLastError();
    }
    // Takes it out of the devices Windows knows, and with it its driver's
    // settings. `after`: set when Windows has to restart for it.
    DWORD remove(bool& after)
    {
        if (!SetupDiCallClassInstaller(DIF_REMOVE, set, &data)) {
            return GetLastError();
        }
        SP_DEVINSTALL_PARAMS_W p = {};
        p.cbSize                 = sizeof(p);
        after = after || (SetupDiGetDeviceInstallParamsW(set, &data, &p) &&
                          (p.Flags & (DI_NEEDREBOOT | DI_NEEDRESTART)));
        return ERROR_SUCCESS;
    }
    // Why Windows does not run it; 0 when it does.
    ULONG problem()
    {
        ULONG status = 0, why = 0;
        return CM_Get_DevNode_Status(&status, &why, data.DevInst, 0) == CR_SUCCESS &&
                       (status & DN_HAS_PROBLEM)
                   ? why
                   : 0;
    }
};

// Windows' own driver for the device, from its winusb.inf, as Device Manager
// offers it under "Universal Serial Bus devices".
DWORD pickDriver(Device& d, SP_DRVINFO_DATA_W& driver)
{
    SP_DEVINSTALL_PARAMS_W p = {};
    p.cbSize                 = sizeof(p);
    if (!SetupDiGetDeviceInstallParamsW(d.set, &d.data, &p)) {
        return GetLastError();
    }
    UINT n = GetSystemWindowsDirectoryW(p.DriverPath, MAX_PATH);
    if (!n || n + 20 > MAX_PATH) {
        return ERROR_PATH_NOT_FOUND;
    }
    wcscat(p.DriverPath, L"\\INF\\winusb.inf");
    p.Flags |= DI_ENUMSINGLEINF;
    p.FlagsEx |= DI_FLAGSEX_ALLOWEXCLUDEDDRVS;
    // The device has no class yet: the list of drivers goes by it.
    wchar_t cls[40];
    StringFromGUID2(USB_DEVICE_CLASS, cls, 40);
    if (!SetupDiSetDeviceRegistryPropertyW(d.set, &d.data, SPDRP_CLASSGUID, (const BYTE*)cls,
                                           (DWORD)((wcslen(cls) + 1) * sizeof(wchar_t))) ||
        !SetupDiSetDeviceInstallParamsW(d.set, &d.data, &p) ||
        !SetupDiBuildDriverInfoList(d.set, &d.data, SPDIT_CLASSDRIVER)) {
        return GetLastError();
    }
    driver.cbSize = sizeof(driver);
    return SetupDiEnumDriverInfoW(d.set, &d.data, SPDIT_CLASSDRIVER, 0, &driver) ? ERROR_SUCCESS
                                                                                 : GetLastError();
}
}

bool consoleOnUsb()
{
    Device d;
    return d.find();
}

bool usbDriverThere()
{
    Device now, before;
    return now.find() ? now.ready() : before.find(true);
}

unsigned long installUsbDriver()
{
    Device d;
    if (!d.find()) {
        return DRIVER_NO_DEVICE;
    }
    BOOL restart = FALSE;
    if (!d.hasDriver()) {
        SP_DRVINFO_DATA_W driver = {};
        DWORD e                  = pickDriver(d, driver);
        if (e != ERROR_SUCCESS) {
            return e;
        }
        HMODULE dll = LoadLibraryExW(L"newdev.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        auto install =
            dll ? (DiInstallDeviceFn)(void*)GetProcAddress(dll, "DiInstallDevice") : nullptr;
        if (!install) {
            return GetLastError();
        }
        if (!install(nullptr, d.set, &d.data, &driver, NO_WIZARD, &restart)) {
            return GetLastError();
        }
    }
    bool added = false;
    DWORD e    = d.nameInterface(added);
    if (e != ERROR_SUCCESS) {
        return e;
    }
    if (restart) {
        return DRIVER_RESTART;
    }
    if (added && (e = d.restart()) != ERROR_SUCCESS) {
        return e;
    }
    ULONG why = d.problem();
    return why == CM_PROB_NEED_RESTART ? DRIVER_RESTART : why ? DRIVER_PROBLEM + why : 0;
}

unsigned long uninstallUsbDriver()
{
    Device d;
    d.list(true);
    bool removed = false, restart = false;
    while (d.next()) {
        DWORD e = d.remove(restart);
        if (e != ERROR_SUCCESS) {
            return e;
        }
        removed = true;
    }
    // A console that is connected comes back, without a driver.
    DEVINST root = 0;
    if (removed && !restart &&
        CM_Locate_DevNodeW(&root, nullptr, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) {
        CM_Reenumerate_DevNode(root, CM_REENUMERATE_SYNCHRONOUS);
    }
    return restart ? DRIVER_RESTART : 0;
}

namespace
{
const char OTHER_WAY[] = "Restart the computer and try again, or use Install over LAN";

// The program once more, with the administrator's rights Windows asks for;
// its exit code.
DWORD asAdministrator(void* window, const char* what)
{
    std::vector<wchar_t> self(32768);
    DWORD n = GetModuleFileNameW(nullptr, self.data(), (DWORD)self.size());
    if (!n || n >= self.size()) {
        return GetLastError();
    }
    std::wstring argument(what, what + strlen(what));
    HRESULT com         = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    SHELLEXECUTEINFOW x = {};
    x.cbSize            = sizeof(x);
    x.fMask             = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    x.hwnd              = (HWND)window;
    x.lpVerb            = L"runas";
    x.lpFile            = self.data();
    x.lpParameters      = argument.c_str();
    x.nShow             = SW_HIDE;
    DWORD code          = 0;
    if (!ShellExecuteExW(&x)) {
        code = GetLastError();
    } else if (!x.hProcess) {
        code = ERROR_INVALID_HANDLE;
    } else {
        WaitForSingleObject(x.hProcess, INFINITE);
        if (!GetExitCodeProcess(x.hProcess, &code)) {
            code = GetLastError();
        }
        CloseHandle(x.hProcess);
    }
    if (SUCCEEDED(com)) {
        CoUninitialize();
    }
    return code;
}

DriverEnd ended(DWORD code)
{
    char n[32];
    switch (code) {
    case 0:
        return {};
    case DRIVER_NO_DEVICE:
        return { "no_device", o2n::ui::tr("gui/release/the_console_is_not_connected"),
                 o2n::ui::tr("gui/release/on_the_console_open_ounce2nx_system_install_a_title_an") };
    case DRIVER_RESTART:
        return { "restart", o2n::ui::tr("gui/release/windows_has_to_restart_first"),
                 o2n::ui::tr("gui/release/restart_the_computer_then_install_the_title") };
    }
    if (code > DRIVER_PROBLEM && code < DRIVER_PROBLEM + 0x1000) {
        snprintf(n, sizeof(n), "%lu", code - DRIVER_PROBLEM);
        return { "driver_problem", o2n::ui::tr("gui/release/windows_does_not_start_the_driver_code") + std::string(n) + ")",
                 o2n::ui::tr("gui/release/plug_the_cable_in_again_if_that_does_not_help_restart") };
    }
    snprintf(n, sizeof(n), "0x%lx", code);
    return { "driver_failed", o2n::ui::tr("gui/release/windows_did_not_assign_the_driver_error") + std::string(n) + ")",
             OTHER_WAY };
}
}

const DriverWords& driverWords()
{
    static const DriverWords words = {
        "usb_driver",
        o2n::ui::tr("gui/release/usb_driver"),
        o2n::ui::tr("gui/release/for_install_over_usb_on_the_console_open_install_a_tit"),
        o2n::ui::tr("gui/release/assigned"),
        o2n::ui::tr("gui/release/assign_driver"),
        o2n::ui::tr("gui/release/unassign_driver"),
        o2n::ui::tr("gui/release/assigning_windows_winusb_driver_allow_it_when_windows"),
        o2n::ui::tr("gui/release/unassigning_the_driver_allow_it_when_windows_asks"),
        o2n::ui::tr("gui/release/assign_windows_winusb_driver_to_the_console_once"),
        o2n::ui::tr("gui/release/driver_assigned_now_open_the_usb_install_on_the_consol"),
        o2n::ui::tr("gui/release/the_driver_is_not_assigned_allow_it_when_windows_asks"),
        "assign Windows' WinUSB driver to the console",
        "unassign the console's USB driver",
    };
    return words;
}

bool usbDriverOurs()
{
    return usbDriverThere();
}

std::string usbByHand(bool)
{
    return "";
}

void* usbDriverWindow()
{
    return GetActiveWindow();
}

DriverEnd setUpUsbDriver(void* window)
{
    {
        Device d;
        if (!d.find()) {
            return ended(DRIVER_NO_DEVICE);
        }
        if (d.ready()) {
            return {};
        }
    }
    DWORD code = asAdministrator(window, DRIVER_ARGUMENT);
    return code == ERROR_CANCELLED ? DriverEnd{ "stopped", "", "" } : ended(code);
}

DriverEnd removeUsbDriver(void* window)
{
    DWORD code = asAdministrator(window, DRIVER_REMOVE_ARGUMENT);
    if (!code) {
        return {};
    }
    if (code == ERROR_CANCELLED) {
        return { "stopped", "", "" };
    }
    if (code == DRIVER_RESTART) {
        return { "restart", o2n::ui::tr("gui/release/windows_has_to_restart_first"), o2n::ui::tr("gui/release/restart_the_computer") };
    }
    char n[32];
    snprintf(n, sizeof(n), "0x%lx", code);
    return { "driver_failed", o2n::ui::tr("gui/release/windows_did_not_unassign_the_driver_error") + std::string(n) + ")",
             o2n::ui::tr("gui/release/unplug_the_console_and_try_again") };
}
}
#endif
