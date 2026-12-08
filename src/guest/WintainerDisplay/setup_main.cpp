// WintainerDisplay.exe - installs the Wintainer Display driver inside this VM and sets the screen size (D-20261110-02).
// Runs as SYSTEM in the console session (the agent's `run`). Part of the agent payload, so it sits in
// %SystemRoot%\DBI\bin next to WintainerDisplay.dll.
//
//   WintainerDisplay.exe install [--size WxH]   driver on Root\WintainerDisplay (once), then the size (default 1920x1080)
//   WintainerDisplay.exe set --size WxH         the size (installs first when needed)
//   WintainerDisplay.exe status                 what the console has
//
// The driver package is signed here, in this VM only: a new code-signing certificate in this VM's machine store
// (key not exportable, deleted after signing) whose public part is trusted only in this VM's Root and
// TrustedPublisher stores (I-169). The INF and the catalog are built into this program (display_package.hpp).
// One run at a time (a named mutex): two would each find no device and make two.
// One JSON line goes to stdout and to %SystemRoot%\DBI\display\last-result.json.
// Exit codes: 0 done, 2 usage, 3 install failed, 4 the size was not applied (also: Windows wants a restart),
// 5 no Wintainer Display monitor, 6 another run held the lock too long.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cfgmgr32.h>
#include <devguid.h>
#include <newdev.h>
#include <setupapi.h>
#include <wincrypt.h>

#include <chrono>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "display_modes.hpp"
#include "display_package.hpp"  // generated: kInf, kCatalog (CMake, from the driver build)

namespace {
using dbi::display::Size;
constexpr wchar_t kHardwareId[] = L"Root\\WintainerDisplay";
constexpr wchar_t kMonitorName[] = L"Wintainer Display";
constexpr wchar_t kRegistryKey[] = LR"(SOFTWARE\Wintainer\Display)";
constexpr wchar_t kLockName[] = L"Global\\WintainerDisplaySetup";
constexpr DWORD kSignTimeoutMs = 120000;

std::string narrow(std::wstring_view text) {
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}
std::string escape(std::string_view text) {
    std::string out;
    for (const char c : text) {
        if (c == '"' || c == '\\') out += '\\';
        if (static_cast<unsigned char>(c) < 0x20) { out += ' '; continue; }
        out += c;
    }
    return out;
}
std::wstring windows_dir() {
    wchar_t buffer[MAX_PATH]{};
    const UINT n = GetSystemWindowsDirectoryW(buffer, MAX_PATH);
    return n > 0 && n < MAX_PATH ? std::wstring(buffer, n) : std::wstring(L"C:\\Windows");
}
std::wstring display_dir() { return windows_dir() + L"\\DBI\\display"; }
std::wstring module_dir() {
    wchar_t buffer[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    std::wstring path(buffer, n < MAX_PATH ? n : 0);
    const auto slash = path.find_last_of(L'\\');
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}
std::string size_text(Size size) { return std::to_string(size.width) + "x" + std::to_string(size.height); }

struct Result {
    int code = 0;
    std::string step, detail;
    bool installed_now = false;
    std::optional<Size> requested, screen;
    std::string json() const {
        std::string s = "{\"kind\":\"wintainer.display\",\"ok\":" + std::string(code == 0 ? "true" : "false") + ",\"code\":" + std::to_string(code);
        s += ",\"step\":\"" + escape(step) + "\",\"detail\":\"" + escape(detail) + "\",\"installed_now\":" + (installed_now ? "true" : "false");
        if (requested) s += ",\"requested\":\"" + size_text(*requested) + "\"";
        if (screen) s += ",\"screen\":\"" + size_text(*screen) + "\"";
        return s + "}";
    }
};

bool write_file(const std::wstring& path, const void* data, size_t size) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, data, static_cast<DWORD>(size), &written, nullptr) && written == size;
    CloseHandle(file);
    return ok;
}

int finish(Result& result) {
    const auto line = result.json();
    std::printf("%s\n", line.c_str());
    // The folder inherits the DBI folder's ACL (SYSTEM, administrators; users read).
    CreateDirectoryW(display_dir().c_str(), nullptr);
    write_file(display_dir() + L"\\last-result.json", line.data(), line.size());
    return result.code;
}

