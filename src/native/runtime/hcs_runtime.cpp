#include "runtime/hcs_runtime.hpp"

#include <computecore.h>
#include <objbase.h>

namespace dbi::runtime {

Json enable_all_privileges() {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &raw)) {
        return Json{{"ok", false}, {"last_error", GetLastError()}};
    }
    const Handle token(raw);
    DWORD size = 0;
    GetTokenInformation(token.get(), TokenPrivileges, nullptr, 0, &size);
    std::vector<unsigned char> buffer(size ? size : 1);
    if (!GetTokenInformation(token.get(), TokenPrivileges, buffer.data(), size, &size)) {
        return Json{{"ok", false}, {"last_error", GetLastError()}};
    }
    auto* privileges = reinterpret_cast<TOKEN_PRIVILEGES*>(buffer.data());
    Json enabled = Json::array();
    Json refused = Json::array();
    for (DWORD i = 0; i < privileges->PrivilegeCount; ++i) {
        TOKEN_PRIVILEGES one{};
        one.PrivilegeCount = 1;
        one.Privileges[0].Luid = privileges->Privileges[i].Luid;
        one.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        wchar_t name[64]{};
        DWORD length = 64;
        LookupPrivilegeNameW(nullptr, &privileges->Privileges[i].Luid, name, &length);
        if (AdjustTokenPrivileges(token.get(), FALSE, &one, sizeof(one), nullptr, nullptr) &&
            GetLastError() == ERROR_SUCCESS) {
            enabled.push_back(utf8(name));
        } else {
            refused.push_back(utf8(name));
        }
    }
    return Json{{"ok", true}, {"enabled", enabled}, {"not_enabled", refused}};
}


ServiceIdentity::ServiceIdentity(std::string_view service_name) {
    detail_ = Json{{"service", std::string(service_name)}, {"impersonating", false}};

    // SeDebugPrivilege first: opening another service's process needs it.
    HANDLE own_raw = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &own_raw)) {
        const Handle own(own_raw);
        LUID luid{};
        if (LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &luid)) {
            TOKEN_PRIVILEGES tp{};
            tp.PrivilegeCount = 1;
            tp.Privileges[0].Luid = luid;
            tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            AdjustTokenPrivileges(own.get(), FALSE, &tp, sizeof(tp), nullptr, nullptr);
            detail_["se_debug"] = GetLastError() == ERROR_SUCCESS;
        }
    }

    const SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) { detail_["why"] = "OpenSCManager failed"; detail_["last_error"] = GetLastError(); return; }
    const SC_HANDLE service = OpenServiceW(manager, wide(service_name).c_str(), SERVICE_QUERY_STATUS);
    if (!service) {
        detail_["why"] = "OpenService failed";
        detail_["last_error"] = GetLastError();
        CloseServiceHandle(manager);
        return;
    }
    SERVICE_STATUS_PROCESS status{};
    DWORD needed = 0;
    const bool queried = QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
                                              reinterpret_cast<LPBYTE>(&status), sizeof(status), &needed) != 0;
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    if (!queried || status.dwProcessId == 0) {
        detail_["why"] = "the service is not running";
        return;
    }
    detail_["service_pid"] = status.dwProcessId;

    const Handle process(OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, status.dwProcessId));
    if (!process) { detail_["why"] = "OpenProcess failed"; detail_["last_error"] = GetLastError(); return; }
    HANDLE token_raw = nullptr;
    if (!OpenProcessToken(process.get(), TOKEN_DUPLICATE | TOKEN_QUERY, &token_raw)) {
        detail_["why"] = "OpenProcessToken failed";
        detail_["last_error"] = GetLastError();
        return;
    }
    const Handle token(token_raw);
    HANDLE duplicate_raw = nullptr;
    if (!DuplicateTokenEx(token.get(), TOKEN_IMPERSONATE | TOKEN_QUERY, nullptr, SecurityImpersonation,
                          TokenImpersonation, &duplicate_raw)) {
        detail_["why"] = "DuplicateTokenEx failed";
        detail_["last_error"] = GetLastError();
        return;
    }
    const Handle duplicate(duplicate_raw);
    if (!SetThreadToken(nullptr, duplicate.get())) {
        detail_["why"] = "SetThreadToken failed";
        detail_["last_error"] = GetLastError();
        return;
    }
    impersonating_ = true;
    detail_["impersonating"] = true;
}

ServiceIdentity::~ServiceIdentity() {
    if (impersonating_) SetThreadToken(nullptr, nullptr);
}

