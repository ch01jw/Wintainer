#pragma once
// The console account logs itself on at the console terminal (D-20261105-03 (b), I-156): the logged-on
// desktop without the host's WindowsSandboxClient and without the password ever leaving this VM. Run by
// WorkspaceAgent (LocalSystem) on a console_logon request:
//   1. Winlogon's autologon values are read (any read error other than "absent" stops here, nothing changed)
//      and recorded with an "armed" marker (armed_value), so an agent that ends before step 5 is disarmed at
//      its next start (recover());
//   2. the ConsoleViewerIssued marker stops WorkspaceSession's password rotation, then WDAGUtilityAccount gets
//      a fresh random password (viewer_account::issue); without a password the marker goes again;
//   3. a one-time autologon: the password as the LSA secret DefaultPassword (never a registry value),
//      DefaultUserName, DefaultDomainName, AutoLogonCount 1, AutoAdminLogon "1";
//   4. LogonUI.exe of the console session is ended - only while no user is on that session, and only a process
//      whose image is still System32's LogonUI.exe in that session - so Winlogon starts its logon again and takes it;
//      the console session is watched until the console account owns it;
//   5. always from step 1 on: AutoAdminLogon, AutoLogonCount, DefaultUserName and DefaultDomainName as they were
//      (absent ones removed), any DefaultPassword (registry value or LSA secret) removed - deliberately, the
//      account's password changes -, the password replaced by one nobody holds (a logged-on session keeps
//      running), and the armed marker removed once every step worked. Every failed step is reported.
// One logged-on desktop per host (I-55, I-155, I-156): with another VM's session logged on, Winlogon refuses
// with STATUS_REMOTE_SESSION_LIMIT and this VM's agent connection is lost, so the host claims its viewer slot
// before it asks for this (dbictl workspace desktop-logon), and the broker refuses the action without a claim.
#include "viewer_account.hpp"
#include <Windows.h>
#include <ntsecapi.h>
#include <tlhelp32.h>
#include <cstring>
#include <cwchar>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "wtsapi32.lib")

namespace dbi::guest::workspace::console_logon {
constexpr const wchar_t* winlogon_key = LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion\Winlogon)";
constexpr const wchar_t* runtime_key = LR"(SOFTWARE\DBI\WorkspaceRuntime)";
constexpr const wchar_t* armed_value = L"ConsoleLogonArmed";
constexpr DWORD poll_ms = 500;
constexpr DWORD default_timeout_ms = 45000;
// After the logon the input desktop stays Winlogon's for seconds after explorer.exe starts (L1 2026-11-05: explorer
// 0.5 s after the logon, a capture right then input_desktop_not_default, one ~10 s later fine): the answer waits
// this long for explorer.exe in the console session and, when this agent runs in that session, for its input
// desktop to be Default.
constexpr DWORD shell_timeout_ms = 30000;
// A console logon that armed an autologon and ended without the logon: for this long afterwards a console_logoff
// does not report the console free (Winlogon may still finish it).
constexpr ULONGLONG unsettled_grace_ms = 120000;

struct Outcome {
    bool logged_on = false;      // the console account owns the console session afterwards
    bool already = false;        // it did before this call: nothing was changed
    bool issued = false;         // a password was set (and replaced again in step 5)
    DWORD session = 0;           // the console session
    DWORD waited_ms = 0;         // from ending LogonUI to the logon (or the timeout)
    DWORD logonui_ended = 0;     // LogonUI processes ended in the console session
    bool shell_running = false;  // explorer.exe runs in the console session (the desktop is up)
    int input_default = -1;      // the console input desktop is Default: 1 yes, 0 no, -1 not observable from here
    DWORD input_error = 0;       // the last failed look at it from inside the console session (counted as "no")
    DWORD shell_waited_ms = 0;   // from the logon to both (or shell_timeout_ms)
    DWORD error = ERROR_SUCCESS; // the failing step's Win32 status, else 0
    const char* step = "";
    std::vector<std::pair<const char*, DWORD>> cleanup;  // every step 5 failure (empty: all undone)
    // No logon, everything undone, and afterwards no session of the console account and the console idle on its
    // logon screen: the only answer on which the host frees its viewer slot (any other ending keeps it: a session,
    // an armed autologon or a logon Winlogon is still running may remain). See release_safe().
    bool released_safe = false;
    DWORD logonui_mismatch = 0;  // console LogonUI.exe processes skipped because the image was not System32's
    std::wstring logonui_path;   // the first such image path (reported: it tells a path-format difference apart)
    ULONGLONG finished = 0;      // GetTickCount64 when log_on returned (the agent drops old results)
};

