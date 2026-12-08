// The guest agent's console_logon decisions (guest/WorkspaceAgent/console_logon.hpp, D-20261105-03 (b)): the
// console account owns the console session = the logged-on desktop; only the console session's LogonUI.exe is
// ended. log_on() changes the account, Winlogon and the LSA secret and is never called here (a host test must not
// touch them).
#include <Windows.h>
#include "WorkspaceAgent/console_logon.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace dbi::guest::workspace;
int checks = 0;
void expect(bool condition, const std::string& what) {
    ++checks;
    if (!condition) throw std::runtime_error(what);
}
viewer_account::ConsoleState state(DWORD session, DWORD console) {
    viewer_account::ConsoleState s;
    s.session = session;
    s.console = console;
    return s;
}
}

int main() {
    try {
        using console_logon::logged_on;
        using console_logon::console_logonui;
        expect(logged_on(state(1, 1)), "the console account on the console session is the logged-on desktop");
        expect(logged_on(state(3, 3)), "any console session id counts, not only 1");
        expect(!logged_on(state(0, 1)), "no console account session: not logged on");
        expect(!logged_on(state(2, 1)), "the account's session elsewhere (a disconnected viewer session) is not the desktop");
        expect(!logged_on(state(1, 0)), "no console session at all: not logged on");
        expect(!logged_on(state(0, 0)), "nothing: not logged on");
        expect(console_logonui(L"LogonUI.exe", 1, 1), "the console session's LogonUI is ended");
        expect(console_logonui(L"logonui.EXE", 1, 1), "the name matches without case");
        expect(!console_logonui(L"LogonUI.exe", 2, 1), "another session's LogonUI is never ended");
        expect(!console_logonui(L"LogonUI.exe", 0, 0), "without a console session nothing is ended");
        expect(!console_logonui(L"winlogon.exe", 1, 1), "Winlogon itself is never ended");
        expect(!console_logonui(L"LogonUI.exe.bak", 1, 1), "only the exact name");
        expect(!console_logonui(nullptr, 1, 1), "no name: not ended");
        expect(console_logon::default_timeout_ms >= 30000 && console_logon::default_timeout_ms <= 60000,
               "the guest waits long enough for a slow first logon and answers within the host's 90 s");
        // The armed marker holds the Winlogon values as they were; disarm and recover() put exactly those back.
        using console_logon::Saved;
        using console_logon::Value;
        Saved image;  // as this image has them (L1 2026-11-05): "0", no count, the account, an empty domain
        image.admin = console_logon::text(L"0");
        image.user = console_logon::text(L"WDAGUtilityAccount");
        image.domain = console_logon::text(L"");
        Saved back;
        expect(console_logon::deserialize(console_logon::serialize(image), back) && back == image,
               "an absent value, an empty string and a name survive the marker");
        Saved numbers;
        numbers.count = console_logon::dword(4294967295u);
        numbers.admin = console_logon::text(L"1");
        expect(console_logon::deserialize(console_logon::serialize(numbers), back) && back == numbers && back.count.number &&
               back.count.dword == 4294967295u && !back.user.present, "a DWORD keeps its type and value, absent stays absent");
        expect(console_logon::serialize(Saved{}) == L"v1\n-\n-\n-\n-", "nothing present: four absent lines");
        expect(!console_logon::deserialize(L"v2\n-\n-\n-\n-", back), "another format version is refused");
        expect(!console_logon::deserialize(L"v1\n-\n-\n-", back), "a missing line is refused");
        expect(!console_logon::deserialize(L"v1\n-\n-\n-\n-\n-", back), "an extra line is refused");
        expect(!console_logon::deserialize(L"v1\nd:12a\n-\n-\n-", back), "a DWORD with a non-digit is refused");
        expect(!console_logon::deserialize(L"v1\nd:4294967296\n-\n-\n-", back), "a DWORD out of range is refused");
        expect(!console_logon::deserialize(L"v1\nx:1\n-\n-\n-", back), "an unknown kind is refused");
        using console_logon::same_system_logonui;
        // Fixed values, not the implementation's own call: GetSystemDirectoryW's "C:\WINDOWS\system32" against the
        // image path QueryFullProcessImageNameW gives.
        expect(same_system_logonui(L"C:\\Windows\\System32\\LogonUI.exe", L"C:\\WINDOWS\\system32"), "the case does not matter");
        expect(same_system_logonui(L"\\\\?\\C:\\Windows\\System32\\LogonUI.exe", L"C:\\Windows\\System32"), "a \\\\?\\ prefix is set aside");
        expect(same_system_logonui(L"C:\\Windows\\System32\\LogonUI.exe", L"C:\\Windows\\System32\\"), "a trailing backslash is set aside");
        expect(!same_system_logonui(L"C:\\Windows\\SysWOW64\\LogonUI.exe", L"C:\\Windows\\System32"), "another directory is not System32's");
        expect(!same_system_logonui(L"C:\\Temp\\LogonUI.exe", L"C:\\Windows\\System32") && !same_system_logonui(nullptr, L"C:\\Windows\\System32") &&
               !same_system_logonui(L"C:\\Windows\\System32\\LogonUI.exe", L""), "a same-named program elsewhere is never ended");
        expect(!same_system_logonui(L"C:\\Windows\\System32\\LogonUI.exe.bak", L"C:\\Windows\\System32") &&
               !same_system_logonui(L"D:\\C:\\Windows\\System32\\LogonUI.exe", L"C:\\Windows\\System32"), "only the exact path");
        wchar_t system[MAX_PATH]{};
        const auto length = GetSystemDirectoryW(system, MAX_PATH);
        const std::wstring real_logonui = std::wstring(system, length) + L"\\LogonUI.exe";
        expect(console_logon::system_logonui(real_logonui.c_str()) && !console_logon::system_logonui(nullptr),
               "system_logonui uses this machine's system directory");
        // When the host may give its one desktop slot back (released_safe).
        using console_logon::release_safe;
        using console_logon::ConsoleCheck;
        const ConsoleCheck idle{true, 0, true};
        expect(release_safe("read_winlogon", false, false, true, false, idle, idle), "an ending before arming, the console idle twice: safe");
        expect(release_safe("open_winlogon", false, false, true, false, idle, idle) && release_safe("armed_marker", false, false, true, false, idle, idle) &&
               release_safe("issued_marker", false, false, true, false, idle, idle), "every step before arming can be safe");
        for (const char* step : {"no_console_session", "no_logonui", "end_logonui","logonui_path_mismatch", "logon_timeout", "console_session_in_use",
                                 "console_user", "query", "account_session_elsewhere", "recovery_pending", "set_password", "switch",
                                 "part_unverified", ""})
            expect(!release_safe(step, false, false, true, false, idle, idle), std::string("never safe after or outside the pre-arming steps: ") + step);
        expect(!release_safe("read_winlogon", true, false, true, false, idle, idle), "a password issued in this attempt: never safe");
        expect(!release_safe("read_winlogon", false, true, true, false, idle, idle), "logged on: not a release");
        expect(!release_safe("read_winlogon", false, false, false, false, idle, idle), "a cleanup failure: not safe");
        expect(!release_safe("read_winlogon", false, false, true, true, idle, idle), "an armed marker left: not safe");
        const ConsoleCheck busy{true, 0, false}, account{true, 2, true}, failed{false, 0, true};
        expect(!release_safe("read_winlogon", false, false, true, false, idle, busy) && !release_safe("read_winlogon", false, false, true, false, busy, idle),
               "no idle logon screen on either look (no LogonUI there: Winlogon may be logging on): not safe");
        expect(!release_safe("read_winlogon", false, false, true, false, idle, account), "a session of the console account: not safe");
        expect(!release_safe("read_winlogon", false, false, true, false, failed, idle), "a failed look: not safe");
        const ConsoleCheck none{true, 0, false, true};
        expect(!release_safe("read_winlogon", false, false, true, false, none, none), "no console session: no idle screen to see, not safe");
        // console_logoff's "gone": the console settled on two looks.
        using console_logon::console_settled;
        expect(console_settled(idle, idle) && console_settled(none, none) && console_settled(idle, none), "idle logon screen or no console: settled");
        expect(!console_settled(idle, busy) && !console_settled(busy, idle), "a console without its logon screen (a logon or logoff on its way): not yet");
        expect(!console_settled(idle, account) && !console_settled(failed, idle), "an account session or a failed look: not settled");
        expect(console_logon::unsettled_grace_ms >= 60000, "an unfinished logon is given at least a minute before the console counts as free");
        // The grace console_logoff waits after a console logon, from how that logon ended.
        using console_logon::unsettled_until;
        using console_logon::unsettled_left;
        console_logon::Outcome armed;
        armed.issued = true;
        armed.finished = 1000;
        expect(unsettled_until(armed, 0) == 1000 + console_logon::unsettled_grace_ms, "armed and not logged on: the grace from its end");
        console_logon::Outcome logged;
        logged.issued = logged.logged_on = true;
        expect(unsettled_until(logged, 99999) == 0, "logged on: nothing left to wait for");
        console_logon::Outcome early;  // ended before anything was armed
        expect(unsettled_until(early, 5000) == 5000 && unsettled_until(early, 0) == 0, "nothing armed: the grace stays as it was");
        expect(unsettled_left(5000, 3000) == 2000 && unsettled_left(5000, 5000) == 0 && unsettled_left(0, 3000) == 0, "the time left of it");
        expect(std::wstring(console_logon::file_name(L"C:\\Windows\\System32\\LogonUI.exe")) == L"LogonUI.exe" &&
               std::wstring(console_logon::file_name(L"LogonUI.exe")) == L"LogonUI.exe" && !console_logon::file_name(nullptr),
               "the image name is the part after the last backslash");
        std::cout << "console logon checks passed: " << checks << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED after " << checks << " checks: " << error.what() << "\n";
        return 1;
    }
}
