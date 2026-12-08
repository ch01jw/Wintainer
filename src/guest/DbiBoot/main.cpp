// DbiBoot: the only DBI program baked into the layer (D-20261028-04). Like a container
// entrypoint, it waits for the host to attach the agent payload as a read-only share, copies
// the files the manifest names into %SystemRoot%\DBI\bin while checking each SHA-256, points
// the DbiWorkspaceSession service there and starts it. Changing the agent therefore never
// changes the layer: one layer per Windows build, as Windows Sandbox has.
//
// The preparation VM never gets the share, so there DbiBoot just waits until the VM is
// saved or shut down; every workspace VM boots from the layer, DbiBoot waits again and
// proceeds once the broker attaches the payload. Results go to
// HKLM\SOFTWARE\DBI\WorkspaceRuntime: BootStep (text), BootResult (Win32; ERROR_IO_PENDING
// while waiting), BootManifestSha256 (manifest being installed) and BootInstalledManifest
// (manifest whose files are installed and whose session was started).
#include "common/workspace_bootstrap.hpp"
#include "WorkspaceSession/viewer_plan.hpp"
#include "boot_plan.hpp"
#include <bcrypt.h>
#include <sddl.h>
#include <array>
#include <mutex>
#include <string>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace {
using namespace dbi::guest;
using workspace::Handle;
constexpr wchar_t service_name[] = L"DbiBoot";
constexpr wchar_t session_service[] = L"DbiWorkspaceSession";
constexpr wchar_t runtime_key[] = LR"(SOFTWARE\DBI\WorkspaceRuntime)";
SERVICE_STATUS_HANDLE status_handle{};
SERVICE_STATUS status{};
std::mutex status_lock;  // the control handler and the service thread both publish
bool stopped = false;    // under status_lock: nothing is published or signalled after STOPPED
HANDLE stop_event{};

void publish_locked(DWORD state, DWORD error) {
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = state;
    status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    status.dwWin32ExitCode = error;
    SetServiceStatus(status_handle, &status);
    if (state == SERVICE_STOPPED) stopped = true;
}
void publish(DWORD state, DWORD error = NO_ERROR) {
    std::lock_guard guard(status_lock);
    if (!stopped) publish_locked(state, error);
}
DWORD WINAPI control(DWORD code, DWORD, void*, void*) {
    if (code == SERVICE_CONTROL_STOP || code == SERVICE_CONTROL_SHUTDOWN) {
        std::lock_guard guard(status_lock);
        if (stopped) return NO_ERROR;  // service_main may already be closing the event
        publish_locked(SERVICE_STOP_PENDING, NO_ERROR);
        SetEvent(stop_event);
    }
    return NO_ERROR;
}
void record(const wchar_t* name, DWORD value) {
    RegSetKeyValueW(HKEY_LOCAL_MACHINE, runtime_key, name, REG_DWORD, &value, sizeof(value));
}
void record_text(const wchar_t* name, const std::wstring& value) {
    RegSetKeyValueW(HKEY_LOCAL_MACHINE, runtime_key, name, REG_SZ, value.c_str(),
                    static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}
std::wstring read_text(const wchar_t* name) {
    wchar_t text[128]{};
    DWORD bytes = sizeof(text);
    return RegGetValueW(HKEY_LOCAL_MACHINE, runtime_key, name, RRF_RT_REG_SZ, nullptr, text, &bytes) == ERROR_SUCCESS
        ? std::wstring(text) : std::wstring();
}
struct Failure { DWORD code; const wchar_t* step; };
// The error is read right after the call, so no later call can replace it.
#define DBI_CHECK(call, step) do { const BOOL ok_ = static_cast<BOOL>(call); const DWORD error_ = GetLastError(); \
    if (!ok_) throw Failure{error_ ? error_ : ERROR_GEN_FAILURE, step}; } while (false)
void require(bool ok, DWORD code, const wchar_t* step) { if (!ok) throw Failure{code ? code : ERROR_GEN_FAILURE, step}; }

