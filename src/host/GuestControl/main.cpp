// GuestControl: the host side of the AI-access channel to a DBI VM's GuestBridge. It registers the service,
// listens on an AF_HYPERV socket, accepts the guest agent's connection, then runs the requested commands on
// that one connection and prints/saves the replies. It is the bridge an AI (or the MCP wrapper) uses to
// drive the windowless VM: screenshot, move/click, type.
//
//   GuestControl.exe [--service GUID] [--accept-timeout-ms N] [--interval-ms N] [--settle-ms N] [--register] <commands...>
// commands (run in order on the accepted connection):
//   --info                      -> prints the guest's {width,height,user}
//   --capture FILE              -> saves the guest's screenshot PNG to FILE
//   --click X Y [right]         -> clicks at (X,Y)
//   --move X Y                  -> moves the cursor to (X,Y)
//   --type TEXT                 -> types TEXT
//   --key VK [up]               -> presses virtual-key VK (down, or up)
//   --target HWND PID           -> the following --capture/--click/--type/--key act on that window only
//                                  (window_* guest commands: PrintWindow capture, posted messages; X Y are
//                                  window coordinates). An agent without window_* refuses them.
//   --epoch N                   -> the following screen --click/--move carry display epoch N; the guest
//                                  refuses them (display_changed) once the screen has changed (P2-GUI-05).
//                                  A screen --capture reports the frame's display_epoch (display_frame.hpp).
//   --frame W H                 -> after --target: the following window --click names the W x H window
//                                  capture its coordinates came from; refused (window_changed) once the
//                                  window is another size. A window --capture reports width/height.
//                                  Neither is sent to an agent that would ignore it (freshness_not_supported).
//   Agent protocol 3 (screen only; refused with agent_protocol_too_old by an older agent; --epoch applies):
//   --dblclick X Y              -> double click at (X,Y)
//   --scroll X Y N [h]          -> wheel N detents at (X,Y), positive up (or right with h), |N| <= 30
//   --drag X1 Y1 X2 Y2 [right]  -> press at (X1,Y1), travel, release at (X2,Y2)
//   --keys CHORD                -> keys pressed together, e.g. ctrl+c, ctrl+shift+esc, win+r, alt+f4
//                                  (names, letters, digits, f1-f24 or 2-3 digit codes; Win+L is refused)
//   --clip-set TEXT / --clip-get -> set or read the VM's clipboard text (never the host's)
//   --network                   -> start the 127.0.0.1 relay to the host egress proxy and point the VM's proxy
//                                  settings at it (network mode "proxy"; the broker sends it only for such a VM)
//   --mount SHARE NAME          -> show an attached share (workspace share id) as C:\Users\Public\Desktop\NAME
//   --mount-file SHARE NAME FILE -> show the file FILE of that share as C:\Users\Public\Desktop\NAME
//   --stream                    -> live mode (stage-2, must be the only command): hold the connection and keep
//                                  capturing; read input lines on stdin (click/move/type/key/quit) and write
//                                  framed PNGs on stdout ("FRM1" + uint32 LE len + bytes). --interval-ms paces it.
//
// A viewer window (WindowsSandboxClient) is for a human to watch; this is for an AI to act. Both can run at
// once. Standalone; links Winsock.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <hvsocket.h>
#include <Windows.h>
#include <objbase.h>
#include <io.h>
#include <fcntl.h>
#include <string>
#include <vector>
#include <deque>
#include <mutex>
#include <atomic>
#include <thread>
#include <chrono>
#include <iostream>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <fstream>
#include "shared/hvbeacon_service.hpp"
#include "prep_report.hpp"
#include "commands.hpp"
#include "display_frame.hpp"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")

namespace {
using dbi::kDbiBeaconService;

bool on_lab() { return GetFileAttributesW(L"C:\\lab") != INVALID_FILE_ATTRIBUTES; }

void register_service(const GUID& service) {
    if (!on_lab()) return;  // changing the host service table is an L1 action
    wchar_t braced[64] = {}; StringFromGUID2(service, braced, 64);
    const std::wstring path = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Virtualization\\GuestCommunicationServices\\" + std::wstring(braced);
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        const wchar_t* n = L"dbi GuestBridge";
        RegSetValueExW(k, L"ElementName", 0, REG_SZ, reinterpret_cast<const BYTE*>(n), static_cast<DWORD>((wcslen(n) + 1) * sizeof(wchar_t)));
        RegCloseKey(k);
    }
}