namespace {

// How long we wait for an operation that the platform runs synchronously enough to wait on. Create
// and start are fast (the platform's own pipeline shows sub-second creates); a longer wait here only
// delays the report of something that has already gone wrong.
constexpr DWORD kOperationTimeoutMs = 60000;

template <class Fn>
Fn resolve(void* module, const char* name) {
    return reinterpret_cast<Fn>(GetProcAddress(static_cast<HMODULE>(module), name));
}

// One operation, closed however the call leaves. HCS operations are handles like any other, and the
// failure path is where they get dropped.
class Operation {
public:
    Operation(decltype(&HcsCreateOperation) make, decltype(&HcsCloseOperation) release)
        : release_(release) {
        value_ = make(nullptr, nullptr);
    }
    ~Operation() { if (value_) release_(value_); }
    Operation(const Operation&) = delete;
    Operation& operator=(const Operation&) = delete;
    HCS_OPERATION get() const { return value_; }
    explicit operator bool() const { return value_ != nullptr; }

private:
    HCS_OPERATION value_ = nullptr;
    decltype(&HcsCloseOperation) release_;
};
}

ComputeSystem::~ComputeSystem() {
    // Closing a system handle does not stop the system unless its document asked for that. The
    // close export is resolved by Hcs, so a system whose Hcs is already gone just leaks the handle
    // into process exit - which is why Hcs outlives the systems it makes.
    if (handle_) {
        const HMODULE module = GetModuleHandleW(L"computecore.dll");
        const auto close = module ? reinterpret_cast<decltype(&HcsCloseComputeSystem)>(
                                        GetProcAddress(module, "HcsCloseComputeSystem"))
                                  : nullptr;
        if (close) close(static_cast<HCS_SYSTEM>(handle_));
        handle_ = nullptr;
    }
}

ComputeSystem::ComputeSystem(ComputeSystem&& other) noexcept
    : handle_(other.handle_), id_(std::move(other.id_)) {
    other.handle_ = nullptr;
}

ComputeSystem& ComputeSystem::operator=(ComputeSystem&& other) noexcept {
    if (this != &other) {
        this->~ComputeSystem();
        handle_ = other.handle_;
        id_ = std::move(other.id_);
        other.handle_ = nullptr;
    }
    return *this;
}

Hcs::Hcs() {
    module_ = LoadLibraryExW(L"computecore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    module_name_ = "computecore.dll";
    if (!module_) {
        module_ = LoadLibraryExW(L"vmcompute.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        module_name_ = "vmcompute.dll";
    }
    if (!module_) throw Error("hcs_library_unavailable", hex_code(GetLastError()));

    create_operation_ = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module_), "HcsCreateOperation"));
    close_operation_ = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module_), "HcsCloseOperation"));
    wait_result_ = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module_), "HcsWaitForOperationResult"));
    create_system_ = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module_), "HcsCreateComputeSystem"));
    start_system_ = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module_), "HcsStartComputeSystem"));
    terminate_system_ = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module_), "HcsTerminateComputeSystem"));
    shutdown_system_ = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module_), "HcsShutDownComputeSystem"));
    open_system_ = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module_), "HcsOpenComputeSystem"));
    close_system_ = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module_), "HcsCloseComputeSystem"));
    modify_system_ = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module_), "HcsModifyComputeSystem"));
    save_system_ = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module_), "HcsSaveComputeSystem"));
    pause_system_ = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module_), "HcsPauseComputeSystem"));
    get_properties_ = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module_), "HcsGetComputeSystemProperties"));
    enumerate_systems_ = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module_), "HcsEnumerateComputeSystems"));

    if (!create_operation_ || !close_operation_ || !wait_result_ || !create_system_ || !start_system_ ||
        !terminate_system_ || !close_system_) {
        FreeLibrary(static_cast<HMODULE>(module_));
        module_ = nullptr;
        throw Error("hcs_export_unavailable",
                    module_name_ + " does not offer the compute system lifecycle exports");
    }
}

Hcs::~Hcs() {
    // Deliberately not freeing: a compute system handle made from this module can outlive the Hcs
    // object in a caller that moved it, and unloading the module under it would turn a leak into a
    // crash. The module stays for the life of the process, as computecore does in every other
    // process that uses it.
}

