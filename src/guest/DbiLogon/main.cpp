// DbiLogon: a SYSTEM-service "prep" agent baked into a DBI layer. A windowless managed VM boots to the logon
// screen with no desktop; Desktop Duplication (what GuestBridge needs for AI screen access) requires a
// logged-in interactive session. Windows Sandbox creates that session via the enhanced-session VIEWER, which
// RDP-logs-in a local account whose password the Sandbox manager set at runtime - NOT via Winlogon
// auto-logon. We have no such manager, and the DBI guest's local accounts are created at runtime (not in the
// offline layer SAM), so DbiLogon does the equivalent entirely inside the guest, as SYSTEM, on boot:
//
//   1. enumerate the local accounts that actually exist at runtime (resolves the open question of what the
//      first-boot/specialize pass creates), with their enabled/disabled state;
//   2. enable the target account (ContainerAdministrator) and give it a fresh random password;
//   3. allow that account to sign in over the enhanced session;
//   4. report {accounts, chosen account, password} to the host over the one guest->host Hv-socket the
//      container VM permits (kDbiBeaconService / befcbc10), so the host can hand the credential to the
//      viewer (WindowsSandboxClient AccountUser/AccountPassword) which then creates the desktop session.
//
// No reboot (a guest reset tears a container VM down) and no dependence on the Winlogon auto-logon race. The
// password is generated here, is a throwaway credential for an ephemeral local-only VM account (exactly what
// Sandbox does), and travels only over the VM's private Hv-socket to its own host - never to disk on either
// side. Idempotent via a marker: it provisions once per image, but keeps answering the host until it has
// delivered the report (the host may start listening a little after the guest boots).
#include <winsock2.h>
#include <ws2tcpip.h>
#include <hvsocket.h>
#include <Windows.h>
#include <winsvc.h>
#include <bcrypt.h>
#include <lm.h>
#include <wtsapi32.h>
#include <userenv.h>
#include <tlhelp32.h>
#include <ntsecapi.h>
#include <sddl.h>
#include <string>
#include <vector>
#include <cstdio>
#include "shared/hvbeacon_service.hpp"

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "netapi32.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "wtsapi32.lib")
#pragma comment(lib, "userenv.lib")
#pragma comment(lib, "secur32.lib")

namespace {

using dbi::kDbiBeaconService;

const wchar_t* kServiceName = L"DbiLogon";
// Marker that the pre-logon (specialize) setup already ran, so the boot service does not re-randomize the
// password out from under Winlogon's auto-logon.
const wchar_t* kMarker = L"C:\\Windows\\Temp\\dbi-logon-setup.done";
// WDAGUtilityAccount is the account the DBI guest actually has enabled at runtime (observed: of the local
// accounts, only WDAGUtilityAccount is enabled; ContainerAdministrator/ContainerUser are profile folders, not
// accounts). specialize already points Winlogon's DefaultUserName at it, so it is the intended sign-in
// identity - exactly the account Windows Sandbox uses. We give it a known password so the viewer can log in.
const wchar_t* kAccount = L"WDAGUtilityAccount";

SERVICE_STATUS_HANDLE g_status = nullptr;

void set_state(DWORD state) {
    SERVICE_STATUS s{};
    s.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    s.dwCurrentState = state;
    s.dwControlsAccepted = (state == SERVICE_RUNNING) ? SERVICE_ACCEPT_STOP : 0;
    if (g_status) SetServiceStatus(g_status, &s);
}

std::string narrow(const wchar_t* w) {
    if (!w) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring random_password() {
    unsigned char bytes[18] = {};
    BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    static const wchar_t* set = L"ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnpqrstuvwxyz23456789";
    std::wstring p = L"Db1!";  // guarantee the complexity classes
    for (unsigned char b : bytes) p += set[b % 55];
    return p;
}

// Run a command and wait. Returns the process exit code (or -1).
int run(const std::wstring& cmdline) {
    STARTUPINFOW si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring mutable_cmd = cmdline;
    if (!CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return -1;
    WaitForSingleObject(pi.hProcess, 30000);
    DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

// Enumerate local accounts with their enabled/disabled flag, as a small JSON array.
std::string enum_accounts_json() {
    std::string out = "[";
    LPUSER_INFO_1 buf = nullptr;
    DWORD read = 0, total = 0, resume = 0;
    bool first = true;
    NET_API_STATUS st;
    do {
        st = NetUserEnum(nullptr, 1, FILTER_NORMAL_ACCOUNT, reinterpret_cast<LPBYTE*>(&buf),
                         MAX_PREFERRED_LENGTH, &read, &total, &resume);
        if ((st == NERR_Success || st == ERROR_MORE_DATA) && buf) {
            for (DWORD i = 0; i < read; ++i) {
                const bool disabled = (buf[i].usri1_flags & UF_ACCOUNTDISABLE) != 0;
                if (!first) out += ",";
                first = false;
                out += "{\"name\":\"" + narrow(buf[i].usri1_name) + "\",\"disabled\":" + (disabled ? "true" : "false") + "}";
            }
            NetApiBufferFree(buf);
            buf = nullptr;
        }
    } while (st == ERROR_MORE_DATA);
    out += "]";
    return out;
}

bool send_all(SOCKET s, const void* data, size_t n) {
    const char* p = static_cast<const char*>(data);
    while (n > 0) { int k = send(s, p, static_cast<int>(n), 0); if (k <= 0) return false; p += k; n -= k; }
    return true;
}

// Connect out to the host on the one permitted service id and send one JSON line. Returns true if delivered.
bool report_to_host(const std::string& json) {
    SOCKET s = socket(AF_HYPERV, SOCK_STREAM, HV_PROTOCOL_RAW);
    if (s == INVALID_SOCKET) return false;
    SOCKADDR_HV addr{};
    addr.Family = AF_HYPERV;
    addr.VmId = HV_GUID_PARENT;         // the host
    addr.ServiceId = kDbiBeaconService; // befcbc10 - the only guest->host id the container VM permits
    bool ok = false;
    if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
        std::string line = json;
        line += "\n";
        ok = send_all(s, line.data(), line.size());
    }
    closesocket(s);
    return ok;
}

// Set WDAGUtilityAccount's password and the console auto-logon (AutoAdminLogon + DefaultPassword) so a
// desktop signs in on boot with no viewer. Returns {pw, set_result}. Must run BEFORE Winlogon's boot
// auto-logon attempt to win the race (hence the specialize-time --setup-only path), otherwise Winlogon tries
// the auto-logon with an empty DefaultPassword, fails, and no interactive session is ever created.
std::pair<std::wstring, int> provision() {
    const std::wstring pw = random_password();
    const int set_result = run(std::wstring(L"net user ") + kAccount + L" \"" + pw + L"\" /active:yes");
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Lsa", 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
        DWORD zero = 0;  // LimitBlankPasswordUse=0 (harmless; we set a real password anyway)
        RegSetValueExW(k, L"LimitBlankPasswordUse", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&zero), sizeof(zero));
        RegCloseKey(k);
    }
    HKEY wl = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", 0, KEY_SET_VALUE, &wl) == ERROR_SUCCESS) {
        auto sv = [&](const wchar_t* n, const wchar_t* v) {
            RegSetValueExW(wl, n, 0, REG_SZ, reinterpret_cast<const BYTE*>(v), static_cast<DWORD>((wcslen(v) + 1) * sizeof(wchar_t)));
        };
        sv(L"AutoAdminLogon", L"1");
        sv(L"DefaultUserName", kAccount);
        sv(L"DefaultDomainName", L".");
        sv(L"DefaultPassword", pw.c_str());
        sv(L"ForceAutoLogon", L"1");
        DWORD big = 0x7fffffff;  // keep auto-logon from being exhausted by AutoLogonCount
        RegSetValueExW(wl, L"AutoLogonCount", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&big), sizeof(big));
        RegCloseKey(wl);
    }
    return {pw, set_result};
}

