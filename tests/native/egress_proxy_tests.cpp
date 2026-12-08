// Host egress proxy (runtime/egress_proxy.hpp) over loopback TCP: the test plays the guest on one end of a socket
// pair and an upstream server on another listener. The upstream side is injected (a fixed resolver, loopback
// permitted except where the test checks the address rule), so nothing leaves this machine. Files go under the
// build directory (../tmp), never %TEMP%.
#include "runtime/egress_proxy.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <iphlpapi.h>

namespace {
using namespace dbi::runtime::egress;
namespace policy = dbi::egress;
using Clock = std::chrono::steady_clock;
int checks = 0;
void expect(bool condition, const std::string& what) {
    ++checks;
    if (!condition) throw std::runtime_error(what);
}

SOCKET listen_loopback(std::uint16_t& port) {
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR || listen(listener, 8) == SOCKET_ERROR)
        throw std::runtime_error("loopback listener");
    int size = sizeof(address);
    getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size);
    port = ntohs(address.sin_port);
    return listener;
}
sockaddr_storage loopback(std::uint16_t port) {
    sockaddr_storage storage{};
    auto& v4 = reinterpret_cast<sockaddr_in&>(storage);
    v4.sin_family = AF_INET;
    v4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    v4.sin_port = htons(port);
    return storage;
}
SOCKET connect_to(std::uint16_t port) {
    SOCKET client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    const auto target = loopback(port);
    if (connect(client, reinterpret_cast<const sockaddr*>(&target), sizeof(sockaddr_in)) == SOCKET_ERROR) throw std::runtime_error("connect");
    DWORD timeout = 15000;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    return client;
}
// A connected pair: first = the guest end the test drives, second = the end serve() owns.
std::pair<SOCKET, SOCKET> socket_pair() {
    std::uint16_t port = 0;
    SOCKET listener = listen_loopback(port);
    SOCKET client = connect_to(port);
    SOCKET server = accept(listener, nullptr, nullptr);
    closesocket(listener);
    return {client, server};
}
sockaddr_storage parse_address(const char* text) {
    sockaddr_storage storage{};
    if (inet_pton(AF_INET, text, &reinterpret_cast<sockaddr_in&>(storage).sin_addr) == 1) { storage.ss_family = AF_INET; return storage; }
    if (inet_pton(AF_INET6, text, &reinterpret_cast<sockaddr_in6&>(storage).sin6_addr) == 1) { storage.ss_family = AF_INET6; return storage; }
    throw std::runtime_error("address literal");
}
void send_text(SOCKET socket, const std::string& text) { send(socket, text.data(), static_cast<int>(text.size()), 0); }
// Reads until the peer closes or `stop` appears.
std::string read_until(SOCKET socket, const std::string& stop = {}) {
    std::string text;
    char chunk[4096];
    while (stop.empty() || text.find(stop) == std::string::npos) {
        const int got = recv(socket, chunk, sizeof(chunk), 0);
        if (got <= 0) break;
        text.append(chunk, static_cast<std::size_t>(got));
    }
    return text;
}
std::filesystem::path output_directory() {
    wchar_t module[MAX_PATH]{};
    GetModuleFileNameW(nullptr, module, MAX_PATH);
    auto folder = std::filesystem::path(module).parent_path() / L"test-output" / (L"egress-" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::create_directories(folder);
    return folder;
}
std::vector<nlohmann::json> audit_lines(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<nlohmann::json> lines;
    for (std::string line; std::getline(in, line);)
        if (!line.empty()) lines.push_back(nlohmann::json::parse(line));
    return lines;
}

// An upstream that answers "pong:<what it read until the client half-closed>" and closes; or, with reset, reads
// once and resets the connection.
struct EchoServer {
    std::uint16_t port = 0;
    SOCKET listener = INVALID_SOCKET;
    std::thread thread;
    std::string seen;
    explicit EchoServer(bool reset = false) {
        listener = listen_loopback(port);
        thread = std::thread([this, reset] {
            SOCKET connection = accept(listener, nullptr, nullptr);
            if (connection == INVALID_SOCKET) return;
            if (reset) {
                char chunk[64];
                recv(connection, chunk, sizeof(chunk), 0);
                linger hard{1, 0};
                setsockopt(connection, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&hard), sizeof(hard));
                closesocket(connection);
                return;
            }
            seen = read_until(connection);
            send_text(connection, "pong:" + seen);
            shutdown(connection, SD_SEND);
            closesocket(connection);
        });
    }
    ~EchoServer() {
        closesocket(listener);
        if (thread.joinable()) thread.join();
    }
};

