// The guest agent's container restore signal (guest/WorkspaceAgent/restore_signal.hpp): when the values combase reads
// say activations wait (needed()), what release_with() changes and in which order against fake registry/WNF calls, the
// registry view each call uses, the arguments of the publish (publish_state() with a fake ntdll call), how a WNF
// change-stamp query is classified (query_stamp() with a fake ntdll call), how the report spells values, and
// read_dword() on this host's registry (reads only). release() and system_ops() write HKLM and publish a machine-wide
// WNF state, so they must only run inside a workspace VM: they are never called here, and no real WNF call is made.
#include <Windows.h>
#include "WorkspaceAgent/restore_signal.hpp"
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace dbi::agent::restore_signal;
int checks = 0;
void expect(bool condition, const std::string& what) {
    ++checks;
    if (!condition) throw std::runtime_error(what);
}
Dword dword(DWORD value) { Dword d; d.status = ERROR_SUCCESS; d.value = value; return d; }
Dword absent() { return Dword{}; }
Dword unreadable() { Dword d; d.status = ERROR_ACCESS_DENIED; return d; }
Stamp stamp(ULONG value) { Stamp s; s.known = true; s.value = value; return s; }

// Fake NtQueryWnfStateData answers.
LONG g_status = 0;
ULONG g_stamp = 0;
unsigned long long g_asked = 0;
const void* g_buffer = reinterpret_cast<const void*>(1);
LONG NTAPI fake_query(const unsigned long long* state, const void*, const void*, ULONG* change_stamp, void* buffer, ULONG* size) {
    g_asked = *state;
    g_buffer = buffer;
    *change_stamp = g_stamp;
    if (size) *size = 0;
    return g_status;
}
// Fake NtUpdateWnfStateData: what the publish passed.
struct Update { unsigned long long state = 0; const void* buffer = reinterpret_cast<const void*>(1); ULONG length = 99;
                const void* type_id = reinterpret_cast<const void*>(1); const void* scope = reinterpret_cast<const void*>(1);
                ULONG matching = 99, check = 99; int calls = 0; } g_update;
LONG NTAPI fake_update(const unsigned long long* state, const void* buffer, ULONG length, const void* type_id, const void* scope,
                       ULONG matching, ULONG check) {
    g_update = {*state, buffer, length, type_id, scope, matching, check, g_update.calls + 1};
    return 0;
}

// A fake world for release_with(): the three values, the mark, the results, and a log of every call that changes
// something (mark, write, publish, sleep) - reads are counted apart.
struct World {
    Dword wait = absent(), wait32 = absent(), first_boot = absent();
    LSTATUS pending = ERROR_FILE_NOT_FOUND;
    LSTATUS mark_result = ERROR_SUCCESS, unmark_result = ERROR_SUCCESS, write_result = ERROR_SUCCESS;
    std::vector<LONG> publish_results{0, 0};
    ULONG stamp_value = 0;
    int reads = 0;
    std::vector<std::string> log;
    Ops ops() {
        Ops o;
        o.read = [this](const wchar_t* key, const wchar_t* name, View view) {
            ++reads;
            const std::wstring k(key), n(name);
            if (k == kContainers && n == L"WaitForRestore") return view == View::wow32 ? wait32 : wait;
            if (k == kControlContainers && n == L"FirstBootExperienceEnabled" && view == View::native) return first_boot;
            log.push_back("unexpected read");
            return absent();
        };
        o.write = [this](const wchar_t* key, const wchar_t* name, View view, DWORD value) {
            log.push_back(std::string("write ") + (view == View::wow32 ? "wow32" : "native") + "=" + std::to_string(value) +
                          (std::wstring(key) == kContainers && std::wstring(name) == L"WaitForRestore" ? "" : " (wrong value)"));
            return write_result;
        };
        o.pending = [this]() { ++reads; return pending; };
        o.mark = [this](bool on) { log.push_back(on ? "mark" : "unmark"); return on ? mark_result : unmark_result; };
        o.query = [this]() { ++reads; return stamp(stamp_value); };
        o.publish = [this]() {
            const LONG r = publish_results.empty() ? 0 : publish_results.front();
            if (!publish_results.empty()) publish_results.erase(publish_results.begin());
            if (r >= 0) ++stamp_value;
            log.push_back("publish");
            return r;
        };
        o.sleep = [this](DWORD ms) { log.push_back("sleep " + std::to_string(ms)); };
        o.build = []() { return std::string("26100.9711"); };
        return o;
    }
};
std::string joined(const std::vector<std::string>& parts) {
    std::string text;
    for (const auto& p : parts) text += (text.empty() ? "" : ", ") + p;
    return text;
}
const std::string kFull = "mark, write native=0, publish, sleep 1500, publish, unmark";
}

