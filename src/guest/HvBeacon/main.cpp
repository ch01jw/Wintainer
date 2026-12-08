// HvBeacon: a tiny guest-side agent that reports the guest's session state to the L1 host over an
// AF_HYPERV (Hyper-V socket) connection. It is the first headless channel out of a windowless DBI VM:
// baked into the layer and started at boot (as a SYSTEM service or a Run entry), it connects to the host
// (HV_GUID_PARENT) on a fixed service id and sends a JSON line, so the host learns - without any viewer,
// WMI or mapped folder - that the guest booted, whether an interactive session logged on (P4-02), and
// what build it is. It loops for a while so the host can watch the login happen.
//
//   HvBeacon.exe [--service GUID] [--seconds N] [--interval-ms N] [--tag TEXT]
//
// Dual mode: run as an auto-start SYSTEM service (its normal life, baked into the layer - it then reports
// from boot, before and across any interactive login) or directly at a console for testing. With
// --seconds <= 0 it reports until the service is stopped; that is how it is injected. Console subsystem,
// no window. Writes nothing to disk. Standalone (no dbi_core); it links only Winsock and the
// session/identity APIs that exist in every guest.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <hvsocket.h>
#include <Windows.h>
#include <objbase.h>
#include <wtsapi32.h>
#include <string>
#include <cstdio>
#include "shared/hvbeacon_service.hpp"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "wtsapi32.lib")

namespace {

using dbi::kDbiBeaconService;

std::string narrow(const wchar_t* w) {
    if (!w) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::string json_escape(const std::string& in) {
    std::string out;
    for (char c : in) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
            else out += c;
        }
    }
    return out;
}

const char* connect_state(WTS_CONNECTSTATE_CLASS s) {
    switch (s) {
    case WTSActive: return "active";
    case WTSConnected: return "connected";
    case WTSConnectQuery: return "connectquery";
    case WTSShadow: return "shadow";
    case WTSDisconnected: return "disconnected";
    case WTSIdle: return "idle";
    case WTSListen: return "listen";
    case WTSReset: return "reset";
    case WTSDown: return "down";
    case WTSInit: return "init";
    }
    return "unknown";
}

// One JSON object describing the current guest session state. This is what the host reads to decide
// whether the guest reached a logged-in interactive session (P4-02).
std::string session_report(const std::string& tag) {
    wchar_t host[256] = {}; DWORD hn = 256; GetComputerNameW(host, &hn);

    // OS build from the registry (CurrentBuildNumber + UBR), so the host can confirm which image booted.
    // Access-denied must not look like "booted an image with no build": record the failing call so the
    // host can tell a real absence from a query that could not run (matters for the P4-02 verdict).
    std::string build;
    std::string query_err;  // first failing query, empty when everything was answered
    HKEY k{};
    LSTATUS rs = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 0, KEY_READ, &k);
    if (rs == ERROR_SUCCESS) {
        wchar_t cb[64] = {}; DWORD cbsz = sizeof(cb), ubr = 0, ubrsz = sizeof(ubr), type = 0;
        RegQueryValueExW(k, L"CurrentBuildNumber", nullptr, &type, reinterpret_cast<BYTE*>(cb), &cbsz);
        RegQueryValueExW(k, L"UBR", nullptr, &type, reinterpret_cast<BYTE*>(&ubr), &ubrsz);
        build = narrow(cb) + "." + std::to_string(ubr);
        RegCloseKey(k);
    } else {
        query_err = "RegOpenKeyExW=" + std::to_string(rs);
    }

    std::string sessions = "[";
    std::string active_user, active_state;
    bool have_interactive = false;
    bool sessions_ok = false;
    PWTS_SESSION_INFOW info = nullptr; DWORD count = 0;
    if (WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &info, &count)) {
        sessions_ok = true;
        for (DWORD i = 0; i < count; ++i) {
            const DWORD sid = info[i].SessionId;
            LPWSTR user = nullptr; DWORD bytes = 0;
            std::string u;
            if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sid, WTSUserName, &user, &bytes) && user) {
                u = narrow(user); WTSFreeMemory(user);
            }
            const char* st = connect_state(info[i].State);
            if (i) sessions += ",";
            sessions += "{\"id\":" + std::to_string(sid) + ",\"state\":\"" + st + "\",\"user\":\"" + json_escape(u) + "\"}";
            // An interactive session that has a user and is active/connected is the login we look for.
            if (!u.empty() && (info[i].State == WTSActive || info[i].State == WTSConnected)) {
                have_interactive = true;
                if (active_user.empty()) { active_user = u; active_state = st; }
            }
        }
        WTSFreeMemory(info);
    } else if (query_err.empty()) {
        query_err = "WTSEnumerateSessionsW=" + std::to_string(GetLastError());
    }
    sessions += "]";

    std::string out = "{";
    out += "\"kind\":\"dbi.hvbeacon\"";
    out += ",\"tag\":\"" + json_escape(tag) + "\"";
    out += ",\"computer_name\":\"" + json_escape(narrow(host)) + "\"";
    out += ",\"os_build\":\"" + json_escape(build) + "\"";
    out += ",\"interactive_logon\":" + std::string(have_interactive ? "true" : "false");
    out += ",\"active_user\":\"" + json_escape(active_user) + "\"";
    out += ",\"active_state\":\"" + json_escape(active_state) + "\"";
    out += ",\"sessions_ok\":" + std::string(sessions_ok ? "true" : "false");
    out += ",\"query_err\":\"" + json_escape(query_err) + "\"";
    out += ",\"ticks\":" + std::to_string(GetTickCount64());
    out += ",\"sessions\":" + sessions;
    out += "}\n";
    return out;
}