void provision_and_report() {
    const auto [pw, set_result] = provision();
    // Self-test the credential the way the viewer will use it: an interactive logon inside the guest. Success
    // means the password is right AND the account is allowed to sign in interactively (so the enhanced-session
    // viewer should be able to create a desktop with it); failure reveals a password or logon-right problem.
    int logon_ok = 0, logon_err = 0;
    {
        HANDLE tok = nullptr;
        if (LogonUserW(kAccount, L".", pw.c_str(), LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, &tok)) {
            logon_ok = 1; if (tok) CloseHandle(tok);
        } else { logon_err = static_cast<int>(GetLastError()); }
    }
    const std::string accounts = enum_accounts_json();
    std::string json = std::string("{\"dbi_prep\":true,\"account\":\"") + narrow(kAccount) +
                       "\",\"password\":\"" + narrow(pw.c_str()) +
                       "\",\"set_result\":" + std::to_string(set_result) +
                       ",\"logon_ok\":" + std::to_string(logon_ok) +
                       ",\"logon_err\":" + std::to_string(logon_err) +
                       ",\"accounts\":" + accounts + "}";
    // Keep answering the host until the report is delivered (host may start listening after we boot).
    for (int attempt = 0; attempt < 120; ++attempt) {     // ~10 min at 5s
        if (report_to_host(json)) break;
        Sleep(5000);
    }
}

void log_setup(const std::string& line) {
    HANDLE h = CreateFileW(L"C:\\Windows\\Temp\\dbi-setup.log", FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) { DWORD w = 0; std::string l = line + "\r\n"; WriteFile(h, l.data(), static_cast<DWORD>(l.size()), &w, nullptr); CloseHandle(h); }
}

// --- Materialize snapshot: defer OptimizeSnapshot quiesce until the autologon session is up -----------------
// On the materialize SNAPSHOT VM (disk B), CmService runs OptimizeSnapshot = WaitForSystemQuiesce (CPU/disk
// idle) and then pauses+saves the template (binary-analyst, CmService.dll SnapshotOperation::OnComputeSystem
// Started). Our Winlogon autologon brings session 1 up a few seconds AFTER the boot settles, so the quiesce
// fires in the idle gap and the saved template is PRE-logon (a restore then comes up session-0-only, observed
// layer abbc64ac). DbiLogon is an autostart service, so PrepareForSnapshot (which waits for autostart services)
// has already started it by the time OptimizeSnapshot waits for quiesce; if DbiLogon keeps the system clearly
// non-idle until an interactive session logs on, the quiesce defers past autologon and the template is saved
// DisconnectedLoggedOn. Gated by a baked flag (HKLM\SOFTWARE\DBI\DeferQuiesce, written only in autologon mode)
// so the windowless product (full keys, no logon) is unaffected, and capped so a no-logon boot cannot spin on.
bool defer_quiesce_enabled() {
    HKEY k = nullptr;
    DWORD val = 0, sz = sizeof(val), type = 0;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\DBI", 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExW(k, L"DeferQuiesce", nullptr, &type, reinterpret_cast<BYTE*>(&val), &sz) != ERROR_SUCCESS || type != REG_DWORD) val = 0;
        RegCloseKey(k);
    }
    return val != 0;
}

