#pragma once
#include "common/workspace_bootstrap.hpp"
#include <nlohmann/json.hpp>
#include <array>

namespace dbi::guest::workspace::diagnostics {
using Json = nlohmann::json;

struct ObjectName {
    bool known{};
    std::wstring name;
    DWORD error{};
    const char* operation = "not_observed";
};
struct InputFlag {
    bool known{};
    bool receives_input{};
    DWORD error{};
};
struct DesktopContext {
    ObjectName input, thread, station;
    InputFlag thread_input;
};
struct InputDecision {
    bool allowed{};
    const char* reason = "not_observed";
    DWORD error = ERROR_NOT_READY;
};

inline ObjectName object_name(HANDLE handle, const char* operation, DWORD handle_error) {
    if (!handle) return {false, {}, handle_error, operation};
    std::array<wchar_t, 256> name{};
    DWORD bytes{};
    if (!GetUserObjectInformationW(handle, UOI_NAME, name.data(), sizeof(name), &bytes))
        return {false, {}, GetLastError(), "GetUserObjectInformationW/UOI_NAME"};
    if (!bytes || bytes > sizeof(name) || bytes % sizeof(wchar_t) ||
        name[bytes / sizeof(wchar_t) - 1] != L'\0')
        return {false, {}, ERROR_INVALID_DATA, "GetUserObjectInformationW/UOI_NAME"};
    return {true, std::wstring(name.data(), bytes / sizeof(wchar_t) - 1), ERROR_SUCCESS, operation};
}
inline DesktopContext observe_desktops() {
    DesktopContext result;
    // Only OpenInputDesktop returns an owned handle here. The thread desktop
    // and process window station are borrowed and must not be closed.
    HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    const DWORD input_error = input ? ERROR_SUCCESS : GetLastError();
    struct InputDesktop {
        HDESK value;
        ~InputDesktop() { if (value) CloseDesktop(value); }
    } input_scope{input};
    result.input = object_name(input, "OpenInputDesktop", input_error);
    HDESK thread = GetThreadDesktop(GetCurrentThreadId());
    const DWORD thread_error = thread ? ERROR_SUCCESS : GetLastError();
    result.thread = object_name(thread, "GetThreadDesktop", thread_error);
    HWINSTA station = GetProcessWindowStation();
    const DWORD station_error = station ? ERROR_SUCCESS : GetLastError();
    result.station = object_name(station, "GetProcessWindowStation", station_error);
    BOOL active{};
    DWORD bytes{};
    if (thread && GetUserObjectInformationW(thread, UOI_IO, &active, sizeof(active), &bytes)) {
        result.thread_input = bytes == sizeof(active)
            ? InputFlag{true, active != FALSE, ERROR_SUCCESS}
            : InputFlag{false, false, ERROR_INVALID_DATA};
    } else result.thread_input = {false, false, thread ? GetLastError() : thread_error};
    return result;
}
inline InputDecision assess(const DesktopContext& value) {
    if (!value.input.known) return {false, "input_desktop_query_failed", value.input.error};
    if (!value.thread.known) return {false, "thread_desktop_query_failed", value.thread.error};
    if (!value.station.known) return {false, "window_station_query_failed", value.station.error};
    if (_wcsicmp(value.station.name.c_str(), L"WinSta0") != 0)
        return {false, "noninteractive_window_station", ERROR_NOT_READY};
    if (_wcsicmp(value.input.name.c_str(), L"Default") != 0)
        return {false, "input_desktop_not_default", ERROR_NOT_READY};
    if (_wcsicmp(value.thread.name.c_str(), L"Default") != 0)
        return {false, "thread_desktop_not_default", ERROR_NOT_READY};
    if (!value.thread_input.known)
        return {false, "thread_input_flag_query_failed", value.thread_input.error};
    if (!value.thread_input.receives_input)
        return {false, "thread_desktop_not_receiving_input", ERROR_NOT_READY};
    return {true, "default_desktop_receiving_input", ERROR_SUCCESS};
}
// The window-targeted path (PrintWindow of a named window, messages posted to
// its queue) does not need the console input desktop: winlogon can hold the
// input desktop while windows on our Default desktop still render and process
// their queues (I-34). It does need this thread on WinSta0\Default, because only
// windows on the calling thread's desktop are enumerated and accepted as targets.
inline InputDecision assess_window_path(const DesktopContext& value) {
    if (!value.thread.known) return {false, "thread_desktop_query_failed", value.thread.error};
    if (!value.station.known) return {false, "window_station_query_failed", value.station.error};
    if (_wcsicmp(value.station.name.c_str(), L"WinSta0") != 0)
        return {false, "noninteractive_window_station", ERROR_NOT_READY};
    if (_wcsicmp(value.thread.name.c_str(), L"Default") != 0)
        return {false, "thread_desktop_not_default", ERROR_NOT_READY};
    return {true, "default_desktop_window_messages", ERROR_SUCCESS};
}
inline Json serialize(const ObjectName& value) {
    Json result{{"status", value.known ? "ok" : "error"}, {"operation", value.operation}};
    if (value.known) result["name"] = utf8(value.name);
    else result["win32"] = value.error;
    return result;
}
inline Json serialize(const DesktopContext& value) {
    const auto decision = assess(value);
    const auto window = assess_window_path(value);
    return {{"input_desktop", serialize(value.input)}, {"thread_desktop", serialize(value.thread)},
        {"window_station", serialize(value.station)},
        {"thread_receives_input", {{"known", value.thread_input.known},
            {"value", value.thread_input.known ? Json(value.thread_input.receives_input) : Json(nullptr)},
            {"win32", value.thread_input.error}}},
        {"input_gate", {{"allowed", decision.allowed}, {"reason", decision.reason}, {"win32", decision.error}}},
        {"window_gate", {{"allowed", window.allowed}, {"reason", window.reason}, {"win32", window.error}}}};
}
inline Json session_summary(DWORD active_console, bool remote_session) {
    // WTSQuerySessionInformation can wait on the session manager without a
    // caller-specified timeout. Do not put it on the control request thread,
    // or infer a logged-on user from a session ID/visible desktop.
    return {{"active_console_session", active_console},
            {"remote_session_metric", remote_session},
            {"connect_state", {{"status", "not_collected"}, {"value", nullptr}}},
            {"logged_on_user", {{"status", "not_collected"}, {"present", nullptr}}},
            {"limitation", "blocking WTS queries excluded from control response path"}};
}
inline Json observe_session() {
    return session_summary(WTSGetActiveConsoleSessionId(), GetSystemMetrics(SM_REMOTESESSION) != 0);
}
inline Json observe_setup() {
    Json result = Json::object();
    // "upgrade" is Windows' upgrade-in-progress marker. On viewer-listener images
    // WorkspaceSession writes it after first-boot setup; gate P4-02 does not judge it.
    // A missing value is reported as absent, not as an error and not as 0.
    for (const auto& item : {std::pair{L"SystemSetupInProgress", "system_setup_in_progress"},
                            std::pair{L"OOBEInProgress", "oobe_in_progress"},
                            std::pair{L"SetupPhase", "setup_phase"},
                            std::pair{L"Upgrade", "upgrade"}}) {
        DWORD value{}, bytes = sizeof(value);
        const auto error = RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", item.first,
                                       RRF_RT_REG_DWORD, nullptr, &value, &bytes);
        result[item.second] = error == ERROR_SUCCESS ? Json{{"status", "ok"}, {"value", value}}
            : error == ERROR_FILE_NOT_FOUND ? Json{{"status", "absent"}}
            : Json{{"status", "error"}, {"win32", error}};
    }
    return result;
}
}
