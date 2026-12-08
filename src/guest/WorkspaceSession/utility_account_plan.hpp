#pragma once
#include <Windows.h>
#include <lmerr.h>

namespace dbi::guest::workspace::utility_account {
// UtilityAccountSession before the step has decided (0 = the wait ran out without a session).
inline constexpr DWORD session_unknown = 0xFFFFFFFF;
// Only an absent account ends the step early; other lookup failures are retried within the wait.
inline bool lookup_final(DWORD status) { return status == NERR_UserNotFound; }
// Rotate once the account's session is seen, or once the bounded wait has run out.
inline bool rotate_now(DWORD session, ULONGLONG now, ULONGLONG deadline) { return session != 0 || now >= deadline; }
}
