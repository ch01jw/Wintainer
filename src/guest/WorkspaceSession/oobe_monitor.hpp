#pragma once
// Guest-only monitor stabilization. The private completion signal (task deletion + WNF 999) needs a
// known build family, the analyzed UserOOBE.dll (exact hash) and the exact guest UBR where that path
// was observed (oobe_monitor_plan.hpp, D-20261102-03). A guest without the monitor task has nothing to
// complete: that path touches nothing and needs no row (D-20261129-01; the guest says so, `analyzed`).
// I-67 documents the copied 29683 code and its lab completion runs (I-68, I-71) validate
// the boundary there; for 26100 the evidence is static (I-88, and I-189 for its second DLL) and every run so far
// took the task-absent path.
// Task Scheduler calls are synchronous. Run this only in the service's owned
// helper job, so a blocked COM call cannot outlive the parent's deadline.
#include "common/workspace_bootstrap.hpp"
#include "oobe_monitor_plan.hpp"
#include <taskschd.h>
#include <wrl/client.h>
#include <wincrypt.h>
#include <array>
#include <vector>

namespace dbi::guest::workspace::oobe_monitor {
using Microsoft::WRL::ComPtr;
constexpr auto class_id = L"{1A1BDCF1-7EBF-427B-BE56-8D7D2B3D6043}";
constexpr ULONGLONG state_name = 0x04840122A3BC1875ULL;
struct Outcome {
    DWORD error = ERROR_GEN_FAILURE;
    HRESULT detail = E_FAIL;
    const wchar_t* step = L"identity";
    ULONG before_stamp{}, before_size{}, before_value{};
    ULONG publish_stamp{}, publish_size{}, publish_value{};
    ULONG after_stamp{};
    bool task_deleted = false;
    // What the pin was checked against, recorded for the host (viewer_preparation): the guest's own
    // CurrentBuild and UBR, and the UserOOBE.dll hash once it was computed.
    std::wstring build;
    DWORD ubr{};
    std::array<BYTE, 32> dll{};
    bool dll_hashed = false;
    // Whether the pin table has a row for this build family and this DLL. False on a Windows part this package
    // never saw: then only the task-absent path can succeed, and the host holds the desktop longer in qualify.
    bool analyzed = false;
};
struct Failure { HRESULT code; };
inline void checked(HRESULT hr) { if (FAILED(hr)) throw Failure{hr}; }
inline void require(bool value, DWORD error) {
    if (!value) throw Failure{HRESULT_FROM_WIN32(error)};
}
inline void win32(BOOL value) {
    if (!value) {
        const auto error = GetLastError();
        throw Failure{HRESULT_FROM_WIN32(error ? error : ERROR_GEN_FAILURE)};
    }
}
struct Bstr {
    BSTR value{};
    Bstr() = default;
    explicit Bstr(const wchar_t* text) : value(SysAllocString(text)) {
        require(value != nullptr, ERROR_NOT_ENOUGH_MEMORY);
    }
    ~Bstr() { SysFreeString(value); }
    Bstr(const Bstr&) = delete;
    Bstr& operator=(const Bstr&) = delete;
    bool is(const wchar_t* expected) const { return value && _wcsicmp(value, expected) == 0; }
};
inline std::wstring registry_string(const wchar_t* key, const wchar_t* name) {
    wchar_t buffer[1024]{};
    DWORD bytes = sizeof(buffer);
    const auto result = RegGetValueW(HKEY_LOCAL_MACHINE, key, name,
        RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, buffer, &bytes);
    require(result == ERROR_SUCCESS, static_cast<DWORD>(result));
    require(bytes >= sizeof(wchar_t) && bytes <= sizeof(buffer) &&
            bytes % sizeof(wchar_t) == 0 && buffer[bytes / sizeof(wchar_t) - 1] == L'\0', ERROR_INVALID_DATA);
    return std::wstring(buffer, bytes / sizeof(wchar_t) - 1);
}
inline DWORD registry_dword(const wchar_t* key, const wchar_t* name) {
    DWORD value{}, bytes = sizeof(value);
    const auto result = RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_DWORD, nullptr, &value, &bytes);
    require(result == ERROR_SUCCESS, static_cast<DWORD>(result));
    return value;
}
inline void check_system() {
    HANDLE raw{};
    win32(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw));
    Handle token(raw);
    DWORD bytes{};
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &bytes);
    require(bytes >= sizeof(TOKEN_USER) && bytes <= 4096, ERROR_INVALID_DATA);
    std::vector<BYTE> data(bytes);
    win32(GetTokenInformation(token.get(), TokenUser, data.data(), bytes, &bytes));
    require(IsWellKnownSid(reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid, WinLocalSystemSid) != FALSE,
            ERROR_PRIVILEGE_NOT_HELD);
}
// Updating Windows is allowed. The private boundary is the analyzed UserOOBE.dll within a
// known build family: on another DLL (or build family) nothing private is done (D-20261102-03),
// and the agent hands the desktop only to a caller that accepts the unverified part and checks
// it on the PC (D-20261129-01, WorkspaceAgent viewer_unprepared).
inline std::wstring guest_build() {
    return registry_string(LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion)", L"CurrentBuild");
}
// 0 when unreadable, which may_publish never accepts.
inline DWORD guest_ubr() {
    DWORD value{}, bytes = sizeof(value);
    return RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion)", L"UBR",
                        RRF_RT_REG_DWORD, nullptr, &value, &bytes) == ERROR_SUCCESS ? value : 0;
}
// Hashes UserOOBE.dll into `digest` (and sets `hashed`), so a refusal still says which DLL it saw.
// Returns the row for this build family and DLL, or nullptr when the table has none. Where the DLL
// is and how it is registered must be as analyzed in every case (those checks throw).
inline const Pin* check_binary(const std::wstring& build, std::array<BYTE, 32>& digest, bool& hashed) {
    wchar_t system[MAX_PATH + 1]{};
    const auto chars = GetSystemDirectoryW(system, MAX_PATH + 1);
    require(chars > 0 && chars <= MAX_PATH, ERROR_BAD_PATHNAME);
    const std::wstring path = std::wstring(system, chars) + LR"(\oobe\UserOOBE.dll)";
    constexpr auto server = LR"(SOFTWARE\Classes\CLSID\{1A1BDCF1-7EBF-427B-BE56-8D7D2B3D6043}\InprocServer32)";
    require(_wcsicmp(registry_string(server, nullptr).c_str(), path.c_str()) == 0 &&
            registry_string(server, L"ThreadingModel") == L"Both", ERROR_INVALID_DATA);
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    require(static_cast<bool>(file), GetLastError());
    BY_HANDLE_FILE_INFORMATION info{};
    win32(GetFileInformationByHandle(file.get(), &info));
    require(!(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
            info.nFileSizeHigh == 0 && info.nFileSizeLow > 0 && info.nFileSizeLow <= 8 * 1024 * 1024, ERROR_INVALID_DATA);
    struct Provider { HCRYPTPROV value{}; ~Provider() { if (value) CryptReleaseContext(value, 0); } } provider;
    struct Hash { HCRYPTHASH value{}; ~Hash() { if (value) CryptDestroyHash(value); } } hash;
    win32(CryptAcquireContextW(&provider.value, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT));
    win32(CryptCreateHash(provider.value, CALG_SHA_256, 0, 0, &hash.value));
    std::array<BYTE, 65536> buffer{};
    DWORD total{};
    for (;;) {
        DWORD count{};
        win32(ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr));
        if (!count) break;
        require(total <= info.nFileSizeLow && count <= info.nFileSizeLow - total, ERROR_INVALID_DATA);
        win32(CryptHashData(hash.value, buffer.data(), count, 0));
        total += count;
    }
    require(total == info.nFileSizeLow, ERROR_READ_FAULT);
    DWORD bytes = static_cast<DWORD>(digest.size());
    win32(CryptGetHashParam(hash.value, HP_HASHVAL, digest.data(), &bytes, 0));
    require(bytes == digest.size(), ERROR_INVALID_DATA);
    hashed = true;
    return find_pin(build, digest);
}
// How long the monitor task may stay unregistered before an image with user OOBE off
// is treated as having none (registration on 29683 was already present at request time).
constexpr ULONGLONG absent_wait_ms = 20000;
// LaunchUserOOBE=0 and SkipUserOOBE=1, as WorkspaceSession's user_oobe_off step writes them.
inline bool user_oobe_disabled() {
    constexpr auto oobe = LR"(SOFTWARE\Microsoft\Windows\CurrentVersion\OOBE)";
    DWORD launch{1}, skip{0}, bytes = sizeof(DWORD);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, oobe, L"LaunchUserOOBE", RRF_RT_REG_DWORD, nullptr, &launch, &bytes) != ERROR_SUCCESS) return false;
    bytes = sizeof(DWORD);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, oobe, L"SkipUserOOBE", RRF_RT_REG_DWORD, nullptr, &skip, &bytes) != ERROR_SUCCESS) return false;
    return launch == 0 && skip == 1;
}
inline void check_task(IRegisteredTask* task) {
    Bstr path;
    checked(task->get_Path(&path.value));
    require(path.is(task_path), ERROR_INVALID_DATA);
    ComPtr<ITaskDefinition> definition;
    checked(task->get_Definition(definition.GetAddressOf()));
    ComPtr<IPrincipal> principal;
    checked(definition->get_Principal(principal.GetAddressOf()));
    Bstr user;
    checked(principal->get_UserId(&user.value));
    require(user.is(L"SYSTEM") || user.is(L"S-1-5-18") || user.is(L"NT AUTHORITY\\SYSTEM"), ERROR_ACCESS_DENIED);
    ComPtr<IActionCollection> actions;
    checked(definition->get_Actions(actions.GetAddressOf()));
    LONG count{};
    checked(actions->get_Count(&count));
    require(count == 1, ERROR_INVALID_DATA);
    ComPtr<IAction> action;
    checked(actions->get_Item(1, action.GetAddressOf()));
    TASK_ACTION_TYPE type{};
    checked(action->get_Type(&type));
    require(type == TASK_ACTION_COM_HANDLER, ERROR_INVALID_DATA);
    ComPtr<IComHandlerAction> handler;
    checked(action.As(&handler));
    Bstr clsid, data;
    checked(handler->get_ClassId(&clsid.value));
    checked(handler->get_Data(&data.value));
    require(clsid.is(class_id) && (!data.value || SysStringLen(data.value) == 0), ERROR_INVALID_DATA);
}
inline std::vector<std::wstring> running(ITaskService* service) {
    ComPtr<IRunningTaskCollection> collection;
    checked(service->GetRunningTasks(TASK_ENUM_HIDDEN, collection.GetAddressOf()));
    LONG count{};
    checked(collection->get_Count(&count));
    require(count >= 0 && count <= 4096, ERROR_INVALID_DATA);
    std::vector<std::wstring> matches;
    for (LONG i = 1; i <= count; ++i) {
        VARIANT index{}; index.vt = VT_I4; index.lVal = i;
        ComPtr<IRunningTask> task;
        checked(collection->get_Item(index, task.GetAddressOf()));
        Bstr path;
        checked(task->get_Path(&path.value));
        if (path.is(task_path)) {
            Bstr instance;
            checked(task->get_InstanceGuid(&instance.value));
            GUID id{};
            require(instance.value != nullptr, ERROR_INVALID_DATA);
            checked(CLSIDFromString(instance.value, &id));
            require(id != GUID{}, ERROR_INVALID_DATA);
            matches.emplace_back(instance.value, SysStringLen(instance.value));
        }
    }
    return matches;
}
inline void pause(HANDLE stop, DWORD milliseconds) {
    const auto status = WaitForSingleObject(stop, milliseconds);
    require(status == WAIT_TIMEOUT, status == WAIT_OBJECT_0 ? ERROR_CANCELLED : GetLastError());
}
inline void check_deadline(HANDLE stop, ULONGLONG deadline) {
    pause(stop, 0);
    require(within_deadline(GetTickCount64(), deadline), ERROR_TIMEOUT);
}
inline Outcome complete(HANDLE stop) {
    Outcome out;
    try {
        check_system();
        require(registry_dword(LR"(SYSTEM\Setup)", L"SystemSetupInProgress") == 0 &&
                registry_dword(LR"(SYSTEM\Setup)", L"OOBEInProgress") == 0, ERROR_NOT_READY);
        // What this guest is, recorded for the host. A build family or a DLL without a row is not refused
        // here: only the completion of a registered task needs the row (present_refusal below).
        out.step = L"build_pin";
        out.build = guest_build();
        out.ubr = guest_ubr();
        const bool family = build_known(out.build);
        out.step = L"dll_hash";
        const Pin* pin = nullptr;
        try { pin = check_binary(out.build, out.dll, out.dll_hashed); }
        catch (const Failure&) {
            // In a build family nobody analyzed, a UserOOBE.dll that is not where and how the analyzed ones are
            // says only that the family is unknown: refused as that (build_pin 1306, as before D-20261129-01).
            if (family) throw;
            out.step = L"build_pin";
            throw Failure{HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH)};
        }
        out.analyzed = family && pin != nullptr;
        const auto deadline = GetTickCount64() + 60000;
        out.step = L"connect";
        checked(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        struct ComLifetime { ~ComLifetime() { CoUninitialize(); } } com;
        ComPtr<ITaskService> service;
        checked(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                 IID_PPV_ARGS(service.GetAddressOf())));
        VARIANT empty{};
        checked(service->Connect(empty, empty, empty, empty));
        ComPtr<ITaskFolder> folder;
        Bstr root(L"\\"), name(task_name);
        checked(service->GetFolder(root.value, folder.GetAddressOf()));
        check_deadline(stop, deadline);
        ComPtr<IRegisteredTask> task;
        out.step = L"wait_task";
        const auto absent_after = GetTickCount64() + absent_wait_ms;
        for (;;) {
            const auto hr = folder->GetTask(name.value, task.ReleaseAndGetAddressOf());
            check_deadline(stop, deadline);
            if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) checked(hr);
            // Absence alone cannot establish completion: registration may be
            // delayed. No persistent receipt from another attempt/boot is used.
            // An image whose answer file skipped machine and user OOBE (the
            // platform-style one, D-20261028-02) never registers the monitor
            // (I-92: absent on 26100.9711); with the user-OOBE switches still
            // off after the wait, there is nothing to complete. Whether a build
            // registers it later anyway is what qualify's desktop hold checks.
            const bool over = !within_deadline(GetTickCount64(), absent_after);
            const auto next = task_wait(SUCCEEDED(hr), over, over && user_oobe_disabled());
            if (next == TaskWait::present) break;
            if (next == TaskWait::absent_done) {
                out.step = L"task_absent_user_oobe_off";
                out.error = ERROR_SUCCESS; out.detail = S_OK;
                return out;
            }
            pause(stop, 250);
        }
        // The task exists, so completing it deletes it and publishes the private WNF state: only with an
        // analyzed DLL of a known build family, on the exact guest UBR where that path was observed
        // (Pin::publish_ubr, D-20261102-03). The step says which of the three was missing (1306).
        if (const auto refused = present_refusal(family, pin, out.ubr)) {
            out.step = refused;
            throw Failure{HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH)};
        }
        out.step = L"task_identity";
        check_task(task.Get());
        auto instances = running(service.Get());
        check_deadline(stop, deadline);
        while (instances.empty()) {
            pause(stop, 250);
            instances = running(service.Get());
            check_deadline(stop, deadline);
        }
        require(instances.size() == 1, ERROR_NOT_READY);
        using Query = LONG (NTAPI*)(const ULONGLONG*, const void*, const void*, ULONG*, void*, ULONG*);
        using Publish = LONG (NTAPI*)(ULONGLONG, const void*, const void*, ULONG, const void*);
        const auto ntdll = GetModuleHandleW(L"ntdll.dll");
        require(ntdll != nullptr, ERROR_MOD_NOT_FOUND);
        const auto query = reinterpret_cast<Query>(GetProcAddress(ntdll, "NtQueryWnfStateData"));
        const auto publish = reinterpret_cast<Publish>(GetProcAddress(ntdll, "RtlPublishWnfStateData"));
        require(query && publish, ERROR_PROC_NOT_FOUND);
        out.step = L"state_before";
        out.before_size = sizeof(ULONG);
        const auto before = query(&state_name, nullptr, nullptr, &out.before_stamp, &out.before_value, &out.before_size);
        if (before < 0) checked(HRESULT_FROM_NT(before));
        require(may_complete(before, out.before_stamp, out.before_size, out.before_value), ERROR_NOT_READY);
        pause(stop, 0);
        checked(folder->GetTask(name.value, task.ReleaseAndGetAddressOf()));
        check_task(task.Get());
        require(running(service.Get()) == instances, ERROR_RETRY);
        check_deadline(stop, deadline);
        out.step = L"delete_task";
        checked(folder->DeleteTask(name.value, 0));
        out.task_deleted = true;
        check_deadline(stop, deadline);
        // Reapply the native guard after deletion, immediately before publish.
        // A changed/unknown state leaves a recorded partial attempt and no Ready.
        out.step = L"state_before_publish";
        out.publish_size = sizeof(ULONG);
        const auto fresh = query(&state_name, nullptr, nullptr, &out.publish_stamp, &out.publish_value, &out.publish_size);
        if (fresh < 0) checked(HRESULT_FROM_NT(fresh));
        require(may_complete(fresh, out.publish_stamp, out.publish_size, out.publish_value), ERROR_NOT_READY);
        check_deadline(stop, deadline);
        out.step = L"publish_completion";
        const ULONG completed = 999;
        const auto published = publish(state_name, nullptr, &completed, sizeof(completed), nullptr);
        if (published < 0) checked(HRESULT_FROM_NT(published));
        require(published == 0, ERROR_INVALID_DATA);
        out.step = L"wait_completion";
        const auto complete_deadline = GetTickCount64() + 20000;
        for (;;) {
            const auto remaining = running(service.Get());
            check_deadline(stop, complete_deadline);
            if (remaining.empty()) break;
            pause(stop, 250);
        }
        const auto absent = folder->GetTask(name.value, task.ReleaseAndGetAddressOf());
        check_deadline(stop, complete_deadline);
        require(absent == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND), ERROR_INVALID_DATA);
        ULONG size = sizeof(ULONG), value{};
        const auto after = query(&state_name, nullptr, nullptr, &out.after_stamp, &value, &size);
        check_deadline(stop, complete_deadline);
        if (after < 0) checked(HRESULT_FROM_NT(after));
        require(completion_observed(after, out.after_stamp, size, value), ERROR_INVALID_DATA);
        out.error = ERROR_SUCCESS; out.detail = S_OK; out.step = L"completed";
    } catch (const Failure& failure) {
        out.detail = failure.code;
        out.error = HRESULT_FACILITY(failure.code) == FACILITY_WIN32 ? HRESULT_CODE(failure.code) : ERROR_GEN_FAILURE;
        if (!out.error) out.error = ERROR_GEN_FAILURE;
    } catch (...) { out.error = ERROR_UNHANDLED_EXCEPTION; out.detail = E_UNEXPECTED; }
    return out;
}
}