// Connect to the host on the beacon service and send one report. Returns true on a successful send. The
// connect has a timeout (non-blocking + select): as a boot service the beacon must never hang on a host
// that is not listening - it should fail this report and try again next interval.
// Connect and send one report. out_err, when given, receives the connect-time WSA error so a probe can
// tell a VM that DENIES the service (WSAEACCES) from one that permits it but has no listener
// (WSAECONNREFUSED/timeout). Returns true only on a successful send.
bool send_once(const GUID& service, const GUID& target, const std::string& payload, int* out_err = nullptr,
               int connect_ms = 4000) {
    if (out_err) *out_err = 0;
    SOCKET s = socket(AF_HYPERV, SOCK_STREAM, HV_PROTOCOL_RAW);
    if (s == INVALID_SOCKET) { if (out_err) *out_err = WSAGetLastError(); return false; }
    SOCKADDR_HV addr{};
    addr.Family = AF_HYPERV;
    addr.VmId = target;              // HV_GUID_PARENT from a guest; HV_GUID_LOOPBACK for a same-host test
    addr.ServiceId = service;

    u_long nonblock = 1;
    ioctlsocket(s, FIONBIO, &nonblock);
    bool connected = false;
    if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
        connected = true;
    } else if (WSAGetLastError() == WSAEWOULDBLOCK) {
        fd_set wr; FD_ZERO(&wr); FD_SET(s, &wr);
        fd_set ex; FD_ZERO(&ex); FD_SET(s, &ex);
        timeval tv{connect_ms / 1000, (connect_ms % 1000) * 1000};
        if (select(0, nullptr, &wr, &ex, &tv) > 0 && FD_ISSET(s, &wr)) {
            connected = true;
        } else {
            int len = sizeof(int), e = 0;  // SO_ERROR holds the real reason a non-blocking connect failed
            getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&e), &len);
            if (out_err) *out_err = e ? e : WSAETIMEDOUT;
        }
    } else if (out_err) {
        *out_err = WSAGetLastError();
    }
    u_long block = 0;
    ioctlsocket(s, FIONBIO, &block);

    bool ok = false;
    if (connected) {
        const char* p = payload.c_str();
        int left = static_cast<int>(payload.size());
        ok = true;
        while (left > 0) {
            int n = send(s, p, left, 0);
            if (n <= 0) { ok = false; break; }
            p += n; left -= n;
        }
    }
    closesocket(s);
    return ok;
}