// The decisions, kept apart from the Win32 calls for the tests.
// The console account owns the console session: the logged-on desktop.
inline bool logged_on(const viewer_account::ConsoleState& state) {
    return state.session != 0 && state.session == state.console;
}
// LogonUI.exe of the console session is the one ended; others (another session's) never are.
inline bool console_logonui(const wchar_t* exe, DWORD process_session, DWORD console_session) {
    return exe && console_session != 0 && process_session == console_session && _wcsicmp(exe, L"LogonUI.exe") == 0;
}
inline const wchar_t* file_name(const wchar_t* path) {
    if (!path) return nullptr;
    const wchar_t* slash = wcsrchr(path, L'\\');
    return slash ? slash + 1 : path;
}
// The image path is <system directory>\LogonUI.exe, case aside and a \\?\ prefix aside.
inline bool same_system_logonui(const wchar_t* path, std::wstring_view system_directory) {
    if (!path || system_directory.empty()) return false;
    std::wstring_view image(path);
    if (image.size() >= 4 && image.substr(0, 4) == L"\\\\?\\") image.remove_prefix(4);
    while (!system_directory.empty() && system_directory.back() == L'\\') system_directory.remove_suffix(1);
    std::wstring expected(system_directory);
    expected += L"\\LogonUI.exe";
    return image.size() == expected.size() && _wcsnicmp(image.data(), expected.c_str(), expected.size()) == 0;
}
// Steps that end before anything was handed to Winlogon and that leave nothing of their own behind. Every other
// ending (a password issued, Winlogon armed, LogonUI ended, a timeout, another user, a failed query) may leave a
// logon running: Winlogon reads the secret when its logon starts and goes on without it.
// (no_console_session is not one: without a console session there is no idle logon screen to see, and a console
// session that appears may already be logging on, so that ending keeps the slot.)
inline bool step_before_arming(std::string_view step) {
    return step == "open_winlogon" || step == "read_winlogon" || step == "armed_marker" || step == "issued_marker";
}
// Whether the host may give its one desktop slot back (released_safe): the attempt never armed anything, is not
// logged on, everything is undone, no armed marker is left, and the console - checked twice, a moment apart - has
// no session of the console account and shows its idle logon screen (LogonUI there, no user): no logon running.
// issued: a password was issued in this attempt (the issue step's own failures included).
struct ConsoleCheck {
    bool ok = false;
    DWORD account_session = 0;
    bool idle_logon_screen = false;
    bool no_console = false;
    DWORD logonui_mismatch = 0;  // console LogonUI.exe images that were not System32's (path kept below)
    std::wstring logonui_path;
};
inline bool release_safe(std::string_view step, bool issued, bool logged_on, bool cleanup_empty, bool marker_present,
                         const ConsoleCheck& first, const ConsoleCheck& second) {
    if (logged_on || issued || !cleanup_empty || marker_present || !step_before_arming(step)) return false;
    for (const auto* check : {&first, &second})
        if (!check->ok || check->account_session != 0 || !check->idle_logon_screen) return false;
    return true;
}
// How long console_logoff keeps the console "not free" after a console logon (logon_may_be_running): from its
// outcome when it ended - logged on: nothing to wait for; a password issued (an autologon armed) without the logon:
// the grace from then; otherwise as it was. An agent that starts with an armed marker left starts the grace too.
inline ULONGLONG unsettled_until(const Outcome& out, ULONGLONG previous) {
    if (out.logged_on) return 0;
    if (out.issued) return out.finished + unsettled_grace_ms;
    return previous;
}
inline ULONGLONG unsettled_left(ULONGLONG until, ULONGLONG now) { return until > now ? until - now : 0; }
// The console has settled after a logoff (console_logoff's "gone"): on two looks a moment apart, no session of the
// console account and either no console session or its idle logon screen (a logoff or logon still on its way
// shows neither).
inline bool console_settled(const ConsoleCheck& first, const ConsoleCheck& second) {
    for (const auto* check : {&first, &second})
        if (!check->ok || check->account_session != 0 || !(check->idle_logon_screen || check->no_console)) return false;
    return true;
}