// ---------------------------------------------------------------- registry: the size the driver offers first

LSTATUS write_requested(Size size) {
    HKEY key = nullptr;
    LSTATUS status = RegCreateKeyExW(HKEY_LOCAL_MACHINE, kRegistryKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
    if (status != ERROR_SUCCESS) return status;
    const DWORD w = size.width, h = size.height;
    status = RegSetValueExW(key, L"Width", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&w), sizeof(w));
    if (status == ERROR_SUCCESS) status = RegSetValueExW(key, L"Height", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&h), sizeof(h));
    RegCloseKey(key);
    return status;
}

// ---------------------------------------------------------------- the device node

struct DeviceSet {
    HDEVINFO set = INVALID_HANDLE_VALUE;
    SP_DEVINFO_DATA data{sizeof(SP_DEVINFO_DATA)};
    DeviceSet() = default;
    DeviceSet(const DeviceSet&) = delete;
    DeviceSet& operator=(const DeviceSet&) = delete;
    ~DeviceSet() {
        if (set != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(set);
    }
};

// The present display-class device whose hardware ids name Root\WintainerDisplay.
bool find_device(DeviceSet& found) {
    found.set = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, DIGCF_PRESENT);
    if (found.set == INVALID_HANDLE_VALUE) return false;
    for (DWORD i = 0;; ++i) {
        SP_DEVINFO_DATA data{sizeof(SP_DEVINFO_DATA)};
        if (!SetupDiEnumDeviceInfo(found.set, i, &data)) return false;
        wchar_t ids[512]{};
        if (!SetupDiGetDeviceRegistryPropertyW(found.set, &data, SPDRP_HARDWAREID, nullptr, reinterpret_cast<BYTE*>(ids), sizeof(ids) - sizeof(wchar_t) * 2, nullptr))
            continue;
        for (const wchar_t* id = ids; *id; id += wcslen(id) + 1)
            if (_wcsicmp(id, kHardwareId) == 0) {
                found.data = data;
                return true;
            }
    }
}

bool device_started(const DeviceSet& device) {
    ULONG status = 0, problem = 0;
    return CM_Get_DevNode_Status(&status, &problem, device.data.DevInst, 0) == CR_SUCCESS && (status & DN_STARTED) && problem == 0;
}

bool needs_reboot(DeviceSet& device) {
    SP_DEVINSTALL_PARAMS_W params{sizeof(params)};
    return SetupDiGetDeviceInstallParamsW(device.set, &device.data, &params) && (params.Flags & (DI_NEEDREBOOT | DI_NEEDRESTART));
}

// Restarts the device so the monitor arrives again (with the newly requested size first).
bool restart_device(DeviceSet& device) {
    SP_PROPCHANGE_PARAMS params{};
    params.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
    params.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
    params.StateChange = DICS_PROPCHANGE;
    params.Scope = DICS_FLAG_CONFIGSPECIFIC;
    return SetupDiSetClassInstallParamsW(device.set, &device.data, &params.ClassInstallHeader, sizeof(params)) &&
           SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, device.set, &device.data);
}

// ---------------------------------------------------------------- installing the package

// The signing step, in this VM's own PowerShell: a one-time certificate, trusted here only, its key deleted after use.
constexpr wchar_t kSignScript[] =
    L"$ErrorActionPreference='Stop';$d=$env:WINTAINER_DISPLAY_DIR;"
    L"$c=New-SelfSignedCertificate -Type CodeSigningCert -Subject 'CN=Wintainer Display (this VM only)' -CertStoreLocation 'Cert:\\LocalMachine\\My' "
    L"-KeyAlgorithm RSA -KeyLength 2048 -HashAlgorithm SHA256 -KeyExportPolicy NonExportable -NotAfter (Get-Date).AddDays(30);"
    L"try{foreach($s in 'Root','TrustedPublisher'){$x=New-Object System.Security.Cryptography.X509Certificates.X509Store($s,'LocalMachine');"
    L"$x.Open('ReadWrite');$x.Add((New-Object System.Security.Cryptography.X509Certificates.X509Certificate2(,$c.RawData)));$x.Close()};"
    L"foreach($f in 'WintainerDisplay.dll','WintainerDisplay.cat'){$r=Set-AuthenticodeSignature -FilePath (Join-Path $d $f) -Certificate $c -HashAlgorithm SHA256;"
    L"if($r.Status -ne 'Valid'){throw ('sign '+$f+': '+$r.Status)}}}"
    L"finally{Remove-Item -LiteralPath ('Cert:\\LocalMachine\\My\\'+$c.Thumbprint) -DeleteKey -ErrorAction SilentlyContinue}";