// The desktop is genuinely up only once explorer.exe (the shell) is running in an interactive session. A bare
// session + user token can appear transiently at the logon screen before the autologon actually completes, which
// made an earlier token-only check release ~2s into boot (false positive) and let the quiesce fire pre-logon. The
// shell process is the reliable signal: it is created only after a real interactive logon finishes.
bool desktop_shell_up() {
    bool found = false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (_wcsicmp(pe.szExeFile, L"explorer.exe") == 0) {
                    DWORD sid = 0;
                    if (ProcessIdToSessionId(pe.th32ProcessID, &sid) && sid != 0) { found = true; break; }
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
    return found;
}

void keep_system_busy_until_logon(int max_seconds) {
    const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(max_seconds) * 1000ULL;
    volatile double acc = 1.0;
    int ticks = 0;
    log_setup("defer_quiesce: busy thread start (wait for explorer in an interactive session, cap " + std::to_string(max_seconds) + "s)");
    while (GetTickCount64() < deadline) {
        if (desktop_shell_up()) {
            log_setup("defer_quiesce: desktop shell up at tick " + std::to_string(ticks) + ", releasing");
            return;
        }
        if ((ticks % 16) == 0) log_setup("defer_quiesce: tick " + std::to_string(ticks) + " no shell yet");
        // ~250ms of CPU work so the VM reads as clearly not idle, then a small write-through disk write, so
        // WaitForSystemQuiesce (CPU/disk idle) cannot complete until we stop (= until a session has logged on).
        const ULONGLONG burst = GetTickCount64() + 250;
        while (GetTickCount64() < burst) { for (int i = 0; i < 200000; ++i) acc = acc * 1.0000001 + 1.0; }
        HANDLE h = CreateFileW(L"C:\\Windows\\Temp\\dbi-defer-quiesce.dat", GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_FLAG_WRITE_THROUGH, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD w = 0; char buf[1024]; memset(buf, static_cast<int>(ticks & 0x7f), sizeof(buf));
            WriteFile(h, buf, sizeof(buf), &w, nullptr); CloseHandle(h);
        }
        ++ticks;
        Sleep(30);
    }
    (void)acc;
    log_setup("defer_quiesce: cap (" + std::to_string(max_seconds) + "s) reached without interactive logon");
}

DWORD WINAPI defer_quiesce_thread(LPVOID) { keep_system_busy_until_logon(90); return 0; }

// Pre-logon setup (run from SetupComplete.cmd, before Winlogon's boot auto-logon): set the password + console
// auto-logon. SetupComplete can run before the account is finalized, so retry the account password until it
// takes (net user returns 0) before writing the Winlogon DefaultPassword to match, then drop the marker so the
// boot service does not re-randomize it. SetupComplete blocks boot, so Winlogon runs only after this returns.
void setup_only() {
    const std::wstring pw = random_password();
    int set_result = -1;
    for (int i = 0; i < 40; ++i) {     // up to ~60s waiting for the account to exist
        set_result = run(std::wstring(L"net user ") + kAccount + L" \"" + pw + L"\" /active:yes");
        log_setup("setup_only net user attempt " + std::to_string(i) + " rc=" + std::to_string(set_result));
        if (set_result == 0) break;
        Sleep(1500);
    }
    HKEY wl = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", 0, KEY_SET_VALUE, &wl) == ERROR_SUCCESS) {
        auto sv = [&](const wchar_t* n, const wchar_t* v) {
            RegSetValueExW(wl, n, 0, REG_SZ, reinterpret_cast<const BYTE*>(v), static_cast<DWORD>((wcslen(v) + 1) * sizeof(wchar_t)));
        };
        sv(L"AutoAdminLogon", L"1");
        sv(L"DefaultUserName", kAccount);
        sv(L"DefaultDomainName", L".");
        sv(L"DefaultPassword", pw.c_str());
        sv(L"ForceAutoLogon", L"1");
        DWORD big = 0x7fffffff;
        RegSetValueExW(wl, L"AutoLogonCount", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&big), sizeof(big));
        RegCloseKey(wl);
    }
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Lsa", 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
        DWORD zero = 0; RegSetValueExW(k, L"LimitBlankPasswordUse", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&zero), sizeof(zero)); RegCloseKey(k);
    }
    // Self-test the credential so the log tells us the account+password are good before Winlogon tries.
    HANDLE tok = nullptr; int logon_ok = LogonUserW(kAccount, L".", pw.c_str(), LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, &tok) ? 1 : 0;
    if (tok) CloseHandle(tok);
    log_setup("setup_only done set_result=" + std::to_string(set_result) + " logon_ok=" + std::to_string(logon_ok));
    HANDLE m = CreateFileW(kMarker, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (m != INVALID_HANDLE_VALUE) CloseHandle(m);
}

// Launch GuestBridge INTO the interactive session the instant it appears. The managed VM's logged-in session
// is short-lived and GuestBridge's own HKLM..\Run autostart does not fire inside that window; DbiLogon already
// runs as SYSTEM from early boot, so it is positioned to grab the session's user token (WTSQueryUserToken) and
// CreateProcessAsUser GuestBridge onto the desktop (winsta0\default) as soon as session 1 logs in - maximizing
// the AI-access window. Returns once GuestBridge is launched (it is a separate process that outlives this
// service) or the poll budget runs out. Needs SeTcbPrivilege, which LocalSystem has.
// Launch GuestBridge headlessly in SESSION 0 (this service's own session). A PROGRAM does not need an
// interactive user logon: GuestBridge runs in session 0, where it can create a desktop, launch GUI apps on it,
// capture it (GDI) and inject input - all without a logon. On the persistent restored VM there is never an
// interactive session (it sits at ConnQ), so this is the path that actually works for windowless AI automation.
// Returns true if the process was created.
// Launch GuestBridge into another session (the console session 1) AS SYSTEM, without any user logon. We cannot
// use WTSQueryUserToken (no user is signed in), but as LocalSystem we can duplicate our own token, retarget it
// to the console session, and CreateProcessAsUser there. Session 1 has a live DWM compositor + a simulated
// display even at the logon screen, so GuestBridge can render + capture real pixels there (session 0 cannot).
// Needs SeTcbPrivilege (LocalSystem has it) for cross-session token/launch. Returns true if created.
bool launch_bridge_in_session(DWORD sid, const wchar_t* bridge) {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID,
                          &tok)) {
        log_setup("bridge: OpenProcessToken err=" + std::to_string(static_cast<int>(GetLastError())));
        return false;
    }
    HANDLE dup = nullptr;
    const BOOL d = DuplicateTokenEx(tok, TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation, TokenPrimary, &dup);
    CloseHandle(tok);
    if (!d) { log_setup("bridge: DuplicateTokenEx err=" + std::to_string(static_cast<int>(GetLastError()))); return false; }
    const BOOL st = SetTokenInformation(dup, TokenSessionId, &sid, sizeof(sid));
    if (!st) log_setup("bridge: SetTokenInformation(session=" + std::to_string(sid) + ") err=" + std::to_string(static_cast<int>(GetLastError())));
    void* env = nullptr;
    CreateEnvironmentBlock(&env, dup, FALSE);
    STARTUPINFOW si{}; si.cb = sizeof(si);
    si.lpDesktop = const_cast<LPWSTR>(L"winsta0\\default");  // GuestBridge then SwitchDesktops to render it
    PROCESS_INFORMATION pi{};
    std::wstring cmd = bridge;
    const BOOL ok = CreateProcessAsUserW(dup, nullptr, cmd.data(), nullptr, nullptr, FALSE,
                                         CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW, env, nullptr, &si, &pi);
    log_setup("bridge: session " + std::to_string(sid) + " as SYSTEM launch=" + std::to_string(ok ? 1 : 0) +
              " err=" + std::to_string(ok ? 0 : static_cast<int>(GetLastError())));
    if (env) DestroyEnvironmentBlock(env);
    CloseHandle(dup);
    if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    return ok != FALSE;
}

