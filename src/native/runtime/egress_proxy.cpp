#include "runtime/egress_proxy.hpp"

#include <hvsocket.h>
#include <iphlpapi.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <set>
#include <thread>

namespace dbi::runtime::egress {
namespace {

using Clock = std::chrono::steady_clock;
namespace policy = dbi::egress;

std::string utc_now() {
    SYSTEMTIME t{};
    GetSystemTime(&t);
    char text[32]{};
    std::snprintf(text, sizeof(text), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
                  t.wSecond, t.wMilliseconds);
    return text;
}

unsigned long remaining_ms(Clock::time_point deadline) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
    return left <= 0 ? 0UL : static_cast<unsigned long>(left);
}

std::uint64_t elapsed_ms(Clock::time_point since) {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - since).count());
}

// 1 = readable, 0 = timeout, -1 = error.
int wait_readable(SOCKET socket, unsigned long timeout_ms) {
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(socket, &readable);
    timeval wait{static_cast<long>(timeout_ms / 1000), static_cast<long>((timeout_ms % 1000) * 1000)};
    const int ready = select(0, &readable, nullptr, nullptr, &wait);
    return ready == SOCKET_ERROR ? -1 : (ready > 0 ? 1 : 0);
}

bool send_all(SOCKET socket, const char* data, std::size_t size) {
    while (size > 0) {
        const int chunk = size > 0x10000 ? 0x10000 : static_cast<int>(size);
        const int sent = send(socket, data, chunk, 0);
        if (sent == SOCKET_ERROR || sent <= 0) return false;
        data += sent;
        size -= static_cast<std::size_t>(sent);
    }
    return true;
}
bool send_all(SOCKET socket, const std::string& text) { return send_all(socket, text.data(), text.size()); }

void set_send_timeout(SOCKET socket, unsigned long timeout_ms) {
    const DWORD value = timeout_ms;
    setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&value), sizeof(value));
}

// After an answer that ends the connection: end our sending, then read and drop what the guest still sends
// (bounded in time and bytes) so that closing does not reset the connection before the answer is read.
void drain(SOCKET socket, unsigned long budget_ms) {
    shutdown(socket, SD_SEND);
    const auto deadline = Clock::now() + std::chrono::milliseconds(budget_ms);
    std::size_t dropped = 0;
    char sink[4096];
    while (dropped < 0x10000) {
        const unsigned long left = remaining_ms(deadline);
        if (left == 0 || wait_readable(socket, left) != 1) break;
        const int got = recv(socket, sink, sizeof(sink), 0);
        if (got <= 0) break;
        dropped += static_cast<std::size_t>(got);
    }
}

// A socket serve() owns: announced to the caller when owned, announced again right before it is closed.
class Owned {
public:
    explicit Owned(const Hooks& hooks) : hooks_(hooks) {}
    Owned(const Owned&) = delete;
    Owned& operator=(const Owned&) = delete;
    ~Owned() { close(); }
    void own(SOCKET socket) noexcept {
        close();
        socket_ = socket;
        if (socket_ != INVALID_SOCKET && hooks_.opened) {
            try { hooks_.opened(socket_); } catch (...) {}  // untracked: only an early shutdown on stop is lost
        }
    }
    SOCKET get() const { return socket_; }
    void close(unsigned long linger_ms = 0) noexcept {
        if (socket_ == INVALID_SOCKET) return;
        if (linger_ms) drain(socket_, linger_ms);
        if (hooks_.closing) {
            try { hooks_.closing(socket_); } catch (...) {}
        }
        closesocket(socket_);
        socket_ = INVALID_SOCKET;
    }

private:
    const Hooks& hooks_;
    SOCKET socket_ = INVALID_SOCKET;
};

bool same_address(const SOCKADDR_INET& a, const sockaddr_storage& b) {
    if (a.si_family != b.ss_family) return false;
    if (b.ss_family == AF_INET) return a.Ipv4.sin_addr.s_addr == reinterpret_cast<const sockaddr_in&>(b).sin_addr.s_addr;
    return std::memcmp(&a.Ipv6.sin6_addr, &reinterpret_cast<const sockaddr_in6&>(b).sin6_addr, 16) == 0;
}