// One Winlogon value as it was: absent, a REG_SZ or a REG_DWORD.
struct Value {
    bool present = false;
    bool number = false;
    std::wstring text;
    DWORD dword = 0;
    bool operator==(const Value&) const = default;
};
struct Saved { Value admin, count, user, domain; bool operator==(const Saved&) const = default; };
// The armed marker's text: "v1" and one line per value ("-" absent, "d:<n>", "s:<text>"). Names hold no newline.
inline std::wstring serialize(const Saved& saved) {
    std::wstring out = L"v1";
    for (const Value* v : {&saved.admin, &saved.count, &saved.user, &saved.domain}) {
        out += L'\n';
        if (!v->present) out += L'-';
        else if (v->number) out += L"d:" + std::to_wstring(v->dword);
        else out += L"s:" + v->text;
    }
    return out;
}
inline bool deserialize(const std::wstring& text, Saved& saved) {
    std::vector<std::wstring> lines;
    size_t start = 0;
    for (;;) {
        const auto end = text.find(L'\n', start);
        lines.push_back(text.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start));
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    if (lines.size() != 5 || lines[0] != L"v1") return false;
    Value* values[] = {&saved.admin, &saved.count, &saved.user, &saved.domain};
    for (size_t i = 0; i < 4; ++i) {
        const auto& line = lines[i + 1];
        Value v;
        if (line == L"-") {}
        else if (line.size() >= 2 && line.compare(0, 2, L"s:") == 0) { v.present = true; v.text = line.substr(2); }
        else if (line.size() >= 3 && line.compare(0, 2, L"d:") == 0 &&
                 line.find_first_not_of(L"0123456789", 2) == std::wstring::npos && line.size() <= 12) {
            const auto n = std::stoull(line.substr(2));
            if (n > 0xFFFFFFFFull) return false;
            v.present = true; v.number = true; v.dword = static_cast<DWORD>(n);
        } else return false;
        *values[i] = v;
    }
    return true;
}

struct Key {
    HKEY handle{};
    Key() = default;
    Key(const Key&) = delete;
    Key& operator=(const Key&) = delete;
    ~Key() { if (handle) RegCloseKey(handle); }
};
// One value; false on any error other than "absent" (REG_EXPAND_SZ, too long, access): nothing is armed then.
inline bool read(HKEY key, const wchar_t* name, Value& out) {
    out = Value{};
    DWORD type{}, bytes{};
    auto r = RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes);
    if (r == ERROR_FILE_NOT_FOUND) return true;
    if (r != ERROR_SUCCESS) return false;
    if (type == REG_DWORD) {
        DWORD value{}, size = sizeof(value);
        if (bytes != sizeof(value) || RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &size)) return false;
        out.present = true; out.number = true; out.dword = value;
        return true;
    }
    if (type != REG_SZ || bytes > 2048 || bytes % sizeof(wchar_t)) return false;
    std::wstring buffer(bytes / sizeof(wchar_t) + 1, L'\0');
    DWORD size = bytes;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(buffer.data()), &size) || type != REG_SZ) return false;
    buffer.resize(wcsnlen(buffer.c_str(), buffer.size()));
    if (buffer.find(L'\n') != std::wstring::npos) return false;  // the marker's line format cannot hold it
    out.present = true;
    out.text = buffer;
    return true;
}
inline LSTATUS write(HKEY key, const wchar_t* name, const Value& value) {
    if (!value.present) {
        const auto removed = RegDeleteValueW(key, name);
        return removed == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : removed;
    }
    if (value.number) return RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value.dword), sizeof(DWORD));
    return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.text.c_str()),
                          static_cast<DWORD>((value.text.size() + 1) * sizeof(wchar_t)));
}
inline Value text(const std::wstring& value) { Value v; v.present = true; v.text = value; return v; }
inline Value dword(DWORD value) { Value v; v.present = true; v.number = true; v.dword = value; return v; }