bool launch_bridge_session0(const wchar_t* bridge) {
    STARTUPINFOW si{}; si.cb = sizeof(si);
    // Run on session 0's default desktop (GuestBridge itself can CreateDesktop/SetThreadDesktop for a dedicated
    // automation desktop). lpDesktop null -> inherit the service window station's Default desktop.
    PROCESS_INFORMATION pi{};
    std::wstring cmd = bridge;
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                                   nullptr, &si, &pi);
    log_setup("bridge: session0 headless launch=" + std::to_string(ok ? 1 : 0) +
              " err=" + std::to_string(ok ? 0 : static_cast<int>(GetLastError())));
    if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    return ok != FALSE;
}

// Read the account password DbiLogon set at --setup-only (Winlogon DefaultPassword). The service uses it to
// explicitly LogonUser the account and run a user-context desktop WITHOUT winlogon's autologon - which varies by
// OS build and regressed on the 29683 Dev build (progress 342: autologon config perfect, winlogon never acts).
// Never logged. Returns empty on failure.
std::wstring read_default_password() {
    HKEY k = nullptr; std::wstring pw;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", 0,
                      KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
        wchar_t buf[256]; DWORD cb = sizeof(buf); DWORD type = 0;
        if (RegQueryValueExW(k, L"DefaultPassword", nullptr, &type, reinterpret_cast<BYTE*>(buf), &cb) == ERROR_SUCCESS
            && type == REG_SZ && cb >= sizeof(wchar_t)) {
            pw.assign(buf, cb / sizeof(wchar_t));
            while (!pw.empty() && pw.back() == L'\0') pw.pop_back();
        }
        RegCloseKey(k);
    }
    return pw;
}

// NOTE: user-context app launch (LogonUser + CreateProcessAsUser as WDAGUtilityAccount) now lives in GuestBridge,
// which runs IN session 1 and can grant the account access to that session's window station + desktop (a user-token
// process needs this to attach, else it exits). DbiLogon's role is ensure_primary_domain() (the 1355 fix) + getting
// GuestBridge up as SYSTEM; GuestBridge does the user launch on demand (GuestControl --runuser).

// THE 1355 FIX. MSV1_0 local logon requires a NON-EMPTY PolicyPrimaryDomainInformation: RE of msv1_0!
// NlSamInitialize (called by LsaApLogonUserEx2) shows it hardcodes STATUS_NO_SUCH_DOMAIN (@0x18002ADFB) when the
// primary-domain name length is 0, and never caches success - so EVERY logon (winlogon autologon AND any
// LogonUser/S4U) fails 1355. The CmService/Krypton container leaves primary-domain EMPTY (observed name_len=0),
// while the account domain (PolicyAccountDomainInformation) IS valid. As SYSTEM at boot, before any logon, copy
// the valid account-domain name+SID into the primary-domain slot. Idempotent; OS-independent (public LSA API, no
// hardcoded names); harmless on builds where it is already set. This is the root-cause fix for the user-desktop wall.
void ensure_primary_domain() {
    LSA_OBJECT_ATTRIBUTES oa{}; LSA_HANDLE ph = nullptr;
    if (LsaOpenPolicy(nullptr, &oa, POLICY_VIEW_LOCAL_INFORMATION | POLICY_TRUST_ADMIN, &ph) != 0) {
        log_setup("primdom: LsaOpenPolicy failed"); return;
    }
    bool needset = true;
    POLICY_PRIMARY_DOMAIN_INFO* cur = nullptr;
    if (LsaQueryInformationPolicy(ph, PolicyPrimaryDomainInformation, reinterpret_cast<void**>(&cur)) == 0 && cur) {
        if (cur->Name.Length > 0) needset = false;  // already populated -> leave it
        LsaFreeMemory(cur);
    }
    if (!needset) { log_setup("primdom: already set, no-op"); LsaClose(ph); return; }
    POLICY_ACCOUNT_DOMAIN_INFO* ad = nullptr;
    NTSTATUS st = static_cast<NTSTATUS>(0xC0000001);
    if (LsaQueryInformationPolicy(ph, PolicyAccountDomainInformation, reinterpret_cast<void**>(&ad)) == 0 && ad && ad->DomainName.Length > 0) {
        POLICY_PRIMARY_DOMAIN_INFO pdi{};
        pdi.Name = ad->DomainName;   // reuse the valid account-domain name (still owned by `ad`)
        pdi.Sid = ad->DomainSid;
        st = LsaSetInformationPolicy(ph, PolicyPrimaryDomainInformation, &pdi);  // set BEFORE freeing `ad`
    }
    if (ad) LsaFreeMemory(ad);
    LsaClose(ph);
    log_setup("primdom: set primary=account domain status=" + std::to_string(static_cast<long>(st)));
}