// Heap state of one GetAddrInfoExW call, including everything passed to it by pointer: a cancelled call that
// never completes keeps all of it.
struct ResolveCall {
    OVERLAPPED overlapped{};
    PADDRINFOEXW result = nullptr;
    HANDLE cancel = nullptr;
    timeval timeout{};
    std::wstring name, service;
    ADDRINFOEXW hints{};
    ~ResolveCall() {
        if (result) FreeAddrInfoExW(result);
        if (overlapped.hEvent) CloseHandle(overlapped.hEvent);
    }
};

int resolve_system(const std::string& host, std::uint16_t port, unsigned long timeout_ms, const std::atomic<bool>* stop,
                   std::vector<sockaddr_storage>& candidates) {
    auto call = std::make_unique<ResolveCall>();
    // The name is normalized ASCII; the trailing dot makes it absolute (no DNS suffix search list).
    call->name = std::wstring(host.begin(), host.end()) + L".";
    call->service = std::to_wstring(port);
    call->hints.ai_family = AF_UNSPEC;
    call->hints.ai_socktype = SOCK_STREAM;
    call->hints.ai_protocol = IPPROTO_TCP;
    call->hints.ai_flags = AI_ADDRCONFIG;
    call->overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!call->overlapped.hEvent) return WSAENOBUFS;
    call->timeout = timeval{static_cast<long>(timeout_ms / 1000), static_cast<long>((timeout_ms % 1000) * 1000)};
    int error = GetAddrInfoExW(call->name.c_str(), call->service.c_str(), NS_DNS, nullptr, &call->hints, &call->result, &call->timeout,
                               &call->overlapped, nullptr, &call->cancel);
    if (error == WSA_IO_PENDING) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms + 250);
        while (true) {
            if (WaitForSingleObject(call->overlapped.hEvent, 200) == WAIT_OBJECT_0) {
                error = GetAddrInfoExOverlappedResult(&call->overlapped);
                break;
            }
            const bool stopped = stop && stop->load();
            if (stopped || Clock::now() >= deadline) {
                GetAddrInfoExCancel(&call->cancel);
                if (WaitForSingleObject(call->overlapped.hEvent, 5000) != WAIT_OBJECT_0) {
                    (void)call.release();  // the call may still complete into it: leave it allocated
                    return stopped ? WSA_E_CANCELLED : WSAETIMEDOUT;
                }
                return stopped ? WSA_E_CANCELLED : WSAETIMEDOUT;
            }
        }
    }
    if (error != 0) return error;
    for (ADDRINFOEXW* item = call->result; item && candidates.size() < 16; item = item->ai_next) {
        if (!item->ai_addr || item->ai_addrlen > sizeof(sockaddr_storage)) continue;
        if (item->ai_family != AF_INET && item->ai_family != AF_INET6) continue;
        sockaddr_storage copy{};
        std::memcpy(&copy, item->ai_addr, item->ai_addrlen);
        candidates.push_back(copy);
    }
    return candidates.empty() ? WSAHOST_NOT_FOUND : 0;
}

