#pragma once
// Releases the viewer account's logon session (D-20261024-01). Closing
// WindowsSandboxClient only disconnects the enhanced session; the session stays
// logged on, and one logged-on viewer session on a VM keeps the first viewer logon
// of every other VM on the same host from completing (I-55). The host side asks
// for this when its viewer window closes. Only sessions whose user is the viewer
// account are logged off; the automation session (the agent's own) is never one.
//
// Timing contract: the broker gives a guest command 7 s in total
// (workspace_control.cpp), so a call here never waits long: it requests the logoff
// and polls only `wait_ms` (default 2 s) for the session to vanish. The host repeats
// the request until `gone` (workspace_viewer.cpp viewer_release). The WTS calls can
// block on the session manager (diagnostics.hpp keeps them out of the control
// path for that reason); the agent therefore runs this on a worker and answers
// `in_progress` when it has not returned in time, so the control channel survives.
#include "common/viewer_credential.hpp"
#include <Windows.h>
#include <wtsapi32.h>
#include <tlhelp32.h>
#include <cwchar>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

namespace dbi::guest::workspace::viewer_session {
struct Found {
    DWORD id = 0;
    int state = 0;              // WTS_CONNECTSTATE_CLASS as recorded (Active 0, Connected 1, Disconnected 4, ...)
    bool viewer = false;        // logged-on user is the viewer account
    DWORD logoff_error = 0;     // WTSLogoffSession result for a viewer session (0 = accepted)
};
struct Outcome {
    DWORD error = ERROR_SUCCESS;   // Win32 error of the failing enumerate/poll step, else 0
    const char* step = "";         // which step failed
    std::vector<Found> sessions;   // every session except 0 and the agent's, as found before the logoff
    unsigned logged_off = 0;       // logoff requests the session manager accepted
    unsigned ended = 0;            // viewer-account processes terminated before the logoff request
    unsigned end_failed = 0;       // processes confirmed as the viewer account that could not be terminated
    unsigned unresolved = 0;       // processes of the viewer session whose owner could not be read (system ones included)
    DWORD end_error = ERROR_SUCCESS;  // why the termination step was skipped or cut short, else 0
    const char* end_step = "";     // "account_lookup" or "snapshot" when end_error is set
    bool gone = false;             // no viewer session remained within the wait
    DWORD waited_ms = 0;
};

struct CloseHandle_ { void operator()(HANDLE h) const { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); } };
using Handle = std::unique_ptr<std::remove_pointer_t<HANDLE>, CloseHandle_>;

// SID of a local account (binary); empty with `error` set when the lookup fails.
inline std::vector<unsigned char> account_sid(const wchar_t* account, DWORD& error) {
    error = ERROR_SUCCESS;
    DWORD sid_bytes = 0, domain_chars = 0;
    SID_NAME_USE use{};
    LookupAccountNameW(nullptr, account, nullptr, &sid_bytes, nullptr, &domain_chars, &use);
    if (!sid_bytes) { error = GetLastError(); return {}; }
    std::vector<unsigned char> sid(sid_bytes);
    std::wstring domain(domain_chars ? domain_chars : 1, L'\0');
    if (!LookupAccountNameW(nullptr, account, sid.data(), &sid_bytes, domain.data(), &domain_chars, &use)) {
        error = GetLastError();
        return {};
    }
    return sid;
}
// SID of the viewer account (binary); empty with `error` set when the lookup fails.
inline std::vector<unsigned char> viewer_sid(DWORD& error) { return account_sid(viewer_credential::account, error); }

inline bool process_user_is(HANDLE process, const std::vector<unsigned char>& sid) {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &raw)) return false;
    Handle token(raw);
    DWORD bytes = 0;
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &bytes);
    if (!bytes) return false;
    std::vector<unsigned char> buffer(bytes);
    if (!GetTokenInformation(token.get(), TokenUser, buffer.data(), bytes, &bytes)) return false;
    const auto* user = reinterpret_cast<TOKEN_USER*>(buffer.data());
    return user->User.Sid && IsValidSid(user->User.Sid) && EqualSid(user->User.Sid, const_cast<unsigned char*>(sid.data()));
}