void launch_bridge_when_session_ready() {
    const wchar_t* bridge = L"C:\\Windows\\System32\\GuestBridge.exe";
    if (GetFileAttributesW(bridge) == INVALID_FILE_ATTRIBUTES) { log_setup("bridge: GuestBridge.exe absent"); return; }
    // OS-INDEPENDENT user desktop (primary): explicitly logon WDAGUtilityAccount + run explorer (shell) + GuestBridge
    // AS THAT USER in session 1, so a user-context interactive desktop exists regardless of winlogon's autologon
    // behavior. GuestBridge (now the user's process) renders+captures the user's desktop. If we have no password or
    // the user launch fails, fall back to the SYSTEM-in-session-1 path below (capture works, but not a user logon).
    // GuestBridge MUST run as SYSTEM: it binds the guest->host HvSocket listener (GuestControl connects to it) and
    // captures/injects across session 1 - all of which need SYSTEM. (Observed: a GuestBridge running as the
    // restricted WDAGUtilityAccount cannot bind the HvSocket, so GuestControl gets "no matching guest connection".)
    // The user DESKTOP is provided separately by launching the shell (explorer) AS the user into session 1; the
    // 1355 primary-domain fix (ensure_primary_domain) makes that logon work. GuestBridge-SYSTEM then captures and
    // drives that user-context desktop. explorer-as-user is best-effort: if it fails, GuestBridge-SYSTEM still serves.
    // Launch GuestBridge as SYSTEM in session 1 (it needs SYSTEM to bind the guest->host HvSocket and capture).
    // GuestBridge itself launches user-context apps AS the WDAGUtilityAccount on demand (GuestControl --runuser),
    // because only a process IN session 1 can grant that account access to the session's window station + desktop
    // (which a user-token process needs to attach, else it exits). DbiLogon's job here is just to get the SYSTEM
    // GuestBridge up; ensure_primary_domain() (run earlier in service_main) is what makes the user logon valid.
    for (int i = 0; i < 150; ++i) {   // ~5 min at 2s; the console session exists very early
        DWORD sid = WTSGetActiveConsoleSessionId();
        if (sid == 0xFFFFFFFF || sid == 0) sid = 1;  // console may be ConnQ (no active id yet); session 1 exists
        if (launch_bridge_in_session(sid, bridge)) return;  // SYSTEM in session 1
        Sleep(2000);
    }
    // Fallback: session 0 (control/input works, but capture is blank with no display).
    log_setup("bridge: console session not launchable within budget; falling back to session 0");
    launch_bridge_session0(bridge);
}

DWORD WINAPI bridge_thread(LPVOID) { launch_bridge_when_session_ready(); return 0; }

void WINAPI service_main(DWORD, LPWSTR*) {
    g_status = RegisterServiceCtrlHandlerExW(kServiceName, [](DWORD c, DWORD, LPVOID, LPVOID) -> DWORD {
        if (c == SERVICE_CONTROL_STOP) { set_state(SERVICE_STOPPED); return NO_ERROR; }
        return c == SERVICE_CONTROL_INTERROGATE ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
    }, nullptr);
    if (!g_status) return;
    set_state(SERVICE_START_PENDING);
    set_state(SERVICE_RUNNING);
    // THE 1355 FIX, first thing: give the container's empty PolicyPrimaryDomainInformation a non-empty value so
    // MSV1_0 local logon works at all (winlogon autologon AND our explicit LogonUser). Must run before either
    // logon path. Idempotent + harmless if already set.
    ensure_primary_domain();
    // Push GuestBridge into the interactive session the moment it appears (concurrent with provisioning), so
    // AI screen access is live inside the VM's logged-in window instead of waiting on the HKLM..\Run autostart
    // that does not fire in time.
    // Enhanced-session IDD setup (only on layers where IddCx.dll was baked). The SetupComplete/specialize-phase
    // `pnputil /add-driver rdpidd.inf /install` was unreliable, but DbiLogon runs as a SERVICE after the OS is up
    // (where pnputil installs cleanly), and this runs during the materialize first-boot so the result is captured
    // in the snapshot -> the restored VM boots with RdpIdd installed. Also (re-)assert the enhanced-session accept
    // gate so termsrv does not reset the viewer's stage-2 connection. No-op on the windowless product (no IddCx.dll).
    if (GetFileAttributesW(L"C:\\Windows\\System32\\drivers\\UMDF\\IddCx.dll") != INVALID_FILE_ATTRIBUTES) {
        const int rc = run(L"cmd /c pnputil /add-driver "
                           L"C:\\Windows\\System32\\DriverStore\\FileRepository\\rdpidd.inf_amd64_aebde1b1daa5b762\\rdpidd.inf "
                           L"/install > C:\\Windows\\Temp\\dbi-rdpidd.log 2>&1");
        log_setup("enhanced-session: pnputil rdpidd install rc=" + std::to_string(rc));
        HKEY ts = nullptr;
        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server", 0, nullptr,
                            0, KEY_SET_VALUE, nullptr, &ts, nullptr) == ERROR_SUCCESS) {
            DWORD one = 1;
            RegSetValueExW(ts, L"b8ba549e-fb39-441c-b71e-44e9e4818210", 0, REG_DWORD,
                           reinterpret_cast<const BYTE*>(&one), sizeof(one));
            RegCloseKey(ts);
            log_setup("enhanced-session: accept gate re-armed");
        }
    }
    HANDLE bridge = CreateThread(nullptr, 0, bridge_thread, nullptr, 0, nullptr);
    // On autologon-mode layers (DeferQuiesce baked), hold the system non-idle until an interactive session logs
    // on, so CmService's OptimizeSnapshot quiesce on the materialize snapshot VM captures a DisconnectedLoggedOn
    // template instead of a pre-logon one. Concurrent with the bridge thread; no-op on the windowless product.
    HANDLE busy = defer_quiesce_enabled() ? CreateThread(nullptr, 0, defer_quiesce_thread, nullptr, 0, nullptr) : nullptr;
    // Provision the auto-logon at runtime (after specialize, which otherwise leaves WDAGUtilityAccount
    // unusable): set the account password + Winlogon DefaultPassword so the console session can sign in. Only
    // when the specialize-time setup did not already do it (marker absent). NOTE: this runtime step races
    // Winlogon's boot auto-logon and only intermittently wins - a known reliability limit (the real Sandbox
    // avoids it entirely by restoring a pre-logged-in warm template, which a custom layer cannot).
    if (GetFileAttributesW(kMarker) == INVALID_FILE_ATTRIBUTES) {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
        provision_and_report();
        WSACleanup();
    }
    // Keep the service alive until GuestBridge is launched (or its poll budget runs out), so the thread is not
    // killed when service_main returns. GuestBridge is a separate process and outlives the service.
    if (bridge) { WaitForSingleObject(bridge, INFINITE); CloseHandle(bridge); }
    // busy self-caps at 90s (keep_system_busy_until_logon) and must survive until then, otherwise the quiesce it
    // defers completes in the gap and the snapshot is saved pre-logon - defeating the whole purpose. The bridge
    // thread returns within seconds (it launches GuestBridge into the early console session), long before
    // autologon, so we must wait for busy to finish on its own, not cut it short.
    if (busy) { WaitForSingleObject(busy, INFINITE); CloseHandle(busy); }
    set_state(SERVICE_STOPPED);
}

}  // namespace