SOCKET connect_system(const sockaddr_storage& address, unsigned long timeout_ms, const std::atomic<bool>* stop, int& error) {
    SOCKET socket = ::socket(address.ss_family, SOCK_STREAM, IPPROTO_TCP);
    if (socket == INVALID_SOCKET) { error = WSAGetLastError(); return INVALID_SOCKET; }
    auto fail = [&](int code) { error = code; closesocket(socket); return INVALID_SOCKET; };
    u_long nonblocking = 1;
    if (ioctlsocket(socket, FIONBIO, &nonblocking) == SOCKET_ERROR) return fail(WSAGetLastError());
    const int length = address.ss_family == AF_INET ? static_cast<int>(sizeof(sockaddr_in)) : static_cast<int>(sizeof(sockaddr_in6));
    if (::connect(socket, reinterpret_cast<const sockaddr*>(&address), length) == SOCKET_ERROR) {
        const int pending = WSAGetLastError();
        if (pending != WSAEWOULDBLOCK) return fail(pending);
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        while (true) {
            if (stop && stop->load()) return fail(WSA_E_CANCELLED);
            const unsigned long left = remaining_ms(deadline);
            if (left == 0) return fail(WSAETIMEDOUT);
            const unsigned long slice = left < 250 ? left : 250;
            fd_set writable, failed;
            FD_ZERO(&writable);
            FD_ZERO(&failed);
            FD_SET(socket, &writable);
            FD_SET(socket, &failed);
            timeval wait{0, static_cast<long>(slice * 1000)};
            const int ready = select(0, nullptr, &writable, &failed, &wait);
            if (ready == SOCKET_ERROR) return fail(WSAGetLastError());
            if (ready == 0) continue;
            int status = 0, size = sizeof(status);
            if (getsockopt(socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&status), &size) == SOCKET_ERROR)
                return fail(WSAGetLastError());
            if (status != 0) return fail(status);
            if (FD_ISSET(socket, &failed)) return fail(WSAECONNREFUSED);
            break;
        }
    }
    u_long blocking = 0;
    if (ioctlsocket(socket, FIONBIO, &blocking) == SOCKET_ERROR) return fail(WSAGetLastError());
    error = 0;
    return socket;
}

}  // namespace

bool public_address(const sockaddr_storage& address) {
    if (address.ss_family == AF_INET) {
        const auto& v4 = reinterpret_cast<const sockaddr_in&>(address);
        std::array<std::uint8_t, 4> bytes{};
        std::memcpy(bytes.data(), &v4.sin_addr, 4);
        return policy::public_v4(bytes);
    }
    if (address.ss_family == AF_INET6) {
        const auto& v6 = reinterpret_cast<const sockaddr_in6&>(address);
        std::array<std::uint8_t, 16> bytes{};
        std::memcpy(bytes.data(), &v6.sin6_addr, 16);
        return policy::public_v6(bytes);
    }
    return false;
}

Locality locality(const sockaddr_storage& address, unsigned long* error) {
    const auto unknown = [error](unsigned long code) { if (error) *error = code; return Locality::unknown; };
    if (error) *error = 0;
    if (address.ss_family != AF_INET && address.ss_family != AF_INET6) return unknown(ERROR_INVALID_PARAMETER);
    PMIB_UNICASTIPADDRESS_TABLE table = nullptr;
    if (const auto status = GetUnicastIpAddressTable(address.ss_family, &table); status != NO_ERROR || !table)
        return unknown(status ? status : ERROR_NOT_FOUND);
    bool own = false;
    for (ULONG i = 0; i < table->NumEntries && !own; ++i) own = same_address(table->Table[i].Address, address);
    FreeMibTable(table);
    if (own) return Locality::own;
    SOCKADDR_INET destination{};
    if (address.ss_family == AF_INET) destination.Ipv4 = reinterpret_cast<const sockaddr_in&>(address);
    else destination.Ipv6 = reinterpret_cast<const sockaddr_in6&>(address);
    MIB_IPFORWARD_ROW2 route{};
    SOCKADDR_INET source{};
    // No route at all (an IPv6 address on a host without IPv6 routing, say) cannot be told either way.
    if (const auto status = GetBestRoute2(nullptr, 0, nullptr, &destination, 0, &route, &source); status != NO_ERROR) return unknown(status);
    const bool on_link = route.NextHop.si_family == AF_INET6 ? IN6_IS_ADDR_UNSPECIFIED(&route.NextHop.Ipv6.sin6_addr) != 0
                                                             : route.NextHop.Ipv4.sin_addr.s_addr == 0;
    if (!on_link) return Locality::remote;
    MIB_IF_ROW2 row{};
    row.InterfaceIndex = route.InterfaceIndex;
    if (const auto status = GetIfEntry2(&row); status != NO_ERROR) return unknown(status);
    return row.Type == IF_TYPE_ETHERNET_CSMACD || row.Type == IF_TYPE_IEEE80211 ? Locality::lan : Locality::remote;
}

bool local_or_lan(const sockaddr_storage& address) { return locality(address) != Locality::remote; }