Upstream fixed_upstream(std::uint16_t port, bool loopback_permitted = true) {
    Upstream upstream = system_upstream();
    upstream.resolve = [port](const std::string& host, std::uint16_t, unsigned long, const std::atomic<bool>*, std::vector<sockaddr_storage>& out) -> int {
        if (host.rfind("missing", 0) == 0) return WSAHOST_NOT_FOUND;  // missing.example.com, missing-N.example.org
        out.push_back(loopback(port));
        return 0;
    };
    if (loopback_permitted) upstream.permitted = [](const sockaddr_storage&) { return true; };
    return upstream;
}

struct Run {
    Audit audit;
    std::string reply;
};
// Sends `request` as the guest (one byte at a time when `trickle`), then (when the answer is 200) `payload` and a
// half close; returns everything the guest read and the proxy's audit.
Run exchange(const std::vector<policy::Rule>& rules, const Upstream& upstream, const std::string& request,
             const std::string& payload = {}, Limits limits = {}, bool trickle = false) {
    auto [guest, proxy_end] = socket_pair();
    Run run;
    std::thread proxy([&, end = proxy_end] { run.audit = serve(end, rules, limits, upstream); });
    if (trickle) {
        for (char c : request) { send(guest, &c, 1, 0); Sleep(1); }
    } else {
        send_text(guest, request);
    }
    std::string head = read_until(guest, "\r\n\r\n");
    if (head.starts_with("HTTP/1.1 200")) {
        if (!payload.empty()) send_text(guest, payload);
        shutdown(guest, SD_SEND);
    }
    run.reply = head + read_until(guest);
    closesocket(guest);
    proxy.join();
    return run;
}
}