// After a signing run that had to be ended: no signing key of ours may stay in the machine store.
constexpr wchar_t kKeyCleanupScript[] =
    L"Get-ChildItem 'Cert:\\LocalMachine\\My' | Where-Object { $_.Subject -eq 'CN=Wintainer Display (this VM only)' } | "
    L"ForEach-Object { Remove-Item -LiteralPath $_.PSPath -DeleteKey -ErrorAction SilentlyContinue }";

DWORD run_powershell(const wchar_t* script, size_t chars, DWORD timeout_ms, bool& timed_out) {
    timed_out = false;
    const auto* bytes = reinterpret_cast<const BYTE*>(script);
    const DWORD size = static_cast<DWORD>(chars * sizeof(wchar_t));
    DWORD length = 0;
    if (!CryptBinaryToStringW(bytes, size, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &length)) return GetLastError();
    std::wstring encoded(length, L'\0');
    if (!CryptBinaryToStringW(bytes, size, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, encoded.data(), &length)) return GetLastError();
    encoded.resize(length);
    const auto exe = windows_dir() + L"\\System32\\WindowsPowerShell\\v1.0\\powershell.exe";
    std::wstring command = L"\"" + exe + L"\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand " + encoded;
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child))
        return GetLastError();
    CloseHandle(child.hThread);
    DWORD code = ERROR_TIMEOUT;
    if (WaitForSingleObject(child.hProcess, timeout_ms) == WAIT_OBJECT_0) {
        GetExitCodeProcess(child.hProcess, &code);
    } else {
        timed_out = true;
        TerminateProcess(child.hProcess, ERROR_TIMEOUT);
        WaitForSingleObject(child.hProcess, 10000);
    }
    CloseHandle(child.hProcess);
    return code;
}

// The package files in %SystemRoot%\DBI\display, signed for this VM.
bool prepare_package(Result& result) {
    const auto base = display_dir();
    CreateDirectoryW(base.c_str(), nullptr);
    result.step = "copy";
    if (!CopyFileW((module_dir() + L"\\WintainerDisplay.dll").c_str(), (base + L"\\WintainerDisplay.dll").c_str(), FALSE)) {
        result.detail = "copy WintainerDisplay.dll: " + std::to_string(GetLastError());
        return false;
    }
    result.step = "write_package";
    if (!write_file(base + L"\\WintainerDisplay.inf", dbi::display::kInf, sizeof(dbi::display::kInf)) ||
        !write_file(base + L"\\WintainerDisplay.cat", dbi::display::kCatalog, sizeof(dbi::display::kCatalog))) {
        result.detail = "write: " + std::to_string(GetLastError());
        return false;
    }
    result.step = "sign";
    SetEnvironmentVariableW(L"WINTAINER_DISPLAY_DIR", base.c_str());
    bool timed_out = false;
    const DWORD code = run_powershell(kSignScript, sizeof(kSignScript) / sizeof(wchar_t) - 1, kSignTimeoutMs, timed_out);
    if (timed_out) {
        bool ignored = false;
        run_powershell(kKeyCleanupScript, sizeof(kKeyCleanupScript) / sizeof(wchar_t) - 1, 60000, ignored);
    }
    if (code != 0) {
        result.detail = timed_out ? "signing timed out" : "powershell exit " + std::to_string(code);
        return false;
    }
    return true;
}