std::string address_text(const sockaddr_storage& address) {
    char text[INET6_ADDRSTRLEN]{};
    if (address.ss_family == AF_INET)
        inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in&>(address).sin_addr, text, sizeof(text));
    else if (address.ss_family == AF_INET6)
        inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6&>(address).sin6_addr, text, sizeof(text));
    return text;
}

Upstream system_upstream() {
    Upstream upstream;
    upstream.resolve = resolve_system;
    upstream.connect = connect_system;
    upstream.permitted = [](const sockaddr_storage& address) { return public_address(address) && !local_or_lan(address); };
    upstream.refusal = [](const sockaddr_storage& address) {
        if (!public_address(address)) return Refusal{"non_public_address", 0};
        unsigned long error = 0;
        switch (locality(address, &error)) {
        case Locality::own:
        case Locality::lan: return Refusal{"local_or_lan_address", 0};
        case Locality::unknown: return Refusal{"route_unknown", static_cast<int>(error)};
        // remote now, though permitted() (its own lookup) refused it a moment ago: the routes changed in between,
        // so where this address is could not be told.
        default: return Refusal{"route_unknown", 0};
        }
    };
    return upstream;
}

Audit serve(SOCKET guest_socket, const std::vector<policy::Rule>& rules, const Limits& limits, const Upstream& upstream,
            const Hooks& hooks) {
    const auto started = Clock::now();
    const auto stopping = [&hooks] { return hooks.stop && hooks.stop->load(); };
    Audit audit;
    Owned guest(hooks), remote(hooks);
    guest.own(guest_socket);
    audit.at = utc_now();
    auto finish = [&](const char* decision, const char* reason, int error = 0, unsigned long linger_ms = 0) {
        remote.close();
        guest.close(linger_ms);
        audit.decision = decision;
        audit.reason = reason;
        if (error) audit.error = error;
        audit.duration_ms = elapsed_ms(started);
        return audit;
    };
    auto refuse = [&](policy::Answer answer, const char* decision, const char* reason, int error = 0) {
        send_all(guest.get(), policy::response(answer, reason));
        return finish(decision, reason, error, 1000);
    };
    set_send_timeout(guest.get(), limits.send_ms);

    // 1. The head, within its deadline and size.
    std::string bytes;
    policy::Head head;
    const auto head_deadline = started + std::chrono::milliseconds(limits.head_ms);
    while (true) {
        if (stopping()) return finish("refused", "stopped");
        const unsigned long left = remaining_ms(head_deadline);
        if (left == 0) return refuse(policy::Answer::request_timeout, "refused", "head_timeout");
        const int ready = wait_readable(guest.get(), left < 1000 ? left : 1000);
        if (ready == 0) continue;
        if (ready < 0) return finish("refused", "guest_error", WSAGetLastError());
        char chunk[2048];
        const int got = recv(guest.get(), chunk, sizeof(chunk), 0);
        if (got == 0) return finish("refused", "guest_closed");
        if (got < 0) return finish("refused", "guest_error", WSAGetLastError());
        bytes.append(chunk, static_cast<std::size_t>(got));
        head = policy::parse_head(bytes);
        if (head.status != policy::HeadStatus::incomplete) break;
    }
    switch (head.status) {
    case policy::HeadStatus::too_large: return refuse(policy::Answer::head_too_large, "refused", head.reason);
    case policy::HeadStatus::not_connect: return refuse(policy::Answer::method_not_allowed, "refused", head.reason);
    case policy::HeadStatus::bad_request: return refuse(policy::Answer::bad_request, "refused", head.reason);
    default: break;
    }
    audit.host = head.host;
    audit.port = head.port;

    // 2. The allow list.
    if (!policy::allowed(rules, head.host, head.port)) return refuse(policy::Answer::forbidden, "refused", "not_allowed");

    // 3. The rate of new lookups and connections (it guards the host's DNS and ephemeral ports, and keeps a guest
    //    from flooding the audit with failed lookups), then resolve on the host (bounded, cancelled on stop);
    //    only permitted addresses.
    if (hooks.admit && !hooks.admit()) return refuse(policy::Answer::unavailable, "refused", "rate_limited");
    std::vector<sockaddr_storage> candidates;
    const int resolved = upstream.resolve(head.host, head.port, limits.resolve_ms, hooks.stop, candidates);
    if (stopping()) return finish("refused", "stopped");
    if (resolved != 0 || candidates.empty())
        return refuse(policy::Answer::bad_gateway, "failed", resolved == WSAETIMEDOUT ? "resolve_timeout" : "resolve_failed",
                      resolved ? resolved : WSAHOST_NOT_FOUND);
    std::vector<sockaddr_storage> usable;
    for (const auto& candidate : candidates)
        if (upstream.permitted(candidate)) usable.push_back(candidate);
    if (usable.empty()) {
        audit.address = address_text(candidates.front());
        // A special-purpose range, a public address that is this host's own or a LAN neighbour's, or one whose
        // route could not be told: the upstream says which when it can.
        if (upstream.refusal) {
            const Refusal why = upstream.refusal(candidates.front());
            return refuse(policy::Answer::forbidden, "refused", why.reason, why.error);
        }
        return refuse(policy::Answer::forbidden, "refused", public_address(candidates.front()) ? "local_or_lan_address" : "non_public_address");
    }

    // 4. Connect, all candidates within one deadline.
    const auto connect_deadline = Clock::now() + std::chrono::milliseconds(limits.connect_ms);
    int last_error = 0;
    for (const auto& candidate : usable) {
        if (stopping()) return finish("refused", "stopped");
        const unsigned long left = remaining_ms(connect_deadline);
        if (left == 0) break;
        int error = 0;
        const SOCKET connected = upstream.connect(candidate, left, hooks.stop, error);
        if (connected != INVALID_SOCKET) {
            remote.own(connected);
            audit.address = address_text(candidate);
            break;
        }
        last_error = error;
    }
    if (stopping()) return finish("refused", "stopped");
    if (remote.get() == INVALID_SOCKET) {
        const bool timed_out = remaining_ms(connect_deadline) == 0 || last_error == WSAETIMEDOUT;
        return refuse(timed_out ? policy::Answer::gateway_timeout : policy::Answer::bad_gateway, "failed",
                      timed_out ? "connect_timeout" : "connect_failed", last_error ? last_error : WSAETIMEDOUT);
    }
    set_send_timeout(remote.get(), limits.send_ms);

    // 5. Established; early tunnel bytes go first.
    if (!send_all(guest.get(), policy::response(policy::Answer::established))) return finish("allowed", "guest_send_failed", WSAGetLastError());
    if (bytes.size() > head.consumed) {
        if (!send_all(remote.get(), bytes.data() + head.consumed, bytes.size() - head.consumed))
            return finish("allowed", "upstream_send_failed", WSAGetLastError());
        audit.sent += bytes.size() - head.consumed;
    }
    bytes.clear();
    bytes.shrink_to_fit();

    // 6. Relay until both directions end, a side fails, the tunnel idles or the listener stops. A side that ends
    //    its sending is passed on as a half close, so a response still flows after the request side is done; a
    //    side that fails (reset) ends the tunnel at once.
    bool from_guest = true, from_remote = true;
    const char* reason = "closed";
    int error = 0;
    auto last = Clock::now();
    std::vector<char> buffer(0x10000);
    while (from_guest || from_remote) {
        if (stopping()) { reason = "stopped"; break; }
        fd_set readable;
        FD_ZERO(&readable);
        if (from_guest) FD_SET(guest.get(), &readable);
        if (from_remote) FD_SET(remote.get(), &readable);
        timeval tick{1, 0};
        const int ready = select(0, &readable, nullptr, nullptr, &tick);
        if (ready == SOCKET_ERROR) { reason = "relay_error"; error = WSAGetLastError(); break; }
        if (ready == 0) {
            if (elapsed_ms(last) >= limits.idle_ms) { reason = "idle_timeout"; break; }
            continue;
        }
        if (from_guest && FD_ISSET(guest.get(), &readable)) {
            const int got = recv(guest.get(), buffer.data(), static_cast<int>(buffer.size()), 0);
            if (got > 0) {
                if (!send_all(remote.get(), buffer.data(), static_cast<std::size_t>(got))) { reason = "upstream_send_failed"; error = WSAGetLastError(); break; }
                audit.sent += static_cast<std::uint64_t>(got);
                last = Clock::now();
            } else if (got == 0) {
                from_guest = false;
                shutdown(remote.get(), SD_SEND);
            } else {
                reason = stopping() ? "stopped" : "guest_error";
                error = WSAGetLastError();
                break;
            }
        }
        if (from_remote && FD_ISSET(remote.get(), &readable)) {
            const int got = recv(remote.get(), buffer.data(), static_cast<int>(buffer.size()), 0);
            if (got > 0) {
                if (!send_all(guest.get(), buffer.data(), static_cast<std::size_t>(got))) { reason = "guest_send_failed"; error = WSAGetLastError(); break; }
                audit.received += static_cast<std::uint64_t>(got);
                last = Clock::now();
            } else if (got == 0) {
                from_remote = false;
                shutdown(guest.get(), SD_SEND);
            } else {
                reason = stopping() ? "stopped" : "upstream_error";
                error = WSAGetLastError();
                break;
            }
        }
    }
    return finish("allowed", reason, std::string_view(reason) == "stopped" ? 0 : error);
}