int main() {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    try {
        const std::vector<policy::Rule> rules = {{"allowed.example.com", false, 443}, {"example.org", true, 443}};

        // An allowed tunnel: 200, bytes both ways, half close passed on, one audit record.
        {
            EchoServer echo;
            auto run = exchange(rules, fixed_upstream(echo.port), "CONNECT allowed.example.com:443 HTTP/1.1\r\nHost: allowed.example.com:443\r\n\r\n", "ping");
            expect(run.reply.starts_with("HTTP/1.1 200 Connection Established\r\n"), "allowed CONNECT answered 200");
            expect(run.reply.ends_with("pong:ping"), "tunnel carried the payload and the answer: " + run.reply);
            expect(run.audit.decision == "allowed" && run.audit.reason == "closed" && run.audit.error == 0, "audit: allowed, closed");
            expect(run.audit.host == "allowed.example.com" && run.audit.port == 443 && run.audit.address == "127.0.0.1", "audit names the target");
            expect(run.audit.sent == 4 && run.audit.received == 9, "audit counts bytes");
        }
        // Early tunnel bytes in the same packet as the head reach the upstream first; a head one byte at a time.
        {
            EchoServer echo;
            auto run = exchange(rules, fixed_upstream(echo.port), "CONNECT www.example.org:443 HTTP/1.1\r\n\r\nhello", " world");
            expect(run.reply.ends_with("pong:hello world"), "early bytes kept in order: " + run.reply);
            expect(run.audit.sent == 11, "early bytes counted");
        }
        {
            EchoServer echo;
            auto run = exchange(rules, fixed_upstream(echo.port), "CONNECT allowed.example.com:443 HTTP/1.1\r\nUser-Agent: trickle\r\n\r\n", "x", {}, true);
            expect(run.reply.starts_with("HTTP/1.1 200") && run.reply.ends_with("pong:x"), "a head sent one byte at a time works");
        }
        // An upstream reset ends the tunnel as a failure of that side, not as a clean close.
        {
            EchoServer reset(true);
            auto run = exchange(rules, fixed_upstream(reset.port), "CONNECT allowed.example.com:443 HTTP/1.1\r\n\r\n", "ping");
            expect(run.audit.decision == "allowed" && run.audit.reason == "upstream_error" && run.audit.error != 0,
                   "upstream reset -> upstream_error: " + run.audit.reason + " " + std::to_string(run.audit.error));
        }
        // Refusals, each with its own answer and reason.
        {
            auto run = exchange(rules, fixed_upstream(1), "CONNECT other.example.com:443 HTTP/1.1\r\n\r\n");
            expect(run.reply.starts_with("HTTP/1.1 403 Forbidden") && run.reply.find("X-Wintainer-Reason: not_allowed") != std::string::npos, "not listed -> 403");
            expect(run.audit.decision == "refused" && run.audit.reason == "not_allowed" && run.audit.host == "other.example.com", "audit: not_allowed");
            run = exchange(rules, fixed_upstream(1), "CONNECT example.org:443 HTTP/1.1\r\n\r\n");
            expect(run.audit.reason == "not_allowed", "wildcard does not allow the apex");
            run = exchange(rules, fixed_upstream(1), "CONNECT allowed.example.com:8443 HTTP/1.1\r\n\r\n");
            expect(run.audit.reason == "not_allowed", "rule is port-specific");
            run = exchange(rules, fixed_upstream(1), "GET http://allowed.example.com/ HTTP/1.1\r\nHost: allowed.example.com\r\n\r\n");
            expect(run.reply.starts_with("HTTP/1.1 405") && run.audit.reason == "http_not_supported", "plain HTTP -> 405");
            run = exchange(rules, fixed_upstream(1), "CONNECT 10.0.0.1:443 HTTP/1.1\r\n\r\n");
            expect(run.reply.starts_with("HTTP/1.1 400") && run.audit.reason == "invalid_host", "IP target -> 400");
            run = exchange(rules, fixed_upstream(1), "CONNECT allowed.example.com:443 HTTP/1.1\r\nX: " + std::string(9000, 'a'));
            expect(run.reply.starts_with("HTTP/1.1 431") && run.audit.reason == "head_too_large", "endless head -> 431");
            Limits quick;
            quick.head_ms = 300;
            run = exchange(rules, fixed_upstream(1), "CONNECT allowed.example.com:443 HTTP/1.1\r\n", {}, quick);
            expect(run.reply.starts_with("HTTP/1.1 408") && run.audit.reason == "head_timeout", "slow head -> 408");
        }
        // The resolved address must be permitted (public, not local); the test injects loopback otherwise.
        {
            auto upstream = fixed_upstream(9, false);  // system permitted(): loopback is refused before any connect
            auto run = exchange(rules, upstream, "CONNECT allowed.example.com:443 HTTP/1.1\r\n\r\n");
            expect(run.reply.starts_with("HTTP/1.1 403") && run.audit.reason == "non_public_address" && run.audit.address == "127.0.0.1",
                   "loopback answer refused");
            // A public address that permitted() refuses: this host's own or a LAN neighbour's (no connect is tried).
            std::atomic<int> connects{0};
            Upstream lan = fixed_upstream(9);
            lan.resolve = [](const std::string&, std::uint16_t, unsigned long, const std::atomic<bool>*, std::vector<sockaddr_storage>& out) -> int {
                out.push_back(parse_address("8.8.8.8"));
                return 0;
            };
            lan.permitted = [](const sockaddr_storage&) { return false; };
            lan.refusal = nullptr;
            lan.connect = [&](const sockaddr_storage&, unsigned long, const std::atomic<bool>*, int& error) -> SOCKET { ++connects; error = WSAECONNREFUSED; return INVALID_SOCKET; };
            run = exchange(rules, lan, "CONNECT allowed.example.com:443 HTTP/1.1\r\n\r\n");
            expect(run.reply.starts_with("HTTP/1.1 403") && run.audit.reason == "local_or_lan_address" && run.audit.address == "8.8.8.8" && connects == 0,
                   "a public address refused as own or LAN -> 403 local_or_lan_address: " + run.audit.reason);
            // The upstream says why: a route that could not be told is named apart, with its error.
            lan.refusal = [](const sockaddr_storage&) { return Refusal{"route_unknown", 1168}; };
            run = exchange(rules, lan, "CONNECT allowed.example.com:443 HTTP/1.1\r\n\r\n");
            expect(run.reply.starts_with("HTTP/1.1 403") && run.audit.reason == "route_unknown" && run.audit.error == 1168 && connects == 0,
                   "an undecidable route -> 403 route_unknown with its error: " + run.audit.reason);
            // The system refusal names a special-purpose range as such.
            expect(std::string(system_upstream().refusal(parse_address("10.1.2.3")).reason) == "non_public_address", "system refusal: a private range");
            expect(std::string(system_upstream().refusal(parse_address("127.0.0.1")).reason) == "non_public_address", "system refusal: loopback");
        }
        // Upstream failures.
        {
            const std::vector<policy::Rule> missing = {{"missing.example.com", false, 443}};
            auto run = exchange(missing, fixed_upstream(1), "CONNECT missing.example.com:443 HTTP/1.1\r\n\r\n");
            expect(run.reply.starts_with("HTTP/1.1 502") && run.audit.decision == "failed" && run.audit.reason == "resolve_failed" &&
                       run.audit.error == WSAHOST_NOT_FOUND, "resolve failure -> 502 with its code");
            std::uint16_t closed_port = 0;
            SOCKET placeholder = listen_loopback(closed_port);
            closesocket(placeholder);  // nothing listens on closed_port now
            run = exchange(rules, fixed_upstream(closed_port), "CONNECT allowed.example.com:443 HTTP/1.1\r\n\r\n");
            expect(run.reply.starts_with("HTTP/1.1 50") && run.audit.decision == "failed" &&
                       (run.audit.reason == "connect_failed" || run.audit.reason == "connect_timeout") && run.audit.error != 0,
                   "refused connect -> 502/504 with its code: " + run.audit.reason + " " + std::to_string(run.audit.error));
        }
        // An idle tunnel closes.
        {
            std::uint16_t port = 0;
            SOCKET silent = listen_loopback(port);
            std::atomic<SOCKET> held{INVALID_SOCKET};
            std::thread holder([&] { held = accept(silent, nullptr, nullptr); });
            auto [guest, proxy_end] = socket_pair();
            Limits limits;
            limits.idle_ms = 1200;
            Audit audit;
            std::thread proxy([&, end = proxy_end] { audit = serve(end, rules, limits, fixed_upstream(port)); });
            send_text(guest, "CONNECT allowed.example.com:443 HTTP/1.1\r\n\r\n");
            const auto t0 = Clock::now();
            const std::string all = read_until(guest);
            const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
            proxy.join();
            holder.join();
            closesocket(held.load());
            closesocket(silent);
            closesocket(guest);
            expect(all.starts_with("HTTP/1.1 200") && audit.reason == "idle_timeout" && waited >= 1000 && waited < 10000,
                   "idle tunnel closed after the limit: " + audit.reason + " " + std::to_string(waited) + " ms");
        }
        // stop during a slow resolve: the call is told, the connection ends as stopped, nothing is connected.
        {
            std::atomic<bool> stop{false}, connected{false};
            Upstream slow = fixed_upstream(1);
            slow.resolve = [](const std::string&, std::uint16_t, unsigned long, const std::atomic<bool>* flag, std::vector<sockaddr_storage>& out) -> int {
                for (int i = 0; i < 200 && !(flag && flag->load()); ++i) Sleep(25);
                out.push_back(loopback(1));
                return flag && flag->load() ? WSA_E_CANCELLED : 0;
            };
            slow.connect = [&](const sockaddr_storage&, unsigned long, const std::atomic<bool>*, int& error) -> SOCKET { connected = true; error = WSAECONNREFUSED; return INVALID_SOCKET; };
            Hooks hooks;
            hooks.stop = &stop;
            auto [guest, proxy_end] = socket_pair();
            Audit audit;
            std::thread proxy([&, end = proxy_end] { audit = serve(end, rules, Limits{}, slow, hooks); });
            send_text(guest, "CONNECT allowed.example.com:443 HTTP/1.1\r\n\r\n");
            Sleep(200);
            const auto t0 = Clock::now();
            stop = true;
            proxy.join();
            const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
            closesocket(guest);
            expect(audit.reason == "stopped" && !connected && took < 2000, "stop during resolve ends the connection without a connect: " +
                   audit.reason + " " + std::to_string(took) + " ms");
        }
        // Admission (the rate of new upstream connections): refused with 503 rate_limited.
        {
            Hooks hooks;
            hooks.admit = [] { return false; };
            std::atomic<int> lookups{0};
            Upstream counted = fixed_upstream(1);
            counted.resolve = [&](const std::string&, std::uint16_t, unsigned long, const std::atomic<bool>*, std::vector<sockaddr_storage>& out) -> int {
                ++lookups;
                out.push_back(loopback(1));
                return 0;
            };
            auto [guest, proxy_end] = socket_pair();
            Audit audit;
            std::thread proxy([&, end = proxy_end] { audit = serve(end, rules, Limits{}, counted, hooks); });
            send_text(guest, "CONNECT allowed.example.com:443 HTTP/1.1\r\n\r\n");
            const std::string all = read_until(guest);
            proxy.join();
            closesocket(guest);
            expect(all.starts_with("HTTP/1.1 503") && audit.reason == "rate_limited", "not admitted -> 503 rate_limited");
            expect(lookups == 0, "a connection that is not admitted costs no name lookup");
            Bucket bucket(0.001, 2);
            expect(bucket.take() && bucket.take() && !bucket.take(), "a bucket gives its burst, then refuses");
        }
        // The listener: accept loop, audit file, the tunnel cap (with a head already sent), stop() and the counters.
        {
            const auto folder = output_directory();
            const auto audit_path = folder / L"listener.jsonl";
            std::filesystem::remove(audit_path);
            std::uint16_t silent_port = 0;
            SOCKET silent = listen_loopback(silent_port);  // an upstream that accepts and never answers
            std::vector<SOCKET> silent_held;
            std::thread silent_accept([&] {
                for (int i = 0; i < 2; ++i) {
                    SOCKET held = accept(silent, nullptr, nullptr);
                    if (held == INVALID_SOCKET) return;
                    silent_held.push_back(held);
                }
            });
            std::uint16_t port = 0;
            SOCKET listening = listen_loopback(port);
            Listener listener;
            Listener::Options options;
            options.rules = rules;
            options.max_tunnels = 2;
            options.audit_path = audit_path.wstring();
            options.upstream = fixed_upstream(silent_port);
            expect(listener.adopt(listening, options) == 0 && listener.running(), "listener adopted a listening socket");
            SOCKET first = connect_to(port), second = connect_to(port);
            send_text(first, "CONNECT allowed.example.com:443 HTTP/1.1\r\n\r\n");
            send_text(second, "CONNECT allowed.example.com:443 HTTP/1.1\r\n\r\n");
            expect(read_until(first, "\r\n\r\n").starts_with("HTTP/1.1 200") && read_until(second, "\r\n\r\n").starts_with("HTTP/1.1 200"),
                   "two tunnels established");
            SOCKET third = connect_to(port);
            send_text(third, "CONNECT allowed.example.com:443 HTTP/1.1\r\n\r\n");  // the head is already there when the cap answers
            const std::string refused = read_until(third);
            expect(refused.starts_with("HTTP/1.1 503") && refused.find("too_many_tunnels") != std::string::npos, "third tunnel over the cap -> 503: " + refused);
            closesocket(third);
            const auto t0 = Clock::now();
            const bool final = listener.stop(5000);
            const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
            const std::string rest_first = read_until(first), rest_second = read_until(second);
            expect(final && rest_first.empty() && rest_second.empty() && took < 3000, "stop() ends open tunnels and waits for them: " + std::to_string(took) + " ms");
            expect(!listener.running(), "stopped listener is not running");
            closesocket(first);
            closesocket(second);
            const auto counters = listener.counters();
            expect(counters.accepted == 3 && counters.over_limit == 1 && counters.refused == 1 && counters.allowed == 2 && counters.active == 0,
                   "counters: accepted " + std::to_string(counters.accepted) + " allowed " + std::to_string(counters.allowed) + " refused " +
                       std::to_string(counters.refused) + " over_limit " + std::to_string(counters.over_limit) + " active " + std::to_string(counters.active));
            int lines = 0, stopped = 0, over = 0;
            for (const auto& line : audit_lines(audit_path)) {
                ++lines;
                if (line.at("reason") == "stopped") ++stopped;
                if (line.at("reason") == "too_many_tunnels") ++over;
            }
            expect(lines == 3 && stopped == 2 && over == 1, "audit file has the three connections");
            closesocket(silent);
            silent_accept.join();
            for (SOCKET held : silent_held) closesocket(held);
        }
        // The audit budget: a flood of refusals cannot push an allowed tunnel's line out.
        {
            const auto audit_path = output_directory() / L"budget.jsonl";
            std::filesystem::remove(audit_path);
            EchoServer echo;
            std::uint16_t port = 0;
            SOCKET listening = listen_loopback(port);
            Listener listener;
            Listener::Options options;
            options.rules = rules;
            options.audit_path = audit_path.wstring();
            options.max_audit_bytes = 4096;  // a quarter (1024 bytes) for refused lines
            options.upstream = fixed_upstream(echo.port);
            expect(listener.adopt(listening, options) == 0, "budget listener adopted");
            // Half refusals (not listed), half failed lookups of made-up names under the wildcard: both are cheap
            // for a guest, both share the second budget.
            for (int i = 0; i < 20; ++i) {
                SOCKET guest = connect_to(port);
                send_text(guest, (i % 2 ? "CONNECT refused-" + std::to_string(i) + ".example.net:443 HTTP/1.1\r\n\r\n"
                                        : "CONNECT missing-" + std::to_string(i) + ".example.org:443 HTTP/1.1\r\n\r\n"));
                (void)read_until(guest);
                closesocket(guest);
            }
            SOCKET guest = connect_to(port);
            send_text(guest, "CONNECT allowed.example.com:443 HTTP/1.1\r\n\r\n");
            expect(read_until(guest, "\r\n\r\n").starts_with("HTTP/1.1 200"), "allowed tunnel after the flood");
            send_text(guest, "ping");
            shutdown(guest, SD_SEND);
            (void)read_until(guest);
            closesocket(guest);
            expect(listener.stop(5000), "budget listener stopped with no tunnel left");
            const auto counters = listener.counters();
            bool allowed_line = false, refused_note = false;
            int refused_lines = 0;
            for (const auto& line : audit_lines(audit_path)) {
                if (line.at("decision") == "allowed" && line.at("host") == "allowed.example.com") allowed_line = true;
                if (line.at("decision") == "note" && line.at("reason") == "refused_or_failed_lines_truncated") refused_note = true;
                if (line.at("decision") == "refused" || line.at("decision") == "failed") ++refused_lines;
            }
            expect(allowed_line && refused_note && refused_lines < 20 && counters.audit_dropped_refused == static_cast<std::uint64_t>(20 - refused_lines) &&
                       counters.audit_dropped == 0 && counters.failed == 10 && counters.refused == 10,
                   "refused and failed lines are capped, the allowed line is kept: kept " + std::to_string(refused_lines));
        }
        // An audit file that cannot be written (its folder does not exist): every line is counted as dropped in its
        // own kind, and the budgets are not charged for lines that never reached the file.
        {
            EchoServer echo;
            std::uint16_t port = 0;
            SOCKET listening = listen_loopback(port);
            Listener listener;
            Listener::Options options;
            options.rules = rules;
            const auto later = output_directory() / L"later-folder";
            std::filesystem::remove_all(later);
            options.audit_path = (later / L"audit.jsonl").wstring();
            options.upstream = fixed_upstream(echo.port);
            expect(listener.adopt(listening, options) == 0, "unwritable-audit listener adopted");
            for (const char* request : {"CONNECT other.example.com:443 HTTP/1.1\r\n\r\n", "CONNECT missing-1.example.org:443 HTTP/1.1\r\n\r\n"}) {
                SOCKET guest = connect_to(port);
                send_text(guest, request);
                (void)read_until(guest);
                closesocket(guest);
            }
            // The folder appears: the next line is written (the failed lines cost the budgets nothing).
            std::filesystem::create_directories(later);
            SOCKET guest = connect_to(port);
            send_text(guest, "CONNECT allowed.example.com:443 HTTP/1.1\r\n\r\n");
            expect(read_until(guest, "\r\n\r\n").starts_with("HTTP/1.1 200"), "a tunnel runs while its audit file could not be written");
            send_text(guest, "ping");
            shutdown(guest, SD_SEND);
            (void)read_until(guest);
            closesocket(guest);
            expect(listener.stop(5000), "unwritable-audit listener stopped");
            const auto counters = listener.counters();
            expect(counters.audit_dropped_refused == 2 && counters.audit_dropped == 0 && counters.refused == 1 && counters.failed == 1 && counters.allowed == 1,
                   "unwritten lines counted by kind: refused-or-failed " + std::to_string(counters.audit_dropped_refused) + ", allowed " +
                       std::to_string(counters.audit_dropped));
            const auto written = audit_lines(later / L"audit.jsonl");
            expect(written.size() == 1 && written[0].at("decision") == "allowed", "once the folder exists the next line is written");
        }
        // Addresses: public ranges, this host's own addresses and LAN neighbours.
        expect(public_address(parse_address("8.8.8.8")) && !public_address(parse_address("127.0.0.1")) &&
                   !public_address(parse_address("192.168.0.10")) && !public_address(parse_address("::1")) &&
                   !public_address(parse_address("::ffff:10.0.0.1")) && public_address(parse_address("2606:4700::1111")),
               "public_address follows the policy");
        expect(local_or_lan(parse_address("127.0.0.1")), "a loopback address is local");
        {
            sockaddr_storage none{};
            unsigned long why = 0;
            expect(locality(none, &why) == Locality::unknown && why != 0, "an address of no family cannot be placed (fails closed)");
        }
        {
            PMIB_UNICASTIPADDRESS_TABLE table = nullptr;
            if (GetUnicastIpAddressTable(AF_INET, &table) == NO_ERROR && table) {
                for (ULONG i = 0; i < table->NumEntries; ++i) {
                    sockaddr_storage own{};
                    reinterpret_cast<sockaddr_in&>(own) = table->Table[i].Address.Ipv4;
                    expect(local_or_lan(own) && locality(own) == Locality::own, "every own IPv4 address is this host's: " + address_text(own));
                }
                FreeMibTable(table);
            }
            SOCKADDR_INET destination{};
            const sockaddr_storage internet = parse_address("8.8.8.8");
            destination.Ipv4 = reinterpret_cast<const sockaddr_in&>(internet);
            MIB_IPFORWARD_ROW2 route{};
            SOCKADDR_INET source{};
            if (GetBestRoute2(nullptr, 0, nullptr, &destination, 0, &route, &source) == NO_ERROR && route.NextHop.si_family == AF_INET &&
                route.NextHop.Ipv4.sin_addr.s_addr != 0) {
                expect(!local_or_lan(parse_address("8.8.8.8")) && locality(parse_address("8.8.8.8")) == Locality::remote,
                       "an internet address through a gateway is remote");
                MIB_IF_ROW2 row{};
                row.InterfaceIndex = route.InterfaceIndex;
                if (GetIfEntry2(&row) == NO_ERROR && (row.Type == IF_TYPE_ETHERNET_CSMACD || row.Type == IF_TYPE_IEEE80211)) {
                    sockaddr_storage gateway{};
                    reinterpret_cast<sockaddr_in&>(gateway) = route.NextHop.Ipv4;
                    // What the gateway is depends on the route to the gateway itself, not on the default route: a VPN or
                    // another route can carry the gateway's own address elsewhere (2026-11-07, the old "the gateway is a
                    // LAN neighbour" check failed on a teammate's PC). The expectation follows that route, as the
                    // proxy's connects would: on-link on Ethernet or Wi-Fi = lan, through another hop or another kind of
                    // interface = remote, no route = unknown (fails closed), this host's own address = own.
                    SOCKADDR_INET to_gateway{};
                    to_gateway.Ipv4 = route.NextHop.Ipv4;
                    MIB_IPFORWARD_ROW2 gateway_route{};
                    SOCKADDR_INET gateway_source{};
                    const bool routed = GetBestRoute2(nullptr, 0, nullptr, &to_gateway, 0, &gateway_route, &gateway_source) == NO_ERROR;
                    const bool gateway_on_link = routed && gateway_route.NextHop.Ipv4.sin_addr.s_addr == 0;
                    MIB_IF_ROW2 gateway_interface{};
                    gateway_interface.InterfaceIndex = gateway_route.InterfaceIndex;
                    const bool lan_interface = gateway_on_link && GetIfEntry2(&gateway_interface) == NO_ERROR &&
                                               (gateway_interface.Type == IF_TYPE_ETHERNET_CSMACD || gateway_interface.Type == IF_TYPE_IEEE80211);
                    unsigned long why = 0;
                    const Locality where = locality(gateway, &why);
                    const auto locality_name = [](Locality l) {
                        switch (l) {
                            case Locality::own: return "own";
                            case Locality::lan: return "lan";
                            case Locality::remote: return "remote";
                            default: return "unknown";
                        }
                    };
                    sockaddr_storage hop{};
                    reinterpret_cast<sockaddr_in&>(hop) = gateway_route.NextHop.Ipv4;
                    const std::string seen = " " + address_text(gateway) + " (route: " +
                        (routed ? "interface " + std::to_string(gateway_route.InterfaceIndex) +
                                      (gateway_on_link ? std::string(" on-link") : " via " + address_text(hop))
                                : std::string("none")) +
                        "; locality " + locality_name(where) + ", error " + std::to_string(why) + ")";
                    if (where == Locality::own) {
                        std::cout << "the gateway is this host's own address:" << seen << "\n";
                    } else if (lan_interface) {
                        expect(local_or_lan(gateway) && where == Locality::lan, "the gateway, on-link on a LAN, is a LAN neighbour:" + seen);
                    } else if (!routed) {
                        expect(where == Locality::unknown && why != 0, "a gateway with no route is unknown (fails closed):" + seen);
                    } else {
                        expect(where == Locality::remote, "a gateway routed through another hop or a non-LAN interface is remote:" + seen);
                        std::cout << "the gateway is not on-link on a LAN interface (a VPN, say):" << seen << "\n";
                    }
                }
            } else {
                std::cout << "no IPv4 default route: the gateway checks were skipped\n";
            }
        }
        expect(address_text(parse_address("2606:4700::1111")) == "2606:4700::1111", "IPv6 text");
        {
            Audit audit;
            audit.at = "2026-11-03T00:00:00.000Z"; audit.host = "a.example.com"; audit.port = 443; audit.decision = "failed"; audit.reason = "connect_failed";
            audit.error = 10061;
            const auto line = nlohmann::json::parse(audit_line(audit));
            expect(line.at("host") == "a.example.com" && line.at("reason") == "connect_failed" && line.at("error") == 10061 && line.at("sent") == 0,
                   "audit line is JSON with the error code");
        }
        std::filesystem::remove_all(output_directory());
        std::cout << "egress proxy checks passed: " << checks << "\n";
        WSACleanup();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED after " << checks << " checks: " << error.what() << "\n";
        WSACleanup();
        return 1;
    }
}
