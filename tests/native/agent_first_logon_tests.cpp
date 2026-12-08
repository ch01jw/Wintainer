// The guest agent's first-logon preparation (guest/WorkspaceAgent/first_logon.hpp): which app store entries belong
// to the two package families it takes off, and with_privilege() (a privilege on an impersonation copy of the token,
// on this thread only). prepare() and take_and_delete() change HKLM and must only run inside a workspace VM: they are
// never called here.
#include <Windows.h>
#include "WorkspaceAgent/first_logon.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace dbi::agent::first_logon;
int checks = 0;
// SE_PRIVILEGE_ENABLED for `name` in `token`, or -1 when the token does not hold it.
int enabled(HANDLE token, const wchar_t* name) {
    LUID luid{};
    if (!LookupPrivilegeValueW(nullptr, name, &luid)) return -1;
    DWORD size = 0;
    GetTokenInformation(token, TokenPrivileges, nullptr, 0, &size);
    std::vector<BYTE> buffer(size);
    if (!GetTokenInformation(token, TokenPrivileges, buffer.data(), size, &size)) return -1;
    const auto* list = reinterpret_cast<const TOKEN_PRIVILEGES*>(buffer.data());
    for (DWORD i = 0; i < list->PrivilegeCount; ++i)
        if (list->Privileges[i].Luid.LowPart == luid.LowPart && list->Privileges[i].Luid.HighPart == luid.HighPart)
            return (list->Privileges[i].Attributes & SE_PRIVILEGE_ENABLED) ? 1 : 0;
    return -1;
}
bool impersonating() {
    HANDLE token{};
    if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token)) { CloseHandle(token); return true; }
    return GetLastError() != ERROR_NO_TOKEN;
}
void expect(bool condition, const std::string& what) {
    ++checks;
    if (!condition) throw std::runtime_error(what);
}
}

int main() {
    try {
        const std::wstring edge = kFamilies[0], narrator = kFamilies[1];
        expect(edge == L"Microsoft.MicrosoftEdge.Stable_8wekyb3d8bbwe" && narrator == L"Microsoft.Windows.NarratorQuickStart_8wekyb3d8bbwe",
               "the two families seen holding the first logon (L1 2026-11-03)");
        expect(of_family(L"Microsoft.MicrosoftEdge.Stable_156.0.4314.58_neutral__8wekyb3d8bbwe", edge), "the provisioned Edge entry (guest, I-132)");
        expect(of_family(L"Microsoft.MicrosoftEdge.Stable_154.0.4258.62_neutral__8wekyb3d8bbwe", edge), "another Edge version");
        expect(of_family(L"Microsoft.Windows.NarratorQuickStart_10.0.26100.1_neutral_neutral_8wekyb3d8bbwe", narrator), "the inbox Narrator QuickStart entry");
        expect(of_family(L"microsoft.microsoftedge.stable_1.0.0.0_neutral__8WEKYB3D8BBWE", edge), "registry names compare without regard to case");
        expect(!of_family(L"Microsoft.MicrosoftEdgeDevToolsClient_1000.25128.1000.0_neutral_neutral_8wekyb3d8bbwe", edge),
               "a package whose name only begins like Edge's is not taken");
        expect(!of_family(L"Microsoft.Edge.GameAssist_1.0.4019.0_x64__8wekyb3d8bbwe", edge), "another Edge package is not taken");
        expect(!of_family(L"Microsoft.MicrosoftEdge.Stable_1.0.0.0_neutral__cw5n1h2txyewy", edge), "another publisher is not taken");
        expect(!of_family(L"Microsoft.MicrosoftEdge.Stable__8wekyb3d8bbwe", edge) && !of_family(L"Microsoft.MicrosoftEdge.Stable_8wekyb3d8bbwe", edge),
               "the family name alone (no version part) is not a package entry");
        expect(!of_family(L"Microsoft.MicrosoftEdge.Stable_1_neutral__8wekyb3d8bbwe", L"nounderscore") && !of_family(L"x_y", L"_y"),
               "a malformed family takes nothing");
        // with_privilege: the process token is never changed, the thread stops impersonating on every path.
        HANDLE process{};
        expect(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &process) != FALSE, "the process token can be read");
        const int before = enabled(process, SE_TAKE_OWNERSHIP_NAME);
        bool ran = false;
        const DWORD tcb = with_privilege(SE_TCB_NAME, [&]() -> DWORD { ran = true; return ERROR_SUCCESS; });
        expect(tcb == ERROR_PRIVILEGE_NOT_HELD && !ran && !impersonating(), "a privilege this token does not hold: 1314, act not run");
        int inside = -2, process_inside = -2;
        const DWORD owned = with_privilege(SE_TAKE_OWNERSHIP_NAME, [&]() -> DWORD {
            HANDLE thread{};
            if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &thread)) { inside = enabled(thread, SE_TAKE_OWNERSHIP_NAME); CloseHandle(thread); }
            process_inside = enabled(process, SE_TAKE_OWNERSHIP_NAME);
            return 1234;
        });
        if (before < 0) {
            expect(owned == ERROR_PRIVILEGE_NOT_HELD && inside == -2, "without SeTakeOwnershipPrivilege the act is not run");
        } else {
            expect(owned == 1234 && inside == 1 && process_inside == before, "enabled on the thread copy only, the act's code returned");
        }
        expect(!impersonating() && enabled(process, SE_TAKE_OWNERSHIP_NAME) == before, "after it: no impersonation, the process token as before");
        bool thrown = false;
        try { (void)with_privilege(SE_CHANGE_NOTIFY_NAME, []() -> DWORD { throw std::runtime_error("inside"); }); }
        catch (const std::runtime_error&) { thrown = true; }
        expect(thrown && !impersonating(), "an exception from the act still ends the impersonation");
        CloseHandle(process);
        std::cout << "agent first logon checks passed: " << checks << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED after " << checks << " checks: " << error.what() << "\n";
        return 1;
    }
}