long Hcs::create(std::string_view id, const Json& document, ComputeSystem& out, Json& detail) {
    const auto make = reinterpret_cast<decltype(&HcsCreateOperation)>(create_operation_);
    const auto release = reinterpret_cast<decltype(&HcsCloseOperation)>(close_operation_);
    const auto wait = reinterpret_cast<decltype(&HcsWaitForOperationResult)>(wait_result_);
    const auto create_system = reinterpret_cast<decltype(&HcsCreateComputeSystem)>(create_system_);

    Operation operation(make, release);
    if (!operation) return HRESULT_FROM_WIN32(GetLastError());

    const std::wstring wide_id = wide(id);
    const std::wstring wide_document = wide(document.dump());
    HCS_SYSTEM system = nullptr;
    const HRESULT started =
        create_system(wide_id.c_str(), wide_document.c_str(), operation.get(), nullptr, &system);
    detail["create_hresult"] = hex_code(static_cast<unsigned long>(started));
    if (FAILED(started)) return started;

    PWSTR result = nullptr;
    const HRESULT finished = wait(operation.get(), kOperationTimeoutMs, &result);
    struct Text { PWSTR value; ~Text() { LocalFree(value); } } text{result};
    detail["result_hresult"] = hex_code(static_cast<unsigned long>(finished));
    if (result && *result) detail["result"] = utf8(result);
    if (FAILED(finished)) {
        if (system) reinterpret_cast<decltype(&HcsCloseComputeSystem)>(close_system_)(system);
        return finished;
    }
    out.handle_ = system;
    out.id_ = std::string(id);
    return finished;
}

long Hcs::open_existing(std::string_view id, ComputeSystem& out, Json& detail) {
    if (!open_system_) return E_NOTIMPL;
    const auto open = reinterpret_cast<decltype(&HcsOpenComputeSystem)>(open_system_);
    HCS_SYSTEM system = nullptr;
    const HRESULT hr = open(wide(id).c_str(), GENERIC_ALL, &system);
    detail["open_hresult"] = hex_code(static_cast<unsigned long>(hr));
    if (FAILED(hr)) return hr;
    out.handle_ = system;
    out.id_ = std::string(id);
    return hr;
}

long Hcs::start(ComputeSystem& system, Json& detail) {
    if (!system.open()) return E_HANDLE;
    const auto make = reinterpret_cast<decltype(&HcsCreateOperation)>(create_operation_);
    const auto release = reinterpret_cast<decltype(&HcsCloseOperation)>(close_operation_);
    const auto wait = reinterpret_cast<decltype(&HcsWaitForOperationResult)>(wait_result_);
    const auto start_system = reinterpret_cast<decltype(&HcsStartComputeSystem)>(start_system_);

    Operation operation(make, release);
    if (!operation) return HRESULT_FROM_WIN32(GetLastError());
    // The platform's own pipeline passes NULL options for every start (H-20), so we do too rather
    // than invent a set.
    const HRESULT started =
        start_system(static_cast<HCS_SYSTEM>(system.handle()), operation.get(), nullptr);
    detail["start_hresult"] = hex_code(static_cast<unsigned long>(started));
    if (FAILED(started)) return started;
    PWSTR result = nullptr;
    const HRESULT finished = wait(operation.get(), kOperationTimeoutMs, &result);
    struct Text { PWSTR value; ~Text() { LocalFree(value); } } text{result};
    detail["result_hresult"] = hex_code(static_cast<unsigned long>(finished));
    if (result && *result) detail["result"] = utf8(result);
    return finished;
}

long Hcs::properties(ComputeSystem& system, Json& out, Json& detail) {
    if (!get_properties_) return E_NOTIMPL;
    if (!system.open()) return E_HANDLE;
    const auto make = reinterpret_cast<decltype(&HcsCreateOperation)>(create_operation_);
    const auto release = reinterpret_cast<decltype(&HcsCloseOperation)>(close_operation_);
    const auto wait = reinterpret_cast<decltype(&HcsWaitForOperationResult)>(wait_result_);
    const auto get = reinterpret_cast<decltype(&HcsGetComputeSystemProperties)>(get_properties_);

    Operation operation(make, release);
    if (!operation) return HRESULT_FROM_WIN32(GetLastError());
    const HRESULT started = get(static_cast<HCS_SYSTEM>(system.handle()), operation.get(), nullptr);
    detail["query_hresult"] = hex_code(static_cast<unsigned long>(started));
    if (FAILED(started)) return started;
    PWSTR result = nullptr;
    const HRESULT finished = wait(operation.get(), kOperationTimeoutMs, &result);
    struct Text { PWSTR value; ~Text() { LocalFree(value); } } text{result};
    detail["result_hresult"] = hex_code(static_cast<unsigned long>(finished));
    if (FAILED(finished) || !result) return finished;
    try { out = Json::parse(utf8(result)); }
    catch (const std::exception& error) { detail["parse_error"] = error.what(); }
    return finished;
}