int main() {
    try {
        unsigned char bytes[8];
        std::memcpy(bytes, &kRestoreComplete, sizeof(bytes));
        const unsigned char rdata[8] = {0x75, 0x08, 0xBC, 0xA3, 0x2E, 0x01, 0x88, 0x15};
        expect(std::memcmp(bytes, rdata, sizeof(bytes)) == 0,
               "the state name in memory is the 8 bytes combase/CmAgent 10.0.26100.9711 hold in .rdata (75 08 BC A3 2E 01 88 15)");
        expect(std::wstring(kContainers) == LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion\Containers)" &&
               std::wstring(kControlContainers) == LR"(SYSTEM\CurrentControlSet\Control\Containers)",
               "the two keys combase reads (ShouldWaitForRestore, IsFirstBootExperienceEnabled)");

        // The registry view of each call.
        expect(read_flags(View::native) == (RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY) &&
               read_flags(View::wow32) == (RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6432KEY), "reads: a DWORD, in the 64-bit or the 32-bit view");
        expect(write_access(View::native) == (KEY_SET_VALUE | KEY_WOW64_64KEY) && write_access(View::wow32) == (KEY_SET_VALUE | KEY_WOW64_32KEY),
               "writes: set-value access, in the 64-bit or the 32-bit view");

        // needed(): the values combase reads, and the pending mark.
        expect(needed(dword(1), absent(), absent(), false), "switch on, first-boot experience absent: release (lab runs 16-17)");
        expect(needed(absent(), dword(1), absent(), false), "only the 32-bit view holds the switch: release");
        expect(!needed(dword(1), dword(1), dword(1), true), "first-boot experience on: combase does not wait");
        expect(needed(dword(1), absent(), dword(0), false), "first-boot experience present but 0: release");
        expect(!needed(absent(), absent(), absent(), false), "no switch in either view: nothing waits");
        expect(!needed(dword(0), dword(0), absent(), false), "switch 0 in both views, no mark (a restarted agent, a rebooted VM): nothing");
        expect(needed(dword(0), absent(), absent(), true), "switch 0 with the mark (stopped between clear and publish): publish again");
        expect(!needed(unreadable(), unreadable(), absent(), false), "an unreadable switch: combase cannot read it either");
        expect(needed(dword(2), absent(), unreadable(), false), "any non-zero switch counts; an unreadable first-boot value is not 'on'");

        // release_with(): order and outcome against fakes.
        {
            World w; w.wait = dword(1);
            const auto r = release_with(w.ops());
            expect(joined(w.log) == kFull, "mark, clear, publish, pause, publish, unmark - in that order: " + joined(w.log));
            expect(r["needed"] == true && r["published"] == true && r["complete"] == true && r["stamp_before"] == 0 && r["stamp_after"] == 2 &&
                   r["wait_for_restore_was"] == 1 && r["wait_for_restore_32_was"].is_null() && r["guest_build"] == "26100.9711" &&
                   r["pending_mark"] == false && r["publish_status"] == nlohmann::json({"0x00000000", "0x00000000"}) &&
                   r["cleared"] == nlohmann::json::array({{{"view", "native"}, {"win32", 0}}}),
                   "the report of the lab case: " + r.dump());
        }
        {
            World w; w.wait = dword(1); w.wait32 = dword(1);
            (void)release_with(w.ops());
            expect(joined(w.log) == "mark, write native=0, write wow32=0, publish, sleep 1500, publish, unmark", "both views cleared: " + joined(w.log));
        }
        {
            World w; w.wait = dword(0); w.pending = ERROR_SUCCESS;
            const auto r = release_with(w.ops());
            expect(joined(w.log) == "mark, publish, sleep 1500, publish, unmark" && r["cleared"].empty() && r["complete"] == true &&
                   r["pending_mark"] == true, "the mark alone: publish without writing: " + joined(w.log));
        }
        {
            World w; w.wait = dword(0); w.pending = ERROR_ACCESS_DENIED;
            const auto r = release_with(w.ops());
            expect(joined(w.log) == "mark, publish, sleep 1500, publish, unmark" && r["complete"] == false &&
                   r["pending_mark"]["win32"] == ERROR_ACCESS_DENIED,
                   "a mark that cannot be read counts as there (publish), reported incomplete: " + joined(w.log));
        }
        {
            World w; w.wait = dword(0);
            const auto r = release_with(w.ops());
            expect(w.log.empty() && w.reads == 5 && r["needed"] == false && r["complete"] == true && !r.contains("published"),
                   "nothing to do: the five reads and no change");
        }
        {
            World w; w.wait = dword(1); w.first_boot = dword(1);
            const auto r = release_with(w.ops());
            expect(w.log.empty() && r["needed"] == false && r["first_boot_experience"] == 1, "first-boot experience on: no change");
        }
        {
            World w; w.wait = dword(1); w.write_result = ERROR_ACCESS_DENIED;
            const auto r = release_with(w.ops());
            expect(joined(w.log) == kFull && r["complete"] == false && r["cleared"][0]["win32"] == ERROR_ACCESS_DENIED,
                   "a refused write still publishes (those waiting wake) and is reported incomplete");
        }
        {
            World w; w.wait = dword(1); w.publish_results = {static_cast<LONG>(0xC0000022L), static_cast<LONG>(0xC0000022L)};
            const auto r = release_with(w.ops());
            expect(joined(w.log) == "mark, write native=0, publish, sleep 1500, publish" && r["published"] == false && r["complete"] == false &&
                   r["publish_status"][0] == "0xC0000022", "refused publishes keep the mark for the next start: " + joined(w.log));
        }
        {
            World w; w.wait = dword(1); w.publish_results = {0, static_cast<LONG>(0xC0000022L)};
            const auto r = release_with(w.ops());
            expect(joined(w.log) == "mark, write native=0, publish, sleep 1500, publish" && r["published"] == false && r["complete"] == false &&
                   r["stamp_after"] == 1, "the second publish refused: the mark stays, incomplete");
        }
        {
            World w; w.wait = dword(1); w.publish_results = {static_cast<LONG>(0xC0000022L), 0};
            const auto r = release_with(w.ops());
            expect(joined(w.log) == "mark, write native=0, publish, sleep 1500, publish" && r["published"] == false && r["complete"] == false,
                   "the first publish refused: the mark stays, incomplete");
        }
        {
            World w; w.wait = dword(1); w.mark_result = ERROR_FILE_NOT_FOUND;
            const auto r = release_with(w.ops());
            expect(joined(w.log) == kFull && r["published"] == true && r["complete"] == false && r["mark_win32"] == ERROR_FILE_NOT_FOUND &&
                   !r.contains("unmark_win32"), "no runtime key for the mark: still released, reported incomplete");
        }
        {
            World w; w.wait = dword(1); w.unmark_result = ERROR_ACCESS_DENIED;
            const auto r = release_with(w.ops());
            expect(joined(w.log) == kFull && r["published"] == true && r["complete"] == false && r["unmark_win32"] == ERROR_ACCESS_DENIED &&
                   !r.contains("mark_win32"), "the mark could not be removed: released, reported incomplete");
        }
        {
            World w; w.wait = unreadable();
            const auto r = release_with(w.ops());
            expect(w.log.empty() && r["complete"] == false && r["wait_for_restore_was"]["win32"] == ERROR_ACCESS_DENIED,
                   "an unreadable switch: nothing changed, reported, not complete");
        }

        // publish_state(): the arguments CmAgent's RtlPublishWnfStateData(name, 0, 0, 0) gives.
        expect(publish_state(&fake_update) == 0 && g_update.calls == 1 && g_update.state == kRestoreComplete && g_update.buffer == nullptr &&
               g_update.length == 0 && g_update.type_id == nullptr && g_update.scope == nullptr && g_update.matching == 0 && g_update.check == 0,
               "the publish: this state, no data, no type, no scope, no stamp check");
        expect(publish_state(nullptr) == kProcedureNotFound, "no ntdll export: STATUS_PROCEDURE_NOT_FOUND, nothing called");

        // query_stamp() with a fake ntdll call: how the answer is classified (not what ntdll does).
        g_status = 0; g_stamp = 3;
        Stamp s = query_stamp(&fake_query);
        expect(s.known && s.value == 3 && g_asked == kRestoreComplete && g_buffer == nullptr, "success: the stamp, for this state, no buffer");
        g_status = static_cast<LONG>(0xC0000023L); g_stamp = 7;
        s = query_stamp(&fake_query);
        expect(s.known && s.value == 7, "STATUS_BUFFER_TOO_SMALL is classified as an answer (kernel behaviour for a state holding data: not observed)");
        g_status = static_cast<LONG>(0xC0000034L); g_stamp = 9;
        s = query_stamp(&fake_query);
        expect(!s.known && s.value == 0 && s.status == static_cast<LONG>(0xC0000034L) && describe(s)["status"] == "0xC0000034",
               "a failed query is unknown, keeps its status, not stamp 9");
        s = query_stamp(nullptr);
        expect(!s.known && s.missing_export && describe(s)["error"] == "NtQueryWnfStateData not found", "no ntdll export: said so, not 0x00000000");

        // Report spelling.
        expect(describe(dword(1)) == nlohmann::json(1) && describe(absent()).is_null() && describe(unreadable())["win32"] == ERROR_ACCESS_DENIED,
               "a value, null when absent, {win32} when unreadable");
        expect(hex_status(0) == "0x00000000" && hex_status(static_cast<LONG>(0xC0000022L)) == "0xC0000022", "NTSTATUS as 8 hex digits");

        // read_dword() on this host (reads only).
        const wchar_t* version = LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion)";
        const Dword major = read_dword(version, L"CurrentMajorVersionNumber");
        expect(major.present() && major.value >= 10, "a DWORD value is read");
        const Dword text = read_dword(version, L"ProductName");
        expect(!text.present() && text.status == ERROR_UNSUPPORTED_TYPE && text.value == 0 && text.unreadable(),
               "a REG_SZ value is not a DWORD: 1630, value 0, unreadable");
        const Dword missing = read_dword(version, L"DbiRestoreSignalTestNoSuchValue");
        expect(!missing.present() && missing.status == ERROR_FILE_NOT_FOUND && !missing.unreadable(), "an absent value: 2, not unreadable");
        const Dword major32 = read_dword(version, L"CurrentMajorVersionNumber", View::wow32);
        expect(major32.present() && major32.value >= 10, "the 32-bit view is read too (this value is in both views)");

        std::cout << "agent restore signal checks passed: " << checks << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED after " << checks << " checks: " << error.what() << "\n";
        return 1;
    }
}