bool send_all(SOCKET s, const void* d, size_t n) {
    const char* p = static_cast<const char*>(d);
    while (n) { int k = send(s, p, static_cast<int>(n), 0); if (k <= 0) return false; p += k; n -= static_cast<size_t>(k); }
    return true;
}
bool recv_all(SOCKET s, void* d, size_t n) {
    char* p = static_cast<char*>(d);
    while (n) { int k = recv(s, p, static_cast<int>(n), 0); if (k <= 0) return false; p += k; n -= static_cast<size_t>(k); }
    return true;
}
// send one JSON command line, read the length-prefixed reply into out. Returns false on socket failure.
bool exchange(SOCKET s, const std::string& json, std::vector<unsigned char>& out) {
    std::string line = json + "\n";
    if (!send_all(s, line.data(), line.size())) return false;
    uint32_t len = 0;
    if (!recv_all(s, &len, 4)) return false;
    // A prep JSON line on this shared service is not an agent frame; never print it
    // as a reply or allocate its first four bytes as a multi-gigabyte length.
    if (len > 32u * 1024u * 1024u) return false;
    out.resize(len);
    return len == 0 ? true : recv_all(s, out.data(), len);
}
std::string jstr(const std::vector<unsigned char>& v) { return std::string(v.begin(), v.end()); }

std::string narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n ? n - 1 : 0, '\0');
    if (n) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}
// Text an operand sends to the guest: UTF-8 of valid UTF-16 only (an unpaired surrogate is refused, not
// turned into U+FFFD). False for invalid text.
bool text_operand(const std::wstring& w, std::string& out) {
    out.clear();
    if (w.empty()) return true;
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return false;
    out.resize(static_cast<size_t>(n));
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr) == n;
}
using dbi::guest_control::json_escape;

