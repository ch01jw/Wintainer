#pragma once
// The logged-on desktop handed to another VM (D-20261104-04). This host has one logged-on desktop
// (I-99): a workspace whose console account's session stays logged on (D-20261029-01) keeps every other
// VM's first logon from completing (I-55). Logging that session off frees the slot. The agent of this VM
// usually runs in that very session (WorkspaceSession moved it there), so the request is answered first,
// and a worker logs the session off a moment later. The session's programs end with it: the console
// account's programs are ended first, so winlogon does not wait for them to answer (I-61); the
// agent's own job goes with the session. WorkspaceSession then starts the agent again in the console
// session (app-window view). The host repeats the request until the answer is `gone` (no console account
// session left); the broker then frees this workspace's claim on the slot (workspace.cpp). A refused logoff
// (the agent is still there to say so) is reported on the next request with its Win32 code.
#include "viewer_account.hpp"
#include "viewer_session.hpp"

#include <nlohmann/json.hpp>

#include <Windows.h>
#include <wtsapi32.h>

#include <atomic>

namespace dbi::guest::workspace::console_logoff {

// How long a logoff request stands before the same session is asked again (a logoff normally ends the
// session, and with it this agent, within seconds; a session still there after this is asked once more).
inline constexpr ULONGLONG kRetryMs = 30000;

struct Step {
    bool gone = false;     // no console account session is left: the answer the host waits for
    bool request = false;  // ask for the logoff now (none was asked for this session lately)
};
// session: the console account's session (0 = none). last_session / last_ms: the session asked for
// last and when (GetTickCount64), now: the current tick.
inline Step decide(DWORD session, DWORD last_session, ULONGLONG last_ms, ULONGLONG now) {
    if (!session) return {true, false};
    const bool recent = last_session == session && last_ms && now - last_ms < kRetryMs;
    return {false, !recent};
}

struct Ended {
    unsigned ended = 0, failed = 0, unresolved = 0;
    DWORD end_error = ERROR_SUCCESS;     // the account lookup or the process snapshot failed
    DWORD logoff_error = ERROR_SUCCESS;  // WTSLogoffSession refused
};
// A logoff asked for: written by its worker, read by the serve thread only after `done` (acquire).
struct Attempt {
    DWORD session = 0;
    ULONGLONG at = 0;
    Ended outcome;
    std::atomic<bool> done{false};
};

// The answer to one console_logoff request, from the session lookup (`state`), the last attempt (null when
// none) and the current tick; `request` says whether a logoff is to be asked for now.
// - a lookup that failed without finding the session: failure (unknown is never "gone");
// - no console account session, but a console logon of this agent that armed an autologon and did not log on
//   ended less than its grace ago (logon_unsettled_ms left of it): not gone yet - Winlogon may still finish
//   that logon (console_logon.hpp);
// - no console account session and the console not settled (console_logon::console_settled: two looks a moment
//   apart, each with no such session and either no console session or its idle logon screen): not gone yet;
// - no console account session otherwise: gone;
// - the last attempt for this session finished and WTSLogoffSession refused: failure with its code (asked
//   again only after kRetryMs);
// - otherwise not gone yet, with whether a logoff was asked for now.
inline nlohmann::json answer(const viewer_account::ConsoleState& state, const Attempt* last, ULONGLONG now, DWORD agent_session,
                             bool& request, bool settled, ULONGLONG logon_unsettled_ms) {
    request = false;
    if (state.error && !state.session)
        return {{"ok", false}, {"error", "console_logoff_query"}, {"win32", state.error}, {"task_completed", false}};
    if (!state.session && logon_unsettled_ms)
        return {{"ok", true}, {"gone", false}, {"session", 0}, {"logon_may_be_running", true}, {"retry_in_ms", logon_unsettled_ms},
                {"agent_session", agent_session}, {"task_completed", false}};
    if (!state.session && !settled)
        return {{"ok", true}, {"gone", false}, {"session", 0}, {"settling", true}, {"agent_session", agent_session}, {"task_completed", false}};
    if (!state.session) return {{"ok", true}, {"gone", true}, {"session", 0}, {"agent_session", agent_session}, {"task_completed", false}};
    const bool same = last && last->session == state.session;
    request = decide(state.session, same ? last->session : 0, same ? last->at : 0, now).request;
    nlohmann::json out{{"ok", true}, {"gone", false}, {"logoff_requested", request}, {"session", state.session},
                       {"own_session", state.session == agent_session}, {"agent_session", agent_session}, {"task_completed", false}};
    if (same && !request) out["requested_ms_ago"] = now - last->at;
    if (same && last->done.load(std::memory_order_acquire)) {
        const auto& ended = last->outcome;
        out["ended"] = ended.ended;
        out["end_failed"] = ended.failed;
        if (ended.end_error) out["end_win32"] = ended.end_error;
        if (ended.logoff_error && request) {
            out["previous_logoff_win32"] = ended.logoff_error;  // asked again now: the old refusal is history
        } else if (ended.logoff_error) {
            out["ok"] = false;
            out["error"] = "console_logoff_refused";
            out["win32"] = ended.logoff_error;
        }
    }
    return out;
}

// Ends the console account's processes in `session`, then requests its logoff without waiting.
inline Ended end(DWORD session) {
    Ended out;
    DWORD error = ERROR_SUCCESS;
    const auto sid = viewer_session::account_sid(viewer_credential::console_account, error);
    if (error) out.end_error = error;
    else out.end_error = viewer_session::end_viewer_processes(session, sid, out.ended, out.failed, out.unresolved);
    if (!WTSLogoffSession(WTS_CURRENT_SERVER_HANDLE, session, FALSE)) out.logoff_error = GetLastError();
    return out;
}

}  // namespace dbi::guest::workspace::console_logoff
