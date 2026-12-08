#pragma once
// The platform-style answer file (automation_assets.cpp) creates WDAGUtilityAccount with
// the platform's public default password and logs it on once, as Windows Sandbox does
// (D-20261028-02). Whether the platform-ready Sysprep VM needs that logon is inference:
// the 26200 stalls (I-84) turned out to be a Sysprep plugin (I-85), so after that fix the
// logon's necessity is unconfirmed. Once the account has a logged-on session, this step replaces the
// password with a random one that is never stored or reported. Rotating earlier would
// make the pending autologon fail, so the step waits for the logon first. The wait is
// bounded by logon_wait_ms, longer than CmService's 600 s platform-ready wait (I-84):
// past it the preparation VM has finished or been ended, no autologon is pending, and
// the password is rotated anyway rather than left at the public default.
// Recorded under SOFTWARE\DBI\WorkspaceRuntime: UtilityAccountRotation (ERROR_IO_PENDING
// while waiting, then the Win32/NET status of the rotation, or of the account lookup when
// it never succeeded - NERR_UserNotFound when the account does not exist),
// UtilityAccountSession (session_unknown until decided, then the session id seen, 0 when
// the wait ran out) and UtilityAccountQueryError (last lookup/session-enumeration error,
// 0 when the last query worked). For judging a Winlogon-based trigger later, it also
// records the start/decision ticks (GetTickCount64, low 32 bits) and Winlogon's
// AutoAdminLogon/AutoLogonCount at both points (autologon_absent / autologon_unreadable
// when the value cannot be read). WorkspaceAgent's info reply reports all of them.
#include "common/viewer_credential.hpp"
#include "utility_account_plan.hpp"
#include <Windows.h>
#include <bcrypt.h>
#include <lm.h>
#include <wtsapi32.h>
#include <cwchar>
#include <string>

#pragma comment(lib, "netapi32.lib")
#pragma comment(lib, "bcrypt.lib")

namespace dbi::guest::workspace::utility_account {
constexpr wchar_t name[] = L"WDAGUtilityAccount";
constexpr ULONGLONG logon_wait_ms = 15ull * 60 * 1000;
constexpr DWORD autologon_absent = 0xFFFFFFFF, autologon_unreadable = 0xFFFFFFFE;
// UtilityAccountRotation when the deadline passed without a logon but a console viewer
// had already been issued this account (WorkspaceAgent viewer_credential "console").
constexpr DWORD superseded = ERROR_ALREADY_EXISTS;
inline bool console_viewer_issued() {
    DWORD value{}, bytes = sizeof(value);
    return RegGetValueW(HKEY_LOCAL_MACHINE, viewer_credential::console_issued_key, viewer_credential::console_issued_value,
                        RRF_RT_REG_DWORD, nullptr, &value, &bytes) == ERROR_SUCCESS && value != 0;
}

struct Autologon { DWORD admin, count; };
// Winlogon's autologon switch ("0"/"1" string) and remaining count, as recorded values.
inline Autologon autologon() {
    constexpr auto winlogon = LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion\Winlogon)";
    const auto value = [](LSTATUS result, DWORD read) {
        return result == ERROR_SUCCESS ? read : result == ERROR_FILE_NOT_FOUND ? autologon_absent : autologon_unreadable;
    };
    wchar_t text[8]{};
    DWORD bytes = sizeof(text), count{};
    const auto admin_read = RegGetValueW(HKEY_LOCAL_MACHINE, winlogon, L"AutoAdminLogon", RRF_RT_REG_SZ, nullptr, text, &bytes);
    const DWORD admin = admin_read != ERROR_SUCCESS ? 0 : wcscmp(text, L"0") == 0 ? 0 : wcscmp(text, L"1") == 0 ? 1 : autologon_unreadable;
    bytes = sizeof(count);
    const auto count_read = RegGetValueW(HKEY_LOCAL_MACHINE, winlogon, L"AutoLogonCount", RRF_RT_REG_DWORD, nullptr, &count, &bytes);
    return {value(admin_read, admin), value(count_read, count)};
}

// NERR_Success when the account exists; otherwise the lookup's own status.
inline NET_API_STATUS lookup() {
    USER_INFO_0* info = nullptr;
    const auto status = NetUserGetInfo(nullptr, name, 0, reinterpret_cast<BYTE**>(&info));
    if (info) NetApiBufferFree(info);
    return status;
}

// Session id of a session whose user is the utility account, or 0. error is the
// enumeration failure, so "no session" and "could not look" stay distinct.
inline DWORD logged_on_session(DWORD& error) {
    WTS_SESSION_INFOW* list = nullptr;
    DWORD count = 0, found = 0;
    error = ERROR_SUCCESS;
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &list, &count)) {
        error = GetLastError();
        if (!error) error = ERROR_GEN_FAILURE;
        return 0;
    }
    for (DWORD i = 0; i < count && !found; ++i) {
        if (list[i].SessionId == 0 || list[i].State == WTSListen) continue;  // listeners have no user
        wchar_t* user = nullptr;
        DWORD bytes = 0;
        if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, list[i].SessionId, WTSUserName, &user, &bytes) && user) {
            if (_wcsicmp(user, name) == 0) found = list[i].SessionId;
            WTSFreeMemory(user);
        } else if (!error) {
            // A session that could not be asked is "unknown", not "someone else's".
            error = GetLastError();
            if (!error) error = ERROR_GEN_FAILURE;
        }
    }
    WTSFreeMemory(list);
    return found;
}

inline DWORD rotate() {
    unsigned char seed[viewer_credential::random_length]{};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, seed, sizeof(seed), BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
        return ERROR_GEN_FAILURE;
    auto password = viewer_credential::shape(seed, sizeof(seed));
    SecureZeroMemory(seed, sizeof(seed));
    if (password.empty()) return ERROR_GEN_FAILURE;
    USER_INFO_1003 info{password.data()};
    const auto status = NetUserSetInfo(nullptr, name, 1003, reinterpret_cast<BYTE*>(&info), nullptr);
    SecureZeroMemory(password.data(), password.size() * sizeof(wchar_t));
    return status;
}
}