long Hcs::modify(ComputeSystem& system, const Json& modification, Json& detail) {
    if (!modify_system_) return E_NOTIMPL;
    if (!system.open()) return E_HANDLE;
    const auto make = reinterpret_cast<decltype(&HcsCreateOperation)>(create_operation_);
    const auto release = reinterpret_cast<decltype(&HcsCloseOperation)>(close_operation_);
    const auto wait = reinterpret_cast<decltype(&HcsWaitForOperationResult)>(wait_result_);
    const auto modify_system = reinterpret_cast<decltype(&HcsModifyComputeSystem)>(modify_system_);

    Operation operation(make, release);
    if (!operation) return HRESULT_FROM_WIN32(GetLastError());
    // identity = nullptr: the platform's own modifies pass no explicit identity (H-16 cross-check), the
    // call runs as the caller. The modification document is sent exactly as the caller built it.
    const HRESULT started = modify_system(static_cast<HCS_SYSTEM>(system.handle()), operation.get(),
                                          wide(modification.dump()).c_str(), nullptr);
    detail["modify_hresult"] = hex_code(static_cast<unsigned long>(started));
    if (FAILED(started)) return started;
    PWSTR result = nullptr;
    const HRESULT finished = wait(operation.get(), kOperationTimeoutMs, &result);
    struct Text { PWSTR value; ~Text() { LocalFree(value); } } text{result};
    detail["result_hresult"] = hex_code(static_cast<unsigned long>(finished));
    if (result && *result) detail["result"] = utf8(result);
    return finished;
}

long Hcs::pause(ComputeSystem& system, const Json& options, Json& detail) {
    if (!pause_system_) return E_NOTIMPL;
    if (!system.open()) return E_HANDLE;
    const auto make = reinterpret_cast<decltype(&HcsCreateOperation)>(create_operation_);
    const auto release = reinterpret_cast<decltype(&HcsCloseOperation)>(close_operation_);
    const auto wait = reinterpret_cast<decltype(&HcsWaitForOperationResult)>(wait_result_);
    const auto pause_system = reinterpret_cast<decltype(&HcsPauseComputeSystem)>(pause_system_);

    Operation operation(make, release);
    if (!operation) return HRESULT_FROM_WIN32(GetLastError());
    const std::wstring opt = options.is_null() ? std::wstring() : wide(options.dump());
    const HRESULT started = pause_system(static_cast<HCS_SYSTEM>(system.handle()), operation.get(),
                                         opt.empty() ? nullptr : opt.c_str());
    detail["pause_hresult"] = hex_code(static_cast<unsigned long>(started));
    if (FAILED(started)) return started;
    PWSTR result = nullptr;
    const HRESULT finished = wait(operation.get(), kOperationTimeoutMs, &result);
    struct Text { PWSTR value; ~Text() { LocalFree(value); } } text{result};
    detail["result_hresult"] = hex_code(static_cast<unsigned long>(finished));
    if (result && *result) detail["result"] = utf8(result);
    return finished;
}

long Hcs::save(ComputeSystem& system, const Json& options, Json& detail) {
    if (!save_system_) return E_NOTIMPL;
    if (!system.open()) return E_HANDLE;
    const auto make = reinterpret_cast<decltype(&HcsCreateOperation)>(create_operation_);
    const auto release = reinterpret_cast<decltype(&HcsCloseOperation)>(close_operation_);
    const auto wait = reinterpret_cast<decltype(&HcsWaitForOperationResult)>(wait_result_);
    const auto save_system = reinterpret_cast<decltype(&HcsSaveComputeSystem)>(save_system_);

    Operation operation(make, release);
    if (!operation) return HRESULT_FROM_WIN32(GetLastError());
    const HRESULT started = save_system(static_cast<HCS_SYSTEM>(system.handle()), operation.get(),
                                        wide(options.dump()).c_str());
    detail["save_hresult"] = hex_code(static_cast<unsigned long>(started));
    if (FAILED(started)) return started;
    PWSTR result = nullptr;
    const HRESULT finished = wait(operation.get(), kOperationTimeoutMs, &result);
    struct Text { PWSTR value; ~Text() { LocalFree(value); } } text{result};
    detail["result_hresult"] = hex_code(static_cast<unsigned long>(finished));
    if (result && *result) detail["result"] = utf8(result);
    return finished;
}

