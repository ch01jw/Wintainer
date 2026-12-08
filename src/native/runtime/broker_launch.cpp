#include "runtime/broker_launch.hpp"
#include "runtime/workspace_broker.hpp"
#include "common/execution_identity.hpp"

namespace dbi::workspace {
namespace {
std::wstring quote(std::wstring_view input) {
    if (input.find(L'\0') != std::wstring_view::npos)
        throw Error("invalid_arguments", "Broker path contains NUL");
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (const auto c : input) {
        if (c == L'\\') { ++slashes; continue; }
        result.append(slashes * (c == L'"' ? 2 : 1), L'\\');
        slashes = 0;
        if (c == L'"') result += L'\\';
        result += c;
    }
    result.append(slashes * 2, L'\\');
    return result + L"\"";
}
std::vector<unsigned char> token_user(HANDLE token) {
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    std::vector<unsigned char> data(bytes);
    if (!bytes || !GetTokenInformation(token, TokenUser, data.data(), bytes, &bytes))
        throw Error("broker_launch_identity_mismatch", "Cannot verify process token user");
    return data;
}
bool same_user(HANDLE left, HANDLE right) {
    const auto a = token_user(left), b = token_user(right);
    return EqualSid(reinterpret_cast<const TOKEN_USER*>(a.data())->User.Sid,
        reinterpret_cast<const TOKEN_USER*>(b.data())->User.Sid) != FALSE;
}
Handle open_token(HANDLE process, DWORD access) {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(process, access, &raw))
        throw Error("broker_launch_identity_mismatch", "Cannot open process token: " + hex_code(GetLastError()));
    return Handle(raw);
}
bool in_job(HANDLE process) {
    BOOL value = FALSE;
    if (!IsProcessInJob(process, nullptr, &value))
        throw Error("broker_context_query_failed", "Cannot establish Job membership: " + hex_code(GetLastError()));
    return value != FALSE;
}
struct Attributes {
    std::vector<unsigned char> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
    explicit Attributes(HANDLE& parent) {
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        if (!bytes) throw Error("broker_launch_context_failed", "Attribute sizing failed");
        storage.resize(bytes);
        auto* value = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(value, 1, 0, &bytes))
            throw Error("broker_launch_context_failed", "Attribute initialization failed");
        if (!UpdateProcThreadAttribute(value, 0, PROC_THREAD_ATTRIBUTE_PARENT_PROCESS,
                &parent, sizeof(parent), nullptr, nullptr)) {
            const auto error = GetLastError();
            DeleteProcThreadAttributeList(value);
            throw Error("broker_launch_context_failed", "Native parent selection failed: " + hex_code(error));
        }
        list = value;
    }
    ~Attributes() { if (list) DeleteProcThreadAttributeList(list); }
};
Handle desktop_parent(HANDLE caller_token) {
    DWORD pid = 0, session = 0, current_session = 0;
    const auto window = GetShellWindow();
    if (!window || !GetWindowThreadProcessId(window, &pid) || !pid)
        throw Error("broker_desktop_unavailable", "No interactive desktop parent in this session");
    Handle process(OpenProcess(PROCESS_CREATE_PROCESS | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process || !ProcessIdToSessionId(pid, &session) ||
        !ProcessIdToSessionId(GetCurrentProcessId(), &current_session) || session != current_session)
        throw Error("broker_launch_identity_mismatch", "Cannot verify same-session desktop parent");
    const auto token = open_token(process.get(), TOKEN_QUERY);
    if (!same_user(caller_token, token.get()) || in_job(process.get()))
        throw Error("broker_launch_identity_mismatch", "Desktop parent must be the same user outside a Job");
    std::wstring image(32768, L'\0'), windows(32768, L'\0');
    DWORD size = static_cast<DWORD>(image.size());
    if (!QueryFullProcessImageNameW(process.get(), 0, image.data(), &size))
        throw Error("broker_launch_identity_mismatch", "Cannot identify desktop executable");
    image.resize(size);
    const auto count = GetWindowsDirectoryW(windows.data(), static_cast<UINT>(windows.size()));
    if (!count || count >= windows.size()) throw Error("broker_launch_identity_mismatch", "Cannot identify Windows directory");
    windows.resize(count);
    const auto expected = fs::path(windows) / L"explorer.exe";
    if (_wcsicmp(image.c_str(), expected.c_str()) != 0)
        throw Error("broker_launch_identity_mismatch", "Desktop parent is not Windows Explorer");
    return process;
}
}
bool process_in_job() { return in_job(GetCurrentProcess()); }
void require_native_broker_context() {
    (void)prepare_high_execution_context();
    if (process_in_job())
        throw Error("broker_context_not_native", "Broker still has an inherited Job context; no VM operation attempted");
}
std::wstring broker_arguments(const fs::path& root, const fs::path& report) {
    if (!root.is_absolute()) throw Error("invalid_arguments", "Broker root must be absolute");
    return L"workspace serve --native-context --root " + quote(root.native()) +
        (report.empty() ? L"" : L" --launch-report " + quote(report.native()));
}
fs::path launch_workspace_broker(const fs::path& root) {
    (void)prepare_high_execution_context(); // no Medium/System/impersonated caller is admitted
    std::wstring name(32768, L'\0');
    const auto count = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    if (!count || count >= name.size()) throw Error("broker_launch_failed", "Cannot locate this executable");
    name.resize(count);
    const auto report = root.parent_path() / (L"broker-launch-" + wide(new_id()) + L".json");
    auto command = quote(name) + L" " + broker_arguments(root, report);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(STARTUPINFOW);
    startup.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
    startup.StartupInfo.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION child{};
    constexpr auto flags = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP | CREATE_SUSPENDED;
    const auto own_token = open_token(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY);
    BOOL created = FALSE;
    DWORD creation_error = ERROR_SUCCESS;
    if (process_in_job()) {
        auto parent = desktop_parent(own_token.get());
        HANDLE parent_handle = parent.get();
        Attributes attributes(parent_handle);
        startup.StartupInfo.cb = sizeof(startup);
        startup.lpAttributeList = attributes.list;
        // Explicit OWN primary token retains the already approved High identity.
        // Only the inherited process/Job environment comes from the verified desktop.
        // No borrowed Explorer token, injection, job changes or global policy changes.
        created = CreateProcessAsUserW(own_token.get(), name.c_str(), command.data(), nullptr, nullptr, FALSE,
            flags | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &child);
        if (!created) creation_error = GetLastError();
    } else {
        created = CreateProcessW(name.c_str(), command.data(), nullptr, nullptr, FALSE,
            flags, nullptr, nullptr, &startup.StartupInfo, &child);
        if (!created) creation_error = GetLastError();
    }
    if (!created) throw Error("broker_launch_failed", "Native broker creation failed: " + hex_code(creation_error));
    Handle process(child.hProcess), thread(child.hThread);
    try {
        const auto token = open_token(process.get(), TOKEN_QUERY);
        TOKEN_ELEVATION elevation{}; DWORD returned = 0;
        if (!same_user(own_token.get(), token.get()) || in_job(process.get()) ||
            !GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof(elevation), &returned) ||
            !elevation.TokenIsElevated)
            throw Error("broker_launch_identity_mismatch", "Suspended broker has the wrong identity or Job context");
        if (ResumeThread(thread.get()) == static_cast<DWORD>(-1))
            throw Error("broker_launch_failed", "Cannot resume the verified broker");
    } catch (...) {
        // Only this newly created, still-suspended process. Never another broker/VM.
        if (!TerminateProcess(process.get(), ERROR_PROCESS_ABORTED) || WaitForSingleObject(process.get(), 5000) != WAIT_OBJECT_0)
            throw Error("broker_launch_cleanup_uncertain", "Could not confirm suspended child cleanup");
        throw;
    }
    return report;
}
}
