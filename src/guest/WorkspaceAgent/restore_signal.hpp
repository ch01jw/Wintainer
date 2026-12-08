#pragma once
// The container "restored from snapshot" signal (D-20261104-01, I-137, I-138). combase 10.0.26100.9711 asks, before an
// out-of-process activation of a class that carries activate-on-host flags, for the machine's flags once per process
// (ActivateOnHost::GetMachineActivateOnHostFlags). Unless HKLM\SYSTEM\CurrentControlSet\Control\Containers\
// FirstBootExperienceEnabled is set, it first waits in ContainerSynchronization::WaitForRestoreFromSnapshotIfNecessary:
// when HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Containers\WaitForRestore is non-zero it reads the change stamp
// of WNF_CONT_RESTORE_FROM_SNAPSHOT_COMPLETE, subscribes from it and waits for a change, with no time limit. The
// platform's VMs are restored from a snapshot, and CmAgent publishes the state when the first-boot experience is on
// (Core::Initialize); a workspace VM boots cold and nobody publishes it. Lab runs 9-15 (symbolized stacks): explorer's
// shell threads and the CDP, clipboard and push services (a service control handler among them, hence the 7011
// cascade) all waited there - no Start menu host, no XAML taskbar, no AppX after the logon, no Calculator.
// Before any logon the agent marks the step pending (a volatile key, gone at the next boot), clears the switch in both
// registry views (a process that reads it afterwards does not wait), publishes the state with no data as CmAgent does
// (a process already waiting wakes on the change), publishes once more after a pause (a process that read the switch
// before the clear and the stamp after the first publish waits for a later change), then removes the mark.
// Left open: a process that read the switch before the clear and its stamp only after the second publish - stalled
// for more than the pause between two adjacent statements of combase - still waits (inferred, not observed).
// Not pinned to a build (D-20261104-01, unlike the OOBE monitor's publish in D-20261102-03): the step runs only when
// the two values combase itself reads say it waits, the publish is the one CmAgent makes, and a pin would bring the
// symptom back with every combase update. What the other subscribers (rpcss, dnsrslvr, winhttp, webio, netio, the
// kernel's cache manager) do on the change is analysed for the kernel only (it re-reads one cache setting); the rest is
// unknown. Only this disposable VM's registry and WNF state change. Idempotent: a restarted agent finds the switch at 0
// and no mark, and does nothing; one that stopped between the clear and the publish finds the mark and publishes.
#include <Windows.h>

#include <nlohmann/json.hpp>

#include <cstdio>
#include <functional>
#include <optional>
#include <string>

namespace dbi::agent::restore_signal {

inline constexpr wchar_t kContainers[] = LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion\Containers)";
inline constexpr wchar_t kControlContainers[] = LR"(SYSTEM\CurrentControlSet\Control\Containers)";
inline constexpr wchar_t kRuntime[] = LR"(SOFTWARE\DBI\WorkspaceRuntime)";  // DbiBoot's hand-off key: wmain checks it exists
inline constexpr wchar_t kPendingName[] = L"RestoreSignalPending";          // volatile subkey of kRuntime
// WNF_CONT_RESTORE_FROM_SNAPSHOT_COMPLETE, the 8 bytes combase and CmAgent (10.0.26100.9711) hold in .rdata.
inline constexpr unsigned long long kRestoreComplete = 0x1588012EA3BC0875ull;
inline constexpr DWORD kSecondPublishMs = 1500;
inline constexpr LONG kProcedureNotFound = static_cast<LONG>(0xC000007AL);  // STATUS_PROCEDURE_NOT_FOUND

// What a DWORD read found: absent, present with a value, or unreadable (another Win32 code).
struct Dword {
    LSTATUS status = ERROR_FILE_NOT_FOUND;
    DWORD value = 0;
    bool present() const { return status == ERROR_SUCCESS; }
    bool unreadable() const { return status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND; }
};

// The 64-bit registry view, or the 32-bit one (WOW6432Node): a 32-bit combase reads its own view.
enum class View { native, wow32 };

inline DWORD read_flags(View view) {
    return RRF_RT_REG_DWORD | (view == View::wow32 ? RRF_SUBKEY_WOW6432KEY : RRF_SUBKEY_WOW6464KEY);
}
inline REGSAM write_access(View view) {
    return KEY_SET_VALUE | (view == View::wow32 ? KEY_WOW64_32KEY : KEY_WOW64_64KEY);
}

inline Dword read_dword(const wchar_t* key, const wchar_t* name, View view = View::native) {
    Dword d;
    DWORD size = sizeof(d.value);
    d.status = RegGetValueW(HKEY_LOCAL_MACHINE, key, name, read_flags(view), nullptr, &d.value, &size);
    if (!d.present()) d.value = 0;
    return d;
}

inline LSTATUS write_dword(const wchar_t* key, const wchar_t* name, View view, DWORD value) {
    HKEY handle{};
    LSTATUS status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, write_access(view), &handle);
    if (status != ERROR_SUCCESS) return status;
    status = RegSetValueExW(handle, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(handle);
    return status;
}