std::string audit_line(const Audit& audit) {
    nlohmann::json line = {{"at", audit.at}, {"host", audit.host}, {"port", audit.port}, {"address", audit.address},
                           {"decision", audit.decision}, {"reason", audit.reason}, {"sent", audit.sent},
                           {"received", audit.received}, {"duration_ms", audit.duration_ms}};
    if (audit.error) line["error"] = audit.error;
    return line.dump();
}

Bucket::Bucket(double rate, double burst) : rate_(rate), burst_(burst), tokens_(burst), last_(Clock::now()) {}
bool Bucket::take() {
    std::lock_guard lock(mutex_);
    const auto now = Clock::now();
    tokens_ = std::min(burst_, tokens_ + rate_ * std::chrono::duration<double>(now - last_).count());
    last_ = now;
    if (tokens_ < 1.0) return false;
    tokens_ -= 1.0;
    return true;
}
Bucket& host_bucket() {
    // About 40 new upstream connections a second for the whole host: far below what TIME_WAIT (120 s) would need
    // to empty the default 16384 ephemeral ports.
    static Bucket bucket(40.0, 80.0);
    return bucket;
}

struct Listener::State {
    mutable std::mutex mutex;          // listener socket and accept thread
    SOCKET listener = INVALID_SOCKET;
    std::thread accept_thread;
    std::atomic<bool> stopping{false};
    Options options;
    std::unique_ptr<Bucket> bucket;    // this workspace's new-tunnel rate (set once in adopt, before any tunnel)
    std::mutex tunnels_mutex;          // the sockets open tunnels own (stop() shuts them down)
    std::set<SOCKET> tunnels;
    std::atomic<long> active{0};
    std::atomic<std::uint64_t> accepted{0}, allowed{0}, refused{0}, failed{0}, over_limit{0}, rate_limited{0};
    std::atomic<std::uint64_t> audit_dropped{0}, audit_dropped_refused{0};
    std::mutex audit_mutex;            // one writer at a time; the byte budgets
    std::uint64_t main_bytes = 0, refused_bytes = 0;
    bool main_noted = false, refused_noted = false;

