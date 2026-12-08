#include "WorkspaceAgent/diagnostics.hpp"
#include "WorkspaceAgent/bounded_worker.hpp"
#include "WorkspaceAgent/display_epoch.hpp"
#include "WorkspaceAgent/input_events.hpp"
#include "WorkspaceAgent/window_request.hpp"
#include "WorkspaceSession/viewer_plan.hpp"
#include "WorkspaceSession/oobe_monitor_plan.hpp"
#include "WorkspaceSession/utility_account_plan.hpp"
#include "DbiBoot/boot_plan.hpp"
#include "common/viewer_credential.hpp"
#include <iostream>
#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>
using namespace dbi::guest::workspace::diagnostics;
namespace window_request = dbi::guest::workspace::window_request;
int main() {
    unsigned checks{};
    try {
        const auto check = [&](bool condition, const char* name) {
            if (!condition) throw std::runtime_error(name);
            ++checks;
        };
        DesktopContext ready{{true, L"Default", 0, "synthetic"},
                             {true, L"Default", 0, "synthetic"},
                             {true, L"WinSta0", 0, "synthetic"}, {true, true, 0}};
        check(assess(ready).allowed, "active matching default desktop");
        auto value = ready;
        value.input = {false, {}, ERROR_ACCESS_DENIED, "OpenInputDesktop"};
        check(!assess(value).allowed && assess(value).error == ERROR_ACCESS_DENIED &&
              std::string(assess(value).reason) == "input_desktop_query_failed", "preserve denied query");
        check(serialize(value).at("input_desktop").at("win32") == ERROR_ACCESS_DENIED &&
              !serialize(value).at("input_desktop").contains("name"), "unknown desktop is not a name");
        value = ready;
        value.input.name = L"Winlogon";
        check(!assess(value).allowed && std::string(assess(value).reason) == "input_desktop_not_default",
              "different input desktop distinct from query error");
        value = ready;
        value.thread.name = L"Other";
        check(!assess(value).allowed, "reject mismatched thread desktop");
        value = ready;
        value.station.name = L"Service-0x0-3e7$";
        check(!assess(value).allowed, "reject noninteractive station");
        value = ready;
        value.thread_input = {false, false, ERROR_INVALID_HANDLE};
        check(!assess(value).allowed && assess(value).error == ERROR_INVALID_HANDLE,
              "unknown UOI_IO is not permission");
        value = ready;
        value.thread_input.receives_input = false;
        check(!assess(value).allowed, "name alone is insufficient");
        value = ready;
        value.thread.known = false;
        check(!assess(value).allowed, "unknown thread is rejected");
        value = ready;
        value.station.known = false;
        check(!assess(value).allowed, "unknown station is rejected");
        value = ready;
        value.input.name = L"default";
        value.station.name = L"winsta0";
        check(assess(value).allowed, "Windows object name casing");
        // I-34: winlogon holds the input desktop while the agent sits on Default.
        auto winlogon = ready;
        winlogon.input.name = L"Winlogon";
        winlogon.thread_input.receives_input = false;
        check(!assess(winlogon).allowed && assess_window_path(winlogon).allowed &&
              std::string(assess_window_path(winlogon).reason) == "default_desktop_window_messages",
              "window path independent of the input desktop");
        value = winlogon;
        value.input = {false, {}, ERROR_ACCESS_DENIED, "OpenInputDesktop"};
        check(assess_window_path(value).allowed, "window path does not need OpenInputDesktop");
        value = winlogon;
        value.station.name = L"Service-0x0-3e7$";
        check(!assess_window_path(value).allowed &&
              std::string(assess_window_path(value).reason) == "noninteractive_window_station",
              "window path refuses a noninteractive station");
        value = winlogon;
        value.thread.name = L"Winlogon";
        check(!assess_window_path(value).allowed, "window path refuses a non-Default thread desktop");
        value = winlogon;
        value.thread = {false, {}, ERROR_INVALID_HANDLE, "GetThreadDesktop"};
        check(!assess_window_path(value).allowed && assess_window_path(value).error == ERROR_INVALID_HANDLE,
              "unknown thread desktop is not permission for the window path");
        const auto gates = serialize(winlogon);
        check(gates.at("input_gate").at("allowed") == false && gates.at("window_gate").at("allowed") == true,
              "both gates reported separately");
        // Window requests cross the host/guest boundary: numbers are read strictly.
        const auto refused = [](auto&& read) {
            try { read(); } catch (const std::exception&) { return true; }
            return false;
        };
        const Json numbers = Json::parse(R"({"ok":131234,"max32":4294967295,"over32":4294971924,"zero":0,
            "negative":-1,"fraction":131234.9,"huge":1e300,"flag":true,"text":"1","nothing":null,
            "x":32767,"x_over":32768})");
        check(window_request::positive_unsigned(numbers, "ok", UINT64_MAX) == 131234 &&
              window_request::positive_unsigned(numbers, "max32", UINT32_MAX) == 4294967295u,
              "positive integers in range accepted");
        for (const auto* field : {"over32", "zero", "negative", "fraction", "huge", "flag", "text", "nothing", "absent"})
            check(refused([&] { (void)window_request::positive_unsigned(numbers, field, UINT32_MAX); }),
                  "pid/hwnd refuse out-of-range, zero, signed, float, bool, string, null and missing");
        check(window_request::bounded_integer(numbers, "x", 0, 32767) == 32767, "coordinate at the bound");
        for (const auto* field : {"x_over", "negative", "fraction", "huge", "flag", "text"})
            check(refused([&] { (void)window_request::bounded_integer(numbers, field, 0, 32767); }),
                  "coordinates refuse out-of-range, float, bool and string");
        // Key messages: extended bit for arrows, WM_SYSKEY* for Alt/F10, transition bits on release.
        const auto left = window_request::key_message(VK_LEFT, 0xE04B, true);
        check(left.message == WM_KEYDOWN && (left.lparam & (LPARAM{1} << 24)) &&
              ((left.lparam >> 16) & 0xFF) == 0x4B && (left.lparam & 0xFFFF) == 1, "arrow key is extended");
        const auto enter_up = window_request::key_message(VK_RETURN, 0x1C, false);
        check(enter_up.message == WM_KEYUP && !(enter_up.lparam & (LPARAM{1} << 24)) &&
              (enter_up.lparam & (LPARAM{1} << 30)) && (enter_up.lparam & (LPARAM{1} << 31)),
              "Enter release is not extended and carries transition bits");
        const auto alt = window_request::key_message(VK_MENU, 0x38, true);
        check(alt.message == WM_SYSKEYDOWN && (alt.lparam & (LPARAM{1} << 29)), "Alt is a system key with context bit");
        const auto alt_up = window_request::key_message(VK_MENU, 0x38, false);
        check(alt_up.message == WM_SYSKEYUP && !(alt_up.lparam & (LPARAM{1} << 29)), "Alt release has no context bit");
        const auto f10 = window_request::key_message(VK_F10, 0x44, false);
        check(f10.message == WM_SYSKEYUP && !(f10.lparam & (LPARAM{1} << 29)), "F10 is a system key without Alt");
        // Blank-frame rule for PrintWindow results.
        std::vector<BYTE> frame(100 * 4, 0);
        check(window_request::mostly_black(frame.data(), 100), "zeroed DIB is blank");
        for (size_t i = 0; i < 2; ++i) frame[i * 4] = frame[i * 4 + 1] = frame[i * 4 + 2] = 255;
        check(!window_request::mostly_black(frame.data(), 100), "2% content is not blank");
        std::fill(frame.begin(), frame.end(), BYTE{0});
        frame[0] = frame[1] = frame[2] = 255;
        check(window_request::mostly_black(frame.data(), 100), "1% content is still blank");
        check(window_request::mostly_black(nullptr, 0), "empty frame is blank");
        // Viewer-listener step in WorkspaceSession: write only after setup, never for a disabled service.
        namespace viewer = dbi::guest::workspace::viewer;
        check(viewer::setup_complete(0, 0) && !viewer::setup_complete(1, 0) && !viewer::setup_complete(0, 1),
              "Setup\\Upgrade waits until both setup progress flags are 0");
        check(viewer::service_action(SERVICE_DISABLED, SERVICE_STOPPED, 0, false).action == viewer::Action::refuse &&
              viewer::service_action(SERVICE_DISABLED, SERVICE_STOPPED, 0, false).error == ERROR_SERVICE_DISABLED,
              "disabled TermService is refused before anything is written");
        check(viewer::service_action(SERVICE_DEMAND_START, SERVICE_STOPPED, 0, false).action == viewer::Action::start_only &&
              viewer::service_action(SERVICE_DEMAND_START, SERVICE_STOPPED, 0, true).action == viewer::Action::start_only,
              "stopped TermService is only started");
        for (const DWORD state : {DWORD{SERVICE_RUNNING}, DWORD{SERVICE_START_PENDING}, DWORD{SERVICE_STOP_PENDING}}) {
            check(viewer::service_action(SERVICE_DEMAND_START, state, 0, false).action == viewer::Action::restart,
                  "running or pending TermService without listeners and without Upgrade is restarted");
            check(viewer::service_action(SERVICE_DEMAND_START, state, 0, true).action == viewer::Action::wait,
                  "with Setup Upgrade already present the step only waits for the listeners (I-53)");
        }
        for (const DWORD state : {DWORD{SERVICE_RUNNING}, DWORD{SERVICE_STOPPED}, DWORD{SERVICE_START_PENDING}})
            check(viewer::service_action(SERVICE_DEMAND_START, state, 2, false).action == viewer::Action::none &&
                  viewer::service_action(SERVICE_DISABLED, state, 1, true).action == viewer::Action::none,
                  "existing listeners mean no write, no start and no restart (I-48)");
        check(viewer::contract == 7, "marker contract version");
        check(viewer::revoke_error(ERROR_FILE_NOT_FOUND) == 0 && viewer::revoke_error(ERROR_PATH_NOT_FOUND) == 0 &&
              viewer::revoke_error(ERROR_ACCESS_DENIED) == ERROR_ACCESS_DENIED &&
              viewer::revoke_error(ERROR_INVALID_HANDLE) == ERROR_INVALID_HANDLE, "only explicit Ready absence is a successful revocation");
        const auto stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        check(stop != nullptr && viewer::stop_error(stop) == ERROR_SUCCESS, "running service stop event is clear");
        SetEvent(stop);
        const auto stopping = viewer::stop_error(stop);
        CloseHandle(stop);
        check(stopping == ERROR_CANCELLED && viewer::stop_error(nullptr) == ERROR_INVALID_HANDLE,
              "signalled or unknown stop state blocks credentials even when registry Ready cannot be deleted");
        {
            namespace monitor = dbi::guest::workspace::oobe_monitor;
            check(monitor::within_deadline(99, 100) && !monitor::within_deadline(100, 100) &&
                  !monitor::within_deadline(101, 100), "late COM results cannot satisfy completion at or after the deadline");
            check(monitor::may_complete(0, 0, 0, 0), "confirmed absent WNF is eligible before first viewer logon");
            for (ULONG event = 0; event < 6; ++event)
                check(!monitor::may_complete(0, 1, 4, event), "present early events retain the native no-op guard");
            check(monitor::may_complete(0, 1, 4, 6) && monitor::may_complete(0, 8, 4, 104),
                  "only observed event range is eligible");
            for (const ULONG size : {ULONG{0}, ULONG{1}, ULONG{3}, ULONG{5}, ULONG{8}})
                check(!monitor::may_complete(0, 1, size, 6), "present malformed data never grants permission to mutate");
            check(!monitor::may_complete(-1, 0, 0, 0) && !monitor::may_complete(1, 0, 0, 0) &&
                  !monitor::may_complete(0, 0, 4, 6) && !monitor::may_complete(0, 1, 4, 105) &&
                  !monitor::may_complete(0, 1, 4, 999), "query uncertainty, malformed absence and unknown events refuse");
            check(monitor::completion_observed(0, 1, 4, 999) && !monitor::completion_observed(0, 0, 4, 999) &&
                  !monitor::completion_observed(-1, 1, 4, 999) && !monitor::completion_observed(0, 1, 0, 999) &&
                  !monitor::completion_observed(0, 1, 4, 6), "completion readback requires valid present999 data");
            // Pins (I-67, I-88, D-20261102-03): the build family and the exact UserOOBE.dll hash as sealed
            // in the evidence. The UBR is not part of the key.
            const auto hex = [](const std::array<BYTE, 32>& bytes) {
                std::string text;
                for (const auto b : bytes) { static const char digits[] = "0123456789ABCDEF"; text += digits[b >> 4]; text += digits[b & 15]; }
                return text;
            };
            const auto bytes_of = [](std::string_view text) {
                std::array<BYTE, 32> out{};
                const auto nibble = [](char c) { return static_cast<BYTE>(c <= '9' ? c - '0' : c - 'A' + 10); };
                for (size_t i = 0; i < out.size() && 2 * i + 1 < text.size(); ++i)
                    out[i] = static_cast<BYTE>(nibble(text[2 * i]) << 4 | nibble(text[2 * i + 1]));
                return out;
            };
            const auto old_dll = bytes_of("6543CFE43995A1D9B14FCC5E7103880CC2B2C580348B5F290A5467A9B85B47F8");
            const auto host_dll = bytes_of("74D14BB2B39DC1E7A370CA1175F9CAD0CA29B7B4866A45D24B113EB8F51BC851");
            const auto host_dll_2 = bytes_of("EDAC7BF59B3CA560184AAA318F933A591BBF8B85F3CC47EFB69EFA9D5E25F98E");
            const auto old_build = monitor::find_pin(L"29683", old_dll);
            const auto host_build = monitor::find_pin(L"26100", host_dll);
            const auto host_build_2 = monitor::find_pin(L"26100", host_dll_2);
            check(host_build_2 && host_build_2 != host_build &&
                  hex(host_build_2->sha256) == "EDAC7BF59B3CA560184AAA318F933A591BBF8B85F3CC47EFB69EFA9D5E25F98E",
                  "26100 has a second analyzed UserOOBE.dll (I-189, the user PC's since 2026-11-12)");
            check(!monitor::find_pin(L"29683", host_dll_2), "the second 26100 DLL counts only in its own build family");
            check(host_build_2 && !monitor::may_publish(*host_build_2, 9974) && !monitor::may_publish(*host_build_2, 0) &&
                  !monitor::may_publish(*host_build_2, 1000), "the second 26100 DLL never takes the publish path either");
            // The values themselves, not only sampled UBRs: a 26100 row that gained a publish UBR fails here.
            check(old_build && host_build && host_build_2 && old_build->publish_ubr == 1000 && host_build->publish_ubr == 0 &&
                  host_build_2->publish_ubr == 0, "only the 29683 row carries an observed publish UBR");
            check(old_build && hex(old_build->sha256) == "6543CFE43995A1D9B14FCC5E7103880CC2B2C580348B5F290A5467A9B85B47F8",
                  "29683 pin is the I-67 UserOOBE.dll");
            check(host_build && hex(host_build->sha256) == "74D14BB2B39DC1E7A370CA1175F9CAD0CA29B7B4866A45D24B113EB8F51BC851",
                  "26100 guest pin is the I-88 UserOOBE.dll");
            check(!monitor::find_pin(L"26100", old_dll) && !monitor::find_pin(L"29683", host_dll),
                  "an analyzed DLL counts only in the build family it was analyzed for");
            auto changed = host_dll;
            changed[31] ^= 1;
            check(!monitor::find_pin(L"26100", changed) && !monitor::find_pin(L"26100", std::array<BYTE, 32>{}),
                  "a changed UserOOBE.dll in a known build family has no row (a registered task is refused at dll_hash)");
            check(!monitor::find_pin(L"26200", host_dll) && !monitor::find_pin(L"", host_dll) && !monitor::find_pin(L"2610", host_dll),
                  "any other build family has no pin");
            check(monitor::build_known(L"26100") && monitor::build_known(L"29683") && !monitor::build_known(L"26200") &&
                  !monitor::build_known(L"") && !monitor::build_known(L"261000"), "build families with an analyzed DLL");
            // A registry value can carry an embedded NUL; the whole string has to be the family.
            const std::wstring_view embedded(L"26100\0x", 7);
            check(!monitor::build_known(embedded) && !monitor::find_pin(embedded, host_dll), "an embedded NUL is no build family");
            // The table is exactly the three sealed rows: an unanalyzed row added later fails here.
            check(std::size(monitor::pins) == 3, "the pin table holds exactly the analyzed rows");
            // The task-deleting, WNF-publishing path: only on the UBR where it was observed (I-68), never on 26100.
            check(monitor::may_publish(*old_build, 1000) && !monitor::may_publish(*old_build, 1001) &&
                  !monitor::may_publish(*old_build, 0), "29683 publishes only on the observed UBR 1000");
            check(!monitor::may_publish(*host_build, 9711) && !monitor::may_publish(*host_build, 0) &&
                  !monitor::may_publish(*host_build, 1000), "26100's publish path was never observed and never runs");
            // (family, DLL) is unique: find_pin returns the first match, so a second row would be silently ignored.
            for (size_t i = 0; i < std::size(monitor::pins); ++i)
                for (size_t j = i + 1; j < std::size(monitor::pins); ++j)
                    check(std::wstring_view(monitor::pins[i].build) != monitor::pins[j].build ||
                          monitor::pins[i].sha256 != monitor::pins[j].sha256, "no two rows share a build family and DLL");
            check(std::wstring_view(monitor::task_path) == std::wstring(L"\\") + monitor::task_name,
                  "the task path is the task name in the root folder");
            // The wait for the task: only a found task goes on (to publish_pin); absence finishes, touching nothing,
            // only after the absent wait and with user OOBE off.
            using monitor::TaskWait;
            check(monitor::task_wait(true, false, false) == TaskWait::present && monitor::task_wait(true, true, true) == TaskWait::present,
                  "a registered task always takes the present path");
            check(monitor::task_wait(false, true, true) == TaskWait::absent_done, "absent after the wait with user OOBE off finishes");
            check(monitor::task_wait(false, false, true) == TaskWait::keep_waiting && monitor::task_wait(false, true, false) == TaskWait::keep_waiting &&
                  monitor::task_wait(false, false, false) == TaskWait::keep_waiting, "too early or user OOBE on keeps waiting");
            // A registered task: its completion needs the build family, a row for the DLL and the observed UBR, in
            // that order (D-20261129-01). The task-absent path (absent_done above) asks none of them.
            const auto refused_at = [](const wchar_t* got, std::wstring_view want) { return got && want == got; };
            check(refused_at(monitor::present_refusal(false, nullptr, 1000), L"build_pin") &&
                  refused_at(monitor::present_refusal(false, old_build, 1000), L"build_pin"),
                  "an unknown build family never completes a registered task, whatever row is handed in");
            check(refused_at(monitor::present_refusal(true, nullptr, 9974), L"dll_hash") &&
                  refused_at(monitor::present_refusal(true, nullptr, 1000), L"dll_hash"),
                  "a DLL without a row never completes a registered task");
            check(refused_at(monitor::present_refusal(true, host_build, 9711), L"publish_pin") &&
                  refused_at(monitor::present_refusal(true, host_build_2, 9974), L"publish_pin") &&
                  refused_at(monitor::present_refusal(true, old_build, 1001), L"publish_pin") &&
                  refused_at(monitor::present_refusal(true, old_build, 0), L"publish_pin"),
                  "a row whose completion was not observed on this UBR does not complete a registered task");
            check(monitor::present_refusal(true, old_build, 1000) == nullptr,
                  "only the 29683 row on its observed UBR 1000 completes a registered task");
            // The agent's judgement before it starts a desktop logon: the helper's explicit "analyzed", or the
            // caller's word for an unverified part.
            check(monitor::part_accepted(true, 1, false) && monitor::part_accepted(true, 1, true),
                  "an analyzed part is taken with or without the caller's word");
            check(!monitor::part_accepted(true, 0, false) && monitor::part_accepted(true, 0, true),
                  "a part without a row is taken only with the caller's word");
            check(!monitor::part_accepted(false, 1, false) && !monitor::part_accepted(false, 0, false) &&
                  !monitor::part_accepted(true, 2, false) && !monitor::part_accepted(true, 0xFFFFFFFF, false),
                  "an unreadable value, or any value but 1, is not \"analyzed\"");
            check(monitor::part_accepted(false, 0, true), "the caller's word also covers a value that could not be read");
            // Which refusal still reaches the logon step (told to report only): the one for the part alone.
            check(monitor::refusal_reports_only("viewer_part_unverified"), "a refusal for the part alone is reported by the logon step");
            for (const char* other : {"", "viewer_not_prepared", "viewer_initialization_failed", "viewer_service_unavailable",
                                      "viewer_request_invalid", "console_logon_part_unverified", "viewer_part_unverified ", "VIEWER_PART_UNVERIFIED"})
                check(!monitor::refusal_reports_only(other), (std::string("every other refusal stays a refusal: ") + other).c_str());
        }
        {
            namespace boot = dbi::guest::boot;
            const std::string a(64, 'a'), b(64, 'b');
            const auto manifest = [](const nlohmann::json& files) {
                return nlohmann::json{{"kind", "dbi.guest-payload"}, {"version", 1}, {"files", files}}.dump();
            };
            const auto good = manifest({{{"name", "WorkspaceSession.exe"}, {"sha256", a}}, {{"name", "WorkspaceAgent.exe"}, {"sha256", b}},
                                        {{"name", "GuiProbe.exe"}, {"sha256", a}}});
            check(boot::parse_manifest(good).size() == 3, "valid payload manifest refused");
            const auto manifest_refused = [&](const std::string& text) {
                try { (void)boot::parse_manifest(text); return false; } catch (const std::exception&) { return true; }
            };
            for (const auto* name : {"..\\x.exe", "a/b.exe", ".hidden.exe", "x.txt", "", "C:x.exe", "x.exe.", "x y.exe"})
                check(manifest_refused(manifest({{{"name", "WorkspaceSession.exe"}, {"sha256", a}}, {{"name", "WorkspaceAgent.exe"}, {"sha256", b}},
                                        {{"name", name}, {"sha256", a}}})), "unsafe payload name accepted");
            check(manifest_refused(manifest({{{"name", "WorkspaceSession.exe"}, {"sha256", "ABC"}}, {{"name", "WorkspaceAgent.exe"}, {"sha256", b}}})),
                  "malformed digest accepted");
            check(manifest_refused(manifest({{{"name", "WorkspaceSession.exe"}, {"sha256", a}}, {{"name", "workspacesession.EXE"}, {"sha256", b}},
                                    {{"name", "WorkspaceAgent.exe"}, {"sha256", b}}})), "duplicate (case-insensitive) name accepted");
            check(manifest_refused(manifest({{{"name", "WorkspaceAgent.exe"}, {"sha256", b}}})), "manifest without the session service accepted");
            check(manifest_refused("{\"kind\":\"other\",\"version\":1,\"files\":[]}") && manifest_refused("{torn") && manifest_refused(""),
                  "foreign or broken manifest accepted");
            check(boot::safe_name("WorkspaceAgent.exe") && boot::safe_name("helper.dll") && !boot::safe_name("a.exe\\b"),
                  "payload name rules");
        }
        {
            namespace utility = dbi::guest::workspace::utility_account;
            check(utility::rotate_now(2, 0, 100) && utility::rotate_now(2, 200, 100), "a seen session rotates at once");
            check(!utility::rotate_now(0, 99, 100) && utility::rotate_now(0, 100, 100) && utility::rotate_now(0, 101, 100),
                  "no session waits until the bound, then rotates");
            check(utility::lookup_final(NERR_UserNotFound) && !utility::lookup_final(NERR_Success) &&
                  !utility::lookup_final(ERROR_ACCESS_DENIED) && !utility::lookup_final(RPC_S_SERVER_UNAVAILABLE),
                  "only an absent account ends the step; other lookup failures are retried");
            check(utility::session_unknown != 0, "undecided session differs from the timed-out 0");
        }
        check(viewer::prepared(true, 0, 0, 0) && !viewer::prepared(false, 0, 0, 0),
              "a previous boot's success never grants current viewer readiness");
        for (const DWORD failure : {DWORD{ERROR_IO_PENDING}, DWORD{ERROR_ACCESS_DENIED}, DWORD{ERROR_INVALID_DATA}}) {
            check(!viewer::prepared(true, failure, 0, 0) && !viewer::prepared(true, 0, failure, 0) &&
                  !viewer::prepared(true, 0, 0, failure), "each initialization failure blocks viewer credentials");
        }
        {
            namespace vc = dbi::guest::workspace::viewer_credential;
            unsigned char seed[vc::random_length]{};
            for (size_t i = 0; i < vc::random_length; ++i) seed[i] = static_cast<unsigned char>(i * 37 + 5);
            const auto password = vc::shape(seed, sizeof(seed));
            check(password.size() == vc::random_length + 4 && vc::well_formed(password),
                  "viewer password: 24 alphabet symbols plus the fixed complexity suffix");
            unsigned char other[vc::random_length]{};
            for (size_t i = 0; i < vc::random_length; ++i) other[i] = static_cast<unsigned char>(i * 37 + 6);
            check(vc::shape(other, sizeof(other)) != password, "different random bytes give a different password");
            check(vc::shape(seed, vc::random_length - 1).empty() && vc::shape(nullptr, vc::random_length).empty(),
                  "too little randomness yields no password rather than a short one");
            check(!vc::well_formed(L"") && !vc::well_formed(password.substr(1)) &&
                  !vc::well_formed(std::wstring(vc::random_length, L'<') + vc::suffix) &&
                  !vc::well_formed(password.substr(0, vc::random_length) + L"!Aa2"),
                  "well_formed rejects wrong length, XML-special symbols and a foreign suffix");
            for (const auto c : std::wstring(vc::alphabet))
                check(std::wstring(L"<>&\"' ").find(c) == std::wstring::npos,
                      "password alphabet has no XML-special or blank symbol");
            check(std::wstring(vc::alphabet).size() == 64, "alphabet has 64 symbols so a byte maps without modulo bias");
        }
        const Json unicode{{"text", "한글 \xF0\x9F\x98\x80"}};
        const auto ascii = unicode.dump(-1, ' ', true);
        check(Json::parse(ascii) == unicode &&
              std::all_of(ascii.begin(), ascii.end(), [](unsigned char c) { return c < 128; }),
              "ASCII diagnostic log preserves Korean and supplementary characters");
        const auto session = session_summary(1, false);
        check(session.at("connect_state").at("status") == "not_collected" &&
              session.at("connect_state").at("value").is_null(), "unknown connection state is not zero");
        check(session.at("logged_on_user").at("status") == "not_collected" &&
              session.at("logged_on_user").at("present").is_null(), "unknown logon is not false");
        {
            // Display epoch (P2-GUI-05): moves only on a geometry change; stale input is refused.
            namespace display = dbi::guest::workspace::display;
            const display::Geometry console{0, 0, 640, 480}, rdp{0, 0, 1076, 537};
            const uint64_t start = uint64_t{1} << 30;
            display::Epoch epoch(start);
            check(epoch.observe(console) == start && epoch.observe(console) == start, "same geometry keeps the epoch");
            check(epoch.observe(rdp) == start + 1 && epoch.observe(rdp) == start + 1, "a new geometry moves it once");
            check(epoch.observe(console) == start + 2, "changing back is another change");
            check(epoch.observe({8, 0, 640, 480}) == start + 3, "an origin change counts too");
            display::Epoch low(5);
            check(low.observe(console) == display::min_start, "a start below the floor is raised to it");
            display::Epoch top(display::max_epoch);
            check(top.observe(console) == display::max_epoch && top.observe(rdp) == display::min_start,
                  "the epoch wraps below 2^53 instead of passing it");
            for (int i = 0; i < 64; ++i) {
                const auto drawn = display::random_start();
                check(drawn >= display::min_start && drawn < (uint64_t{1} << 40), "random start stays in [2^20, 2^40)");
            }
            const auto fresh = [](const Json& request) { return display::freshness(request, start); };
            check(fresh({{"cmd", "click"}}) == display::Freshness::unspecified, "no epoch is unspecified");
            check(fresh({{"epoch", start}}) == display::Freshness::current, "the current epoch is current");
            check(fresh({{"epoch", start + 1}}) == display::Freshness::stale &&
                  fresh({{"epoch", start - 1}}) == display::Freshness::stale, "another epoch is stale");
            for (const Json& bad : {Json{{"epoch", -1}}, Json{{"epoch", true}}, Json{{"epoch", 1.5}},
                                    Json{{"epoch", "1073741824"}}, Json{{"epoch", nullptr}},
                                    Json{{"epoch", display::max_epoch + 1}}, Json{{"epoch", uint64_t{0}}},
                                    Json{{"epoch", display::min_start - 1}}})
                check(fresh(bad) == display::Freshness::invalid, "only an integer an agent hands out names an epoch");
            check(fresh({{"epoch", display::min_start}}) == display::Freshness::stale &&
                  fresh({{"epoch", display::max_epoch}}) == display::Freshness::stale, "the range ends are epochs");
            const auto described = display::describe(start, rdp);
            check(described.at("current_display_epoch") == start && !described.contains("display_epoch") &&
                  described.at("width") == 1076 && described.at("height") == 537 && described.at("left") == 0 &&
                  described.at("top") == 0 && described.at("protocol") == display::protocol && display::protocol == 3,
                  "a display read names the current epoch (never display_epoch) and protocol 3 (protocol-3 input)");
            check(!display::moved_since_check(console, console, start), "unchanged just before SendInput: the input goes");
            const auto moved_late = display::moved_since_check(rdp, console, start + 1);
            check(moved_late && moved_late->at("error") == "display_changed" && moved_late->at("width") == 640 &&
                  moved_late->at("current_display_epoch") == start + 1, "changed just before SendInput: refused");
            // The refusal decides before any input is built; it never hands out an epoch to resend with.
            check(!display::screen_input_refusal({{"cmd", "click"}, {"x", 1}, {"y", 1}}, start, console),
                  "no epoch: the input goes on as before");
            check(!display::screen_input_refusal({{"epoch", start}}, start, console), "current epoch: the input goes on");
            const auto stale = display::screen_input_refusal({{"epoch", start - 1}}, start, console);
            check(stale && stale->at("ok") == false && stale->at("error") == "display_changed" &&
                  stale->at("recapture") == true && stale->at("current_display_epoch") == start &&
                  !stale->contains("display_epoch") && stale->at("width") == 640 && stale->at("height") == 480,
                  "stale epoch refused: recapture, current geometry, no display_epoch to reuse");
            const auto invalid = display::screen_input_refusal({{"epoch", true}}, start, console);
            check(invalid && invalid->at("error") == "invalid_epoch" && invalid->at("win32") == 87 &&
                  !invalid->contains("current_display_epoch"), "invalid epoch refused without the current one");
            const auto moved_on = display::changed(start + 1, rdp);
            check(moved_on.at("current_display_epoch") == start + 1 && moved_on.at("width") == 1076 &&
                  moved_on.at("recapture") == true, "a change seen just before SendInput names the new display");
            // Window coordinates: refused when the window is another size than the capture they came from.
            check(!window_request::window_frame_refusal({{"x", 1}}, 400, 300), "no frame size: the click goes on");
            check(!window_request::window_frame_refusal({{"frame_width", 400u}, {"frame_height", 300u}}, 400, 300),
                  "same window size: the click goes on");
            const auto resized = window_request::window_frame_refusal({{"frame_width", 1076u}, {"frame_height", 537u}}, 640, 480);
            check(resized && resized->at("error") == "window_changed" && resized->at("recapture") == true &&
                  resized->at("width") == 640 && resized->at("height") == 480, "a resized window refuses old coordinates");
            check(window_request::window_changed(300, 200) == Json{{"ok", false}, {"error", "window_changed"}, {"recapture", true},
                                                                   {"width", 300}, {"height", 200}, {"task_completed", false}},
                  "a window that moves before posting is refused the same way");
            for (const Json& bad : {Json{{"frame_width", 400u}}, Json{{"frame_height", 300u}},
                                    Json{{"frame_width", 0u}, {"frame_height", 300u}},
                                    Json{{"frame_width", -400}, {"frame_height", 300u}},
                                    Json{{"frame_width", 400.0}, {"frame_height", 300u}},
                                    Json{{"frame_width", "400"}, {"frame_height", 300u}},
                                    Json{{"frame_width", 16385u}, {"frame_height", 300u}}}) {
                const auto malformed = window_request::window_frame_refusal(bad, 400, 300);
                check(malformed && malformed->at("error") == "invalid_frame_size", "a malformed frame size is refused");
            }
        }
        {
            // Agent protocol 3 input (input_events.hpp) with a fake SendInput: what goes in, what is let go.
            namespace ie = dbi::guest::workspace::input_events;
            const ie::Screen screen{640, 480};
            // A scripted SendInput: each call accepts the next count (all when the script is used up) and keeps
            // what it was given, so a test sees every batch in order.
            struct Fake {
                std::vector<UINT> script;
                std::vector<std::vector<INPUT>> batches;
                size_t at = 0;
                ie::Sent operator()(std::vector<INPUT>& events) {
                    batches.push_back(events);
                    const UINT take = at < script.size() ? script[at++] : static_cast<UINT>(events.size());
                    return {(std::min)(take, static_cast<UINT>(events.size())), take < events.size() ? 5u : 0u};
                }
            };
            const auto send_with = [](Fake& fake) { return ie::Send([&fake](std::vector<INPUT>& e) { return fake(e); }); };
            const auto is_key = [](const INPUT& e, WORD vk, bool up) {
                return e.type == INPUT_KEYBOARD && e.ki.wVk == vk && ((e.ki.dwFlags & KEYEVENTF_KEYUP) != 0) == up;
            };
            const auto is_button = [](const INPUT& e, DWORD flags) { return e.type == INPUT_MOUSE && e.mi.dwFlags == flags; };

            // Normalization: the screen's corners are the virtual desktop's, and further right is never less.
            check(ie::move_to(0, 0, screen).mi.dx == 0 && ie::move_to(639, 479, screen).mi.dx == 65535 &&
                  ie::move_to(639, 479, screen).mi.dy == 65535, "corners map to 0 and 65535");
            bool monotonic = true;
            for (int x = 1; x < 640; ++x) monotonic = monotonic && ie::move_to(x, 0, screen).mi.dx > ie::move_to(x - 1, 0, screen).mi.dx;
            check(monotonic, "each pixel to the right is a larger normalized x");

            // Chords: down in order, up in reverse; the extended flag from the mapper's E0 prefix.
            const auto mapper = [](int vk) -> WORD { return vk == VK_LWIN ? WORD{0xE05B} : vk == VK_DELETE ? WORD{0xE053} : static_cast<WORD>(0x13); };
            const auto chord = ie::chord({VK_LWIN, 'R'}, mapper);
            check(chord.size() == 4 && is_key(chord[0], VK_LWIN, false) && is_key(chord[1], 'R', false) &&
                  is_key(chord[2], 'R', true) && is_key(chord[3], VK_LWIN, true), "chord: Win, R down; R, Win up");
            check((chord[0].ki.dwFlags & KEYEVENTF_EXTENDEDKEY) && chord[0].ki.wScan == 0x5B && !(chord[1].ki.dwFlags & KEYEVENTF_EXTENDEDKEY),
                  "the E0 prefix sets the extended flag; the low byte is the scan code");
            check(ie::extended_key(VK_DELETE, 0) && !ie::extended_key('A', 0) && !ie::extended_key(VK_DELETE, 0x53),
                  "without a mapper answer the E0 set decides; a plain scan code is not extended");
            check(ie::chord_refusal({VK_LWIN, 'L'}) == std::string("chord_not_allowed") &&
                  ie::chord_refusal({'L', VK_RWIN, VK_SHIFT}) == std::string("chord_not_allowed") &&
                  !ie::chord_refusal({VK_CONTROL, VK_SHIFT, VK_ESCAPE}) && !ie::chord_refusal({VK_LWIN, 'R'}),
                  "Win+L refused in any order, other chords allowed");
            check(ie::chord_refusal({}) == std::string("invalid_chord") && ie::chord_refusal({1, 2, 3, 4, 5, 6, 7}) == std::string("invalid_chord") &&
                  ie::chord_refusal({17, 17}) == std::string("invalid_chord") && ie::chord_refusal({17, -1}) == std::string("invalid_key"),
                  "empty, long, repeated and out-of-range chords refused");

            // A partly accepted chord lets go of exactly what it left down, latest first.
            std::vector<INPUT> ctrl_shift_esc = ie::chord({VK_CONTROL, VK_SHIFT, VK_ESCAPE}, mapper);
            for (UINT taken = 0; taken <= 6; ++taken) {
                const auto releases = ie::residual_releases(ctrl_shift_esc, taken);
                std::vector<WORD> expected;
                if (taken >= 3) { for (UINT k = taken; k < 6; ++k) expected.push_back(ctrl_shift_esc[k].ki.wVk); }
                else { for (UINT k = taken; k-- > 0;) expected.push_back(ctrl_shift_esc[k].ki.wVk); }
                bool same = releases.size() == expected.size();
                for (size_t k = 0; same && k < releases.size(); ++k) same = is_key(releases[k], expected[k], true);
                check(same, "the releases match what each prefix left down");
            }
            // A double click whose second press went in alone leaves only the button to release.
            auto two = ie::clicks(10, 10, screen, ie::Button::left, 2);
            check(two.size() == 5 && is_button(two[3], MOUSEEVENTF_LEFTDOWN), "double click: move, down, up, down, up");
            const auto held = ie::residual_releases(two, 4);
            check(held.size() == 1 && is_button(held[0], MOUSEEVENTF_LEFTUP), "a second press without its release is let go");
            check(ie::residual_releases(two, 5).empty() && ie::residual_releases(two, 1).empty(), "nothing to release after all or only the move");
            // Characters typed with KEYEVENTF_UNICODE are released by character, not by virtual key.
            std::vector<INPUT> typed(2);
            for (auto& e : typed) { e.type = INPUT_KEYBOARD; e.ki.wScan = L'x'; e.ki.dwFlags = KEYEVENTF_UNICODE; }
            typed[1].ki.dwFlags |= KEYEVENTF_KEYUP;
            const auto char_left = ie::residual_releases(typed, 1);
            check(char_left.size() == 1 && char_left[0].ki.wScan == L'x' && (char_left[0].ki.dwFlags & KEYEVENTF_UNICODE) &&
                  (char_left[0].ki.dwFlags & KEYEVENTF_KEYUP), "a typed character is released as that character");

            // deliver(): all in -> nothing more; a prefix -> its releases; refused releases stay pending.
            {
                Fake fake;
                auto events = ie::chord({VK_CONTROL, 'C'}, mapper);
                const auto d = ie::deliver(events, send_with(fake));
                check(!d.partial && d.accepted == 4 && fake.batches.size() == 1, "a whole batch is one call");
            }
            {
                Fake fake{{1}};  // only Ctrl down goes in
                auto events = ie::chord({VK_CONTROL, 'C'}, mapper);
                const auto d = ie::deliver(events, send_with(fake));
                check(d.partial && d.accepted == 1 && d.released && d.pending.empty() && fake.batches.size() == 2 &&
                      fake.batches[1].size() == 1 && is_key(fake.batches[1][0], VK_CONTROL, true), "a held Ctrl is let go at once");
            }
            {
                Fake fake{{3, 0}};  // Ctrl, Shift, Esc down; the releases are refused too
                auto events = ie::chord({VK_CONTROL, VK_SHIFT, VK_ESCAPE}, mapper);
                const auto d = ie::deliver(events, send_with(fake));
                check(d.partial && !d.released && d.pending.size() == 3 && is_key(d.pending[0], VK_ESCAPE, true) &&
                      is_key(d.pending[2], VK_CONTROL, true), "refused releases are kept, latest press first");
                std::vector<INPUT> pending = d.pending;
                Fake later{{1}};  // the next attempt sends one of them
                const auto partly = ie::flush_pending(pending, send_with(later));
                check(!partly.clear && partly.sent == 1 && partly.error == 5 && pending.size() == 2, "a partly sent flush keeps the rest");
                Fake last;
                const auto fully = ie::flush_pending(pending, send_with(last));
                check(fully.clear && fully.sent == 2 && !fully.button && pending.empty(), "a full flush clears them");
                check(ie::release_pending(2, 5).at("error") == "release_pending" && ie::release_pending(2, 5).at("win32") == 5,
                      "until then input is refused, with SendInput's error");
            }
            // Releasing Alt or a Windows key alone would open a menu: a mask-key tap goes first.
            {
                const auto win_r = ie::chord({VK_LWIN, 'R'}, mapper);
                const auto releases = ie::residual_releases(win_r, 1);  // only Win went down
                check(releases.size() == 3 && is_key(releases[0], ie::menu_mask_key, false) && is_key(releases[1], ie::menu_mask_key, true) &&
                      is_key(releases[2], VK_LWIN, true), "a lone Win release is masked");
                check(ie::residual_releases(ie::chord({VK_CONTROL, 'C'}, mapper), 1).size() == 1, "Ctrl needs no mask");
            }
            // A press and a release of the same button in one event: down first, then up (nothing left down).
            {
                INPUT both{};
                both.type = INPUT_MOUSE;
                both.mi.dwFlags = MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_LEFTUP;
                check(ie::residual_releases({both}, 1).empty(), "a combined press and release leaves nothing down");
                INPUT right_down{};
                right_down.type = INPUT_MOUSE;
                right_down.mi.dwFlags = MOUSEEVENTF_RIGHTDOWN | MOUSEEVENTF_LEFTUP;
                const auto r = ie::residual_releases({both, right_down}, 2);
                check(r.size() == 1 && is_button(r[0], MOUSEEVENTF_RIGHTUP), "other buttons in the same event are kept apart");
            }
            // Win+L is judged by the keys the control channel holds, net of releases sent first.
            {
                std::vector<WORD> keys_held;
                std::vector<INPUT> win_down{ie::chord({VK_LWIN}, mapper).front()};
                ie::track_keys(keys_held, win_down, 1);
                std::vector<INPUT> no_pending;
                check(keys_held == std::vector<WORD>{static_cast<WORD>(VK_LWIN)} && ie::windows_key_down(keys_held, no_pending),
                      "a Win down sent alone is held");
                std::vector<INPUT> pending_up{ie::chord({VK_LWIN}, mapper).back()};
                check(!ie::windows_key_down(keys_held, pending_up), "a pending Win release goes first: not held for the next key");
                std::vector<INPUT> typed_char(1);
                typed_char[0].type = INPUT_KEYBOARD;
                typed_char[0].ki.wScan = L'L';
                typed_char[0].ki.dwFlags = KEYEVENTF_UNICODE;
                ie::track_keys(keys_held, typed_char, 1);
                check(keys_held.size() == 1, "typed characters are not keys held");
                ie::track_keys(keys_held, pending_up, 0);
                check(keys_held.size() == 1, "an event that did not go in changes nothing");
                ie::track_keys(keys_held, pending_up, 1);
                check(keys_held.empty(), "the release that went in clears it");
            }
            // The gate: the desktop, then the geometry, and only then the pending releases.
            {
                const Json desktop_refusal{{"ok", false}, {"error", "input_desktop_not_default"}};
                const Json changed{{"ok", false}, {"error", "display_changed"}, {"recapture", true}};
                int geometry_calls = 0;
                std::vector<INPUT> pending{ie::button_event(ie::Button::left, false)};
                Fake fake;
                const auto no = []() -> std::optional<Json> { return std::nullopt; };
                auto gate = ie::input_gate([&] { return std::optional<Json>(desktop_refusal); }, [&] { ++geometry_calls; return std::optional<Json>(); },
                                           pending, send_with(fake));
                check(gate.refusal == desktop_refusal && geometry_calls == 0 && fake.batches.empty() && pending.size() == 1,
                      "no input desktop: nothing checked further, nothing sent");
                gate = ie::input_gate(no, [&] { return std::optional<Json>(changed); }, pending, send_with(fake));
                check(gate.refusal == changed && fake.batches.empty() && pending.size() == 1 && !gate.flushed.sent,
                      "a changed screen: refused before the pending release, which stays (nothing was sent)");
                gate = ie::input_gate(no, no, pending, send_with(fake));
                check(!gate.refusal && gate.flushed.sent == 1 && gate.flushed.button && pending.empty(), "otherwise the pending release goes first");
                Json reply{{"ok", true}};
                ie::report_flush(reply, gate.flushed);
                check(reply.at("released_pending") == 1 && reply.at("released_pending_button") == true, "and the reply says so");
                std::vector<INPUT> stuck{ie::button_event(ie::Button::left, false)};
                Fake refusing{{0}};
                gate = ie::input_gate(no, nullptr, stuck, send_with(refusing));
                check(gate.refusal && gate.refusal->at("error") == "release_pending" && gate.refusal->at("win32") == 5 && stuck.size() == 1,
                      "a release that still does not go in refuses the input");
            }
            // E1 (Pause) is not an extended key and has no single scan byte.
            {
                check(!ie::extended_key(VK_PAUSE, 0xE11D) && ie::extended_key(VK_RCONTROL, 0xE01D), "E1 is not extended, E0 is");
                const auto pause = ie::chord({VK_PAUSE}, [](int) -> WORD { return 0xE11D; });
                check(!(pause[0].ki.dwFlags & KEYEVENTF_EXTENDEDKEY) && pause[0].ki.wScan == 0, "Pause goes by its virtual key alone");
                const auto right_ctrl = window_request::key_message(VK_RCONTROL, 0xE01D, true);
                const auto pause_message = window_request::key_message(VK_PAUSE, 0xE11D, true);
                check((right_ctrl.lparam & (LPARAM{1} << 24)) && !(pause_message.lparam & (LPARAM{1} << 24)), "the window path agrees");
            }
            // The display epoch read under its lock: the reading and its epoch go together.
            {
                namespace display = dbi::guest::workspace::display;
                display::Epoch epoch{display::min_start};
                const display::Geometry a{0, 0, 640, 480}, b{0, 0, 802, 537};
                const auto first = epoch.sample([&] { return a; });
                const auto changed_to_b = epoch.sample([&] { return b; });
                const auto again = epoch.sample([&] { return b; });
                check(first.second == a && changed_to_b.first == first.first + 1 && again.first == changed_to_b.first && again.second == b,
                      "one change, one step; the same reading keeps its epoch");
            }

            // run_drag(): refusals before the press, interruption after it, and the release.
            const auto steps = ie::drag(0, 0, 120, 60, screen, ie::Button::left);
            check(steps.size() == static_cast<size_t>(ie::drag_moves) + 2 && steps.front().size() == 2 &&
                  is_button(steps.front()[1], MOUSEEVENTF_LEFTDOWN) && steps.back().size() == 1 && is_button(steps.back()[0], MOUSEEVENTF_LEFTUP),
                  "a drag: move and press, moves, release alone");
            check(steps[steps.size() - 2][0].mi.dx == ie::move_to(120, 60, screen).mi.dx &&
                  steps[steps.size() - 2][0].mi.dy == ie::move_to(120, 60, screen).mi.dy, "the last move reaches the end point");
            const auto no_pause = [] {};
            const Json changed{{"ok", false}, {"error", "display_changed"}, {"recapture", true}};
            {
                Fake fake;
                std::vector<INPUT> pending;
                const auto r = ie::run_drag(steps, ie::Button::left, [](size_t, bool) { return std::optional<Json>(); }, send_with(fake), no_pause, pending);
                check(r.at("ok") == true && r.at("accepted") == steps.size() + 1 && pending.empty(), "a whole drag: every event accepted");
            }
            {
                Fake fake;
                std::vector<INPUT> pending;
                const auto r = ie::run_drag(steps, ie::Button::left, [&](size_t step, bool) { return step == 0 ? std::optional<Json>(changed) : std::nullopt; },
                                            send_with(fake), no_pause, pending);
                check(r == changed && fake.batches.empty(), "refused before the press: the plain refusal, nothing sent");
            }
            {
                Fake fake;
                std::vector<INPUT> pending;
                const auto r = ie::run_drag(steps, ie::Button::left, [&](size_t step, bool) { return step == 5 ? std::optional<Json>(changed) : std::nullopt; },
                                            send_with(fake), no_pause, pending);
                check(r.at("error") == "drag_interrupted" && r.at("reason") == "display_changed" && r.at("input_sent") == true &&
                      r.at("released") == true && r.at("step") == 5 && r.at("accepted") == 6 && !r.contains("recapture") && pending.empty(),
                      "refused after the press: drag_interrupted, input_sent, released, the count so far");
                check(fake.batches.size() == 6 && fake.batches.back().size() == 1 && is_button(fake.batches.back()[0], MOUSEEVENTF_LEFTUP),
                      "the interruption sends exactly one release");
            }
            {
                Fake fake{{2, 0, 0}};  // the press goes in; the next move and the release are refused
                std::vector<INPUT> pending;
                const auto r = ie::run_drag(steps, ie::Button::left, [](size_t, bool) { return std::optional<Json>(); }, send_with(fake), no_pause, pending);
                check(r.at("error") == "drag_interrupted" && r.at("reason") == "partial_input" && r.at("released") == false &&
                      r.at("release_pending") == true && pending.size() == 1 && is_button(pending[0], MOUSEEVENTF_LEFTUP),
                      "a refused release stays pending for the next screen input");
            }
            {
                Fake fake{{1}};  // only the first move goes in: the button never went down
                std::vector<INPUT> pending;
                const auto r = ie::run_drag(steps, ie::Button::left, [](size_t, bool) { return std::optional<Json>(); }, send_with(fake), no_pause, pending);
                check(r.at("error") == "drag_interrupted" && r.at("pressed") == false && !r.contains("released") && pending.empty() &&
                      fake.batches.size() == 1, "a move without the press needs no release");
            }
            {
                Fake fake;
                std::vector<INPUT> pending;
                const auto r = ie::run_drag(steps, ie::Button::left,
                                            [](size_t step, bool) -> std::optional<Json> { if (step == 3) throw std::runtime_error("x"); return std::nullopt; },
                                            send_with(fake), no_pause, pending);
                check(r.at("reason") == "operation_failed" && r.at("released") == true, "an exception after the press still lets go");
            }
            {
                // The release is checked without coordinates; when it does not go in (nor its retry), it stays pending.
                Fake fake{{2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0}};
                std::vector<INPUT> pending;
                bool release_checked = false;
                const auto r = ie::run_drag(steps, ie::Button::left,
                                            [&](size_t, bool release) { if (release) release_checked = true; return std::optional<Json>(); },
                                            send_with(fake), no_pause, pending);
                check(release_checked && r.at("error") == "drag_interrupted" && pending.size() == 1, "a release that does not go in is kept");
            }

            // Wheel: one event per detent, the sign of each.
            const auto down = ie::wheel(10, 10, screen, -3, false);
            check(down.size() == 4 && is_button(down[1], MOUSEEVENTF_WHEEL) && static_cast<int>(down[1].mi.mouseData) == -WHEEL_DELTA,
                  "three detents toward the user");
            const auto sideways = ie::wheel(10, 10, screen, 2, true);
            check(sideways.size() == 3 && is_button(sideways[2], MOUSEEVENTF_HWHEEL) && static_cast<int>(sideways[2].mi.mouseData) == WHEEL_DELTA,
                  "two detents to the right");
            check(ie::residual_releases(down, 2).empty(), "a wheel leaves nothing down");

            // Clipboard text: bounded, stops at the terminator, repairs cut surrogate pairs.
            const wchar_t plain[] = L"abc\0def";
            auto read = ie::clipboard_text(plain, 8);
            check(read.text == L"abc" && read.length == 3 && !read.truncated, "stops at the terminator");
            const wchar_t unterminated[] = {L'x', L'y', L'z'};
            check(ie::clipboard_text(unterminated, 3).text == L"xyz", "never past the allocation");
            const wchar_t emoji[] = L"a\xD83D\xDE00";
            read = ie::clipboard_text(emoji, 4, 2);
            check(read.truncated && read.length == 3 && read.text == std::wstring(L"a\xFFFD"), "a pair cut by the limit becomes U+FFFD");
            check(ie::clipboard_text(emoji, 4).text == std::wstring(L"a\xD83D\xDE00"), "a whole pair stays");
            const wchar_t lone[] = L"\xDC00x";
            check(ie::clipboard_text(lone, 3).text == std::wstring(L"\xFFFDx"), "a lone low surrogate is replaced");
        }
        {
            // bounded_worker: a call that waits on another program returns in time; one at a time; the flag
            // is cleared by the worker even after the caller stopped waiting.
            namespace bw = dbi::guest::workspace::bounded_worker;
            static std::atomic<bool> busy{false};
            check(bw::run(busy, [] {}, 2000) == bw::Wait::done && !busy, "a quick call is done and leaves the flag clear");
            const HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            const HANDLE finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            check(release && finished, "test events");
            const auto blocked = bw::run(busy, [release, finished] { WaitForSingleObject(release, 10000); SetEvent(finished); }, 100);
            check(blocked == bw::Wait::timed_out && busy, "a blocked call times out and is still running");
            check(bw::run(busy, [] {}, 100) == bw::Wait::busy, "a second call while it runs is refused");
            SetEvent(release);
            check(WaitForSingleObject(finished, 5000) == WAIT_OBJECT_0, "the blocked call ends when released");
            for (int k = 0; k < 50 && busy; ++k) Sleep(20);
            check(!busy && bw::run(busy, [] {}, 2000) == bw::Wait::done, "then the flag is clear and the next call runs");
            CloseHandle(release);
            CloseHandle(finished);
            // A caller that cannot give up (the change committed) waits once more and gets the real result.
            const auto slow = [] { Sleep(300); };
            int asked = 0;
            check(bw::run(busy, slow, 200, [&] { ++asked; return false; }) == bw::Wait::done && asked == 1,
                  "a committed change is waited for once more");
            for (int k = 0; k < 50 && busy; ++k) Sleep(20);
            check(bw::run(busy, slow, 100, [] { return true; }) == bw::Wait::timed_out, "otherwise the caller gives up");
            for (int k = 0; k < 50 && busy; ++k) Sleep(20);
            // The stage: exactly one of commit and abandon wins.
            bw::Stage committed_first;
            check(committed_first.commit() && !committed_first.abandon() && !committed_first.given_up(), "a commit makes the caller wait");
            bw::Stage abandoned_first;
            check(abandoned_first.abandon() && !abandoned_first.commit() && abandoned_first.given_up(), "an abandon stops the write");
        }
        {
            namespace ie = dbi::guest::workspace::input_events;
            // Left/right Shift, Ctrl and Alt are one tracked key; the Windows keys stay apart.
            std::vector<WORD> keys_held;
            std::vector<INPUT> mixed(2);
            for (auto& e : mixed) e.type = INPUT_KEYBOARD;
            mixed[0].ki.wVk = VK_LSHIFT;
            mixed[1].ki.wVk = VK_SHIFT;
            mixed[1].ki.dwFlags = KEYEVENTF_KEYUP;
            ie::track_keys(keys_held, mixed, 2);
            check(keys_held.empty(), "a left Shift down and a generic Shift up leave nothing held");
            std::vector<INPUT> wins(2);
            for (auto& e : wins) e.type = INPUT_KEYBOARD;
            wins[0].ki.wVk = VK_LWIN;
            wins[1].ki.wVk = VK_RWIN;
            wins[1].ki.dwFlags = KEYEVENTF_KEYUP;
            ie::track_keys(keys_held, wins, 2);
            check(keys_held == std::vector<WORD>{static_cast<WORD>(VK_LWIN)}, "a right Win up does not release the left one");
        }
        std::cout << checks << " diagnostic invariants passed; synthetic observations, no UI/input/VM calls\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}
