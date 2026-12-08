#include "inspect/host_inspector.hpp"
#include "inspect/query_worker.hpp"
#include "image/profile.hpp"
#include <computecore.h>
#include <objbase.h>
#include <algorithm>
#include <array>
#include <memory>

namespace dbi {
namespace {
class Key {
public:
    Key(HKEY root, const std::wstring& path) { error = RegOpenKeyExW(root, path.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &value); }
    ~Key() { if (value) RegCloseKey(value); }
    Key(const Key&) = delete;
    Key& operator=(const Key&) = delete;
    HKEY value = nullptr;
    LSTATUS error = ERROR_SUCCESS;
};
std::wstring reg_string(HKEY key, const wchar_t* name) {
    DWORD length = 0;
    auto status = RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, nullptr, nullptr, &length);
    if (status != ERROR_SUCCESS) throw Error("registry_read_failed", utf8(name) + ": " + hex_code(status));
    std::vector<wchar_t> buffer(length / sizeof(wchar_t) + 1, L'\0');
    status = RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, nullptr, buffer.data(), &length);
    if (status != ERROR_SUCCESS) throw Error("registry_read_failed", utf8(name) + ": " + hex_code(status));
    return buffer.data();
}
DWORD reg_dword(HKEY key, const wchar_t* name) {
    DWORD result = 0, size = sizeof(result);
    const auto status = RegGetValueW(key, nullptr, name, RRF_RT_REG_DWORD, nullptr, &result, &size);
    if (status != ERROR_SUCCESS) throw Error("registry_read_failed", utf8(name) + ": " + hex_code(status));
    return result;
}
std::vector<std::wstring> subkeys(HKEY key) {
    std::vector<std::wstring> result;
    std::array<wchar_t, 512> name{};
    for (DWORD i = 0; i < 20000; ++i) {
        DWORD length = static_cast<DWORD>(name.size());
        const auto status = RegEnumKeyExW(key, i, name.data(), &length, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS) { std::sort(result.begin(), result.end()); return result; }
        if (status != ERROR_SUCCESS) throw Error("registry_enumeration_failed", hex_code(status));
        result.emplace_back(name.data(), length);
    }
    throw Error("registry_enumeration_limit", "Registry enumeration exceeded 20000 keys");
}
template<class Fn> Json section(Fn function) {
    try { return function(); }
    catch (const Error& error) { return {{"status", "error"}, {"error", {{"code", error.code()}, {"message", error.what()}}}}; }
    catch (const std::exception& error) { return {{"status", "error"}, {"error", {{"code", "inspection_failed"}, {"message", error.what()}}}}; }
}
Json os_info() {
    Key key(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion");
    if (key.error) throw Error("os_registry_unavailable", hex_code(key.error));
    SYSTEM_INFO info{}; GetNativeSystemInfo(&info);
    std::string architecture = "unknown";
    if (info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64) architecture = "x64";
    if (info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64) architecture = "arm64";
    if (info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL) architecture = "x86";
    return {{"status", "ok"}, {"build", std::stoul(reg_string(key.value, L"CurrentBuildNumber"))},
        {"ubr", reg_dword(key.value, L"UBR")}, {"edition", utf8(reg_string(key.value, L"EditionID"))},
        {"display_version", utf8(reg_string(key.value, L"DisplayVersion"))},
        {"product_name_registry", utf8(reg_string(key.value, L"ProductName"))},
        {"architecture", architecture}, {"installation_type", utf8(reg_string(key.value, L"InstallationType"))}};
}
Json token_info() {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) throw Error("token_open_failed", hex_code(GetLastError()));
    Handle token(raw);
    TOKEN_ELEVATION elevation{}; DWORD size = sizeof(elevation);
    if (!GetTokenInformation(token.get(), TokenElevation, &elevation, size, &size)) throw Error("token_elevation_failed", hex_code(GetLastError()));
    GetTokenInformation(token.get(), TokenIntegrityLevel, nullptr, 0, &size);
    std::vector<unsigned char> data(size);
    if (!GetTokenInformation(token.get(), TokenIntegrityLevel, data.data(), size, &size)) throw Error("token_integrity_failed", hex_code(GetLastError()));
    const auto label = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(data.data());
    const auto count = *GetSidSubAuthorityCount(label->Label.Sid);
    const auto integrity = *GetSidSubAuthority(label->Label.Sid, static_cast<DWORD>(count - 1));
    std::array<unsigned char, SECURITY_MAX_SID_SIZE> sid{};
    DWORD sid_size = static_cast<DWORD>(sid.size()); BOOL administrator = FALSE;
    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, sid.data(), &sid_size) ||
        !CheckTokenMembership(nullptr, sid.data(), &administrator)) throw Error("token_membership_failed", hex_code(GetLastError()));
    return {{"status", "ok"}, {"elevated", elevation.TokenIsElevated != 0}, {"administrator_enabled", administrator != FALSE}, {"integrity_rid", integrity}};
}
Json languages() {
    Key key(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\MUI\\UILanguages");
    if (key.error) throw Error("languages_unavailable", hex_code(key.error));
    Json installed = Json::array();
    for (const auto& name : subkeys(key.value)) installed.push_back(utf8(name));
    return {{"status", "ok"}, {"installed", installed}, {"system_ui_language", GetSystemDefaultUILanguage()}};
}
Json packages() {
    Key key(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Component Based Servicing\\Packages");
    if (key.error) throw Error("packages_unavailable", hex_code(key.error));
    Json records = Json::array();
    for (const auto& name : subkeys(key.value)) {
        Key package(key.value, name);
        if (package.error) throw Error("package_unavailable", utf8(name) + ": " + hex_code(package.error));
        records.push_back({{"identity", utf8(name)}, {"current_state", reg_dword(package.value, L"CurrentState")}});
    }
    return {{"status", "ok"}, {"count", records.size()}, {"records", records}, {"fingerprint", sha256(records.dump())},
        {"coverage", "CBS registry package identities and raw CurrentState; not package payload integrity"}};
}
Json pending_reboot() {
    Key key(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Component Based Servicing\\RebootPending");
    if (key.error == ERROR_FILE_NOT_FOUND || key.error == ERROR_PATH_NOT_FOUND) return {{"status", "ok"}, {"cbs_reboot_pending", false}};
    if (key.error) throw Error("servicing_state_unavailable", hex_code(key.error));
    return {{"status", "ok"}, {"cbs_reboot_pending", true}};
}
Json service(const wchar_t* name) {
    const auto scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) throw Error("scm_open_failed", hex_code(GetLastError()));
    const auto handle = OpenServiceW(scm, name, SERVICE_QUERY_STATUS);
    const auto open_error = GetLastError();
    if (!handle) { CloseServiceHandle(scm); throw Error("service_open_failed", hex_code(open_error)); }
    SERVICE_STATUS_PROCESS info{}; DWORD needed = 0;
    const auto ok = QueryServiceStatusEx(handle, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&info), sizeof(info), &needed);
    const auto query_error = GetLastError(); CloseServiceHandle(handle); CloseServiceHandle(scm);
    if (!ok) throw Error("service_query_failed", hex_code(query_error));
    return {{"status", "ok"}, {"state_code", info.dwCurrentState}, {"running", info.dwCurrentState == SERVICE_RUNNING}, {"process_id", info.dwProcessId}};
}
std::vector<fs::path> component_directories(const fs::path& directory, const wchar_t* pattern) {
    WIN32_FIND_DATAW data{};
    const auto find = FindFirstFileW((directory / pattern).c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND) return {};
        throw Error("component_enumeration_failed", hex_code(error));
    }
    struct Cleanup { HANDLE value; ~Cleanup() { FindClose(value); } } cleanup{find};
    std::vector<fs::path> result;
    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) result.push_back(directory / data.cFileName);
        if (result.size() > 128) throw Error("component_limit", "Too many servicing candidates");
    } while (FindNextFileW(find, &data));
    if (GetLastError() != ERROR_NO_MORE_FILES) throw Error("component_enumeration_failed", hex_code(GetLastError()));
    std::sort(result.begin(), result.end()); return result;
}
// Read-only lookup of the CBS component store's current winning versions for one component family.
Json winner(const std::vector<fs::path>& directories) {
    if (directories.empty()) return {{"status", "unavailable"}};
    std::wstring prefix;
    for (const auto& directory : directories) {
        const auto name = path_utf8(directory.filename());
        const auto candidate = wide(winner_prefix(name));
        if (candidate.empty()) throw Error("winner_unrecognized_component", "Unrecognized component name: " + name);
        if (!prefix.empty() && _wcsicmp(prefix.c_str(), candidate.c_str()) != 0) throw Error("winner_ambiguous_family", "Candidates belong to more than one component family");
        prefix = candidate;
    }
    Key winners(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\SideBySide\\Winners");
    if (winners.error) throw Error("winners_unavailable", hex_code(winners.error));
    std::vector<std::wstring> families;
    std::array<wchar_t, 512> name{};
    for (DWORD i = 0;; ++i) {
        if (i >= 500000) throw Error("registry_enumeration_limit", "Winners enumeration exceeded 500000 keys");
        DWORD length = static_cast<DWORD>(name.size());
        const auto status = RegEnumKeyExW(winners.value, i, name.data(), &length, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS) break;
        if (status != ERROR_SUCCESS) throw Error("registry_enumeration_failed", hex_code(status));
        if (length >= prefix.size() && _wcsnicmp(name.data(), prefix.c_str(), prefix.size()) == 0) families.emplace_back(name.data(), length);
    }
    if (families.size() != 1) throw Error("winner_not_found", "Expected one Winners family for " + utf8(prefix) + ", found " + std::to_string(families.size()));
    Key family(winners.value, families.front());
    if (family.error) throw Error("winner_unavailable", hex_code(family.error));
    Json versions = Json::array();
    for (const auto& major : subkeys(family.value)) {
        Key entry(family.value, major);
        if (entry.error) throw Error("winner_unavailable", utf8(major) + ": " + hex_code(entry.error));
        versions.push_back(utf8(reg_string(entry.value, L"")));
    }
    return {{"status", "ok"}, {"key", utf8(families.front())}, {"versions", versions}, {"source", "HKLM SideBySide Winners default values (read-only)"}};
}
Json components(const fs::path& root, const wchar_t* pattern, const std::vector<std::string>& files) {
    Json candidates = Json::array();
    const auto directories = component_directories(root, pattern);
    for (const auto& directory : directories) {
        Json identities = Json::object();
        for (const auto& name : files) identities[name] = file_identity(directory / wide(name));
        candidates.push_back({{"component", path_utf8(directory.filename())}, {"files", identities}});
    }
    return {{"status", "ok"}, {"candidates", candidates}, {"winner", section([&] { return winner(directories); })},
        {"selection", "No highest-version assumption; profiles select by explicit name or CBS winner"}};
}
Json hcs_query() {
    HMODULE module = LoadLibraryExW(L"computecore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    std::string loaded = "computecore.dll";
    if (!module) { module = LoadLibraryExW(L"vmcompute.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); loaded = "vmcompute.dll"; }
    if (!module) throw Error("hcs_library_unavailable", hex_code(GetLastError()));
    struct Cleanup { HMODULE module; ~Cleanup() { FreeLibrary(module); } } cleanup{module};
    const auto create = reinterpret_cast<decltype(&HcsCreateOperation)>(GetProcAddress(module, "HcsCreateOperation"));
    const auto close = reinterpret_cast<decltype(&HcsCloseOperation)>(GetProcAddress(module, "HcsCloseOperation"));
    const auto enumerate = reinterpret_cast<decltype(&HcsEnumerateComputeSystems)>(GetProcAddress(module, "HcsEnumerateComputeSystems"));
    const auto wait = reinterpret_cast<decltype(&HcsWaitForOperationResult)>(GetProcAddress(module, "HcsWaitForOperationResult"));
    if (!create || !close || !enumerate || !wait) throw Error("hcs_export_unavailable", "Public HCS query exports unavailable");
    const auto operation = create(nullptr, nullptr);
    if (!operation) throw Error("hcs_operation_failed", hex_code(GetLastError()));
    struct Operation { HCS_OPERATION value; decltype(&HcsCloseOperation) release; ~Operation() { release(value); } } guard{operation, close};
    Json result = {{"status", "error"}, {"module", loaded}, {"systems", Json::array()}};
    const auto started = enumerate(L"{}", operation);
    result["start_hresult"] = hex_code(started);
    if (FAILED(started)) return result;
    PWSTR document = nullptr;
    const auto finished = wait(operation, 15000, &document);
    // HcsWaitForOperationResult returns a LocalAlloc-family document.
    struct Text { PWSTR value; ~Text() { LocalFree(value); } } text{document};
    result["result_hresult"] = hex_code(finished);
    if (FAILED(finished)) return result;
    const auto parsed = document ? Json::parse(utf8(document)) : Json::array();
    if (!parsed.is_array()) throw Error("hcs_invalid_result", "Expected HCS system array");
    for (const auto& item : parsed) {
        Json summary = Json::object();
        for (const auto* key : {"Id", "SystemType", "State", "Name", "RuntimeId", "RuntimeTemplateId", "Owner"})
            if (item.contains(key)) summary[key] = item.at(key);
        result["systems"].push_back(summary);
    }
    std::sort(result["systems"].begin(), result["systems"].end(), [](const Json& a, const Json& b) { return a.value("Id", "") < b.value("Id", ""); });
    result["status"] = "ok";
    return result;
}
}

Json inspect_host(std::stop_token stop, ULONGLONG deadline_tick, const inspection::QueryObserver& observer) {
    Json result = {{"kind", "dbi.host-inspection"}, {"schema_version", 1}, {"tool_version", tool_version}, {"read_only", true},
        {"capture", {{"started_at", utc_now()}, {"process_id", GetCurrentProcessId()}}}};
    result["os"] = section(os_info);
    result["token"] = section(token_info);
    result["languages"] = section(languages);
    result["packages"] = section(packages);
    result["servicing"] = section(pending_reboot);
    // The observer must propagate cleanup uncertainty before later sections
    // run; wrapping it in section() would swallow its exception.
    result["features"] = inspection::inspect_features(stop, deadline_tick, observer);
    result["services"] = Json::object();
    for (const auto* name : {L"vmcompute", L"CmService", L"wcifs"}) result["services"][utf8(name)] = section([&] { return service(name); });
    std::array<wchar_t, 32768> buffer{};
    const auto length = GetWindowsDirectoryW(buffer.data(), static_cast<UINT>(buffer.size()));
    if (!length || length >= buffer.size()) throw Error("windows_directory_failed", hex_code(GetLastError()));
    const fs::path windows(std::wstring(buffer.data(), length));
    result["windows_directory"] = path_utf8(windows);
    result["binaries"] = Json::object();
    for (const auto* name : {"cmservice.dll", "cmimageworker.exe", "wcimage.dll"}) result["binaries"][name] = file_identity(windows / L"System32" / wide(name));
    result["binaries"]["wcifs.sys"] = file_identity(windows / L"System32/drivers/wcifs.sys");
    result["recipes"] = section([&] { return components(windows / L"WinSxS", L"amd64_microsoft-windows-professional-config_*", {"Professional.xml", "Metadata.json", "Adjustments.json"}); });
    result["servicing_stacks"] = section([&] { return components(windows / L"WinSxS", L"amd64_microsoft-windows-servicingstack_*", {"CbsCore.dll", "wcp.dll", "turbostack.dll", "containerworker.exe", "turbocontainer.dll"}); });
    result["hcs"] = section(hcs_query);
    const auto os_after = section(os_info), packages_after = section(packages);
    const bool comparable = result["os"].value("status", "") == "ok" && os_after.value("status", "") == "ok" &&
        result["packages"].value("status", "") == "ok" && packages_after.value("status", "") == "ok";
    const bool unchanged = comparable && result["os"] == os_after && result["packages"].at("fingerprint") == packages_after.at("fingerprint");
    result["consistency"] = {{"status", comparable ? (unchanged ? "ok" : "changed") : "unknown"}, {"scope", "OS identity and CBS package state before/after; file hashes check size/write-time during read"}};
    result["capture"]["finished_at"] = utc_now();
    return result;
}
}