// --- live stream mode (stage-2): hold ONE connection and keep capturing, applying any queued input ---
// The server feeds newline-delimited input lines on stdin and reads framed PNGs on stdout. This reuses the
// exact capture/click/move/type/key exchanges the one-shot commands use, so GuestBridge is unchanged.
//
// stdin  (one per line):  "click X Y [right]" | "move X Y" | "type <text...>" | "key VK" | "quit"
// stdout (per frame):     "FRM1" (4 bytes) + uint32 LE length + <length> PNG bytes
std::string next_token(const std::string& s, size_t& p) {
    while (p < s.size() && s[p] == ' ') ++p;
    size_t q = p; while (q < s.size() && s[q] != ' ') ++q;
    std::string t = s.substr(p, q - p); p = q; return t;
}
// Apply one input line over the live connection. Returns false only on socket failure (ends the stream).
bool stream_apply_input(SOCKET s, const std::string& line) {
    size_t sp = line.find(' ');
    const std::string verb = (sp == std::string::npos) ? line : line.substr(0, sp);
    const std::string rest = (sp == std::string::npos) ? std::string() : line.substr(sp + 1);
    std::vector<unsigned char> reply;
    if (verb == "click") {
        size_t p = 0; const long x = std::atol(next_token(rest, p).c_str()); const long y = std::atol(next_token(rest, p).c_str());
        const bool right = (next_token(rest, p) == "right");
        return exchange(s, "{\"cmd\":\"click\",\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) + ",\"button\":\"" + (right ? "right" : "left") + "\"}", reply);
    }
    if (verb == "move") {
        size_t p = 0; const long x = std::atol(next_token(rest, p).c_str()); const long y = std::atol(next_token(rest, p).c_str());
        return exchange(s, "{\"cmd\":\"move\",\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) + "}", reply);
    }
    if (verb == "type") {
        return exchange(s, "{\"cmd\":\"type\",\"text\":\"" + json_escape(rest) + "\"}", reply);
    }
    if (verb == "key") {
        size_t p = 0; const long vk = std::atol(next_token(rest, p).c_str());
        if (vk < 0 || vk > 255) return true;  // ignore out-of-range; keep streaming
        if (!exchange(s, "{\"cmd\":\"key\",\"vk\":" + std::to_string(vk) + ",\"down\":true}", reply)) return false;
        return exchange(s, "{\"cmd\":\"key\",\"vk\":" + std::to_string(vk) + ",\"down\":false}", reply);
    }
    return true;  // unknown verb: ignore
}
struct StreamState { std::deque<std::string> inq; std::mutex m; std::atomic<bool> done{false}; };
int run_stream(SOCKET conn, int interval_ms, int settle_ms) {
    _setmode(_fileno(stdout), _O_BINARY);  // PNG bytes must pass through untranslated
    const std::string cap_cmd = "{\"cmd\":\"capturefast\",\"settle\":" + std::to_string(settle_ms) + "}";
    // Heap-allocated + intentionally leaked: the detached stdin reader may still reference it at process exit.
    StreamState* st = new StreamState();
    std::thread([st] {
        std::string line;
        while (std::getline(std::cin, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line == "quit") break;
            if (line.empty()) continue;
            { std::lock_guard<std::mutex> lk(st->m); st->inq.push_back(line); }
        }
        st->done = true;  // stdin closed (server gone) -> stop streaming
    }).detach();

    const auto frame_interval = std::chrono::milliseconds(interval_ms);
    bool sock_fail = false;   // did the loop end because the guest connection died (vs a clean stdin close)?
    while (!st->done) {
        const auto t0 = std::chrono::steady_clock::now();
        bool input_fail = false;
        for (;;) {  // apply all queued input before the next capture, so a click shows in the very next frame
            std::string line;
            { std::lock_guard<std::mutex> lk(st->m); if (st->inq.empty()) break; line = st->inq.front(); st->inq.pop_front(); }
            if (!stream_apply_input(conn, line)) { input_fail = true; break; }
        }
        if (input_fail) { sock_fail = true; break; }
        if (st->done) break;
        std::vector<unsigned char> frame;
        // capturefast re-grabs the already-established window with only a short `settle` paint wait (not 700ms;
        // the guest falls back to a full capture on the first frame), which is what makes the live stream smooth.
        if (!exchange(conn, cap_cmd, frame)) { sock_fail = true; break; }
        if (frame.size() > 8 && frame[0] == 0x89 && frame[1] == 'P') {  // only forward real PNG frames
            const char magic[4] = {'F', 'R', 'M', '1'};
            const uint32_t len = static_cast<uint32_t>(frame.size());
            std::fwrite(magic, 1, 4, stdout);
            std::fwrite(&len, sizeof(len), 1, stdout);
            std::fwrite(frame.data(), 1, frame.size(), stdout);
            std::fflush(stdout);
        }
        if (interval_ms > 0) {
            const auto elapsed = std::chrono::steady_clock::now() - t0;
            if (elapsed < frame_interval) std::this_thread::sleep_for(frame_interval - elapsed);
        }
    }
    closesocket(conn);
    WSACleanup();
    // The detached stdin reader may still be parked in std::getline. End the process now WITHOUT running static
    // destructors -- tearing down std::cin/std::cout under that still-blocked thread would be exit-time UB. The
    // exit code distinguishes a guest-socket failure (1) from a clean stdin close / "quit" (0).
    std::_Exit(sock_fail ? 1 : 0);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    GUID service = kDbiBeaconService;
    const GUID empty_guid{};
    int accept_timeout_ms = 60000;
    int stream_interval_ms = 120;           // --stream pacing (min ms between frames; 0 = as fast as capture allows)
    int stream_settle_ms = 80;              // --stream per-frame repaint wait in the guest (capturefast settle)
    bool do_register = false;
    bool wait_prep = false;                 // receive the DbiLogon prep report instead of running commands
    GUID target_vmid{}; bool have_vmid = false;  // only accept the connection from THIS VM (multi-instance)
    bool show_peer = false;                       // print the connecting VM's HvSocket VmId (to learn ids)
    // collect commands (parsed after we connect)
    std::vector<std::wstring> args(argv + 1, argv + argc);
    size_t command_start = 0;
    for (size_t i = 0; i < args.size(); ++i) {
        // Connection options form a prefix. Command operands such as --type "--vmid"
        // are data and must not be reinterpreted as connection options.
        const std::wstring& option = args[i];
        if (dbi::guest_control::is_command(option)) break;
        if (args[i] == L"--service" && i + 1 < args.size()) {
            std::wstring raw = args[++i];
            if (!raw.empty() && raw.front() != L'{') raw = L"{" + raw + L"}";
            if (CLSIDFromString(raw.c_str(), &service) != NOERROR || IsEqualGUID(service, empty_guid)) {
                std::printf("{\"error\":\"invalid service id\"}\n"); return 2;
            }
        }
        else if (args[i] == L"--accept-timeout-ms" && i + 1 < args.size()) {
            try {
                const auto& raw = args[++i]; size_t pos = 0; const long n = std::stol(raw, &pos);
                if (pos != raw.size() || n < 1 || n > 3600000) throw std::invalid_argument("timeout");
                accept_timeout_ms = static_cast<int>(n);
            } catch (const std::exception&) { std::printf("{\"error\":\"invalid accept timeout\"}\n"); return 2; }
        }
        else if (args[i] == L"--interval-ms" && i + 1 < args.size()) {
            try {
                const auto& raw = args[++i]; size_t pos = 0; const long n = std::stol(raw, &pos);
                if (pos != raw.size() || n < 0 || n > 2000) throw std::invalid_argument("interval");
                stream_interval_ms = static_cast<int>(n);
            } catch (const std::exception&) { std::printf("{\"error\":\"invalid stream interval\"}\n"); return 2; }
        }
        else if (args[i] == L"--settle-ms" && i + 1 < args.size()) {
            try {
                const auto& raw = args[++i]; size_t pos = 0; const long n = std::stol(raw, &pos);
                if (pos != raw.size() || n < 0 || n > 2000) throw std::invalid_argument("settle");
                stream_settle_ms = static_cast<int>(n);
            } catch (const std::exception&) { std::printf("{\"error\":\"invalid stream settle\"}\n"); return 2; }
        }
        else if (args[i] == L"--register") do_register = true;
        else if (args[i] == L"--wait-prep") wait_prep = true;
        else if (args[i] == L"--vmid" && i + 1 < args.size()) {
            std::wstring raw = args[++i];
            if (!raw.empty() && raw.front() != L'{') raw = L"{" + raw + L"}";
            if (have_vmid || CLSIDFromString(raw.c_str(), &target_vmid) != NOERROR || IsEqualGUID(target_vmid, empty_guid)) {
                std::printf("{\"error\":\"invalid or repeated VM id\"}\n"); return 2;
            }
            have_vmid = true;
        }
        else if (args[i] == L"--show-peer") show_peer = true;
        else { std::printf("{\"error\":\"unsupported connection option; credential config writing is disabled\"}\n"); return 2; }
        command_start = i + 1;
    }
    args.erase(args.begin(), args.begin() + static_cast<std::ptrdiff_t>(command_start));
    if (!dbi::guest_control::valid_commands(args) || (wait_prep && !args.empty())) {
        std::printf("{\"error\":\"invalid command syntax; put connection options before commands\"}\n"); return 2;
    }
    // --stream is a terminal mode; reject a mixed invocation up front (before binding/accepting a guest socket,
    // so a bad call does not consume a guest connection). valid_commands accepts the mixed form by design.
    {
        bool has_stream = false; for (const auto& a : args) if (a == L"--stream") has_stream = true;
        if (has_stream && args.size() != 1) { std::printf("{\"error\":\"--stream must be the only command\"}\n"); return 2; }
    }

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { std::printf("{\"error\":\"WSAStartup\"}\n"); return 1; }
    if (do_register) register_service(service);

    SOCKET listener = socket(AF_HYPERV, SOCK_STREAM, HV_PROTOCOL_RAW);
    if (listener == INVALID_SOCKET) { std::printf("{\"error\":\"socket %d\"}\n", WSAGetLastError()); return 1; }
    SOCKADDR_HV addr{};
    // Bind the intended partition, not a wildcard listener that consumes and
    // closes another environment's GuestBridge connection.
    addr.Family = AF_HYPERV; addr.VmId = have_vmid ? target_vmid : HV_GUID_WILDCARD; addr.ServiceId = service;
    if (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) { std::printf("{\"error\":\"bind %d\"}\n", WSAGetLastError()); return 1; }
    if (listen(listener, 4) == SOCKET_ERROR) { std::printf("{\"error\":\"listen %d\"}\n", WSAGetLastError()); return 1; }

    // wait for the guest agent to connect (it connects out on boot and retries). With --vmid, keep accepting
    // until the connection comes from THAT specific VM (so N concurrent instances can be driven independently);
    // The peer check remains defense in depth after the partition-specific bind.
    SOCKADDR_HV peer{}; int plen = sizeof(peer);
    SOCKET conn = INVALID_SOCKET;
    const DWORD deadline = GetTickCount() + static_cast<DWORD>(accept_timeout_ms);
    for (;;) {
        long remain = static_cast<long>(deadline - GetTickCount());
        if (remain <= 0) { std::printf("{\"error\":\"no%s guest connection within timeout\"}\n", have_vmid ? " matching" : ""); closesocket(listener); WSACleanup(); return 2; }
        fd_set fds; FD_ZERO(&fds); FD_SET(listener, &fds);
        timeval tv{remain / 1000, (remain % 1000) * 1000};
        if (select(0, &fds, nullptr, nullptr, &tv) <= 0) { std::printf("{\"error\":\"no%s guest connection within timeout\"}\n", have_vmid ? " matching" : ""); closesocket(listener); WSACleanup(); return 2; }
        plen = sizeof(peer);
        SOCKET c = accept(listener, reinterpret_cast<sockaddr*>(&peer), &plen);
        if (c == INVALID_SOCKET) { std::printf("{\"error\":\"accept %d\"}\n", WSAGetLastError()); closesocket(listener); WSACleanup(); return 1; }
        if (show_peer) { wchar_t g[64] = {}; StringFromGUID2(peer.VmId, g, 64); std::printf("{\"peer_vmid\":\"%s\"}\n", narrow(g).c_str()); }
        if (have_vmid && !IsEqualGUID(peer.VmId, target_vmid)) { closesocket(c); continue; }  // not our VM; wait for the next
        conn = c; break;
    }
    closesocket(listener);
    const DWORD io_timeout = 30000;
    if (setsockopt(conn, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&io_timeout), sizeof(io_timeout)) == SOCKET_ERROR ||
        setsockopt(conn, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&io_timeout), sizeof(io_timeout)) == SOCKET_ERROR) {
        std::printf("{\"error\":\"socket timeout configuration failed\"}\n");
        closesocket(conn); WSACleanup(); return 1;
    }

    if (wait_prep) {
        // The DbiLogon prep agent sends one newline-terminated JSON line (not length-prefixed).
        std::string line; char ch; int rc = 0;
        const ULONGLONG prep_deadline = GetTickCount64() + io_timeout;
        for (;;) {
            const auto now = GetTickCount64();
            if (now >= prep_deadline || line.size() >= 65536) { rc = 1; break; }
            const DWORD remaining = static_cast<DWORD>(prep_deadline - now);
            if (setsockopt(conn, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&remaining), sizeof(remaining)) == SOCKET_ERROR ||
                recv(conn, &ch, 1, 0) != 1) { rc = 1; break; }
            if (ch == '\n') break;
            line += ch;
        }
        closesocket(conn);
        if (rc == 0) {
            try { std::printf("%s\n", dbi::guest_control::prep_summary(line).dump().c_str()); }
            catch (const std::exception&) { std::printf("{\"error\":\"invalid prep report\"}\n"); rc = 3; }
        }
        if (!line.empty()) SecureZeroMemory(line.data(), line.size());
        WSACleanup();
        return rc;
    }

    // Live stream is a terminal mode: hold this connection and stream frames until stdin closes (server gone).
    bool want_stream = false;
    for (const auto& a : args) if (a == L"--stream") want_stream = true;
    if (want_stream) {
        if (args.size() != 1) { std::printf("{\"error\":\"--stream must be the only command\"}\n"); closesocket(conn); WSACleanup(); return 2; }
        return run_stream(conn, stream_interval_ms, stream_settle_ms);
    }

    int rc = 0;
    // Set by --target (already validated as unsigned decimals): the JSON fields naming the window, and the
    // verb prefix that selects the guest's window_* commands for the capture/click/type/key that follow.
    std::string target, verb;
    // Set by --epoch / --frame (validated): the freshness fields the following screen click/move or
    // window click carry (P2-GUI-05).
    std::string epoch, frame;
    // Such a click goes only to an agent that enforces the field (protocol 2, display_frame.hpp): an
    // older agent would ignore it and act on stale coordinates. 1 yes, 0 no, -1 connection lost.
    // Protocol 3 input (click count, wheel, drag, chords, clipboard) goes only to an agent naming 3:
    // an older one would ignore a click count and refuse the rest.
    dbi::guest_control::ProtocolGate gate;
    const auto agent_at_least = [&](int64_t minimum) -> int {
        return gate.at_least(minimum, [&](const std::string& request, std::vector<unsigned char>& out) { return exchange(conn, request, out); });
    };
    const auto enforces_freshness = [&]() -> int { return agent_at_least(2); };
    // A text operand as a JSON string body: valid UTF-16 only, every control character escaped.
    const auto guest_text = [](const std::wstring& operand, std::string& escaped) -> bool {
        std::string raw;
        if (!text_operand(operand, raw)) {
            std::printf("{\"ok\":false,\"error\":\"invalid_text\",\"task_completed\":false}\n");
            return false;
        }
        escaped = json_escape(raw);
        return true;
    };
    // The agent reads at most max_agent_request bytes per request: a longer one is refused before sending.
    const auto fits = [](const std::string& request) -> bool {
        if (request.size() <= dbi::guest_control::max_agent_request) return true;
        std::printf("{\"ok\":false,\"error\":\"request_too_large\",\"task_completed\":false}\n");
        return false;
    };
    // run the commands in order on this connection
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        std::vector<unsigned char> reply;
        auto num = [&](size_t idx) -> long { return (idx < args.size()) ? _wtol(args[idx].c_str()) : 0; };
        if (a == L"--epoch" && i + 1 < args.size()) {
            epoch = dbi::guest_control::epoch_field(args[++i]);
            if (epoch.empty()) { std::printf("{\"error\":\"invalid epoch\"}\n"); rc = 2; break; }
            continue;
        }
        if (a == L"--frame" && i + 2 < args.size()) {
            frame = dbi::guest_control::frame_fields(args[i + 1], args[i + 2]);
            if (frame.empty()) { std::printf("{\"error\":\"invalid frame size\"}\n"); rc = 2; break; }
            i += 2;
            continue;
        }
        if (a == L"--target" && i + 2 < args.size()) {
            target = dbi::guest_control::target_fields(args[i + 1], args[i + 2]);
            if (target.empty()) { std::printf("{\"error\":\"invalid target\"}\n"); rc = 2; break; }
            verb = "window_";
            i += 2;
            continue;
        }
        if (a == L"--info") {
            if (!exchange(conn, "{\"cmd\":\"info\"}", reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (a == L"--win") {
            if (!exchange(conn, "{\"cmd\":\"win\"}", reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (a == L"--viewer-credential") {
            // The reply is the credential itself (account + one-time password): stdout only,
            // for the broker that asked; never echoed or saved here. A following "console"
            // asks for the console account (WDAGUtilityAccount) instead of DbiViewer.
            const bool console = i + 1 < args.size() && args[i + 1] == L"console";
            if (console) ++i;
            if (!exchange(conn, console ? "{\"cmd\":\"viewer_credential\",\"account\":\"console\"}" : "{\"cmd\":\"viewer_credential\"}", reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (a == L"--viewer-logoff") {
            if (!exchange(conn, "{\"cmd\":\"viewer_logoff\"}", reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (a == L"--console-logoff") {
            // The console account's session logged off (D-20261104-04); asked again until "gone".
            if (!exchange(conn, "{\"cmd\":\"console_logoff\"}", reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (a == L"--console-logon") {
            // The console account's own autologon (D-20261105-03 (b)); asked again while in_progress.
            // "accept-unverified": the caller takes a Windows part the guest has no analyzed row for (D-20261129-01).
            const bool accept = i + 1 < args.size() && args[i + 1] == L"accept-unverified";
            if (accept) ++i;
            if (!exchange(conn, accept ? "{\"cmd\":\"console_logon\",\"accept_unverified_part\":true}" : "{\"cmd\":\"console_logon\"}", reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (a == L"--viewer-detach") {
            if (!exchange(conn, "{\"cmd\":\"viewer_detach\"}", reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (a == L"--diag") {
            if (!exchange(conn, "{\"cmd\":\"diag\"}", reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (a == L"--inputtest") {
            if (!exchange(conn, "{\"cmd\":\"inputtest\"}", reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (a == L"--display") {
            if (!exchange(conn, "{\"cmd\":\"display\"}", reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (a == L"--setres" && i + 2 < args.size()) {
            const long w = num(i + 1), h = num(i + 2); i += 2;
            std::string cmd = "{\"cmd\":\"setres\",\"w\":" + std::to_string(w) + ",\"h\":" + std::to_string(h) + "}";
            if (!exchange(conn, cmd, reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if ((a == L"--run" || a == L"--runuser") && i + 1 < args.size()) {
            std::string exe;
            if (!guest_text(args[++i], exe)) { rc = 2; break; }
            const std::string cmd = std::string("{\"cmd\":\"") + (a == L"--run" ? "run" : "runuser") + "\",\"exe\":\"" + exe + "\"}";
            if (!fits(cmd)) { rc = 2; break; }
            if (!exchange(conn, cmd, reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (a == L"--request" && i + 1 < args.size()) {
            // The broker checked the request (runtime/workspace.cpp validate_action). It is parsed and written
            // again here, so what goes to the guest is one line of JSON naming a job command and nothing else.
            std::string raw, cmd;
            if (!text_operand(args[++i], raw)) {
                std::printf("{\"ok\":false,\"error\":\"invalid_text\",\"task_completed\":false}\n");
                rc = 2; break;
            }
            try {
                const auto parsed = nlohmann::json::parse(raw);
                if (!parsed.is_object() || !parsed.contains("cmd") || !parsed["cmd"].is_string() ||
                    !dbi::guest_control::job_command(parsed["cmd"].get<std::string>())) throw std::invalid_argument("request");
                cmd = parsed.dump();
            } catch (const std::exception&) { std::printf("{\"error\":\"invalid request\"}\n"); rc = 2; break; }
            if (!fits(cmd)) { rc = 2; break; }
            if (!exchange(conn, cmd, reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (a == L"--capture" && i + 1 < args.size()) {
            const std::wstring file = args[++i];
            // A screen frame carries the display epoch its coordinates belong to (display_frame.hpp); a
            // window frame carries its size, which a following window click names with --frame.
            nlohmann::json fields;
            if (verb.empty()) {
                auto captured = dbi::guest_control::screen_capture(
                    [&](const std::string& request, std::vector<unsigned char>& out) { return exchange(conn, request, out); });
                if (captured.lost) { rc = 1; break; }
                reply = captured.png.empty() ? std::move(captured.error) : std::move(captured.png);
                fields = std::move(captured.fields);
            } else {
                if (!exchange(conn, "{\"cmd\":\"window_capture\"" + target + "}", reply)) { rc = 1; break; }
                uint32_t width = 0, height = 0;
                if (dbi::guest_control::png_size(reply, width, height)) fields = {{"width", width}, {"height", height}};
            }
            if (dbi::guest_control::is_png(reply)) {
                HANDLE output = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (output == INVALID_HANDLE_VALUE) {
                    std::printf("{\"ok\":false,\"error\":\"capture output already exists or cannot be created\"}\n");
                    rc = 3; break;
                }
                DWORD written = 0;
                const bool saved = WriteFile(output, reply.data(), static_cast<DWORD>(reply.size()), &written, nullptr) &&
                                   written == reply.size() && FlushFileBuffers(output);
                CloseHandle(output);
                if (!saved) {
                    std::printf("{\"ok\":false,\"error\":\"capture write failed; partial output retained\"}\n");
                    rc = 3; break;
                }
                nlohmann::json report{{"ok", true}, {"saved", narrow(file)}, {"bytes", reply.size()}};
                if (fields.is_object()) report.update(fields);
                std::printf("%s\n", report.dump().c_str());
            } else { std::printf("%s\n", jstr(reply).c_str()); rc = 3; }
        } else if (a == L"--click" && i + 2 < args.size()) {
            const long x = num(i + 1), y = num(i + 2); i += 2;
            const bool right = (i + 1 < args.size() && args[i + 1] == L"right"); if (right) ++i;
            const std::string& fence = verb.empty() ? epoch : frame;
            if (!fence.empty()) {
                const int enforced = enforces_freshness();
                if (enforced < 0) { rc = 1; break; }
                if (!enforced) { std::printf("{\"ok\":false,\"error\":\"freshness_not_supported\",\"task_completed\":false}\n"); rc = 3; break; }
            }
            std::string cmd = "{\"cmd\":\"" + verb + "click\",\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) + ",\"button\":\"" + (right ? "right" : "left") + "\"" + fence + target + "}";
            if (!exchange(conn, cmd, reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (a == L"--move" && i + 2 < args.size()) {
            const long x = num(i + 1), y = num(i + 2); i += 2;
            if (!epoch.empty()) {
                const int enforced = enforces_freshness();
                if (enforced < 0) { rc = 1; break; }
                if (!enforced) { std::printf("{\"ok\":false,\"error\":\"freshness_not_supported\",\"task_completed\":false}\n"); rc = 3; break; }
            }
            if (!exchange(conn, "{\"cmd\":\"move\",\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) + epoch + "}", reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (a == L"--type" && i + 1 < args.size()) {
            std::string text;
            if (!guest_text(args[++i], text)) { rc = 2; break; }
            const std::string cmd = "{\"cmd\":\"" + verb + "type\",\"text\":\"" + text + "\"" + target + "}";
            if (!fits(cmd)) { rc = 2; break; }
            if (!exchange(conn, cmd, reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (a == L"--key" && i + 1 < args.size()) {
            const long vk = num(i + 1); ++i;
            const bool up = (i + 1 < args.size() && args[i + 1] == L"up"); if (up) ++i;
            if (!exchange(conn, "{\"cmd\":\"" + verb + "key\",\"vk\":" + std::to_string(vk) + ",\"down\":" + (up ? "false" : "true") + target + "}", reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        } else if (dbi::guest_control::needs_protocol3(a)) {
            // Validated by valid_commands (screen only, numbers and chord checked). The display epoch of a
            // preceding --epoch goes with the screen coordinates of --dblclick, --scroll and --drag.
            const int supported = agent_at_least(3);
            if (supported < 0) { rc = 1; break; }
            if (!supported) {
                std::printf("{\"ok\":false,\"error\":\"agent_protocol_too_old\",\"needs_protocol\":3,\"task_completed\":false}\n");
                rc = 3; break;
            }
            std::string cmd;
            if (a == L"--dblclick" && i + 2 < args.size()) {
                const long x = num(i + 1), y = num(i + 2); i += 2;
                cmd = "{\"cmd\":\"click\",\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) + ",\"button\":\"left\",\"count\":2" + epoch + "}";
            } else if (a == L"--scroll" && i + 3 < args.size()) {
                const long x = num(i + 1), y = num(i + 2), delta = num(i + 3); i += 3;
                const bool horizontal = (i + 1 < args.size() && args[i + 1] == L"h"); if (horizontal) ++i;
                cmd = "{\"cmd\":\"scroll\",\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) + ",\"delta\":" + std::to_string(delta) +
                      ",\"horizontal\":" + (horizontal ? "true" : "false") + epoch + "}";
            } else if (a == L"--drag" && i + 4 < args.size()) {
                const long x1 = num(i + 1), y1 = num(i + 2), x2 = num(i + 3), y2 = num(i + 4); i += 4;
                const bool right = (i + 1 < args.size() && args[i + 1] == L"right"); if (right) ++i;
                cmd = "{\"cmd\":\"drag\",\"x\":" + std::to_string(x1) + ",\"y\":" + std::to_string(y1) + ",\"x2\":" + std::to_string(x2) +
                      ",\"y2\":" + std::to_string(y2) + ",\"button\":\"" + (right ? "right" : "left") + "\"" + epoch + "}";
            } else if (a == L"--keys" && i + 1 < args.size()) {
                cmd = "{\"cmd\":\"keys\"" + dbi::guest_control::chord_field(dbi::guest_control::chord_keys(args[++i])) + "}";
            } else if (a == L"--clip-set" && i + 1 < args.size()) {
                std::string text;
                if (!guest_text(args[++i], text)) { rc = 2; break; }
                cmd = "{\"cmd\":\"clipboard_set\",\"text\":\"" + text + "\"}";
            } else if (a == L"--clip-get") {
                cmd = "{\"cmd\":\"clipboard_get\"}";
            } else if (a == L"--network") {
                cmd = "{\"cmd\":\"network\"}";
            } else if ((a == L"--mount" && i + 2 < args.size()) || (a == L"--mount-file" && i + 3 < args.size())) {
                // The share id is a canonical GUID (checked again by the agent); the names are escaped text.
                const std::wstring share = args[++i];
                std::string name, file;
                if (share.size() != 36 || share.find_first_not_of(L"0123456789abcdef-") != std::wstring::npos) {
                    std::printf("{\"error\":\"invalid share id\"}\n");
                    rc = 2;
                    break;
                }
                if (!guest_text(args[++i], name) || (a == L"--mount-file" && !guest_text(args[++i], file))) {
                    rc = 2;
                    break;
                }
                std::string share_text;
                for (wchar_t c : share) share_text.push_back(static_cast<char>(c));
                cmd = "{\"cmd\":\"mount\",\"share\":\"" + share_text + "\",\"name\":\"" + name + "\"" +
                      (a == L"--mount-file" ? ",\"file\":\"" + file + "\"" : std::string()) + "}";
            }
            if (cmd.empty()) { std::printf("{\"error\":\"invalid command operands\"}\n"); rc = 2; break; }
            if (!fits(cmd)) { rc = 2; break; }
            if (!exchange(conn, cmd, reply)) { rc = 1; break; }
            std::printf("%s\n", jstr(reply).c_str());
        }
        if (a != L"--capture") {
            try {
                const auto response = nlohmann::json::parse(reply);
                if (!response.is_object() || response.contains("error") || !response.value("ok", true)) { rc = 3; break; }
            } catch (const nlohmann::json::exception&) { rc = 3; break; }
        }
    }
    closesocket(conn);
    WSACleanup();
    return rc;
}
