#pragma once
// Before a new user's first logon in this VM (D-20261103-07). On the lab build (L1 26300.9711, 2026-11-03, runs
// 3-7) app readiness held explorer for its 300 s limit on the first-logon install of two Store-signed packages:
// the provisioned Microsoft.MicrosoftEdge.Stable (its per-user Register never finished, I-132) and the inbox
// Microsoft.Windows.NarratorQuickStart (its repair Register never finished either and held the user's deployment
// queue). Taking them off the machine's app store lists (Deprovisioned\<family> added, their Applications /
// InboxApplications entries removed) let explorer draw the desktop as soon as the logon ended (runs 5-7: 7-8 s
// instead of 308 s) and app readiness finish every task (run 7). The inbox entry belongs to TrustedInstaller: it is
// taken over (owner SYSTEM, SYSTEM full control) on this thread only, with SeTakeOwnershipPrivilege enabled on an
// impersonation copy of the agent's token, then removed. The registry only: the AppX and DISM cmdlets did not return
// before the logon (run 4). Only this disposable VM's registry changes; Edge itself (the Win32 browser) stays.
// Idempotent: an agent that starts again (it follows the session) finds nothing left to do.
#include <Windows.h>
#include <aclapi.h>

#include <nlohmann/json.hpp>

#include <cwchar>
#include <string>
#include <vector>

namespace dbi::agent::first_logon {

inline constexpr wchar_t kStore[] = LR"(SOFTWARE\Microsoft\Windows\CurrentVersion\Appx\AppxAllUserStore)";
// Package family names (name_publisherId).
inline constexpr const wchar_t* kFamilies[] = {L"Microsoft.MicrosoftEdge.Stable_8wekyb3d8bbwe",
                                               L"Microsoft.Windows.NarratorQuickStart_8wekyb3d8bbwe"};

// True when `key` (a package full name, name_version_architecture_resource_publisherId) belongs to `family`
// (name_publisherId). Registry names compare without regard to case.
inline bool of_family(const std::wstring& key, const std::wstring& family) {
    const auto cut = family.rfind(L'_');
    if (cut == std::wstring::npos || cut == 0) return false;
    const std::wstring name = family.substr(0, cut) + L"_", publisher = L"_" + family.substr(cut + 1);
    return key.size() > name.size() + publisher.size() && _wcsnicmp(key.c_str(), name.c_str(), name.size()) == 0 &&
           _wcsicmp(key.c_str() + (key.size() - publisher.size()), publisher.c_str()) == 0;
}

inline std::string narrow(const std::wstring& text) {
    std::string out;
    out.reserve(text.size());
    for (wchar_t c : text) out.push_back(c < 0x80 ? static_cast<char>(c) : '?');  // package names are ASCII
    return out;
}

struct Key {
    HKEY value{};
    Key() = default;
    Key(const Key&) = delete;
    Key& operator=(const Key&) = delete;
    ~Key() { if (value) RegCloseKey(value); }
};

// The subkeys of one list (Applications or InboxApplications) that belong to `family`.
inline std::vector<std::wstring> entries(const wchar_t* list, const std::wstring& family, LSTATUS& status) {
    std::vector<std::wstring> found;
    Key key;
    status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, (std::wstring(kStore) + L"\\" + list).c_str(), 0, KEY_ENUMERATE_SUB_KEYS, &key.value);
    if (status == ERROR_FILE_NOT_FOUND) { status = ERROR_SUCCESS; return found; }
    if (status != ERROR_SUCCESS) return found;
    for (DWORD i = 0;; ++i) {
        wchar_t name[256];
        DWORD size = static_cast<DWORD>(std::size(name));
        const LSTATUS next = RegEnumKeyExW(key.value, i, name, &size, nullptr, nullptr, nullptr, nullptr);
        if (next == ERROR_NO_MORE_ITEMS) break;
        if (next == ERROR_MORE_DATA) continue;  // longer than any package full name: not one of these
        if (next != ERROR_SUCCESS) { status = next; break; }
        if (of_family(name, family)) found.emplace_back(name);
    }
    return found;
}