    bool write_line(const std::string& line) {  // audit_mutex held; true when the whole line is in the file
        HANDLE file = CreateFileW(options.audit_path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        const bool whole = WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr) && written == line.size();
        CloseHandle(file);
        return whole;
    }
    void note(const char* reason) {  // audit_mutex held; one short line from the slack kept for notes
        Audit marker;
        marker.at = utc_now();
        marker.decision = "note";
        marker.reason = reason;
        (void)write_line(audit_line(marker) + "\n");  // a note that cannot be written changes no count
    }
    void record(const Audit& audit) {
        // Only a tunnel that ran (allowed) is kept in the main budget. Refusals and failures before or at the
        // connect (a guest can produce those cheaply, e.g. lookups of made-up names under a wildcard) share the
        // second budget, so they can never push a tunnel's line out.
        const bool secondary = audit.decision != "allowed";
        if (audit.decision == "allowed") ++allowed;
        else if (audit.decision == "failed") ++failed;
        else ++refused;
        if (audit.reason == "rate_limited") ++rate_limited;
        if (options.audit_path.empty()) return;
        std::string line;
        try { line = audit_line(audit) + "\n"; } catch (...) { ++(secondary ? audit_dropped_refused : audit_dropped); return; }
        std::lock_guard lock(audit_mutex);
        constexpr std::uint64_t slack = 1024;  // for the two note lines
        const std::uint64_t refused_budget = options.max_audit_bytes / 4;
        const std::uint64_t main_budget = options.max_audit_bytes - refused_budget;
        if (secondary) {
            if (refused_bytes + line.size() > refused_budget) {
                ++audit_dropped_refused;
                if (!refused_noted) { refused_noted = true; note("refused_or_failed_lines_truncated"); }
                return;
            }
        } else if (main_bytes + line.size() + slack > main_budget) {
            ++audit_dropped;
            if (!main_noted) { main_noted = true; note("audit_truncated"); }
            return;
        }
        // A line that could not be written (the disk is full, the file is locked) is counted as dropped in its own
        // kind and costs its budget nothing.
        if (!write_line(line)) { ++(secondary ? audit_dropped_refused : audit_dropped); return; }
        (secondary ? refused_bytes : main_bytes) += line.size();
    }
};

