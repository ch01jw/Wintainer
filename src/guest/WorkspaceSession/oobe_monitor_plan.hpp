#pragma once
#include <Windows.h>
#include <array>
#include <cwchar>
#include <string_view>

namespace dbi::guest::workspace::oobe_monitor {
// The User OOBE Health Monitor task (I-67), in the root folder. Also read by WorkspaceAgent's
// info, which reports whether it is registered (qualify's desktop hold, D-20261102-03).
constexpr auto task_name = L"{B08EE1C0-1212-4416-8BD9-4A3B767DDFAD}";
constexpr auto task_path = L"\\{B08EE1C0-1212-4416-8BD9-4A3B767DDFAD}";
// One turn of complete()'s wait for that task (step wait_task). Only `present` goes on, and the
// present path reaches the task deletion and the WNF publish only after publish_pin. An image
// whose answer file skipped user OOBE never registers the task (I-92); with the user-OOBE
// switches still off after the absent wait, there is nothing to complete (`absent_done`, which
// touches nothing).
enum class TaskWait { keep_waiting, absent_done, present };
inline TaskWait task_wait(bool found, bool absent_wait_over, bool user_oobe_off) {
    if (found) return TaskWait::present;
    return absent_wait_over && user_oobe_off ? TaskWait::absent_done : TaskWait::keep_waiting;
}
inline bool within_deadline(ULONGLONG now, ULONGLONG deadline) { return now < deadline; }
// Exact UserOOBE.dll code boundary investigated in I-67. An absent state is
// different from a present early event: FireOOBEMonitorEvent permits the former.
inline bool may_complete(LONG status, ULONG stamp, ULONG size, ULONG value) {
    return status == 0 && ((stamp == 0 && size == 0) ||
                          (stamp != 0 && size == sizeof(ULONG) && value >= 6 && value <= 104));
}
inline bool completion_observed(LONG status, ULONG stamp, ULONG size, ULONG value) {
    return status == 0 && stamp != 0 && size == sizeof(ULONG) && value == 999;
}
// One row per (GUEST build family, analyzed UserOOBE.dll); two analyzed DLLs of one family
// are two rows. The guest's own CurrentBuild is what it reports, not the host's.
// The DLL's exact SHA-256 is the key, not the UBR (D-20261102-03): a cumulative update that
// leaves UserOOBE.dll as it was keeps the boundary; one that changes the DLL leaves the guest
// without a row. The completion of a registered task is then refused at dll_hash until the new
// DLL is analyzed and a row is added; the task-absent path stays open (present_refusal below).
// publish_ubr: the one guest UBR on which the completion that deletes the running task and
// publishes the WNF state was run and observed; 0 = never. That path also rests on code outside
// UserOOBE.dll (other subscribers of the WNF state, the ntdll WNF exports, Task Scheduler's
// handling of the deletion), so it stays pinned to an exact UBR. The path of an image without
// the monitor task (task absent, user OOBE off) publishes nothing; whether a build registers the
// task later anyway is what qualify's desktop hold checks (launcher, D-20261102-03).
// 29683: I-67 (static), completion run on UBR 1000 (I-68 script, I-71 product helper). 26100: guests on a 26200.9711 (25H2)
// host report 26100 - the layer has no 25H2 enablement package (I-92) - with the host's
// UserOOBE.dll (74D14BB2, the binary's own version 10.0.26100.9549); I-88, static only - same task, WNF state, early-state guard,
// 999 publish and 120000 ms sign-in timeout as 29683 (D-20261028-03). Every 26100 run so far
// took the task-absent path, so its publish path has never run (publish_ubr 0).
// 26100, second DLL (2026-11-17, I-189): the user PC's UserOOBE.dll changed on 2026-11-12 (the binary's own version
// 10.0.26100.9818; older notes call both "10.0.26100.8875", a localized resource string that does not tell the
// binaries apart). Static only: against 74D14BB2 all 151 monitor functions have the same instructions - the task,
// the WNF state, the early-state guard, the 999 publish, the 120000 ms sign-in timeout and the task removal. Until
// this row, the desktop logon was refused there at dll_hash (1306), so no run with this DLL has gone past dll_hash
// yet: which path it takes (the task-absent one is expected) is still to be seen. publish_ubr 0: never the publish.
struct Pin { const wchar_t* build; std::array<BYTE, 32> sha256; DWORD publish_ubr; };
inline constexpr Pin pins[] = {
    {L"29683", {0x65,0x43,0xCF,0xE4,0x39,0x95,0xA1,0xD9,0xB1,0x4F,0xCC,0x5E,0x71,0x03,0x88,0x0C,0xC2,0xB2,0xC5,0x80,0x34,0x8B,0x5F,0x29,0x0A,0x54,0x67,0xA9,0xB8,0x5B,0x47,0xF8}, 1000},
    {L"26100", {0x74,0xD1,0x4B,0xB2,0xB3,0x9D,0xC1,0xE7,0xA3,0x70,0xCA,0x11,0x75,0xF9,0xCA,0xD0,0xCA,0x29,0xB7,0xB4,0x86,0x6A,0x45,0xD2,0x4B,0x11,0x3E,0xB8,0xF5,0x1B,0xC8,0x51}, 0},
    {L"26100", {0xED,0xAC,0x7B,0xF5,0x9B,0x3C,0xA5,0x60,0x18,0x4A,0xAA,0x31,0x8F,0x93,0x3A,0x59,0x1B,0xBF,0x8B,0x85,0xF3,0xCC,0x47,0xEF,0xB6,0x9E,0xFA,0x9D,0x5E,0x25,0xF9,0x8E}, 0},
};
// Whether a UserOOBE.dll was analyzed for this build family at all (so a 1306 at build_pin
// says the build is unknown, and one at dll_hash says the DLL changed). The whole string is
// compared, so a value with an embedded NUL is no family.
inline bool build_known(std::wstring_view build) {
    for (const auto& pin : pins)
        if (build == pin.build) return true;
    return false;
}
// The row for exactly this build family and UserOOBE.dll hash, or nullptr.
inline const Pin* find_pin(std::wstring_view build, const std::array<BYTE, 32>& sha256) {
    for (const auto& pin : pins)
        if (build == pin.build && pin.sha256 == sha256) return &pin;
    return nullptr;
}
// Whether the task-deleting, WNF-publishing completion may run on this guest UBR (1306 at
// publish_pin otherwise). UBR 0 (unreadable) never may.
inline bool may_publish(const Pin& pin, DWORD ubr) { return pin.publish_ubr != 0 && ubr == pin.publish_ubr; }
// The step that refuses a guest whose monitor task IS registered, or nullptr when its completion may run. The
// completion deletes the task and publishes the private WNF state, and that rests on the analyzed DLL: an unknown
// build family is refused at build_pin, a DLL without a row at dll_hash, a row whose completion was never observed
// on this guest UBR at publish_pin (each 1306).
// The task-absent path never comes here. It touches nothing and uses nothing the analysis found, so since
// 2026-11-29 (D-20261129-01) it is open to a build family or a DLL without a row as well: a Windows update that
// changes UserOOBE.dll no longer turns the desktop off until a new Wintainer is built (I-189: five days on the user
// PC). What the analysis gave that path - that the monitor is the same one, with the same task name and timers -
// is seen on the PC instead: the guest reports that it has no row (Outcome::analyzed false) and qualify then holds
// the desktop past the monitor's longest known timer (launcher, Get-DesktopHoldSeconds).
// Whether the agent starts a desktop logon on this guest (WorkspaceAgent viewer_unprepared): the helper said
// "analyzed" - its value read without error and exactly 1 - or the caller accepts an unverified part. A value that
// is absent, unreadable or anything else is not "analyzed".
inline bool part_accepted(bool value_read, DWORD analyzed, bool caller_accepts) {
    return (value_read && analyzed == 1) || caller_accepts;
}
// Whether a console logon the agent refuses is still handed to the logon step, told to report only
// (console_logon::log_on with may_start false): only the refusal for the part alone. That step answers "already" for
// a desktop that is there - taken earlier with the caller's word - and refuses (part_unverified, 1306) without
// arming anything otherwise. Every other refusal (not prepared, initialization failed, busy) stays a refusal.
inline bool refusal_reports_only(std::string_view error) { return error == "viewer_part_unverified"; }
inline const wchar_t* present_refusal(bool family_known, const Pin* pin, DWORD ubr) {
    if (!family_known) return L"build_pin";
    if (!pin) return L"dll_hash";
    return may_publish(*pin, ubr) ? nullptr : L"publish_pin";
}
}