long Hcs::terminate(ComputeSystem& system, Json& detail) {
    if (!system.open()) return E_HANDLE;
    const auto make = reinterpret_cast<decltype(&HcsCreateOperation)>(create_operation_);
    const auto release = reinterpret_cast<decltype(&HcsCloseOperation)>(close_operation_);
    const auto wait = reinterpret_cast<decltype(&HcsWaitForOperationResult)>(wait_result_);
    const auto terminate_system = reinterpret_cast<decltype(&HcsTerminateComputeSystem)>(terminate_system_);

    Operation operation(make, release);
    if (!operation) return HRESULT_FROM_WIN32(GetLastError());
    const HRESULT started =
        terminate_system(static_cast<HCS_SYSTEM>(system.handle()), operation.get(), nullptr);
    detail["terminate_hresult"] = hex_code(static_cast<unsigned long>(started));
    if (FAILED(started)) return started;
    PWSTR result = nullptr;
    const HRESULT finished = wait(operation.get(), kOperationTimeoutMs, &result);
    struct Text { PWSTR value; ~Text() { LocalFree(value); } } text{result};
    detail["result_hresult"] = hex_code(static_cast<unsigned long>(finished));
    if (result && *result) detail["result"] = utf8(result);
    return finished;
}

long Hcs::shutdown(ComputeSystem& system, Json& detail) {
    if (!shutdown_system_) return E_NOTIMPL;
    if (!system.open()) return E_HANDLE;
    const auto make = reinterpret_cast<decltype(&HcsCreateOperation)>(create_operation_);
    const auto release = reinterpret_cast<decltype(&HcsCloseOperation)>(close_operation_);
    const auto wait = reinterpret_cast<decltype(&HcsWaitForOperationResult)>(wait_result_);
    const auto shut = reinterpret_cast<decltype(&HcsShutDownComputeSystem)>(shutdown_system_);

    Operation operation(make, release);
    if (!operation) return HRESULT_FROM_WIN32(GetLastError());
    const HRESULT started = shut(static_cast<HCS_SYSTEM>(system.handle()), operation.get(), nullptr);
    detail["shutdown_hresult"] = hex_code(static_cast<unsigned long>(started));
    if (FAILED(started)) return started;
    PWSTR result = nullptr;
    const HRESULT finished = wait(operation.get(), kOperationTimeoutMs, &result);
    struct Text { PWSTR value; ~Text() { LocalFree(value); } } text{result};
    detail["result_hresult"] = hex_code(static_cast<unsigned long>(finished));
    if (result && *result) detail["result"] = utf8(result);
    return finished;
}

long parse_compute_system_list(std::wstring_view text, Json& out) {
    out = nullptr;
    try {
        auto parsed = Json::parse(utf8(text));
        if (!parsed.is_array()) return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        for (const auto& row : parsed)
            if (!row.is_object() || !row.contains("Id") || !row["Id"].is_string() ||
                row["Id"].get_ref<const std::string&>().empty())
                return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        out = std::move(parsed);
        return S_OK;
    } catch (const std::exception&) {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
}
long Hcs::enumerate(Json& out, unsigned long timeout_ms) {
    out = nullptr;
    const auto make = reinterpret_cast<decltype(&HcsCreateOperation)>(create_operation_);
    const auto release = reinterpret_cast<decltype(&HcsCloseOperation)>(close_operation_);
    const auto wait = reinterpret_cast<decltype(&HcsWaitForOperationResult)>(wait_result_);
    const auto enumerate_systems = reinterpret_cast<decltype(&HcsEnumerateComputeSystems)>(enumerate_systems_);
    if (!enumerate_systems) return E_NOTIMPL;

    Operation operation(make, release);
    if (!operation) return HRESULT_FROM_WIN32(GetLastError());
    const HRESULT started = enumerate_systems(L"{}", operation.get());
    if (FAILED(started)) return started;
    PWSTR result = nullptr;
    const HRESULT finished = wait(operation.get(), timeout_ms ? static_cast<DWORD>(timeout_ms) : kOperationTimeoutMs, &result);
    struct Text { PWSTR value; ~Text() { LocalFree(value); } } text{result};
    if (FAILED(finished)) return finished;
    if (!result) return E_UNEXPECTED;
    return parse_compute_system_list(result, out);
}
}