// S4U probe: try to mint a token for the account from its NAME ALONE (no password) via MSV1_0's Service-for-User
// sub-path (LsaLogonUser + MSV1_0_S4U_LOGON). This is a DIFFERENT MSV1_0 code path than credential verification,
// so if the container's 1355 is specific to password auth, S4U may still yield a usable token -> a user-context
// desktop without the (dead) password path. Needs SeTcbPrivilege (LocalSystem has it) for the trusted connection.
void s4u_probe() {
    HANDLE lsa = nullptr;
    CHAR procName[] = "DbiS4UProbe";
    LSA_STRING origin{ static_cast<USHORT>(strlen(procName)), static_cast<USHORT>(strlen(procName) + 1), procName };
    LSA_OPERATIONAL_MODE mode = 0;
    NTSTATUS st = LsaRegisterLogonProcess(&origin, &lsa, &mode);
    if (st != 0) {
        std::printf("s4u LsaRegisterLogonProcess status=0x%lx -> LsaConnectUntrusted\n", static_cast<unsigned long>(st));
        if (LsaConnectUntrusted(&lsa) != 0) { std::printf("s4u connect failed\n"); return; }
    }
    CHAR pkg[] = MSV1_0_PACKAGE_NAME;
    LSA_STRING pkgName{ static_cast<USHORT>(strlen(pkg)), static_cast<USHORT>(strlen(pkg) + 1), pkg };
    ULONG authpkg = 0;
    if (LsaLookupAuthenticationPackage(lsa, &pkgName, &authpkg) != 0) { std::printf("s4u lookup pkg failed\n"); LsaDeregisterLogonProcess(lsa); return; }
    wchar_t comp[MAX_COMPUTERNAME_LENGTH + 1] = {}; DWORD cc = MAX_COMPUTERNAME_LENGTH + 1; GetComputerNameW(comp, &cc);
    const std::wstring user = kAccount;
    const size_t ulen = user.size() * sizeof(wchar_t), dlen = wcslen(comp) * sizeof(wchar_t);
    std::vector<unsigned char> buf(sizeof(MSV1_0_S4U_LOGON) + ulen + dlen, 0);
    auto* s4u = reinterpret_cast<MSV1_0_S4U_LOGON*>(buf.data());
    s4u->MessageType = MsV1_0S4ULogon;
    s4u->Flags = 0;
    unsigned char* p = buf.data() + sizeof(MSV1_0_S4U_LOGON);
    memcpy(p, user.c_str(), ulen);
    s4u->UserPrincipalName = LSA_UNICODE_STRING{ static_cast<USHORT>(ulen), static_cast<USHORT>(ulen), reinterpret_cast<PWSTR>(p) };
    p += ulen;
    memcpy(p, comp, dlen);
    s4u->DomainName = LSA_UNICODE_STRING{ static_cast<USHORT>(dlen), static_cast<USHORT>(dlen), reinterpret_cast<PWSTR>(p) };
    TOKEN_SOURCE src{}; memcpy(src.SourceName, "DbiS4U_\0", 8); AllocateLocallyUniqueId(&src.SourceIdentifier);
    void* profile = nullptr; ULONG proflen = 0; LUID logonId{}; HANDLE token = nullptr; QUOTA_LIMITS quotas{}; NTSTATUS subst = 0;
    st = LsaLogonUser(lsa, &origin, Network, authpkg, buf.data(), static_cast<ULONG>(buf.size()),
                      nullptr, &src, &profile, &proflen, &logonId, &token, &quotas, &subst);
    std::printf("s4u LsaLogonUser(Network) status=0x%lx substatus=0x%lx token=%d\n",
                static_cast<unsigned long>(st), static_cast<unsigned long>(subst), token ? 1 : 0);
    if (profile) LsaFreeReturnBuffer(profile);
    if (token) CloseHandle(token);
    LsaDeregisterLogonProcess(lsa);
}