// Ends every process of `session` that runs as the viewer account. The viewer session's
// application state is discarded by design (D-20261024-01); without this, winlogon
// waits for the session's programs to answer the logoff (about 18-20 s in the lab,
// I-61) before the session goes away. System processes of the session (csrss,
// winlogon, LogonUI: not the viewer's SID) are never touched.
// Two steps per process: the owner is read with query rights only (protected system
// processes such as csrss refuse a handle with PROCESS_TERMINATE), and only a process
// confirmed as the viewer account is reopened for termination. A process already on
// its way out (TerminateProcess refused, exit code no longer STILL_ACTIVE) counts as ended.
inline DWORD end_viewer_processes(DWORD session, const std::vector<unsigned char>& sid, unsigned& ended, unsigned& failed, unsigned& unresolved) {
    ended = failed = unresolved = 0;
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (snapshot.get() == INVALID_HANDLE_VALUE) return GetLastError();
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(snapshot.get(), &entry); more; more = Process32NextW(snapshot.get(), &entry)) {
        DWORD process_session = 0;
        if (!ProcessIdToSessionId(entry.th32ProcessID, &process_session) || process_session != session) continue;
        Handle query(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID));
        if (!query) { ++unresolved; continue; }
        if (!process_user_is(query.get(), sid)) continue;
        Handle process(OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID));
        if (!process) { ++failed; continue; }
        DWORD again = 0;
        if (!ProcessIdToSessionId(entry.th32ProcessID, &again) || again != session || !process_user_is(process.get(), sid)) continue;  // pid reused
        if (TerminateProcess(process.get(), 0)) { ++ended; continue; }
        DWORD exit_code = STILL_ACTIVE;
        if (GetExitCodeProcess(process.get(), &exit_code) && exit_code != STILL_ACTIVE) ++ended; else ++failed;
    }
    return ERROR_SUCCESS;
}

inline bool is_viewer(DWORD session) {
    wchar_t* user = nullptr;
    DWORD bytes = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session, WTSUserName, &user, &bytes) || !user) return false;
    const bool match = _wcsicmp(user, viewer_credential::account) == 0;
    WTSFreeMemory(user);
    return match;
}

// Every session other than 0 and `skip` (the agent's), with the viewer flag. A
// session still in logon (no user name yet) is listed with viewer=false, so the
// lab can see it; it is not logged off.
inline DWORD find(std::vector<Found>& out, DWORD skip) {
    out.clear();
    WTS_SESSION_INFOW* list = nullptr;
    DWORD count = 0;
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &list, &count)) return GetLastError();
    for (DWORD i = 0; i < count; ++i) {
        const auto& session = list[i];
        if (session.SessionId == 0 || session.SessionId == skip) continue;
        out.push_back({session.SessionId, static_cast<int>(session.State), is_viewer(session.SessionId), 0});
    }
    WTSFreeMemory(list);
    return ERROR_SUCCESS;
}

inline bool any_viewer(const std::vector<Found>& sessions) {
    for (const auto& session : sessions) if (session.viewer) return true;
    return false;
}

// Requests a logoff of every viewer session (without waiting inside the session
// manager; a refused request is recorded per session and the others continue) and
// polls until none is left or `wait_ms` passed. A logoff still in progress at the
// deadline is reported with gone=false, not as an error.
inline Outcome logoff(DWORD skip, DWORD wait_ms = 2000) {
    Outcome outcome;
    if ((outcome.error = find(outcome.sessions, skip))) { outcome.step = "enumerate"; return outcome; }
    DWORD lookup_error = ERROR_SUCCESS;
    const auto sid = viewer_sid(lookup_error);
    if (lookup_error) { outcome.end_error = lookup_error; outcome.end_step = "account_lookup"; }
    for (auto& session : outcome.sessions) {
        if (!session.viewer) continue;
        if (!sid.empty()) {
            unsigned ended = 0, failed = 0, unresolved = 0;
            const auto snapshot_error = end_viewer_processes(session.id, sid, ended, failed, unresolved);
            if (snapshot_error && !outcome.end_error) { outcome.end_error = snapshot_error; outcome.end_step = "snapshot"; }
            outcome.ended += ended;
            outcome.end_failed += failed;
            outcome.unresolved += unresolved;
        }
        if (WTSLogoffSession(WTS_CURRENT_SERVER_HANDLE, session.id, FALSE)) ++outcome.logged_off;
        else session.logoff_error = GetLastError();
    }
    const auto started = GetTickCount64();
    std::vector<Found> remaining;
    for (;;) {
        const auto polled = find(remaining, skip);
        if (polled != ERROR_SUCCESS) { outcome.error = polled; outcome.step = "poll"; break; }
        if (!any_viewer(remaining)) { outcome.gone = true; break; }
        if (GetTickCount64() - started >= wait_ms) break;
        Sleep(250);
    }
    outcome.waited_ms = static_cast<DWORD>(GetTickCount64() - started);
    return outcome;
}
}