std::string hex(const unsigned char* data, size_t size) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < size; ++i) { out += digits[data[i] >> 4]; out += digits[data[i] & 15]; }
    return out;
}
std::string sha256_bytes(const void* data, size_t size) {
    std::array<unsigned char, 32> digest{};
    require(BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, static_cast<PUCHAR>(const_cast<void*>(data)),
                                      static_cast<ULONG>(size), digest.data(), static_cast<ULONG>(digest.size()))),
            ERROR_GEN_FAILURE, L"hash");
    return hex(digest.data(), digest.size());
}
// SHA-256 read through `file` (which must deny writers), from offset 0.
std::string handle_sha256(HANDLE file, unsigned long long limit) {
    LARGE_INTEGER size{}, zero{};
    DBI_CHECK(GetFileSizeEx(file, &size), L"hash_size");
    require(size.QuadPart >= 0 && static_cast<unsigned long long>(size.QuadPart) <= limit, ERROR_FILE_TOO_LARGE, L"hash_size");
    DBI_CHECK(SetFilePointerEx(file, zero, nullptr, FILE_BEGIN), L"hash_seek");
    BCRYPT_HASH_HANDLE hash{};
    require(BCRYPT_SUCCESS(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0)), ERROR_GEN_FAILURE, L"hash_create");
    struct Hash { BCRYPT_HASH_HANDLE h; ~Hash() { BCryptDestroyHash(h); } } guard{hash};
    std::vector<unsigned char> buffer(1 << 16);
    for (;;) {
        DWORD read{};
        DBI_CHECK(ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr), L"hash_read");
        if (!read) break;
        require(BCRYPT_SUCCESS(BCryptHashData(hash, buffer.data(), read, 0)), ERROR_GEN_FAILURE, L"hash_data");
    }
    std::array<unsigned char, 32> digest{};
    require(BCRYPT_SUCCESS(BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0)), ERROR_GEN_FAILURE, L"hash_finish");
    return hex(digest.data(), digest.size());
}
std::string read_small(const std::wstring& path) {
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    const DWORD open_error = GetLastError();
    require(static_cast<bool>(file), open_error, L"manifest_open");
    LARGE_INTEGER size{};
    DBI_CHECK(GetFileSizeEx(file.get(), &size), L"manifest_size");
    require(size.QuadPart > 0 && size.QuadPart <= static_cast<LONGLONG>(boot::max_manifest_bytes), ERROR_INVALID_DATA, L"manifest_size");
    std::string text(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read{};
    DBI_CHECK(ReadFile(file.get(), text.data(), static_cast<DWORD>(text.size()), &read, nullptr), L"manifest_read");
    require(read == text.size(), ERROR_READ_FAULT, L"manifest_read");
    return text;
}
// A directory this service created or one only an administrator could have: under
// %SystemRoot% users cannot create folders, and a reparse point is refused outright.
void ensure_directory(const std::wstring& path, SECURITY_ATTRIBUTES& sa) {
    if (!CreateDirectoryW(path.c_str(), &sa)) {
        const DWORD error = GetLastError();
        require(error == ERROR_ALREADY_EXISTS, error, L"bin_create");
    }
    const DWORD attributes = GetFileAttributesW(path.c_str());
    const DWORD error = GetLastError();
    require(attributes != INVALID_FILE_ATTRIBUTES, error, L"bin_attributes");
    require((attributes & FILE_ATTRIBUTE_DIRECTORY) && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT), ERROR_BAD_PATHNAME, L"bin_reparse");
}
// %SystemRoot%\DBI\bin: SYSTEM and administrators full, users read and execute.
std::wstring bin_directory() {
    wchar_t windows[MAX_PATH + 1]{};
    const UINT chars = GetSystemWindowsDirectoryW(windows, MAX_PATH + 1);
    const DWORD error = GetLastError();
    require(chars > 0 && chars <= MAX_PATH, error, L"windows_directory");
    const auto dbi = std::wstring(windows, chars) + L"\\DBI", bin = dbi + L"\\bin";
    PSECURITY_DESCRIPTOR sd{};
    DBI_CHECK(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)",
                                                                   SDDL_REVISION_1, &sd, nullptr), L"bin_acl");
    struct Local { PSECURITY_DESCRIPTOR p; ~Local() { LocalFree(p); } } guard{sd};
    SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
    ensure_directory(dbi, sa);
    ensure_directory(bin, sa);
    return bin;
}
// Copies one payload file next to its final name, then hashes and renames it through one
// handle that denies writers and deleters, so what was checked is what lands in place.
void install(const std::wstring& bin, const boot::PayloadFile& file) {
    const auto name = workspace::wide(file.name);
    const auto source = std::wstring(boot::share_root) + L"\\" + name;
    const auto target = bin + L"\\" + name, part = target + L".part";
    DeleteFileW(part.c_str());
    DBI_CHECK(CopyFileW(source.c_str(), part.c_str(), FALSE), L"copy");
    SetFileAttributesW(part.c_str(), FILE_ATTRIBUTE_NORMAL);  // a read-only share hands over READONLY
    Handle handle(CreateFileW(part.c_str(), GENERIC_READ | DELETE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    const DWORD open_error = GetLastError();
    require(static_cast<bool>(handle), open_error, L"part_open");
    if (handle_sha256(handle.get(), boot::max_file_bytes) != file.sha256) {
        FILE_DISPOSITION_INFO dispose{TRUE};
        SetFileInformationByHandle(handle.get(), FileDispositionInfo, &dispose, sizeof(dispose));
        throw Failure{ERROR_INVALID_IMAGE_HASH, L"hash_mismatch"};
    }
    std::vector<BYTE> buffer(sizeof(FILE_RENAME_INFO) + target.size() * sizeof(wchar_t));
    auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
    rename->ReplaceIfExists = TRUE;
    rename->FileNameLength = static_cast<DWORD>(target.size() * sizeof(wchar_t));
    memcpy(rename->FileName, target.c_str(), target.size() * sizeof(wchar_t));
    DBI_CHECK(SetFileInformationByHandle(handle.get(), FileRenameInfo, rename, static_cast<DWORD>(buffer.size())), L"install");
}
// Creates or repoints DbiWorkspaceSession (LocalSystem, demand start) at the installed copy and
// starts it. An already running session counts only when it runs this same installed manifest.
void start_session(const std::wstring& bin, const std::wstring& manifest) {
    const auto image = L"\"" + bin + L"\\WorkspaceSession.exe\"";
    struct Svc { SC_HANDLE h; ~Svc() { if (h) CloseServiceHandle(h); } };
    Svc manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE)};
    const DWORD manager_error = GetLastError();
    require(manager.h != nullptr, manager_error, L"scm");
    Svc service{OpenServiceW(manager.h, session_service, SERVICE_CHANGE_CONFIG | SERVICE_START | SERVICE_QUERY_STATUS)};
    const DWORD open_error = GetLastError();
    if (!service.h) {
        require(open_error == ERROR_SERVICE_DOES_NOT_EXIST, open_error, L"service_open");
        service.h = CreateServiceW(manager.h, session_service, L"DBI Workspace Session", SERVICE_CHANGE_CONFIG | SERVICE_START | SERVICE_QUERY_STATUS,
                                   SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL, image.c_str(),
                                   nullptr, nullptr, nullptr, L"LocalSystem", nullptr);
        const DWORD create_error = GetLastError();
        require(service.h != nullptr, create_error, L"service_create");
    } else {
        SERVICE_STATUS_PROCESS current{};
        DWORD bytes{};
        DBI_CHECK(QueryServiceStatusEx(service.h, SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE*>(&current), sizeof(current), &bytes),
                  L"service_query");
        if (current.dwCurrentState != SERVICE_STOPPED) {
            require(read_text(L"BootInstalledManifest") == manifest, ERROR_SERVICE_ALREADY_RUNNING, L"session_running_other");
            return;
        }
        DBI_CHECK(ChangeServiceConfigW(service.h, SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL, image.c_str(),
                                       nullptr, nullptr, nullptr, L"LocalSystem", L"", nullptr), L"service_config");
    }
    DBI_CHECK(StartServiceW(service.h, 0, nullptr), L"service_start");
}
// Viewer images only (layer marker ViewerListener == viewer::contract): once first-boot setup is
// over, leave Setup\Upgrade=1 and the user-OOBE switches for the next TermService start. In the
// preparation VM this lands in the layer's prepared state, so every workspace VM boots with its
// RDP/HvSocket listeners up - what the in-layer WorkspaceSession used to do there (I-55: action
// "none"). Restarting an already running TermService at run time left no listener on 26100.9711
// (I-92), and Upgrade written offline before setup broke OOBE (I-41), hence after setup only.
// Recorded as BootViewerPrepared (Win32).
bool prepare_viewer_boot() {
    DWORD marker{}, bytes = sizeof(marker);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, runtime_key, L"ViewerListener", RRF_RT_REG_DWORD, nullptr, &marker, &bytes) != ERROR_SUCCESS ||
        marker != workspace::viewer::contract)
        return true;  // not a viewer image: nothing to prepare
    DWORD setup{1}, oobe{1};
    bytes = sizeof(setup);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SYSTEM\Setup)", L"SystemSetupInProgress", RRF_RT_REG_DWORD, nullptr, &setup, &bytes) != ERROR_SUCCESS)
        return false;
    bytes = sizeof(oobe);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SYSTEM\Setup)", L"OOBEInProgress", RRF_RT_REG_DWORD, nullptr, &oobe, &bytes) != ERROR_SUCCESS)
        return false;
    if (!workspace::viewer::setup_complete(setup, oobe)) return false;  // try again on the next pass
    const DWORD zero = 0, one = 1;
    const wchar_t* key = LR"(SOFTWARE\Microsoft\Windows\CurrentVersion\OOBE)";
    LSTATUS result = RegSetKeyValueW(HKEY_LOCAL_MACHINE, key, L"LaunchUserOOBE", REG_DWORD, &zero, sizeof(zero));
    if (!result) result = RegSetKeyValueW(HKEY_LOCAL_MACHINE, key, L"SkipUserOOBE", REG_DWORD, &one, sizeof(one));
    if (!result) result = RegSetKeyValueW(HKEY_LOCAL_MACHINE, key, L"SkipMachineOOBE", REG_DWORD, &one, sizeof(one));
    if (!result) result = RegSetKeyValueW(HKEY_LOCAL_MACHINE, LR"(SYSTEM\Setup)", L"Upgrade", REG_DWORD, &one, sizeof(one));
    if (!result) RegFlushKey(HKEY_LOCAL_MACHINE);
    record(L"BootViewerPrepared", static_cast<DWORD>(result));
    return true;
}
// One attempt: manifest, install, start. Throws Failure with the step that failed.
void install_payload(const std::wstring& manifest_path) {
    record_text(L"BootStep", L"manifest");
    const auto text = read_small(manifest_path);
    std::vector<boot::PayloadFile> files;
    try { files = boot::parse_manifest(text); }
    catch (const std::exception&) { throw Failure{ERROR_INVALID_DATA, L"manifest_invalid"}; }
    // The manifest's own digest identifies the payload; the host pins the same value.
    const auto manifest = workspace::wide(sha256_bytes(text.data(), text.size()));
    record_text(L"BootManifestSha256", manifest);
    record_text(L"BootStep", L"install");
    const auto bin = bin_directory();
    if (read_text(L"BootInstalledManifest") != manifest) {
        for (const auto& file : files) install(bin, file);
        // Recorded before the start, so a retry after a slow start (1053) neither reinstalls
        // over a running session nor mistakes it for another manifest's.
        record_text(L"BootInstalledManifest", manifest);
    }
    record_text(L"BootStep", L"start_session");
    start_session(bin, manifest);
}
// Waits (cancellable) for the payload, then installs it, retrying a transient failure a few
// times; returns the final Win32 result (also recorded).
DWORD run() {
    record(L"BootResult", ERROR_IO_PENDING);
    record_text(L"BootStep", L"wait_payload");
    const auto manifest_path = std::wstring(boot::share_root) + L"\\manifest.json";
    bool viewer_prepared = false;
    for (;;) {
        if (!viewer_prepared) viewer_prepared = prepare_viewer_boot();
        if (GetFileAttributesW(manifest_path.c_str()) != INVALID_FILE_ATTRIBUTES) break;
        const auto waited = WaitForSingleObject(stop_event, 2000);
        if (waited == WAIT_TIMEOUT) continue;
        const DWORD result = waited == WAIT_OBJECT_0 ? ERROR_CANCELLED : GetLastError();
        record_text(L"BootStep", waited == WAIT_OBJECT_0 ? L"cancelled" : L"wait_failed");
        record(L"BootResult", result);
        return result;
    }
    Failure last{ERROR_GEN_FAILURE, L"unknown"};
    for (int attempt = 0; attempt < 3; ++attempt) {
        try {
            install_payload(manifest_path);
            record_text(L"BootStep", L"done");
            record(L"BootResult", ERROR_SUCCESS);
            return ERROR_SUCCESS;
        } catch (const Failure& failure) {
            last = failure;
        } catch (...) {
            last = Failure{ERROR_UNHANDLED_EXCEPTION, L"unexpected"};
        }
        // A bad manifest or digest does not get better by waiting; a share read might.
        if (last.code == ERROR_INVALID_DATA || last.code == ERROR_INVALID_IMAGE_HASH || last.code == ERROR_SERVICE_ALREADY_RUNNING) break;
        if (WaitForSingleObject(stop_event, 2000) != WAIT_TIMEOUT) { last = Failure{ERROR_CANCELLED, L"cancelled"}; break; }
    }
    record_text(L"BootStep", last.step);
    record(L"BootResult", last.code);
    return last.code;
}
void WINAPI service_main(DWORD, wchar_t**) {
    Handle stop(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    stop_event = stop.get();
    status_handle = RegisterServiceCtrlHandlerExW(service_name, control, nullptr);
    if (!status_handle) return;
    if (!stop) { publish(SERVICE_STOPPED, ERROR_NOT_ENOUGH_MEMORY); return; }
    publish(SERVICE_START_PENDING);
    // Only an image prepared for DBI has the runtime key; anywhere else this does nothing.
    if (!workspace::enabled_image()) { publish(SERVICE_STOPPED, ERROR_NOT_SUPPORTED); return; }
    publish(SERVICE_RUNNING);
    const auto result = run();
    publish(SERVICE_STOPPED, result == ERROR_CANCELLED ? NO_ERROR : result);
}
}

int wmain(int argc, wchar_t** argv) {
    // Service only: any interactive invocation is refused, like WorkspaceSession.
    if (argc > 1) { (void)argv; return ERROR_INVALID_PARAMETER; }
    SERVICE_TABLE_ENTRYW table[] = {{const_cast<wchar_t*>(service_name), service_main}, {nullptr, nullptr}};
    return StartServiceCtrlDispatcherW(table) ? 0 : static_cast<int>(GetLastError());
}