// Runs `act` with one privilege enabled on this thread only (an impersonation copy of the process token), so the
// agent's own token never changes. Returns act()'s Win32 code, or why the privilege could not be enabled.
template <class Act> DWORD with_privilege(const wchar_t* privilege, Act act) {
    if (!ImpersonateSelf(SecurityImpersonation)) return GetLastError();
    struct Revert { ~Revert() { RevertToSelf(); } } revert;
    HANDLE token{};
    if (!OpenThreadToken(GetCurrentThread(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, TRUE, &token)) return GetLastError();
    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount = 1;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    DWORD adjusted = ERROR_SUCCESS;
    if (!LookupPrivilegeValueW(nullptr, privilege, &privileges.Privileges[0].Luid) ||
        !AdjustTokenPrivileges(token, FALSE, &privileges, sizeof(privileges), nullptr, nullptr))
        adjusted = GetLastError();
    else
        adjusted = GetLastError();  // ERROR_NOT_ALL_ASSIGNED when the token does not hold it
    CloseHandle(token);
    if (adjusted != ERROR_SUCCESS) return adjusted == ERROR_NOT_ALL_ASSIGNED ? static_cast<DWORD>(ERROR_PRIVILEGE_NOT_HELD) : adjusted;
    return act();
}

// A key under HKLM\<path> that the caller may not delete (TrustedInstaller's): owner SYSTEM, a protected DACL that
// grants SYSTEM full control (the key goes next), then the key and what is under it. `step` names where a failure
// happened (privilege, owner, dacl, delete).
inline DWORD take_and_delete(const std::wstring& path, std::string& step) {
    step = "privilege";
    return with_privilege(SE_TAKE_OWNERSHIP_NAME, [&]() -> DWORD {
        BYTE system[SECURITY_MAX_SID_SIZE]{};
        DWORD size = sizeof(system);
        step = "owner";
        if (!CreateWellKnownSid(WinLocalSystemSid, nullptr, system, &size)) return GetLastError();
        std::wstring object = L"MACHINE\\" + path;
        DWORD status = SetNamedSecurityInfoW(object.data(), SE_REGISTRY_KEY, OWNER_SECURITY_INFORMATION, system, nullptr, nullptr, nullptr);
        if (status != ERROR_SUCCESS) return status;
        step = "dacl";
        EXPLICIT_ACCESS_W full{};
        full.grfAccessPermissions = KEY_ALL_ACCESS;
        full.grfAccessMode = SET_ACCESS;
        full.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
        full.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        full.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        full.Trustee.ptstrName = reinterpret_cast<LPWSTR>(system);
        PACL acl = nullptr;
        status = SetEntriesInAclW(1, &full, nullptr, &acl);
        if (status != ERROR_SUCCESS) return status;
        status = SetNamedSecurityInfoW(object.data(), SE_REGISTRY_KEY, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                       nullptr, nullptr, acl, nullptr);
        LocalFree(acl);
        if (status != ERROR_SUCCESS) return status;
        step = "delete";
        status = RegDeleteTreeW(HKEY_LOCAL_MACHINE, path.c_str());
        if (status == ERROR_SUCCESS) status = RegDeleteKeyW(HKEY_LOCAL_MACHINE, path.c_str());  // the emptied key itself
        return status == ERROR_FILE_NOT_FOUND ? static_cast<DWORD>(ERROR_SUCCESS) : status;
    });
}

// Marks each family deprovisioned and removes its provisioned / inbox entries. Reports every step.
inline nlohmann::json prepare() {
    nlohmann::json deprovisioned = nlohmann::json::array(), removed = nlohmann::json::array(), failed = nlohmann::json::array();
    bool first_start = false;  // a marker made now: this VM's first agent start (a restart finds them all)
    int found = 0;             // matching entries seen in the two lists
    for (const wchar_t* family : kFamilies) {
        Key marker;
        DWORD disposition = 0;
        const LSTATUS created = RegCreateKeyExW(HKEY_LOCAL_MACHINE, (std::wstring(kStore) + L"\\Deprovisioned\\" + family).c_str(), 0, nullptr,
                                                REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &marker.value, &disposition);
        if (created == ERROR_SUCCESS) {
            first_start = first_start || disposition == REG_CREATED_NEW_KEY;
            deprovisioned.push_back({{"family", narrow(family)}, {"new", disposition == REG_CREATED_NEW_KEY}});
        } else {
            failed.push_back({{"step", "deprovisioned"}, {"family", narrow(family)}, {"win32", created}});
        }
        for (const wchar_t* list : {L"Applications", L"InboxApplications"}) {
            LSTATUS listed = ERROR_SUCCESS;
            const auto names = entries(list, family, listed);
            if (listed != ERROR_SUCCESS) failed.push_back({{"step", "list"}, {"list", narrow(list)}, {"win32", listed}});
            found += static_cast<int>(names.size());
            for (const auto& name : names) {
                const std::wstring path = std::wstring(kStore) + L"\\" + list + L"\\" + name;
                LSTATUS gone = RegDeleteTreeW(HKEY_LOCAL_MACHINE, path.c_str());
                if (gone == ERROR_SUCCESS) gone = RegDeleteKeyW(HKEY_LOCAL_MACHINE, path.c_str());  // the emptied key itself
                if (gone == ERROR_FILE_NOT_FOUND) gone = ERROR_SUCCESS;
                bool taken = false;
                std::string step = "remove";
                if (gone == ERROR_ACCESS_DENIED) {  // the inbox entry is TrustedInstaller's (runs 5-6)
                    gone = static_cast<LSTATUS>(take_and_delete(path, step));
                    taken = true;
                }
                const auto entry = narrow(std::wstring(list) + L"\\" + name);
                if (gone == ERROR_SUCCESS) removed.push_back(taken ? entry + " (taken over)" : entry);
                else failed.push_back({{"step", taken ? "take_over_" + step : step}, {"entry", entry}, {"win32", gone}});
            }
        }
    }
    // first_start with nothing found: this build lists the two families elsewhere (or not at all), so nothing was
    // taken off; reported rather than hidden.
    return {{"deprovisioned", deprovisioned}, {"removed", removed}, {"failed", failed}, {"first_start", first_start},
            {"entries_found", found}, {"nothing_matched", first_start && found == 0}, {"complete", failed.empty()}};
}

}  // namespace dbi::agent::first_logon