// The platform's own ServiceTable GUIDs seen in a Sandbox VM's HCS document (H-16). A probe connects to
// each from the guest to learn which ones THIS container VM's HvSocketConfig permits (WSAEACCES = denied).
struct NamedGuid { const char* name; GUID id; };
const NamedGuid kProbeServices[] = {
    {"dbi",      kDbiBeaconService},
    {"befcbc10", {0xbefcbc10,0x1381,0x45ab,{0x94,0x6e,0xb1,0xa1,0x2d,0x6b,0xce,0x94}}},
    {"7b3014c3", {0x7b3014c3,0x284a,0x40d4,{0xa9,0x7f,0x9d,0x23,0xa7,0x5c,0x6a,0x80}}},
    {"e97910d9", {0xe97910d9,0x55bb,0x455e,{0x91,0x70,0x11,0x4f,0xdf,0xce,0x76,0x3d}}},
    {"e5afd2e3", {0xe5afd2e3,0x9b98,0x4913,{0xb3,0x7c,0x09,0xde,0x98,0x77,0x29,0x40}}},
    {"a715ac94", {0xa715ac94,0xb745,0x4889,{0x9a,0x0f,0x77,0x2d,0x85,0xa3,0xcf,0xa4}}},
    {"f58797f6", {0xf58797f6,0xc9f3,0x4d63,{0x9b,0xd4,0xe5,0x2a,0xc0,0x20,0xe5,0x86}}},
    {"abd802e8", {0xabd802e8,0xffcc,0x40d2,{0xa5,0xf1,0xf0,0x4b,0x1d,0x12,0xcb,0xc8}}},
};

// Parsed config, shared by the console and service entry points. ServiceMain gets its arguments from
// StartService, not from the ImagePath, so the config is parsed once in wmain (from the ImagePath args)
// into these globals and both paths read them.
struct Config {
    GUID service = kDbiBeaconService;
    GUID target = HV_GUID_PARENT;  // the host partition; --loopback aims at this same partition for a test
    int seconds = 150;       // <=0 means run until stopped (the service default)
    int interval_ms = 5000;
    std::string tag;
    std::wstring log_path;   // optional guest-disk breadcrumb: proves the guest ran our code and what
                             // session it reached even when the HvSocket egress is blocked (diagnostic).
    bool probe = false;      // instead of reporting, test which ServiceTable GUIDs this VM permits.
};
Config g_cfg;
SERVICE_STATUS_HANDLE g_status = nullptr;
HANDLE g_stop_event = nullptr;
const wchar_t* kServiceName = L"DbiBeacon";

// Send reports every interval until the deadline (seconds>0) or the stop event fires (seconds<=0).
// Returns the number of reports that reached the host. Interruptible so a service stop is prompt.
int run_beacon(HANDLE stop_event) {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 0;
    const bool forever = g_cfg.seconds <= 0;
    const DWORD interval = g_cfg.interval_ms > 0 ? static_cast<DWORD>(g_cfg.interval_ms) : 1000;  // never a tight loop
    const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(g_cfg.seconds) * 1000ull;
    int sent = 0;
    for (;;) {
        // Probe mode: connect to every candidate service and record the error, so we learn which GUIDs
        // this container VM's HvSocketConfig permits (WSAEACCES=10013 denied; 10061/10060 permitted but
        // nothing listening). Writes one line per candidate to the breadcrumb, then waits like normal.
        if (g_cfg.probe) {
            std::string line = "probe t=" + std::to_string(GetTickCount64());
            for (const auto& c : kProbeServices) {
                int err = 0;
                const bool ok = send_once(c.id, g_cfg.target, "probe\n", &err);
                line += std::string(" ") + c.name + "=" + (ok ? "SENT" : std::to_string(err));
            }
            line += "\n";
            if (!g_cfg.log_path.empty()) {
                FILE* f = nullptr;
                if (_wfopen_s(&f, g_cfg.log_path.c_str(), L"ab") == 0 && f) { std::fprintf(f, "%s", line.c_str()); std::fclose(f); }
            }
            if (!forever && GetTickCount64() >= deadline) break;
            if (stop_event) { if (WaitForSingleObject(stop_event, interval) == WAIT_OBJECT_0) break; } else { Sleep(interval); }
            continue;
        }
        const std::string report = session_report(g_cfg.tag);
        int err = 0;
        const bool ok = send_once(g_cfg.service, g_cfg.target, report, &err);
        if (ok) ++sent;
        if (!g_cfg.log_path.empty()) {
            // Append the report plus whether it reached the host. A FILE* in append mode is written whole
            // each tick, so a reader (after the VM stops) sees progress even mid-run.
            FILE* f = nullptr;
            if (_wfopen_s(&f, g_cfg.log_path.c_str(), L"ab") == 0 && f) {
                std::fprintf(f, "sent=%d err=%d %s", ok ? 1 : 0, err, report.c_str());
                std::fclose(f);
            }
        }
        if (!forever && GetTickCount64() >= deadline) break;
        if (stop_event) {
            if (WaitForSingleObject(stop_event, interval) == WAIT_OBJECT_0) break;
        } else {
            Sleep(interval);
        }
    }
    WSACleanup();
    return sent;
}

