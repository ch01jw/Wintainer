#include "common/execution_identity.hpp"
#include <sddl.h>
#include <mutex>

namespace dbi {
namespace {
std::vector<unsigned char> token_info(HANDLE token, TOKEN_INFORMATION_CLASS kind) {
    DWORD bytes{};
    GetTokenInformation(token, kind, nullptr, 0, &bytes);
    if (!bytes) throw Error("execution_identity_failed", "Could not size execution token information");
    std::vector<unsigned char> value(bytes);
    if (!GetTokenInformation(token, kind, value.data(), bytes, &bytes))
        throw Error("execution_identity_failed", "Could not read execution token information");
    return value;
}
bool debug_enabled(HANDLE token, const LUID& debug) {
    const auto data = token_info(token, TokenPrivileges);
    const auto* privileges = reinterpret_cast<const TOKEN_PRIVILEGES*>(data.data());
    for (DWORD i = 0; i < privileges->PrivilegeCount; ++i) {
        const auto& privilege = privileges->Privileges[i];
        if (privilege.Luid.LowPart == debug.LowPart && privilege.Luid.HighPart == debug.HighPart)
            return (privilege.Attributes & SE_PRIVILEGE_ENABLED) != 0;
    }
    return false;
}
}
void require_process_execution_context() {
    HANDLE raw{};
    if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &raw)) {
        const Handle token(raw);
        throw Error("execution_identity_mismatch", "Workspace execution refuses an impersonated thread");
    }
    const DWORD error = GetLastError();
    if (error != ERROR_NO_TOKEN)
        throw Error("execution_identity_failed", "Could not establish absence of a thread token: " + hex_code(error));
}
Json prepare_high_execution_context() {
    require_process_execution_context();
    HANDLE raw{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES, &raw))
        throw Error("execution_identity_failed", "Could not open this process's execution token");
    const Handle token(raw);
    const auto integrity = token_info(token.get(), TokenIntegrityLevel);
    const auto elevation = token_info(token.get(), TokenElevation);
    const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(integrity.data());
    if (!IsValidSid(label->Label.Sid) || !*GetSidSubAuthorityCount(label->Label.Sid))
        throw Error("execution_identity_failed", "Invalid execution integrity label");
    const DWORD level = *GetSidSubAuthority(label->Label.Sid, *GetSidSubAuthorityCount(label->Label.Sid) - 1);
    unsigned char admin[SECURITY_MAX_SID_SIZE]{};
    DWORD admin_bytes = sizeof(admin); BOOL administrator{};
    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admin, &admin_bytes) ||
        !CheckTokenMembership(nullptr, admin, &administrator))
        throw Error("execution_identity_failed", "Could not verify enabled administrator membership");
    if (level != SECURITY_MANDATORY_HIGH_RID || !administrator ||
        !reinterpret_cast<const TOKEN_ELEVATION*>(elevation.data())->TokenIsElevated)
        throw Error("execution_identity_mismatch", "Execution requires an elevated High administrator process");
    const auto user = token_info(token.get(), TokenUser);
    wchar_t* sid{};
    if (!ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid, &sid))
        throw Error("execution_identity_failed", "Could not identify the execution user");
    struct Local { wchar_t* value; ~Local() { LocalFree(value); } } keep{sid};
    const auto user_sid = utf8(sid);
    LUID debug{};
    if (!LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &debug))
        throw Error("execution_privilege_failed", "SeDebug privilege identity is unavailable");
    static std::mutex privilege_mutex;
    std::lock_guard lock(privilege_mutex);
    const bool before = debug_enabled(token.get(), debug);
    if (!before) {
        TOKEN_PRIVILEGES change{};
        change.PrivilegeCount = 1;
        change.Privileges[0] = {debug, SE_PRIVILEGE_ENABLED};
        SetLastError(ERROR_SUCCESS);
        const BOOL changed = AdjustTokenPrivileges(token.get(), FALSE, &change, 0, nullptr, nullptr);
        const DWORD error = GetLastError();
        if (!changed || error != ERROR_SUCCESS)
            throw Error("execution_privilege_failed", "Could not enable this process's SeDebug privilege: " + hex_code(error));
    }
    if (!debug_enabled(token.get(), debug))
        throw Error("execution_privilege_failed", "SeDebug privilege activation did not read back as enabled");
    require_process_execution_context();
    return {{"wanted", "administrator_high"}, {"ok", true}, {"user_sid", user_sid},
        {"integrity_rid", level}, {"thread_token_absent", true}, {"se_debug_enabled", true},
        {"se_debug_was_enabled", before}, {"privilege_lifetime", "this process; no per-build restore"},
        {"worker_identity", "caller; no borrowed token or fallback"}};
}
}