Listener::Listener() : state_(std::make_shared<State>()) {}
Listener::~Listener() { stop(0); }

int Listener::start(const GUID& vm_id, Options options) {
    // The broker uses no other socket; Winsock stays initialized for the process lifetime (reference counted).
    static const int winsock = [] { WSADATA data{}; return WSAStartup(MAKEWORD(2, 2), &data); }();
    if (winsock != 0) return winsock;
    SOCKET socket = ::socket(AF_HYPERV, SOCK_STREAM, HV_PROTOCOL_RAW);
    if (socket == INVALID_SOCKET) return WSAGetLastError();
    SOCKADDR_HV address{};
    address.Family = AF_HYPERV;
    address.VmId = vm_id;
    address.ServiceId = dbi::egress::kDbiEgressService;
    if (bind(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR || listen(socket, 16) == SOCKET_ERROR) {
        const int error = WSAGetLastError();
        closesocket(socket);
        return error;
    }
    return adopt(socket, std::move(options));
}

int Listener::adopt(SOCKET socket, Options options) {
    std::lock_guard lock(state_->mutex);
    if (state_->listener != INVALID_SOCKET || state_->stopping) { closesocket(socket); return WSAEALREADY; }
    // accept() after select() must not hang on a connection that went away: the listener is non-blocking (an
    // accepted socket inherits that and is made blocking again).
    u_long nonblocking = 1;
    if (ioctlsocket(socket, FIONBIO, &nonblocking) == SOCKET_ERROR) { const int error = WSAGetLastError(); closesocket(socket); return error; }
    if (!options.upstream.resolve || !options.upstream.connect || !options.upstream.permitted) options.upstream = system_upstream();
    if (options.max_tunnels < 1) options.max_tunnels = 1;
    if (!options.audit_path.empty()) {
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (GetFileAttributesExW(options.audit_path.c_str(), GetFileExInfoStandard, &data))
            state_->main_bytes = (std::uint64_t{data.nFileSizeHigh} << 32) | data.nFileSizeLow;
    }
    try { state_->bucket = std::make_unique<Bucket>(options.tunnels_per_second, options.tunnel_burst); }
    catch (...) { closesocket(socket); return WSAENOBUFS; }
    state_->options = std::move(options);
    state_->listener = socket;
    auto state = state_;
    try {
        state_->accept_thread = std::thread([state, socket] {
            while (!state->stopping) {
                const int ready = wait_readable(socket, 250);
                if (ready < 0) { Sleep(100); continue; }  // a failing select must not spin
                if (ready == 0) continue;
                SOCKET guest = accept(socket, nullptr, nullptr);
                if (guest == INVALID_SOCKET) { Sleep(10); continue; }
                ++state->accepted;
                try {
                    u_long blocking = 0;
                    ioctlsocket(guest, FIONBIO, &blocking);
                    if (state->active.fetch_add(1) >= state->options.max_tunnels) {
                        --state->active;
                        ++state->over_limit;
                        set_send_timeout(guest, 2000);
                        send_all(guest, policy::response(policy::Answer::unavailable, "too_many_tunnels"));
                        drain(guest, 200);  // short: this is the accept thread
                        closesocket(guest);
                        guest = INVALID_SOCKET;
                        Audit audit;
                        audit.at = utc_now();
                        audit.decision = "refused";
                        audit.reason = "too_many_tunnels";
                        state->record(audit);
                        continue;
                    }
                    try {
                        std::thread([state, guest] {
                            Audit audit;
                            try {
                                Hooks hooks;
                                hooks.stop = &state->stopping;
                                hooks.opened = [state](SOCKET s) { std::lock_guard lock(state->tunnels_mutex); state->tunnels.insert(s); };
                                hooks.closing = [state](SOCKET s) { std::lock_guard lock(state->tunnels_mutex); state->tunnels.erase(s); };
                                hooks.admit = [state] { return state->bucket->take() && host_bucket().take(); };
                                audit = serve(guest, state->options.rules, state->options.limits, state->options.upstream, hooks);
                            } catch (...) {
                                // serve() closed its sockets while unwinding (or never got to own the guest one).
                                audit.at = utc_now();
                                audit.decision = "failed";
                                audit.reason = "proxy_error";
                            }
                            try { state->record(audit); } catch (...) {}
                            --state->active;
                        }).detach();
                    } catch (...) {
                        --state->active;
                        set_send_timeout(guest, 2000);
                        send_all(guest, policy::response(policy::Answer::unavailable, "thread_unavailable"));
                        drain(guest, 200);
                        closesocket(guest);
                        guest = INVALID_SOCKET;
                        Audit audit;
                        audit.at = utc_now();
                        audit.decision = "failed";
                        audit.reason = "thread_unavailable";
                        state->record(audit);
                    }
                } catch (...) {
                    if (guest != INVALID_SOCKET) closesocket(guest);
                    ++state->failed;
                }
            }
            closesocket(socket);
            std::lock_guard lock(state->mutex);
            state->listener = INVALID_SOCKET;
        });
    } catch (...) {
        state_->listener = INVALID_SOCKET;
        closesocket(socket);
        return WSAENOBUFS;
    }
    return 0;
}

bool Listener::stop(unsigned long wait_ms) noexcept {
    std::thread waiting;
    {
        std::lock_guard lock(state_->mutex);
        state_->stopping = true;
        waiting = std::move(state_->accept_thread);
    }
    if (waiting.joinable()) waiting.join();  // the loop wakes within 250 ms and closes the listener itself
    {
        std::lock_guard lock(state_->tunnels_mutex);
        for (SOCKET socket : state_->tunnels) shutdown(socket, SD_BOTH);
    }
    const auto deadline = Clock::now() + std::chrono::milliseconds(wait_ms);
    while (state_->active > 0 && Clock::now() < deadline) Sleep(50);
    return state_->active == 0;
}

bool Listener::running() const {
    std::lock_guard lock(state_->mutex);
    return state_->listener != INVALID_SOCKET && !state_->stopping;
}

Counters Listener::counters() const {
    Counters counters;
    counters.accepted = state_->accepted;
    counters.allowed = state_->allowed;
    counters.refused = state_->refused;
    counters.failed = state_->failed;
    counters.over_limit = state_->over_limit;
    counters.rate_limited = state_->rate_limited;
    counters.audit_dropped = state_->audit_dropped;
    counters.audit_dropped_refused = state_->audit_dropped_refused;
    counters.active = state_->active;
    return counters;
}

}  // namespace dbi::runtime::egress