void set_status(DWORD state, DWORD exit_code = 0) {
    SERVICE_STATUS s{};
    s.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    s.dwCurrentState = state;
    s.dwControlsAccepted = (state == SERVICE_RUNNING) ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    s.dwWin32ExitCode = exit_code;
    s.dwWaitHint = (state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING) ? 3000 : 0;
    if (g_status) SetServiceStatus(g_status, &s);
}

DWORD WINAPI service_ctrl(DWORD ctrl, DWORD, LPVOID, LPVOID) {
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
        set_status(SERVICE_STOP_PENDING);
        if (g_stop_event) SetEvent(g_stop_event);
        return NO_ERROR;
    }
    return (ctrl == SERVICE_CONTROL_INTERROGATE) ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
}

void WINAPI service_main(DWORD, LPWSTR*) {
    g_status = RegisterServiceCtrlHandlerExW(kServiceName, service_ctrl, nullptr);
    if (!g_status) return;
    set_status(SERVICE_START_PENDING);
    g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    set_status(SERVICE_RUNNING);
    run_beacon(g_stop_event);  // as a service, seconds<=0 keeps reporting until stopped
    if (g_stop_event) CloseHandle(g_stop_event);
    set_status(SERVICE_STOPPED);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        auto next = [&]() -> std::wstring { return (i + 1 < argc) ? argv[++i] : L""; };
        if (a == L"--service") { GUID g{}; if (CLSIDFromString((L"{" + next() + L"}").c_str(), &g) == NOERROR) g_cfg.service = g; }
        else if (a == L"--loopback") g_cfg.target = HV_GUID_LOOPBACK;  // connect to this same partition (L1 self-test)
        else if (a == L"--target-vmid") { GUID g{}; if (CLSIDFromString((L"{" + next() + L"}").c_str(), &g) == NOERROR) g_cfg.target = g; }  // host->guest connect test
        else if (a == L"--seconds") g_cfg.seconds = _wtoi(next().c_str());
        else if (a == L"--interval-ms") g_cfg.interval_ms = _wtoi(next().c_str());
        else if (a == L"--tag") g_cfg.tag = narrow(next().c_str());
        else if (a == L"--log") g_cfg.log_path = next();
        else if (a == L"--probe") g_cfg.probe = true;
    }

    // Dual mode. Baked into the layer, the SCM starts us and StartServiceCtrlDispatcher connects; run from
    // a console it fails with ERROR_FAILED_SERVICE_CONTROLLER_CONNECT and we run the loop directly. One
    // binary serves both so the same exe can be tested at a prompt and injected as an auto-start service.
    SERVICE_TABLE_ENTRYW table[] = {{const_cast<LPWSTR>(kServiceName), service_main}, {nullptr, nullptr}};
    if (StartServiceCtrlDispatcherW(table)) return 0;
    if (GetLastError() != ERROR_FAILED_SERVICE_CONTROLLER_CONNECT) return 1;

    const int sent = run_beacon(nullptr);
    return sent > 0 ? 0 : 2;  // 0: at least one report reached the host; 2: never connected
}
