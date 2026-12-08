// SessionRun - launch a program in the active interactive console session's desktop (winsta0\default)
// via CreateProcessAsUser with that session's user token. Must run as SYSTEM (WTSQueryUserToken needs
// SeTcbPrivilege). Used to inject the enhanced-session viewer (WsbShim / WindowsSandboxClient) into the
// logged-in interactive session of the lab host, which a scheduled task (/IT) killed and a PS-Direct
// (non-interactive) session cannot render in. The launched child persists after this process exits.
//
// Usage: SessionRun.exe "<full command line to run>" [sessionId]
// Lab/experiment tool; runs inside L1.
//
// Session selection (2026-10-12): the physical console (WTSGetActiveConsoleSessionId) is NOT always where the
// interactive user is - when the lab host is itself in an enhanced session (vmconnect-enhanced), the user moves
// to a VMBus WinStation and the console session becomes an empty "Conn" session with NO user token, so
// WTSQueryUserToken failed err=1008. So: honor an explicit [sessionId] arg; else take the console if it has a
// user token; else enumerate sessions and pick the first Active (then any) session that yields a user token.
#include <windows.h>
#include <wtsapi32.h>
#include <userenv.h>
#include <cstdio>

// Find a session with a queryable user token, returning its id in *out and an open token in *tok.
static bool find_user_session(DWORD preferred, DWORD* out, HANDLE* tok) {
    // 1) explicit/preferred session id.
    if (preferred != 0xFFFFFFFF && WTSQueryUserToken(preferred, tok)) { *out = preferred; return true; }
    // 2) physical console, if it has a user.
    const DWORD con = WTSGetActiveConsoleSessionId();
    if (con != 0xFFFFFFFF && WTSQueryUserToken(con, tok)) { *out = con; return true; }
    // 3) enumerate; prefer WTSActive, else any session that yields a token.
    WTS_SESSION_INFOW* sessions = nullptr; DWORD count = 0;
    if (WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &sessions, &count)) {
        for (int pass = 0; pass < 2; ++pass) {
            for (DWORD i = 0; i < count; ++i) {
                if (pass == 0 && sessions[i].State != WTSActive) { continue; }
                if (sessions[i].SessionId == 0) { continue; }  // skip services session
                if (WTSQueryUserToken(sessions[i].SessionId, tok)) { *out = sessions[i].SessionId; WTSFreeMemory(sessions); return true; }
            }
        }
        WTSFreeMemory(sessions);
    }
    return false;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        wprintf(L"usage: SessionRun.exe \"<command line>\" [sessionId]\n");
        return 1;
    }
    DWORD preferred = 0xFFFFFFFF;
    if (argc >= 3 && argv[2] != nullptr) { preferred = static_cast<DWORD>(_wtoi(argv[2])); }

    DWORD sessionId = 0xFFFFFFFF;
    HANDLE userToken = nullptr;
    if (!find_user_session(preferred, &sessionId, &userToken)) {
        wprintf(L"no session with a user token (need SYSTEM/SeTcbPrivilege; last err=%lu)\n", GetLastError());
        return 3;
    }
    wprintf(L"using session = %lu (user token acquired)\n", sessionId);

    HANDLE dupToken = nullptr;
    if (!DuplicateTokenEx(userToken, MAXIMUM_ALLOWED, nullptr, SecurityIdentification,
                          TokenPrimary, &dupToken)) {
        wprintf(L"DuplicateTokenEx failed err=%lu\n", GetLastError());
        CloseHandle(userToken);
        return 4;
    }

    LPVOID env = nullptr;
    CreateEnvironmentBlock(&env, dupToken, FALSE);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    wchar_t desktop[] = L"winsta0\\default";
    si.lpDesktop = desktop;

    PROCESS_INFORMATION pi{};
    // CreateProcessAsUser needs a writable command-line buffer.
    wchar_t cmdline[1024];
    wcsncpy_s(cmdline, argv[1], _TRUNCATE);

    const DWORD flags = CREATE_UNICODE_ENVIRONMENT | CREATE_NEW_CONSOLE | NORMAL_PRIORITY_CLASS;
    const BOOL ok = CreateProcessAsUserW(dupToken, nullptr, cmdline, nullptr, nullptr, FALSE,
                                         flags, env, nullptr, &si, &pi);
    if (!ok) {
        wprintf(L"CreateProcessAsUser failed err=%lu\n", GetLastError());
        if (env != nullptr) { DestroyEnvironmentBlock(env); }
        CloseHandle(dupToken);
        CloseHandle(userToken);
        return 5;
    }
    wprintf(L"launched pid=%lu in session %lu\n", pi.dwProcessId, sessionId);

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (env != nullptr) { DestroyEnvironmentBlock(env); }
    CloseHandle(dupToken);
    CloseHandle(userToken);
    return 0;
}