// A new root device Root\WintainerDisplay. Called with the setup lock held, after looking for one.
bool create_device(Result& result, const std::wstring& inf) {
    result.step = "create_device";
    GUID cls{};
    wchar_t class_name[MAX_CLASS_NAME_LEN]{};
    if (!SetupDiGetINFClassW(inf.c_str(), &cls, class_name, MAX_CLASS_NAME_LEN, nullptr)) {
        result.detail = "GetINFClass " + std::to_string(GetLastError());
        return false;
    }
    DeviceSet created;
    created.set = SetupDiCreateDeviceInfoList(&cls, nullptr);
    if (created.set == INVALID_HANDLE_VALUE ||
        !SetupDiCreateDeviceInfoW(created.set, class_name, &cls, nullptr, nullptr, DICD_GENERATE_ID, &created.data)) {
        result.detail = "CreateDeviceInfo " + std::to_string(GetLastError());
        return false;
    }
    wchar_t ids[64]{};
    wcscpy_s(ids, kHardwareId);  // a multi-string: the id, then the second terminator already zeroed
    if (!SetupDiSetDeviceRegistryPropertyW(created.set, &created.data, SPDRP_HARDWAREID, reinterpret_cast<const BYTE*>(ids),
                                           static_cast<DWORD>((wcslen(kHardwareId) + 2) * sizeof(wchar_t))) ||
        !SetupDiCallClassInstaller(DIF_REGISTERDEVICE, created.set, &created.data)) {
        result.detail = "RegisterDevice " + std::to_string(GetLastError());
        return false;
    }
    return true;
}

void remove_device() {
    DeviceSet device;
    if (find_device(device)) SetupDiCallClassInstaller(DIF_REMOVE, device.set, &device.data);
}

// The driver on Root\WintainerDisplay: a missing device is made; a device left without a working driver (an earlier
// run that failed half way) gets the driver again rather than a second device.
bool install_driver(Result& result, bool device_exists) {
    if (!prepare_package(result)) return false;
    const auto inf = display_dir() + L"\\WintainerDisplay.inf";
    bool made_now = false;
    if (!device_exists) {
        DeviceSet again;
        if (!find_device(again)) {
            if (!create_device(result, inf)) return false;
            made_now = true;
        }
    }
    result.step = "install_driver";
    BOOL reboot = FALSE;
    if (!UpdateDriverForPlugAndPlayDevicesW(nullptr, kHardwareId, inf.c_str(), INSTALLFLAG_FORCE, &reboot)) {
        result.detail = "UpdateDriver " + std::to_string(GetLastError());
        if (made_now) remove_device();  // no driverless device for the next run to stumble on
        return false;
    }
    if (reboot) result.detail = "Windows asked for a restart after the driver install";
    result.installed_now = true;
    return true;
}

// ---------------------------------------------------------------- the screen

// Runs `work` on a new thread placed on the input desktop: display settings change only from there (I-168).
template <class Work>
void on_input_desktop(Work work) {
    std::thread worker([&work] {
        if (HDESK desk = OpenInputDesktop(0, FALSE, GENERIC_ALL)) {
            SetThreadDesktop(desk);
            work();
            CloseDesktop(desk);
        } else {
            work();
        }
    });
    worker.join();
}

// The attached display whose device string is ours (\\.\DISPLAYn), or empty.
std::wstring our_display() {
    for (DWORD i = 0;; ++i) {
        DISPLAY_DEVICEW device{sizeof(device)};
        if (!EnumDisplayDevicesW(nullptr, i, &device, 0)) return {};
        if ((device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) && wcscmp(device.DeviceString, kMonitorName) == 0) return device.DeviceName;
    }
}

std::wstring wait_for_display(std::chrono::milliseconds limit) {
    const auto until = std::chrono::steady_clock::now() + limit;
    for (;;) {
        auto name = our_display();
        if (!name.empty() || std::chrono::steady_clock::now() >= until) return name;
        Sleep(250);
    }
}

// The display's current mode in pixels (not scaled by a DPI setting).
std::optional<Size> current_mode(const std::wstring& display) {
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsExW(display.c_str(), ENUM_CURRENT_SETTINGS, &mode, 0)) return std::nullopt;
    return Size{mode.dmPelsWidth, mode.dmPelsHeight};
}