// The LSA secret Winlogon reads for an autologon; value nullptr deletes it (absent counts as deleted).
inline DWORD store_secret(const wchar_t* value) {
    LSA_OBJECT_ATTRIBUTES attributes{};
    LSA_HANDLE policy{};
    NTSTATUS status = LsaOpenPolicy(nullptr, &attributes, POLICY_CREATE_SECRET, &policy);
    if (status) return LsaNtStatusToWinError(status);
    wchar_t name[] = L"DefaultPassword";
    LSA_UNICODE_STRING key{static_cast<USHORT>(wcslen(name) * sizeof(wchar_t)), static_cast<USHORT>(sizeof(name)), name};
    LSA_UNICODE_STRING data{};
    if (value) {
        data.Buffer = const_cast<wchar_t*>(value);
        data.Length = static_cast<USHORT>(wcslen(value) * sizeof(wchar_t));
        data.MaximumLength = data.Length;
    }
    status = LsaStorePrivateData(policy, &key, value ? &data : nullptr);
    LsaClose(policy);
    constexpr NTSTATUS object_name_not_found = static_cast<NTSTATUS>(0xC0000034L);
    if (!value && status == object_name_not_found) return ERROR_SUCCESS;
    return status ? LsaNtStatusToWinError(status) : ERROR_SUCCESS;
}
inline LSTATUS set_issued_marker() {
    Key key;
    auto r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, viewer_credential::console_issued_key, 0, KEY_SET_VALUE, &key.handle);
    if (r != ERROR_SUCCESS) return r;
    const DWORD one = 1;
    return RegSetValueExW(key.handle, viewer_credential::console_issued_value, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof(one));
}
inline LSTATUS drop_issued_marker() {
    Key key;
    auto r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, viewer_credential::console_issued_key, 0, KEY_SET_VALUE, &key.handle);
    if (r != ERROR_SUCCESS) return r;
    r = RegDeleteValueW(key.handle, viewer_credential::console_issued_value);
    return r == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : r;
}

// Step 5, from the saved values: each step tried, each failure recorded; the armed marker goes only after all.
// written: Winlogon or the account were changed (a password was issued); without that only the marker goes.
// names: DefaultUserName and DefaultDomainName are put back (false when their old values are unknown).
inline void disarm(HKEY winlogon, const Saved& saved, bool written, bool names, Outcome& out) {
    const auto note = [&](DWORD error, const char* step) { if (error) out.cleanup.emplace_back(step, error); };
    const bool rekey = written;
    if (written) {
        note(static_cast<DWORD>(write(winlogon, L"AutoAdminLogon", saved.admin)), "switch");
        note(static_cast<DWORD>(write(winlogon, L"AutoLogonCount", saved.count)), "count");
        note(static_cast<DWORD>(write(winlogon, L"DefaultPassword", Value{})), "registry_password");
        note(store_secret(nullptr), "secret");
        if (names) {
            note(static_cast<DWORD>(write(winlogon, L"DefaultUserName", saved.user)), "user");
            note(static_cast<DWORD>(write(winlogon, L"DefaultDomainName", saved.domain)), "domain");
        }
    }
    if (rekey) {
        std::wstring scratch;
        note(viewer_account::set_password(viewer_credential::console_account, scratch), "rekey");
        SecureZeroMemory(scratch.data(), scratch.size() * sizeof(wchar_t));
    }
    if (out.cleanup.empty()) {
        Key runtime;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, runtime_key, 0, KEY_SET_VALUE, &runtime.handle) == ERROR_SUCCESS) {
            const auto removed = RegDeleteValueW(runtime.handle, armed_value);
            if (removed != ERROR_SUCCESS && removed != ERROR_FILE_NOT_FOUND) note(static_cast<DWORD>(removed), "armed_marker");
        } else note(ERROR_ACCESS_DENIED, "armed_marker");
    }
}