inline nlohmann::json describe(const Dword& d) {
    if (d.present()) return d.value;
    if (d.status == ERROR_FILE_NOT_FOUND) return nullptr;
    return {{"win32", d.status}};
}

inline std::string hex_status(LONG status) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%08lX", static_cast<unsigned long>(status));
    return text;
}

// ntdll's WNF calls (exported, not in the SDK headers).
using QueryWnf = LONG(NTAPI*)(const unsigned long long* state, const void* type_id, const void* scope, ULONG* change_stamp,
                              void* buffer, ULONG* buffer_size);
using UpdateWnf = LONG(NTAPI*)(const unsigned long long* state, const void* buffer, ULONG length, const void* type_id,
                               const void* scope, ULONG matching_change_stamp, ULONG check_stamp);

struct Stamp {
    LONG status = 0;
    ULONG value = 0;
    bool known = false;  // the query answered (success, or "buffer too small" for a state that holds data)
    bool missing_export = false;
};

inline Stamp query_stamp(QueryWnf query) {
    Stamp s;
    if (!query) { s.missing_export = true; return s; }
    const unsigned long long state = kRestoreComplete;
    ULONG size = 0;
    s.status = query(&state, nullptr, nullptr, &s.value, nullptr, &size);
    s.known = s.status >= 0 || s.status == static_cast<LONG>(0xC0000023L);  // STATUS_BUFFER_TOO_SMALL
    if (!s.known) s.value = 0;
    return s;
}

// The state changed once with no data, as CmAgent's RtlPublishWnfStateData(name, 0, 0, 0) does.
inline LONG publish_state(UpdateWnf update) {
    if (!update) return kProcedureNotFound;
    const unsigned long long state = kRestoreComplete;
    return update(&state, nullptr, 0, nullptr, nullptr, 0, 0);
}

inline nlohmann::json describe(const Stamp& s) {
    if (s.known) return s.value;
    if (s.missing_export) return {{"error", "NtQueryWnfStateData not found"}};
    return {{"status", hex_status(s.status)}};
}

// Whether this VM's activations can be waiting for a restore that never comes, from the values combase reads: nothing
// waits when the first-boot experience lets combase skip the wait, or when both views of the switch are absent, 0 or
// unreadable (combase cannot read them either). A pending mark means an agent cleared the switch in this boot and
// stopped before publishing: those already waiting still need the change.
inline bool needed(const Dword& wait, const Dword& wait32, const Dword& first_boot, bool pending) {
    if (first_boot.present() && first_boot.value != 0) return false;
    return (wait.present() && wait.value != 0) || (wait32.present() && wait32.value != 0) || pending;
}

// The calls release_with() makes, so the tests can run it against fakes (system_ops() holds the real ones).
struct Ops {
    std::function<Dword(const wchar_t* key, const wchar_t* name, View view)> read;
    std::function<LSTATUS(const wchar_t* key, const wchar_t* name, View view, DWORD value)> write;
    std::function<LSTATUS()> pending;      // ERROR_SUCCESS: the volatile mark exists; ERROR_FILE_NOT_FOUND: it does not
    std::function<LSTATUS(bool on)> mark;  // make (true) or remove (false) the mark; removing an absent mark succeeds
    std::function<Stamp()> query;
    std::function<LONG()> publish;
    std::function<void(DWORD ms)> sleep;
    std::function<std::string()> build;    // the guest's CurrentBuildNumber.UBR, for the report
};

