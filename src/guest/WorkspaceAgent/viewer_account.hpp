#pragma once
// The one-time viewer account (common/viewer_credential.hpp) as Win32 operations,
// run by WorkspaceAgent (LocalSystem) on a viewer_credential request. The account is
// DbiViewer (a separate session) or the console account WDAGUtilityAccount (the session
// the agent follows, D-20261029-01; never created here: a missing account is an error):
//   1. create DbiViewer if absent (normal, enabled, password never expires),
//   2. put it in Remote Desktop Users (the enhanced-session logon is a type-10
//      logon; without that right the guest answers 0xC000015B, I-45),
//   3. set a fresh random password and return it to the caller.
// The password exists in this process and in the reply only. The agent is the
// only writer of DbiViewer; WDAGUtilityAccount is also rotated once by
// WorkspaceSession, which stands down once a console viewer was issued it
// (utility_account::console_viewer_issued). A user session that is already logged
// on keeps running when the password changes (the viewer reconnects to the same
// session with the new one).
#include "common/viewer_credential.hpp"
#include <Windows.h>
#include <bcrypt.h>
#include <lm.h>
#include <wtsapi32.h>
#include <cwchar>
#include <string>

#pragma comment(lib, "netapi32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "wtsapi32.lib")

namespace dbi::guest::workspace::viewer_account {
struct Outcome {
    DWORD error = ERROR_SUCCESS;  // Win32 or NET_API_STATUS of the failing step, else 0
    const char* step = "";        // which step failed
    bool created = false;         // the account was created by this call
    std::wstring password;        // set only when error == ERROR_SUCCESS
};

inline DWORD ensure_account(const wchar_t* account, bool create, bool& created) {
    created = false;
    USER_INFO_1* existing = nullptr;
    const auto looked = NetUserGetInfo(nullptr, account, 1, reinterpret_cast<BYTE**>(&existing));
    if (looked == NERR_Success) {
        NetApiBufferFree(existing);
        // Always rewrite the flags: this clears a disabled bit and a lockout
        // (UF_LOCKOUT) left by failed logons in one step, so the issued password works.
        USER_INFO_1008 flags{UF_SCRIPT | UF_NORMAL_ACCOUNT | UF_DONT_EXPIRE_PASSWD};
        return NetUserSetInfo(nullptr, account, 1008, reinterpret_cast<BYTE*>(&flags), nullptr);
    }
    if (looked != NERR_UserNotFound || !create) return looked;
    // Created with a throwaway random password; the caller replaces it right away.
    unsigned char seed[viewer_credential::random_length]{};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, seed, sizeof(seed), BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
        return ERROR_GEN_FAILURE;
    auto initial = viewer_credential::shape(seed, sizeof(seed));
    SecureZeroMemory(seed, sizeof(seed));
    USER_INFO_1 info{};
    info.usri1_name = const_cast<wchar_t*>(account);
    info.usri1_password = initial.data();
    info.usri1_priv = USER_PRIV_USER;
    info.usri1_flags = UF_SCRIPT | UF_NORMAL_ACCOUNT | UF_DONT_EXPIRE_PASSWD;
    info.usri1_comment = const_cast<wchar_t*>(L"DBI workspace viewer account (one-time passwords, managed by WorkspaceAgent)");
    DWORD bad_field = 0;
    const auto added = NetUserAdd(nullptr, 1, reinterpret_cast<BYTE*>(&info), &bad_field);
    SecureZeroMemory(initial.data(), initial.size() * sizeof(wchar_t));
    if (added == NERR_Success) created = true;
    return added;
}

inline DWORD ensure_logon_group(const wchar_t* account) {
    LOCALGROUP_MEMBERS_INFO_3 member{};
    member.lgrmi3_domainandname = const_cast<wchar_t*>(account);
    const auto added = NetLocalGroupAddMembers(nullptr, viewer_credential::logon_group, 3,
                                               reinterpret_cast<BYTE*>(&member), 1);
    return added == ERROR_MEMBER_IN_ALIAS ? ERROR_SUCCESS : added;
}

inline DWORD set_password(const wchar_t* account, std::wstring& password) {
    unsigned char seed[viewer_credential::random_length]{};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, seed, sizeof(seed), BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
        return ERROR_GEN_FAILURE;
    password = viewer_credential::shape(seed, sizeof(seed));
    SecureZeroMemory(seed, sizeof(seed));
    USER_INFO_1003 info{password.data()};
    return NetUserSetInfo(nullptr, account, 1003, reinterpret_cast<BYTE*>(&info), nullptr);
}

// console=false: DbiViewer, created on demand. console=true: WDAGUtilityAccount, which
// the image provides; NERR_UserNotFound from ensure_account when it is missing.
inline Outcome issue(bool console = false) {
    Outcome outcome;
    const auto* account = console ? viewer_credential::console_account : viewer_credential::account;
    if ((outcome.error = ensure_account(account, !console, outcome.created))) { outcome.step = "ensure_account"; return outcome; }
    if ((outcome.error = ensure_logon_group(account))) { outcome.step = "ensure_logon_group"; return outcome; }
    if ((outcome.error = set_password(account, outcome.password))) {
        outcome.step = "set_password";
        SecureZeroMemory(outcome.password.data(), outcome.password.size() * sizeof(wchar_t));
        outcome.password.clear();
    }
    return outcome;
}

// After a console viewer closes (D-20261029-01): the console account's session stays logged
// on as the desktop the automation works on. While a session still sits on the console
// terminal (the boot-time session, until the first attach), the disconnected session is
// moved onto it so the desktop keeps a display - lab: tscon run as LocalSystem needed no
// password; once the viewer has taken the session from the console no console session
// comes back, and the session stays disconnected with window-level automation working.
// The password the viewer was given is then replaced by one nobody holds.
struct Detach {
    DWORD session = 0;                   // the console account's session, 0 when none
    DWORD console = 0;                   // the session on the console terminal beforehand, 0 when none
    bool relocating = false;             // the caller itself is on that console session: nothing attached yet
    bool attach_requested = false;
    bool attached = false;               // afterwards the console account's session is the Console winstation
    DWORD attach_error = ERROR_SUCCESS;  // WTSConnectSessionW failure, else 0
    DWORD query_error = ERROR_SUCCESS;   // session enumeration failure, else 0
    DWORD rekey_error = ERROR_SUCCESS;   // NetUserSetInfo status of the new password
};
struct ConsoleState { DWORD session = 0, console = 0, error = ERROR_SUCCESS; };
inline ConsoleState console_state() {
    ConsoleState out;
    WTS_SESSION_INFOW* list = nullptr;
    DWORD count = 0;
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &list, &count)) {
        out.error = GetLastError();
        if (!out.error) out.error = ERROR_GEN_FAILURE;
        return out;
    }
    for (DWORD i = 0; i < count; ++i) {
        const auto id = list[i].SessionId;
        if (!id) continue;
        if (list[i].pWinStationName && _wcsicmp(list[i].pWinStationName, L"Console") == 0) out.console = id;
        wchar_t* user = nullptr;
        DWORD bytes = 0;
        if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, id, WTSUserName, &user, &bytes) && user) {
            if (_wcsicmp(user, viewer_credential::console_account) == 0) out.session = id;
            WTSFreeMemory(user);
        } else if (!out.error) {
            out.error = GetLastError();
            if (!out.error) out.error = ERROR_GEN_FAILURE;
        }
    }
    WTSFreeMemory(list);
    return out;
}
// own_session: the caller's session. The password is replaced first, so a lost reply
// never leaves the viewer's one valid; the attach is idempotent and may be asked again.
inline Detach detach_console(DWORD own_session) {
    Detach out;
    std::wstring password;
    out.rekey_error = set_password(viewer_credential::console_account, password);
    SecureZeroMemory(password.data(), password.size() * sizeof(wchar_t));
    const auto before = console_state();
    out.query_error = before.error;
    out.session = before.session;
    out.console = before.console;
    if (before.error || !before.session || !before.console || before.console == before.session) {
        out.attached = !before.error && before.session && before.console == before.session;
        return out;
    }
    if (before.console == own_session) { out.relocating = true; return out; }  // would end this caller's own session
    out.attach_requested = true;
    if (!WTSConnectSessionW(before.session, before.console, const_cast<wchar_t*>(L""), TRUE)) out.attach_error = GetLastError();
    const auto after = console_state();
    out.attached = !after.error && after.session == before.session && after.console == before.session;
    return out;
}
}