// A user on the console session (a locked desktop): its LogonUI is not ours to end.
inline DWORD console_user(DWORD session, bool& present) {
    present = false;
    wchar_t* user = nullptr;
    DWORD bytes = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session, WTSUserName, &user, &bytes)) {
        const auto error = GetLastError();
        return error ? error : ERROR_GEN_FAILURE;
    }
    present = user && *user;
    if (user) WTSFreeMemory(user);
    return ERROR_SUCCESS;
}
// The image is %SystemRoot%\System32\LogonUI.exe itself, not a same-named program elsewhere.
inline bool system_logonui(const wchar_t* path) {
    wchar_t system[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(system, MAX_PATH);
    if (!length || length >= MAX_PATH) return false;
    return same_system_logonui(path, std::wstring_view(system, length));
}
// Any value of the marker's name counts, whatever its type, and so does a read that fails for another reason
// (access): only "absent" is absent. recover() treats the same cases as armed with unknown values.
inline bool armed_marker_present() {
    DWORD bytes = 0;
    return RegGetValueW(HKEY_LOCAL_MACHINE, runtime_key, armed_value, RRF_RT_ANY, nullptr, nullptr, &bytes) != ERROR_FILE_NOT_FOUND;
}
// The shell of the console session: an explorer.exe in it.
inline bool shell_in(DWORD console_session) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    for (BOOL more = Process32FirstW(snapshot, &entry); more && !found; more = Process32NextW(snapshot, &entry)) {
        DWORD session{};
        found = _wcsicmp(entry.szExeFile, L"explorer.exe") == 0 && ProcessIdToSessionId(entry.th32ProcessID, &session) &&
                session == console_session;
    }
    CloseHandle(snapshot);
    return found;
}
// System32's LogonUI.exe processes of the console session, each one checked again through its handle (a pid can
// be reused between the snapshot and the open). terminate: step 4 ends them; otherwise they are only counted.
// Same-named images elsewhere are counted in mismatch (the first path kept). The first failure is returned when
// none was found.
struct LogonUiScan { DWORD found = 0; DWORD mismatch = 0; std::wstring mismatch_path; };
inline DWORD scan_logonui(DWORD console_session, bool terminate, LogonUiScan& scan) {
    scan = LogonUiScan{};
    DWORD first_error = ERROR_SUCCESS;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return GetLastError();
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        DWORD session{};
        if (!ProcessIdToSessionId(entry.th32ProcessID, &session) || !console_logonui(entry.szExeFile, session, console_session)) continue;
        const DWORD access = PROCESS_QUERY_LIMITED_INFORMATION | (terminate ? PROCESS_TERMINATE : 0);
        HANDLE process = OpenProcess(access, FALSE, entry.th32ProcessID);
        if (!process) { if (!first_error) first_error = GetLastError(); continue; }
        wchar_t path[MAX_PATH]{};
        DWORD size = MAX_PATH;
        DWORD again{};
        if (QueryFullProcessImageNameW(process, 0, path, &size) && ProcessIdToSessionId(entry.th32ProcessID, &again) &&
            console_logonui(file_name(path), again, console_session)) {
            if (!system_logonui(path)) {
                if (!scan.mismatch++) scan.mismatch_path = path;
            } else if (!terminate || TerminateProcess(process, 0)) ++scan.found;
            else if (!first_error) first_error = GetLastError();
        }
        CloseHandle(process);
    }
    CloseHandle(snapshot);
    return scan.found ? ERROR_SUCCESS : first_error;
}
// The console now: the console account's session, and whether the console shows its idle logon screen.
inline ConsoleCheck console_check() {
    ConsoleCheck check;
    const auto state = viewer_account::console_state();
    if (state.error) return check;
    check.account_session = state.session;
    if (!state.console) { check.ok = check.no_console = true; return check; }
    bool user = false;
    if (console_user(state.console, user)) return check;
    LogonUiScan scan;
    if (scan_logonui(state.console, false, scan) && !scan.found) return check;
    check.logonui_mismatch = scan.mismatch;
    check.logonui_path = scan.mismatch_path;
    check.ok = true;
    check.idle_logon_screen = !user && scan.found != 0;
    return check;
}
// console_logoff's lookup: the console account's session and, when there is none, whether the console settled.
struct Settle { viewer_account::ConsoleState state; bool settled = false; ConsoleCheck first, second; };
inline Settle settle_console() {
    Settle out;
    out.state = viewer_account::console_state();
    if (out.state.error || out.state.session) return out;
    out.first = console_check();
    Sleep(1000);
    out.second = console_check();
    out.settled = console_settled(out.first, out.second);
    return out;
}
// The console input desktop is Default (the shell took over from Winlogon): 1 or 0, or -1 only when this process
// is not in that session (another session's input desktop cannot be read from here). From inside the session a
// failed look (the desktop switching) is 0 with its error, so the wait goes on.
inline int console_input_default(DWORD console_session, DWORD& error) {
    error = ERROR_SUCCESS;
    DWORD own{};
    if (!console_session || !ProcessIdToSessionId(GetCurrentProcessId(), &own) || own != console_session) return -1;
    HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input) {
        const DWORD failed = GetLastError();
        error = failed ? failed : ERROR_GEN_FAILURE;
        return 0;
    }
    wchar_t name[64]{};
    DWORD bytes{};
    const bool named = GetUserObjectInformationW(input, UOI_NAME, name, sizeof(name) - sizeof(wchar_t), &bytes) != FALSE;
    if (!named) {
        const DWORD failed = GetLastError();
        error = failed ? failed : ERROR_GEN_FAILURE;
    }
    CloseDesktop(input);
    if (!named) return 0;
    return _wcsicmp(name, L"Default") == 0 ? 1 : 0;
}