inline nlohmann::json release_with(const Ops& ops) {
    const std::string build = ops.build();
    const Dword wait = ops.read(kContainers, L"WaitForRestore", View::native);
    const Dword wait32 = ops.read(kContainers, L"WaitForRestore", View::wow32);
    const Dword first_boot = ops.read(kControlContainers, L"FirstBootExperienceEnabled", View::native);
    const LSTATUS pending_status = ops.pending();
    // A mark that cannot be read counts as there: a missed publish leaves waiters stuck for good, an extra one was harmless.
    const bool pending = pending_status != ERROR_FILE_NOT_FOUND;
    const Stamp before = ops.query();
    const bool need = needed(wait, wait32, first_boot, pending);

    // Every state change first, with plain values only; the report (which allocates) is built afterwards.
    std::optional<LSTATUS> marked, cleared_native, cleared_wow32, unmarked;
    std::optional<LONG> first, second;
    Stamp after;
    if (need) {
        // 1. The mark first: an agent that stops after the clear and before the publish leaves it for the next start.
        marked = ops.mark(true);
        // 2. The switch in each view that holds it: processes that read it from now on do not wait.
        if (wait.present() && wait.value != 0) cleared_native = ops.write(kContainers, L"WaitForRestore", View::native, 0);
        if (wait32.present() && wait32.value != 0) cleared_wow32 = ops.write(kContainers, L"WaitForRestore", View::wow32, 0);
        // 3. Publish, pause, publish again: the second change wakes a process that subscribed after the first one.
        first = ops.publish();
        ops.sleep(kSecondPublishMs);
        second = ops.publish();
        after = ops.query();
        // 4. Done: the mark goes (kept when a publish failed, so the next start tries again).
        if (*first >= 0 && *second >= 0) unmarked = ops.mark(false);
    }

    nlohmann::json report;
    report["guest_build"] = build;
    report["wait_for_restore_was"] = describe(wait);
    report["wait_for_restore_32_was"] = describe(wait32);
    report["first_boot_experience"] = describe(first_boot);
    report["pending_mark"] = pending_status == ERROR_SUCCESS ? nlohmann::json(true)
                             : pending_status == ERROR_FILE_NOT_FOUND ? nlohmann::json(false)
                             : nlohmann::json{{"win32", pending_status}};
    report["stamp_before"] = describe(before);
    report["needed"] = need;
    // Unreadable values are reported, not guessed at: complete stays false so a person looks.
    bool ok = !wait.unreadable() && !wait32.unreadable() && !first_boot.unreadable() &&
              (pending_status == ERROR_SUCCESS || pending_status == ERROR_FILE_NOT_FOUND);
    if (need) {
        if (*marked != ERROR_SUCCESS) { report["mark_win32"] = *marked; ok = false; }
        nlohmann::json cleared = nlohmann::json::array();
        if (cleared_native) { cleared.push_back({{"view", "native"}, {"win32", *cleared_native}}); ok = ok && *cleared_native == ERROR_SUCCESS; }
        if (cleared_wow32) { cleared.push_back({{"view", "wow32"}, {"win32", *cleared_wow32}}); ok = ok && *cleared_wow32 == ERROR_SUCCESS; }
        report["cleared"] = cleared;
        report["publish_status"] = {hex_status(*first), hex_status(*second)};
        const bool published = *first >= 0 && *second >= 0;
        report["published"] = published;
        report["stamp_after"] = describe(after);
        if (!published) ok = false;
        if (unmarked && *unmarked != ERROR_SUCCESS) { report["unmark_win32"] = *unmarked; ok = false; }
    }
    report["complete"] = ok;
    return report;
}

inline std::string guest_build() {
    wchar_t build[32]{};
    DWORD size = sizeof(build), ubr = 0, ubr_size = sizeof(ubr);
    const wchar_t* key = LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion)";
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"CurrentBuildNumber", RRF_RT_REG_SZ, nullptr, build, &size) != ERROR_SUCCESS)
        return "unknown";
    std::string text;
    for (const wchar_t* c = build; *c; ++c) text.push_back(*c < 0x80 ? static_cast<char>(*c) : '?');
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"UBR", RRF_RT_REG_DWORD, nullptr, &ubr, &ubr_size) == ERROR_SUCCESS)
        text += "." + std::to_string(ubr);
    return text;
}

// The real calls. Changes this VM's registry and WNF state: the tests never call release() or system_ops().
inline Ops system_ops() {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto query = ntdll ? reinterpret_cast<QueryWnf>(GetProcAddress(ntdll, "NtQueryWnfStateData")) : nullptr;
    const auto update = ntdll ? reinterpret_cast<UpdateWnf>(GetProcAddress(ntdll, "NtUpdateWnfStateData")) : nullptr;
    const std::wstring mark_path = std::wstring(kRuntime) + L"\\" + kPendingName;
    Ops ops;
    ops.read = [](const wchar_t* key, const wchar_t* name, View view) { return read_dword(key, name, view); };
    ops.write = [](const wchar_t* key, const wchar_t* name, View view, DWORD value) { return write_dword(key, name, view, value); };
    ops.pending = [mark_path]() -> LSTATUS {
        HKEY handle{};
        const LSTATUS status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, mark_path.c_str(), 0, KEY_READ, &handle);
        if (status == ERROR_SUCCESS) RegCloseKey(handle);
        return status;
    };
    ops.mark = [mark_path](bool on) -> LSTATUS {
        if (!on) {
            const LSTATUS gone = RegDeleteKeyW(HKEY_LOCAL_MACHINE, mark_path.c_str());
            return gone == ERROR_FILE_NOT_FOUND ? static_cast<LSTATUS>(ERROR_SUCCESS) : gone;
        }
        // Under the existing runtime key, never creating it: a volatile parent would refuse later non-volatile keys.
        HKEY parent{};
        LSTATUS status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, kRuntime, 0, KEY_CREATE_SUB_KEY, &parent);
        if (status != ERROR_SUCCESS) return status;
        HKEY child{};
        DWORD disposition = 0;
        status = RegCreateKeyExW(parent, kPendingName, 0, nullptr, REG_OPTION_VOLATILE, KEY_READ, nullptr, &child, &disposition);
        if (status == ERROR_SUCCESS) RegCloseKey(child);
        RegCloseKey(parent);
        return status;
    };
    ops.query = [query]() { return query_stamp(query); };
    ops.publish = [update]() { return publish_state(update); };
    ops.sleep = [](DWORD ms) { Sleep(ms); };
    ops.build = []() { return guest_build(); };
    return ops;
}

inline nlohmann::json release() { return release_with(system_ops()); }

}  // namespace dbi::agent::restore_signal
