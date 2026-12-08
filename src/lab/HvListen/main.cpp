// HvListen: the L1 host side of the dbi guest<->host channel. It registers the beacon service id (so a
// plain Hyper-V guest may connect), listens on an AF_HYPERV socket, and prints every JSON line a guest
// sends. This is how a windowless DBI VM reports out with no viewer, WMI or mapped folder: the guest's
// HvBeacon connects to HV_GUID_PARENT on the service id and sends its session state, and this program on
// L1 reads it.
//
//   HvListen.exe [--register|--unregister] [--service GUID] [--seconds N] [--out FILE]
//
// --register writes the service under HKLM\...\Virtualization\GuestCommunicationServices; --unregister
// removes it. That registry is the gate for a PLAIN Hyper-V VM; an HCS guest (our DBI VM, Windows Sandbox)
// is instead gated by its document's HvSocketConfig.ServiceTable (H-16), so registering here may not be
// what lets our product guest connect - the channel run settles which mechanism applies (P2-GUI-04).
//
// Writing that key changes host state, so it is a lab (L1) action: the program refuses --register /
// --unregister unless it sees the lab marker C:\lab (DBI VMs put it there), and prints only. Build and
// --help work anywhere; nothing else here touches the host.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <hvsocket.h>
#include <Windows.h>
#include <objbase.h>
#include <string>
#include <cstdio>
#include <fstream>
#include "shared/hvbeacon_service.hpp"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "advapi32.lib")

namespace {

using dbi::kDbiBeaconService;

// The GUID is ASCII, so a byte-wise narrowing of StringFromGUID2's output is exact. Keeping everything on
// the byte stdio side (never wprintf) avoids mixing stream orientations, which would silently drop output.
std::string guid_str(const GUID& g) {
    wchar_t buf[64] = {};
    StringFromGUID2(g, buf, 64);
    std::string s;
    for (wchar_t wc : std::wstring(buf)) s += static_cast<char>(wc);
    return s;
}

std::wstring service_key_path(const GUID& service) {
    wchar_t braced[64] = {};
    StringFromGUID2(service, braced, 64);
    return L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Virtualization\\GuestCommunicationServices\\" + std::wstring(braced);
}

// L1 only: refuse to change host state unless the lab marker is present.
bool on_lab() { return GetFileAttributesW(L"C:\\lab") != INVALID_FILE_ATTRIBUTES; }

bool register_service(const GUID& service, std::string& err) {
    if (!on_lab()) { err = "not on L1 (no C:\\lab marker); refusing to change host state"; return false; }
    HKEY key = nullptr;
    LSTATUS s = RegCreateKeyExW(HKEY_LOCAL_MACHINE, service_key_path(service).c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
    if (s != ERROR_SUCCESS) { err = "RegCreateKeyExW=" + std::to_string(s); return false; }
    const wchar_t* name = L"dbi HvBeacon channel";
    RegSetValueExW(key, L"ElementName", 0, REG_SZ, reinterpret_cast<const BYTE*>(name),
                   static_cast<DWORD>((wcslen(name) + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return true;
}

bool unregister_service(const GUID& service, std::string& err) {
    if (!on_lab()) { err = "not on L1 (no C:\\lab marker); refusing to change host state"; return false; }
    LSTATUS s = RegDeleteKeyW(HKEY_LOCAL_MACHINE, service_key_path(service).c_str());
    if (s != ERROR_SUCCESS && s != ERROR_FILE_NOT_FOUND) { err = "RegDeleteKeyW=" + std::to_string(s); return false; }
    return true;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    GUID service = kDbiBeaconService;
    int seconds = 0;  // 0 = until Ctrl-C
    bool do_register = false, do_unregister = false;
    std::wstring out_file;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        auto next = [&]() -> std::wstring { return (i + 1 < argc) ? argv[++i] : L""; };
        if (a == L"--register") do_register = true;
        else if (a == L"--unregister") do_unregister = true;
        else if (a == L"--service") { GUID g{}; if (CLSIDFromString((L"{" + next() + L"}").c_str(), &g) == NOERROR) service = g; }
        else if (a == L"--seconds") seconds = _wtoi(next().c_str());
        else if (a == L"--out") out_file = next();
    }

    std::printf("service %s\n", guid_str(service).c_str());
    if (do_register || do_unregister) {
        std::string err;
        const bool ok = do_unregister ? unregister_service(service, err) : register_service(service, err);
        std::printf("%s: %s\n", do_unregister ? "unregister" : "register", ok ? "ok" : err.c_str());
        if (do_unregister) return ok ? 0 : 1;  // --unregister is a standalone maintenance action
    }

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { std::printf("WSAStartup failed\n"); return 1; }

    int rc = 0;
    SOCKET listener = socket(AF_HYPERV, SOCK_STREAM, HV_PROTOCOL_RAW);
    if (listener == INVALID_SOCKET) { std::printf("socket(AF_HYPERV) failed %d\n", WSAGetLastError()); WSACleanup(); return 1; }

    SOCKADDR_HV addr{};
    addr.Family = AF_HYPERV;
    addr.VmId = HV_GUID_WILDCARD;    // accept from any child VM
    addr.ServiceId = service;
    if (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        std::printf("bind failed %d\n", WSAGetLastError()); closesocket(listener); WSACleanup(); return 1;
    }
    if (listen(listener, 8) == SOCKET_ERROR) {
        std::printf("listen failed %d\n", WSAGetLastError()); closesocket(listener); WSACleanup(); return 1;
    }
    std::printf("listening on AF_HYPERV (wildcard VM); %s\n", seconds ? "timed" : "until Ctrl-C");
    std::fflush(stdout);

    std::ofstream file;
    if (!out_file.empty()) file.open(out_file, std::ios::app | std::ios::binary);

    const ULONGLONG deadline = seconds ? GetTickCount64() + static_cast<ULONGLONG>(seconds) * 1000ull : 0;
    int received = 0;
    while (true) {
        if (deadline) {
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) break;
            const DWORD ms = static_cast<DWORD>(deadline - now);
            timeval tv{static_cast<long>(ms / 1000), static_cast<long>((ms % 1000) * 1000)};
            fd_set fds; FD_ZERO(&fds); FD_SET(listener, &fds);
            if (select(0, &fds, nullptr, nullptr, &tv) <= 0) continue;
        }
        SOCKADDR_HV peer{}; int plen = sizeof(peer);
        SOCKET conn = accept(listener, reinterpret_cast<sockaddr*>(&peer), &plen);
        if (conn == INVALID_SOCKET) { if (deadline) continue; else break; }
        std::string msg;
        char buf[4096];
        int n;
        while ((n = recv(conn, buf, sizeof(buf), 0)) > 0) msg.append(buf, static_cast<size_t>(n));
        closesocket(conn);
        ++received;
        const std::string from = guid_str(peer.VmId);
        std::printf("[from VM %s] %s", from.c_str(), msg.c_str());
        if (!msg.empty() && msg.back() != '\n') std::printf("\n");
        std::fflush(stdout);
        if (file) { file << "[from " << from << "] " << msg; file.flush(); }
    }
    std::printf("=== done, %d reports received ===\n", received);
    rc = received > 0 ? 0 : 3;
    closesocket(listener);
    WSACleanup();
    return rc;
}