// At the agent's start (and before a new logon finds one): an autologon a previous agent armed and never disarmed
// (it ended in between, or its cleanup failed) is undone with the values it recorded, and the password replaced.
// Nothing to do without the marker; the marker stays until every step worked.
struct Recovery { bool armed = false; bool recovered = false; DWORD error = ERROR_SUCCESS; Outcome undo; };
inline Recovery recover() {
    Recovery result;
    DWORD bytes = 0;
    auto read_marker = RegGetValueW(HKEY_LOCAL_MACHINE, runtime_key, armed_value, RRF_RT_REG_SZ, nullptr, nullptr, &bytes);
    if (read_marker == ERROR_FILE_NOT_FOUND) return result;
    result.armed = true;
    std::wstring buffer;
    if (read_marker == ERROR_SUCCESS && bytes <= 64 * 1024) {
        buffer.assign(bytes / sizeof(wchar_t) + 1, L'\0');
        read_marker = RegGetValueW(HKEY_LOCAL_MACHINE, runtime_key, armed_value, RRF_RT_REG_SZ, nullptr, buffer.data(), &bytes);
        buffer.resize(wcsnlen(buffer.c_str(), buffer.size()));
    } else if (read_marker == ERROR_SUCCESS) read_marker = ERROR_INVALID_DATA;
    Key winlogon;
    if (const auto opened = RegOpenKeyExW(HKEY_LOCAL_MACHINE, winlogon_key, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &winlogon.handle)) {
        result.error = static_cast<DWORD>(opened);
        return result;
    }
    Saved saved;
    bool names = true;
    if (read_marker != ERROR_SUCCESS || !deserialize(buffer, saved)) {
        // The values cannot be told: nothing autologons any more, the password is not the armed one, and the user
        // and domain names stay as they are now.
        saved = Saved{};
        saved.admin = text(L"0");
        names = false;
    }
    disarm(winlogon.handle, saved, true, names, result.undo);
    result.recovered = result.undo.cleanup.empty();
    return result;
}

