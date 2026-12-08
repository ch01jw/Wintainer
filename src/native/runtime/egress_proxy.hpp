#pragma once
// Host egress proxy for a workspace in network mode "proxy" (commercialization gap 4, D-20261103-05). One guest
// connection per serve() call: read the CONNECT head within a deadline, decide with shared/egress_policy.hpp,
// resolve the name on the host (bounded, cancelled on stop), connect only to a permitted address (public unicast,
// not one of this host's own addresses, not a LAN neighbour reached on-link), answer, then relay bytes both ways
// until a side closes, a side fails, the tunnel idles or the listener stops. Every connection ends in exactly one
// Audit record. The guest socket can be an AF_HYPERV stream (production) or any stream socket (tests); the
// upstream side is injectable.
#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../../shared/egress_policy.hpp"

namespace dbi::runtime::egress {

struct Limits {
    unsigned long head_ms = 10000;        // the guest must send the whole head within this
    unsigned long resolve_ms = 5000;      // name resolution on the host; cancelled after this
    unsigned long connect_ms = 10000;     // upstream connect, all candidate addresses together
    unsigned long idle_ms = 300000;       // no byte either way for this long closes the tunnel
    unsigned long send_ms = 30000;        // one blocked send to either side
};

struct Audit {
    std::string at;              // UTC, ISO 8601 with milliseconds
    std::string host;            // normalized name; empty when the head was refused before a name was read
    std::uint16_t port{};
    std::string address;         // the address connected to (or the first refused one); empty when none
    std::string decision;        // "allowed" (tunnel ran), "refused" (policy, limit or malformed), "failed" (upstream/proxy)
    std::string reason;          // a fixed token
    int error{};                 // the WSA/EAI code behind a failure, 0 when none
    std::uint64_t sent{};        // guest -> upstream bytes after the head (including early tunnel bytes)
    std::uint64_t received{};    // upstream -> guest bytes
    std::uint64_t duration_ms{};
};

// What a caller (the Listener) gives serve(). stop is checked between steps and while waiting. opened/closing
// bracket every socket serve() owns, so the caller can shut them down from another thread without racing the
// close (closing runs before closesocket, both on serve()'s thread). admit is asked once, after the allow list and
// before the name is resolved (it guards the host's DNS and ephemeral ports, and a flood of made-up names under a
// wildcard costs no lookup); false answers 503 rate_limited.
struct Hooks {
    const std::atomic<bool>* stop = nullptr;
    std::function<void(SOCKET)> opened;
    std::function<void(SOCKET)> closing;
    std::function<bool()> admit;
};

// Why an address may not be used, for the audit line: a fixed token and the error behind it (0 when none).
struct Refusal {
    const char* reason;
    int error;
};

// The upstream side. resolve() returns 0 or a WSA/EAI error (WSAETIMEDOUT after timeout_ms, WSA_E_CANCELLED on
// stop) and fills candidates in resolver order; connect() returns a connected blocking socket or INVALID_SOCKET
// with error set; permitted() says whether an address may be used; refusal() (optional) says why permitted()
// refused one (absent: local_or_lan_address for a public address, non_public_address otherwise).
struct Upstream {
    std::function<int(const std::string& host, std::uint16_t port, unsigned long timeout_ms, const std::atomic<bool>* stop,
                      std::vector<sockaddr_storage>& candidates)> resolve;
    std::function<SOCKET(const sockaddr_storage& address, unsigned long timeout_ms, const std::atomic<bool>* stop, int& error)> connect;
    std::function<bool(const sockaddr_storage& address)> permitted;
    std::function<Refusal(const sockaddr_storage& address)> refusal;
};

// GetAddrInfoExW (DNS only, the name made absolute so no suffix search applies, bounded and cancellable), a
// non-blocking connect bounded by its timeout, permitted = public_address && !local_or_lan, and refusal naming
// non_public_address, local_or_lan_address or route_unknown (with the IP Helper error).
Upstream system_upstream();
bool public_address(const sockaddr_storage& address);
// Where an address is from this host: one of its own unicast addresses (own), a destination whose best route is
// on-link through an Ethernet or Wi-Fi interface (lan: a LAN neighbour, public address or not; on-link routes of
// tunnel or PPP interfaces do not count), any other routed destination (remote), or unknown when a lookup failed
// (error set to the IP Helper code).
enum class Locality { remote, own, lan, unknown };
Locality locality(const sockaddr_storage& address, unsigned long* error = nullptr);
// locality() != remote: anything that cannot be decided counts as local (the connection is refused).
bool local_or_lan(const sockaddr_storage& address);
std::string address_text(const sockaddr_storage& address);

// Serves one guest connection to its end and closes `guest` (also when an exception escapes, which only
// std::bad_alloc can).
Audit serve(SOCKET guest, const std::vector<dbi::egress::Rule>& rules, const Limits& limits, const Upstream& upstream,
            const Hooks& hooks = {});

// The record as one JSON line (no trailing newline).
std::string audit_line(const Audit& audit);

// A token bucket (rate per second, burst); take() is thread-safe.
class Bucket {
public:
    Bucket(double rate, double burst);
    bool take();

private:
    std::mutex mutex_;
    double rate_, burst_, tokens_;
    std::chrono::steady_clock::time_point last_;
};
// Every listener in this process also takes from this one: the ephemeral ports are the host's.
Bucket& host_bucket();

// Counters a listener reports (status).
struct Counters {
    std::uint64_t accepted{}, allowed{}, refused{}, failed{}, over_limit{}, rate_limited{}, audit_dropped{}, audit_dropped_refused{};
    long active{};
};

// The broker's listener for one workspace: binds AF_HYPERV {VmId = the workspace's container id, ServiceId =
// kDbiEgressService} (no wildcard), serves each guest connection on its own thread (at most max_tunnels at once;
// more are answered 503 too_many_tunnels), limits new upstream connections (tunnels_per_second / tunnel_burst,
// and host_bucket()), and appends one audit line per connection to audit_path. The audit budget is split: lines of
// tunnels that ran (allowed) use three quarters of max_audit_bytes; refused and failed lines (cheap for a guest to
// produce) share the other quarter, so they can never push a tunnel's line out. A budget that runs out leaves one
// note line and counts what it drops; a line that cannot be written is counted as dropped in its own kind.
class Listener {
public:
    struct Options {
        std::vector<dbi::egress::Rule> rules;
        Limits limits;
        long max_tunnels = 32;
        double tunnels_per_second = 10;
        double tunnel_burst = 30;
        std::wstring audit_path;
        std::uint64_t max_audit_bytes = 16ull << 20;
        Upstream upstream;  // defaults to system_upstream() when empty
    };
    Listener();
    ~Listener();
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;
    // 0, or the WSA error of socket/bind/listen (the listener is then not running).
    int start(const GUID& vm_id, Options options);
    // The same service on a socket that already listens (tests use loopback TCP). Takes ownership.
    int adopt(SOCKET listening, Options options);
    // Ends the accept loop (which closes the listening socket), shuts every open tunnel's sockets down and waits up
    // to wait_ms for the tunnel threads; true when none is left (their audit lines are then all written).
    bool stop(unsigned long wait_ms = 3000) noexcept;
    bool running() const;
    Counters counters() const;

private:
    struct State;
    std::shared_ptr<State> state_;
};

}  // namespace dbi::runtime::egress