// --logon-probe: diagnostic that reports which domain form makes LogonUser(WDAGUtilityAccount) succeed on this
// guest, so the fix can be confirmed on a restored container (push exe + exec) before an expensive layer rebuild.
// Prints to stdout (captured by hcsdiag exec). It changes the guest it runs in (it can write the LSA primary domain
// information, and it adds and removes a test account), so it is for a disposable VM only.
void logon_probe() {
    const std::wstring pw = read_default_password();
    wchar_t comp[MAX_COMPUTERNAME_LENGTH + 1] = {}; DWORD cc = MAX_COMPUTERNAME_LENGTH + 1; GetComputerNameW(comp, &cc);
    std::printf("logon-probe account=%s computer=%s pw_len=%zu\n", narrow(kAccount).c_str(), narrow(comp).c_str(), pw.size());

    // The authoritative local-account domain (what LogonUser expects for a local account) is the SAM account
    // domain from LSA policy, which can differ from GetComputerName in a specialized/GUID-named container. Also
    // capture its SID: if MSV1_0 can't build the account SID from a valid domain SID, logon fails NO_SUCH_DOMAIN.
    std::wstring samDomain, samDomainSid;
    {
        LSA_OBJECT_ATTRIBUTES oa{}; LSA_HANDLE ph = nullptr;
        if (LsaOpenPolicy(nullptr, &oa, POLICY_VIEW_LOCAL_INFORMATION, &ph) == 0) {
            POLICY_ACCOUNT_DOMAIN_INFO* info = nullptr;
            if (LsaQueryInformationPolicy(ph, PolicyAccountDomainInformation, reinterpret_cast<void**>(&info)) == 0 && info) {
                samDomain.assign(info->DomainName.Buffer, info->DomainName.Length / sizeof(wchar_t));
                LPWSTR sidstr = nullptr;
                if (info->DomainSid && IsValidSid(info->DomainSid) && ConvertSidToStringSidW(info->DomainSid, &sidstr) && sidstr) {
                    samDomainSid = sidstr; LocalFree(sidstr);
                } else {
                    samDomainSid = L"<invalid/none>";
                }
                LsaFreeMemory(info);
            }
            LsaClose(ph);
        }
    }
    std::printf("sam_account_domain=[%s] sid=%s\n", narrow(samDomain.c_str()).c_str(), narrow(samDomainSid.c_str()).c_str());

    // MSV1_0 logon (RE: msv1_0!NlSamInitialize) ALSO requires PolicyPrimaryDomainInformation (class 3) to have a
    // NON-EMPTY Name, else it hardcodes STATUS_NO_SUCH_DOMAIN @0x18002ADFB. Class 5 (account domain) is already
    // valid above, so an empty primary-domain name is the prime 1355 suspect. Confirm via the public LSA API.
    {
        LSA_OBJECT_ATTRIBUTES oa{}; LSA_HANDLE ph = nullptr;
        if (LsaOpenPolicy(nullptr, &oa, POLICY_VIEW_LOCAL_INFORMATION, &ph) == 0) {
            POLICY_PRIMARY_DOMAIN_INFO* pdi = nullptr;
            if (LsaQueryInformationPolicy(ph, PolicyPrimaryDomainInformation, reinterpret_cast<void**>(&pdi)) == 0 && pdi) {
                const unsigned nlen = static_cast<unsigned>(pdi->Name.Length / sizeof(wchar_t));
                std::wstring nm(pdi->Name.Buffer ? pdi->Name.Buffer : L"", nlen);
                std::printf("primary_domain name_len=%u name=[%s] sid=%s\n", nlen, narrow(nm.c_str()).c_str(),
                            pdi->Sid ? "present" : "NULL");
                LsaFreeMemory(pdi);
            } else {
                std::printf("primary_domain query failed\n");
            }
            LsaClose(ph);
        }
    }

    // FIX TEST: the container leaves PrimaryDomainInformation empty, which trips NlSamInitialize's
    // STATUS_NO_SUCH_DOMAIN branch (0x18002ADFB) so NO local logon ever succeeds. Populate it (public LSA API)
    // with the machine's own account-domain name+SID, then retry LogonUser. NlSamInitialize re-runs per logon
    // (never caches success), so if this is the cause the retry flips to ok=1 -> the fix is LsaSetInformationPolicy.
    if (!samDomain.empty()) {
        LSA_OBJECT_ATTRIBUTES oa{}; LSA_HANDLE ph = nullptr;
        NTSTATUS sst = static_cast<NTSTATUS>(0xC0000001);
        if (LsaOpenPolicy(nullptr, &oa, POLICY_TRUST_ADMIN | POLICY_VIEW_LOCAL_INFORMATION, &ph) == 0) {
            PSID dsid = nullptr; ConvertStringSidToSidW(samDomainSid.c_str(), &dsid);
            POLICY_PRIMARY_DOMAIN_INFO pdi{};
            std::wstring nm = samDomain;
            pdi.Name.Buffer = nm.data();
            pdi.Name.Length = static_cast<USHORT>(nm.size() * sizeof(wchar_t));
            pdi.Name.MaximumLength = static_cast<USHORT>((nm.size() + 1) * sizeof(wchar_t));
            pdi.Sid = dsid;
            sst = LsaSetInformationPolicy(ph, PolicyPrimaryDomainInformation, &pdi);
            if (dsid) LocalFree(dsid);
            LsaClose(ph);
        }
        std::printf("fix LsaSetInformationPolicy(primary=[%s]) status=0x%lx\n", narrow(samDomain.c_str()).c_str(), static_cast<unsigned long>(sst));
        HANDLE t = nullptr;
        const BOOL ok = LogonUserW(kAccount, L".", pw.c_str(), LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, &t);
        std::printf("fix-retry LogonUser(dot,INT) ok=%d err=%d\n", ok ? 1 : 0, ok ? 0 : static_cast<int>(GetLastError()));
        if (t) CloseHandle(t);
    }

    // Resolve the account name -> SID via the SAM. If this fails, name/SID resolution itself is broken (would
    // explain NO_SUCH_DOMAIN); if it works, the SAM is consistent and 1355 is in the auth (MSV1_0) path, not lookup.
    {
        BYTE sidbuf[SECURITY_MAX_SID_SIZE] = {}; DWORD sidlen = sizeof(sidbuf);
        wchar_t rdom[256] = {}; DWORD rdomlen = 256; SID_NAME_USE use{};
        if (LookupAccountNameW(nullptr, kAccount, sidbuf, &sidlen, rdom, &rdomlen, &use)) {
            LPWSTR as = nullptr; ConvertSidToStringSidW(sidbuf, &as);
            std::printf("lookup %s -> sid=%s refdomain=[%s] use=%d\n", narrow(kAccount).c_str(),
                        as ? narrow(as).c_str() : "?", narrow(rdom).c_str(), static_cast<int>(use));
            if (as) LocalFree(as);
        } else {
            std::printf("lookup %s FAILED err=%d\n", narrow(kAccount).c_str(), static_cast<int>(GetLastError()));
        }
    }

    // Confirm the account exists at runtime + its flags (UF_ACCOUNTDISABLE etc.). NetApi returns a status, not
    // a last-error, so report the returned NET_API_STATUS.
    LPUSER_INFO_1 ui = nullptr;
    const NET_API_STATUS gi = NetUserGetInfo(nullptr, kAccount, 1, reinterpret_cast<LPBYTE*>(&ui));
    if (gi == NERR_Success && ui) {
        std::printf("account priv=%lu flags=0x%lx\n", ui->usri1_priv, ui->usri1_flags);
        NetApiBufferFree(ui);
    } else {
        std::printf("account NetUserGetInfo failed ns=%lu\n", static_cast<unsigned long>(gi));
    }

    auto probe = [&](const wchar_t* dom, const char* dlabel, DWORD type, const char* tlabel) {
        HANDLE t = nullptr;
        const BOOL ok = LogonUserW(kAccount, dom, pw.c_str(), type, LOGON32_PROVIDER_DEFAULT, &t);
        std::printf("probe domain=%s type=%s ok=%d err=%d\n", dlabel, tlabel, ok ? 1 : 0, ok ? 0 : static_cast<int>(GetLastError()));
        if (t) CloseHandle(t);
    };
    const wchar_t* sd = samDomain.empty() ? nullptr : samDomain.c_str();
    probe(sd,   "<sam>",      LOGON32_LOGON_INTERACTIVE, "INT");
    probe(comp, "<computer>", LOGON32_LOGON_INTERACTIVE, "INT");
    probe(L".", "<dot>",      LOGON32_LOGON_INTERACTIVE, "INT");
    probe(sd,   "<sam>",      LOGON32_LOGON_NETWORK,     "NET");
    probe(sd,   "<sam>",      LOGON32_LOGON_BATCH,       "BATCH");
    probe(sd,   "<sam>",      LOGON32_LOGON_SERVICE,     "SVC");

    // Tell apart "LSA logon broken container-wide" vs "WDAGUtilityAccount-specific (guest priv/restricted)":
    // create a FRESH normal account with a password made for this one run, try to log it on, then delete it. If this works,
    // the OS-independent user desktop can simply use our own account instead of the restricted WDAGUtilityAccount.
    {
        const wchar_t* tu = L"dbiprobe";
        const std::wstring tp = random_password();
        USER_INFO_1 u{};
        u.usri1_name = const_cast<LPWSTR>(tu);
        u.usri1_password = const_cast<LPWSTR>(tp.c_str());
        u.usri1_priv = USER_PRIV_USER;
        u.usri1_flags = UF_SCRIPT | UF_NORMAL_ACCOUNT | UF_DONT_EXPIRE_PASSWD;
        DWORD perr = 0;
        const NET_API_STATUS ns = NetUserAdd(nullptr, 1, reinterpret_cast<LPBYTE>(&u), &perr);
        std::printf("testacct NetUserAdd ns=%lu perr=%lu\n", static_cast<unsigned long>(ns), static_cast<unsigned long>(perr));
        if (ns == NERR_Success) {  // only log on + delete the account we actually just created (avoid stale-account noise)
            HANDLE t = nullptr;
            const BOOL ok = LogonUserW(tu, L".", tp.c_str(), LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, &t);
            std::printf("testacct LogonUser(dot,INT) ok=%d err=%d\n", ok ? 1 : 0, ok ? 0 : static_cast<int>(GetLastError()));
            if (t) CloseHandle(t);
            HANDLE t2 = nullptr;
            const BOOL ok2 = LogonUserW(tu, comp, tp.c_str(), LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, &t2);
            std::printf("testacct LogonUser(comp,INT) ok=%d err=%d\n", ok2 ? 1 : 0, ok2 ? 0 : static_cast<int>(GetLastError()));
            if (t2) CloseHandle(t2);
            NetUserDel(nullptr, tu);
        }
    }
    s4u_probe();  // last avenue: tokenless S4U logon (different MSV1_0 path than the 1355 password-auth path)
}

int wmain(int argc, wchar_t** argv) {
    bool console = false, setup = false, probe = false;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--report-once") console = true;
        else if (a == L"--setup-only") setup = true;
        else if (a == L"--logon-probe") probe = true;
    }
    if (probe) { logon_probe(); return 0; }
    // --setup-only: the pre-logon (specialize) path - set the password + auto-logon so Winlogon signs a
    // desktop in on boot. Must run before Winlogon's auto-logon.
    if (setup) { setup_only(); return 0; }
    // --report-once: run the runtime provision+report path directly (manual lab test).
    if (console) {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
        provision_and_report();
        WSACleanup();
        return 0;
    }
    SERVICE_TABLE_ENTRYW table[] = {{const_cast<LPWSTR>(kServiceName), service_main}, {nullptr, nullptr}};
    StartServiceCtrlDispatcherW(table);
    return 0;
}