// may_start false: only report a desktop that is already there. The agent passes it for a caller it let in solely
// because the desktop looked logged on (a Windows part without an analyzed row and no caller's word, D-20261129-01):
// if it is not there after all, nothing is armed and no logon is begun (step part_unverified, 1306).
inline Outcome log_on(DWORD timeout_ms = default_timeout_ms, bool may_start = true) {
    Outcome out;
    // Every ending: whether the host may free its slot (released_safe) is decided by release_safe() on the step and
    // on what is there afterwards, looked at twice a moment apart. Only an ending before anything was armed can
    // qualify: Winlogon may still finish a logon it began (this attempt's or an earlier one's).
    const auto done = [&out]() -> Outcome {
        if (!out.logged_on && !out.issued && out.cleanup.empty() && step_before_arming(out.step)) {
            const auto first = console_check();
            Sleep(1000);
            const auto second = console_check();
            out.released_safe = release_safe(out.step, out.issued, out.logged_on, out.cleanup.empty(), armed_marker_present(), first, second);
        }
        out.finished = GetTickCount64();
        return out;
    };
    // An autologon left armed by an earlier attempt is undone first; its marker's values are the real originals.
    if (armed_marker_present()) {
        const auto earlier = recover();
        if (!earlier.recovered) {
            out.error = earlier.error ? earlier.error : ERROR_INVALID_STATE;
            out.step = "recovery_pending";
            for (const auto& failure : earlier.undo.cleanup) out.cleanup.push_back(failure);
            if (out.cleanup.empty()) out.cleanup.emplace_back("recovery", out.error);
            return done();
        }
    }
    const auto before = viewer_account::console_state();
    if (before.error) { out.error = before.error; out.step = "query"; return done(); }
    out.session = before.console;
    if (logged_on(before)) {
        out.logged_on = out.already = true;
        out.shell_running = shell_in(before.console);
        out.input_default = console_input_default(before.console, out.input_error);
        return done();
    }
    if (!may_start) { out.error = ERROR_REVISION_MISMATCH; out.step = "part_unverified"; return done(); }
    // The account's session elsewhere (a disconnected viewer session, with or without a console session): not this
    // step's to move, and the host keeps its slot for it. Checked before "no console session" for that reason.
    if (before.session) { out.error = ERROR_ALREADY_EXISTS; out.step = "account_session_elsewhere"; return done(); }
    if (!before.console) { out.error = ERROR_NOT_FOUND; out.step = "no_console_session"; return done(); }
    bool user = false;
    if (const auto queried = console_user(before.console, user)) { out.error = queried; out.step = "console_user"; return done(); }
    if (user) { out.error = ERROR_ALREADY_EXISTS; out.step = "console_session_in_use"; return done(); }
    Key winlogon;
    if (const auto opened = RegOpenKeyExW(HKEY_LOCAL_MACHINE, winlogon_key, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &winlogon.handle)) {
        out.error = static_cast<DWORD>(opened); out.step = "open_winlogon"; return done();
    }
    Saved saved;
    if (!read(winlogon.handle, L"AutoAdminLogon", saved.admin) || !read(winlogon.handle, L"AutoLogonCount", saved.count) ||
        !read(winlogon.handle, L"DefaultUserName", saved.user) || !read(winlogon.handle, L"DefaultDomainName", saved.domain)) {
        out.error = ERROR_INVALID_DATA; out.step = "read_winlogon"; return done();
    }
    {
        // Step 1's marker: written before anything is armed; without it nothing is armed.
        Key runtime;
        auto r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, runtime_key, 0, KEY_SET_VALUE, &runtime.handle);
        const auto marker = serialize(saved);
        if (r == ERROR_SUCCESS)
            r = RegSetValueExW(runtime.handle, armed_value, 0, REG_SZ, reinterpret_cast<const BYTE*>(marker.c_str()),
                               static_cast<DWORD>((marker.size() + 1) * sizeof(wchar_t)));
        if (r != ERROR_SUCCESS) { out.error = static_cast<DWORD>(r); out.step = "armed_marker"; return done(); }
    }
    // From here on step 5 always runs, a throw on the way included.
    struct Disarm {
        HKEY key; const Saved& saved; Outcome& out;
        ~Disarm() { try { disarm(key, saved, out.issued, true, out); } catch (...) { out.cleanup.emplace_back("unexpected", ERROR_GEN_FAILURE); } }
    };
    {
        // No return inside this block: the guard's cleanup entries must be in the result returned below.
        Disarm guard{winlogon.handle, saved, out};
        viewer_account::Outcome issued;
        if (const auto marked = set_issued_marker()) { out.error = static_cast<DWORD>(marked); out.step = "issued_marker"; }
        else issued = viewer_account::issue(true);
        if (out.error) {}
        else if (issued.error) {
            out.error = issued.error;
            out.step = issued.step;
            // No password was handed to Winlogon: WorkspaceSession's rotation keeps its say.
            if (const auto dropped = drop_issued_marker()) out.cleanup.emplace_back("issued_marker", static_cast<DWORD>(dropped));
        } else {
            out.issued = true;
            const char* step = "";
            DWORD armed = static_cast<DWORD>(write(winlogon.handle, L"DefaultPassword", Value{}));
            if (armed) step = "clear_registry_password";
            if (!armed && (armed = store_secret(issued.password.c_str()))) step = "store_secret";
            wchar_t computer[MAX_COMPUTERNAME_LENGTH + 1]{};
            DWORD size = MAX_COMPUTERNAME_LENGTH + 1;
            if (!armed && !GetComputerNameW(computer, &size)) { armed = GetLastError(); step = "computer_name"; }
            if (!armed && (armed = static_cast<DWORD>(write(winlogon.handle, L"DefaultUserName", text(viewer_credential::console_account))))) step = "user";
            if (!armed && (armed = static_cast<DWORD>(write(winlogon.handle, L"DefaultDomainName", text(computer))))) step = "domain";
            if (!armed && (armed = static_cast<DWORD>(write(winlogon.handle, L"AutoLogonCount", dword(1))))) step = "count";
            if (!armed && (armed = static_cast<DWORD>(write(winlogon.handle, L"AutoAdminLogon", text(L"1"))))) step = "switch";
            if (armed) { out.error = armed; out.step = step; }
        }
        SecureZeroMemory(issued.password.data(), issued.password.size() * sizeof(wchar_t));
        issued.password.clear();
        if (!out.error) {
            LogonUiScan scan;
            const auto ended = scan_logonui(out.session, true, scan);
            out.logonui_ended = scan.found;
            out.logonui_mismatch = scan.mismatch;
            out.logonui_path = scan.mismatch_path;
            if (ended) { out.error = ended; out.step = "end_logonui"; }
            else if (!out.logonui_ended && scan.mismatch) { out.error = ERROR_BAD_PATHNAME; out.step = "logonui_path_mismatch"; }
            else if (!out.logonui_ended) { out.error = ERROR_NOT_FOUND; out.step = "no_logonui"; }
        }
        if (!out.error) {
            const auto started = GetTickCount64();
            for (;;) {
                const auto state = viewer_account::console_state();
                out.waited_ms = static_cast<DWORD>(GetTickCount64() - started);
                if (logged_on(state)) { out.logged_on = true; break; }
                if (out.waited_ms >= timeout_ms) { out.error = WAIT_TIMEOUT; out.step = "logon_timeout"; break; }
                Sleep(poll_ms);
            }
        }
    }
    // Logged on: the answer waits for the shell and, where it can be seen from here, for the input desktop to
    // move to Default (seconds after the shell starts). Late is reported, not an error: the session is the
    // desktop either way.
    if (out.logged_on) {
        const auto started = GetTickCount64();
        for (;;) {
            out.shell_waited_ms = static_cast<DWORD>(GetTickCount64() - started);
            out.shell_running = shell_in(out.session);
            out.input_default = console_input_default(out.session, out.input_error);
            if ((out.shell_running && out.input_default != 0) || out.shell_waited_ms >= shell_timeout_ms) break;
            Sleep(poll_ms);
        }
    }
    return done();
}

}  // namespace dbi::guest::workspace::console_logon