LONG apply_size(const std::wstring& display, Size size) {
    LONG outcome = DISP_CHANGE_FAILED;
    on_input_desktop([&] {
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
        mode.dmPelsWidth = size.width;
        mode.dmPelsHeight = size.height;
        outcome = ChangeDisplaySettingsExW(display.c_str(), &mode, nullptr, CDS_UPDATEREGISTRY, nullptr);
    });
    return outcome;
}

int set_size(Result& result, Size size) {
    result.requested = size;
    result.step = "registry";
    if (const LSTATUS status = write_requested(size); status != ERROR_SUCCESS) {
        result.code = 4;
        result.detail = "registry " + std::to_string(status);
        return finish(result);
    }
    {
        DeviceSet device;
        const bool exists = find_device(device);
        if (!exists || !device_started(device)) {
            if (!install_driver(result, exists)) {
                result.code = 3;
                return finish(result);
            }
        }
    }
    result.step = "wait_display";
    auto display = wait_for_display(std::chrono::seconds(20));
    if (display.empty()) {
        result.code = 5;
        return finish(result);
    }
    result.step = "apply";
    LONG outcome = apply_size(display, size);
    if (outcome == DISP_CHANGE_BADMODE) {
        // Not among the offered modes yet: the monitor arrives again with the requested size first.
        result.step = "restart_device";
        DeviceSet again;
        if (!find_device(again) || !restart_device(again)) {
            result.code = 4;
            result.detail = "restart " + std::to_string(GetLastError());
            return finish(result);
        }
        if (needs_reboot(again)) {
            result.code = 4;
            result.detail = "Windows wants a restart to replug the monitor";
            return finish(result);
        }
        display = wait_for_display(std::chrono::seconds(20));
        if (display.empty()) {
            result.code = 5;
            return finish(result);
        }
        result.step = "apply";
        outcome = apply_size(display, size);
    }
    result.screen = current_mode(display);
    if (outcome != DISP_CHANGE_SUCCESSFUL || !result.screen || !(*result.screen == size)) {
        result.code = 4;
        result.detail = "ChangeDisplaySettingsEx " + std::to_string(outcome);
        return finish(result);
    }
    result.step = "done";
    return finish(result);
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
    // Sizes are pixels: without this a scaled desktop (125% and up) would report smaller numbers.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Result result;
    const std::wstring command = argc > 1 ? argv[1] : L"";
    std::optional<Size> size;
    bool size_given = false;
    for (int i = 2; i < argc; ++i)
        if (std::wstring_view(argv[i]) == L"--size") {
            size_given = true;
            if (i + 1 < argc) size = dbi::display::parse(narrow(argv[++i]));
        }
    if (command == L"status") {
        result.step = "status";
        DeviceSet device;
        result.detail = find_device(device) ? (device_started(device) ? "device started" : "device not started") : "no device";
        if (const auto display = our_display(); !display.empty()) result.screen = current_mode(display);
        return finish(result);
    }
    if ((command != L"install" && command != L"set") || (size_given && !size) || (command == L"set" && !size)) {
        result.code = 2;
        result.step = "usage";
        result.detail = "WintainerDisplay.exe install [--size WxH] | set --size WxH | status  (WxH 640x480..7680x4320, even width)";
        return finish(result);
    }
    // One at a time: a second run waits (the hub and a start may both ask).
    const HANDLE lock = CreateMutexW(nullptr, FALSE, kLockName);
    if (!lock) {
        result.code = 6;
        result.step = "lock";
        result.detail = "CreateMutex " + std::to_string(GetLastError());
        return finish(result);
    }
    const DWORD waited = WaitForSingleObject(lock, 300000);
    if (waited != WAIT_OBJECT_0 && waited != WAIT_ABANDONED) {
        CloseHandle(lock);
        result.code = 6;
        result.step = "lock";
        result.detail = "another WintainerDisplay.exe kept the lock";
        return finish(result);
    }
    const int code = set_size(result, size.value_or(dbi::display::kDefault));
    ReleaseMutex(lock);
    CloseHandle(lock);
    return code;
}
