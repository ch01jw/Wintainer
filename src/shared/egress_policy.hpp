#pragma once
// Controlled network for a workspace (commercialization gap 4, D-20261103-05): the guest has no NIC; its apps
// reach a guest-local proxy endpoint whose connections are relayed over AF_HYPERV to a host egress proxy. The
// host decides every connection with the pure rules below, so the decision never depends on anything inside the
// VM. Everything a guest sends is untrusted input.
//
//   * Only HTTPS tunnels: "CONNECT host:port HTTP/1.1". Plain HTTP and every other method are refused.
//   * Allow list: "example.com" (that name only), "*.example.com" (its subdomains only), default port 443,
//     "name:port" for another port. Names are ASCII (IDN as xn--), at least two labels, the last starting with
//     a letter, so no IP literal or numeric form can be written or requested.
//   * The host resolves the name itself and connects only to public unicast addresses: loopback, private,
//     link-local, CGNAT, multicast, documentation, benchmarking, reserved and tunnelled/embedded IPv4 ranges are
//     refused, which keeps the host, its LAN and its local services out of reach through an allowed name.
// Pure data: no socket, no DNS, no allocation beyond std::string.
#include <guiddef.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dbi::egress {

// {42797f93-28a7-4e76-999a-05935c9e3f4f}: our own id for the egress relay. The guest connects out (VmId = parent)
// and the host proxy binds the workspace's container id, so it only ever accepts that VM. Listed in the
// container's HvSocket ServiceTable only when the workspace's network mode is "proxy". Not a platform id.
constexpr GUID kDbiEgressService = {0x42797f93, 0x28a7, 0x4e76, {0x99, 0x9a, 0x05, 0x93, 0x5c, 0x9e, 0x3f, 0x4f}};
constexpr std::uint16_t kGuestProxyPort = 3128;  // the guest-local endpoint, 127.0.0.1 only

constexpr std::size_t kMaxHead = 8192;        // request head bytes the host reads before it decides
constexpr std::size_t kMaxRules = 64;         // allow-list entries per workspace
constexpr std::size_t kMaxName = 253;         // DNS name length without the trailing dot
constexpr std::uint16_t kDefaultPort = 443;

struct Rule {
    std::string host;      // normalized: lowercase, no trailing dot
    bool subdomains{};     // "*.host": names below host, not host itself
    std::uint16_t port{kDefaultPort};
    bool operator==(const Rule&) const = default;
};

namespace detail {
constexpr char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }
constexpr bool alpha(char c) { return c >= 'a' && c <= 'z'; }
constexpr bool digit(char c) { return c >= '0' && c <= '9'; }
inline bool valid_label(std::string_view label) {
    if (label.empty() || label.size() > 63) return false;
    if (label.front() == '-' || label.back() == '-') return false;
    for (char c : label)
        if (!alpha(c) && !digit(c) && c != '-' && c != '_') return false;
    return true;
}
// "1".."65535", digits only, no sign, no leading zeros beyond a single "0" (which is refused anyway).
inline std::optional<std::uint16_t> parse_port(std::string_view text) {
    if (text.empty() || text.size() > 5) return std::nullopt;
    if (text.size() > 1 && text.front() == '0') return std::nullopt;
    std::uint32_t value = 0;
    for (char c : text) {
        if (!digit(c)) return std::nullopt;
        value = value * 10 + static_cast<std::uint32_t>(c - '0');
    }
    if (value == 0 || value > 65535) return std::nullopt;
    return static_cast<std::uint16_t>(value);
}
}  // namespace detail

// A host name as the proxy compares it: ASCII letters, digits, '-', '_' in dot-separated labels, lowercased, one
// trailing dot dropped, two labels or more, the last label starting with a letter (so "10.0.0.1", "0x7f.1" and
// "[::1]" are not names).
inline std::optional<std::string> normalize_host(std::string_view text) {
    if (!text.empty() && text.back() == '.') text.remove_suffix(1);
    if (text.empty() || text.size() > kMaxName) return std::nullopt;
    std::string host;
    host.reserve(text.size());
    for (char c : text) host.push_back(detail::lower(c));
    std::size_t labels = 0, start = 0;
    while (true) {
        const std::size_t dot = host.find('.', start);
        const std::string_view label = std::string_view(host).substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (!detail::valid_label(label)) return std::nullopt;
        ++labels;
        if (dot == std::string::npos) {
            if (!detail::alpha(label.front())) return std::nullopt;
            break;
        }
        start = dot + 1;
    }
    if (labels < 2) return std::nullopt;
    return host;
}

// One allow-list entry: "example.com", "*.example.com", either with ":port". Anything else is refused with a
// short reason (shown to the person who wrote the list).
inline std::optional<Rule> parse_rule(std::string_view text, std::string* why = nullptr) {
    auto fail = [&](const char* reason) -> std::optional<Rule> { if (why) *why = reason; return std::nullopt; };
    Rule rule;
    if (text.size() >= 2 && text[0] == '*' && text[1] == '.') { rule.subdomains = true; text.remove_prefix(2); }
    if (text.find('*') != std::string_view::npos) return fail("wildcard_only_as_leading_label");
    if (text.find('[') != std::string_view::npos || text.find(']') != std::string_view::npos) return fail("ip_literal");
    const std::size_t colon = text.rfind(':');
    if (colon != std::string_view::npos) {
        const auto port = detail::parse_port(text.substr(colon + 1));
        if (!port) return fail("invalid_port");
        rule.port = *port;
        text = text.substr(0, colon);
    }
    if (!text.empty() && text.back() == '.') return fail("trailing_dot");
    auto host = normalize_host(text);
    if (!host) return fail("invalid_host");
    rule.host = std::move(*host);
    return rule;
}

// The whole list: one entry per element; duplicates collapse; more than kMaxRules is refused.
inline std::optional<std::vector<Rule>> parse_rules(const std::vector<std::string>& entries, std::string* why = nullptr) {
    std::vector<Rule> rules;
    for (const auto& entry : entries) {
        std::string reason;
        auto rule = parse_rule(entry, &reason);
        if (!rule) { if (why) *why = entry + ": " + reason; return std::nullopt; }
        bool seen = false;
        for (const auto& existing : rules) seen = seen || existing == *rule;
        if (!seen) rules.push_back(std::move(*rule));
        if (rules.size() > kMaxRules) { if (why) *why = "too_many_rules"; return std::nullopt; }
    }
    return rules;
}

// host must already be normalized.
inline bool matches(const Rule& rule, std::string_view host, std::uint16_t port) {
    if (port != rule.port) return false;
    if (!rule.subdomains) return host == rule.host;
    return host.size() > rule.host.size() + 1 && host.ends_with(rule.host) && host[host.size() - rule.host.size() - 1] == '.';
}
inline bool allowed(const std::vector<Rule>& rules, std::string_view host, std::uint16_t port) {
    for (const auto& rule : rules)
        if (matches(rule, host, port)) return true;
    return false;
}

// ---- the request head ----
enum class HeadStatus { incomplete, connect, not_connect, bad_request, too_large };
struct Head {
    HeadStatus status{HeadStatus::incomplete};
    std::string host;              // normalized, when status == connect
    std::uint16_t port{};
    std::size_t consumed{};        // bytes of the head including the final CRLFCRLF; the rest is tunnel data
    const char* reason = "";       // why it was refused
};

// Reads the bytes received so far. A head ends at the first CRLFCRLF; it must arrive within kMaxHead bytes.
// Request line exactly "METHOD SP target SP HTTP/1.x"; header fields are read only for well-formedness (no NUL,
// no bare CR or LF, no obsolete line folding) and otherwise ignored.
inline Head parse_head(std::string_view bytes) {
    Head head;
    const std::size_t end = bytes.find("\r\n\r\n");
    if (end == std::string_view::npos) {
        if (bytes.size() >= kMaxHead) { head.status = HeadStatus::too_large; head.reason = "head_too_large"; }
        return head;
    }
    if (end + 4 > kMaxHead) { head.status = HeadStatus::too_large; head.reason = "head_too_large"; return head; }
    head.consumed = end + 4;
    const std::string_view text = bytes.substr(0, end + 2);  // every line keeps its CRLF
    auto bad = [&](const char* reason) { head.status = HeadStatus::bad_request; head.reason = reason; return head; };
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\0') return bad("nul_byte");
        if (c == '\r' && (i + 1 >= text.size() || text[i + 1] != '\n')) return bad("bare_cr");
        if (c == '\n' && (i == 0 || text[i - 1] != '\r')) return bad("bare_lf");
    }
    const std::size_t line_end = text.find("\r\n");
    const std::string_view line = text.substr(0, line_end);
    for (std::size_t at = line_end + 2; at < text.size();) {
        const std::size_t next = text.find("\r\n", at);
        const std::string_view field = text.substr(at, next - at);
        if (field.empty() || field.front() == ' ' || field.front() == '\t') return bad("bad_header_field");
        const std::size_t colon = field.find(':');
        if (colon == std::string_view::npos || colon == 0) return bad("bad_header_field");
        at = next + 2;
    }
    const std::size_t sp1 = line.find(' ');
    const std::size_t sp2 = sp1 == std::string_view::npos ? std::string_view::npos : line.find(' ', sp1 + 1);
    if (sp1 == std::string_view::npos || sp2 == std::string_view::npos || line.find(' ', sp2 + 1) != std::string_view::npos)
        return bad("bad_request_line");
    const std::string_view method = line.substr(0, sp1), target = line.substr(sp1 + 1, sp2 - sp1 - 1), version = line.substr(sp2 + 1);
    if (method.empty() || target.empty()) return bad("bad_request_line");
    if (version != "HTTP/1.1" && version != "HTTP/1.0") return bad("bad_version");
    if (method != "CONNECT") { head.status = HeadStatus::not_connect; head.reason = "http_not_supported"; return head; }
    if (target.find('[') != std::string_view::npos) return bad("ip_literal");
    const std::size_t colon = target.rfind(':');
    if (colon == std::string_view::npos) return bad("connect_needs_port");
    const auto port = detail::parse_port(target.substr(colon + 1));
    if (!port) return bad("invalid_port");
    auto host = normalize_host(target.substr(0, colon));
    if (!host) return bad("invalid_host");
    head.status = HeadStatus::connect;
    head.host = std::move(*host);
    head.port = *port;
    return head;
}

// ---- addresses the host connects to ----
// Public unicast only. Everything special-purpose (RFC 6890 and friends) is refused, including forms that embed
// or tunnel an IPv4 address, so an allowed name that resolves to 127.0.0.1, 10.x, 169.254.x or ::ffff:192.168.x
// is not reachable.
inline bool public_v4(const std::array<std::uint8_t, 4>& a) {
    const std::uint32_t v = (std::uint32_t{a[0]} << 24) | (std::uint32_t{a[1]} << 16) | (std::uint32_t{a[2]} << 8) | a[3];
    struct Range { std::uint32_t base; int bits; };
    constexpr Range refused[] = {
        {0x00000000, 8},   // 0/8 "this network"
        {0x0A000000, 8},   // 10/8 private
        {0x64400000, 10},  // 100.64/10 CGNAT
        {0x7F000000, 8},   // 127/8 loopback
        {0xA9FE0000, 16},  // 169.254/16 link-local
        {0xAC100000, 12},  // 172.16/12 private
        {0xC0000000, 24},  // 192.0.0/24 IETF protocol assignments
        {0xC0000200, 24},  // 192.0.2/24 documentation
        {0xC0586300, 24},  // 192.88.99/24 6to4 relay anycast
        {0xC0A80000, 16},  // 192.168/16 private
        {0xC6120000, 15},  // 198.18/15 benchmarking
        {0xC6336400, 24},  // 198.51.100/24 documentation
        {0xCB007100, 24},  // 203.0.113/24 documentation
        {0xE0000000, 4},   // 224/4 multicast
        {0xF0000000, 4},   // 240/4 reserved, includes 255.255.255.255
    };
    for (const auto& range : refused) {
        const std::uint32_t mask = range.bits == 0 ? 0 : (0xFFFFFFFFu << (32 - range.bits));
        if ((v & mask) == range.base) return false;
    }
    return true;
}
inline bool public_v6(const std::array<std::uint8_t, 16>& a) {
    // Global unicast is 2000::/3; everything outside it (::, ::1, ::ffff:0:0/96, 64:ff9b::/96, fc00::/7, fe80::/10,
    // fec0::/10, ff00::/8, ...) is refused.
    if ((a[0] & 0xE0) != 0x20) return false;
    const std::uint16_t w0 = static_cast<std::uint16_t>((a[0] << 8) | a[1]);
    const std::uint16_t w1 = static_cast<std::uint16_t>((a[2] << 8) | a[3]);
    if (w0 == 0x2002) return false;                                // 2002::/16 6to4 (embeds IPv4)
    if (w0 == 0x2001 && w1 == 0x0000) return false;                // 2001::/32 Teredo (embeds IPv4)
    if (w0 == 0x2001 && w1 == 0x0db8) return false;                // 2001:db8::/32 documentation
    if (w0 == 0x2001 && (w1 & 0xFFF0) == 0x0010) return false;     // 2001:10::/28 ORCHID
    if (w0 == 0x2001 && (w1 & 0xFFF0) == 0x0020) return false;     // 2001:20::/28 ORCHIDv2
    if (w0 == 0x2001 && w1 == 0x0002 && a[4] == 0 && a[5] == 0) return false;  // 2001:2::/48 benchmarking
    if (w0 == 0x3fff && (w1 & 0xF000) == 0x0000) return false;     // 3fff::/20 documentation (RFC 9637)
    return true;
}

// ---- what the host answers ----
enum class Answer { established, bad_request, forbidden, method_not_allowed, request_timeout, head_too_large, bad_gateway, gateway_timeout, unavailable };
inline std::string response(Answer answer, std::string_view reason = {}) {
    // reason is one of this file's fixed tokens (or a fixed token of the proxy); it is never guest text.
    const char* status = "";
    switch (answer) {
    case Answer::established: return "HTTP/1.1 200 Connection Established\r\nProxy-Agent: Wintainer\r\n\r\n";
    case Answer::bad_request: status = "400 Bad Request"; break;
    case Answer::forbidden: status = "403 Forbidden"; break;
    case Answer::method_not_allowed: status = "405 Method Not Allowed"; break;
    case Answer::request_timeout: status = "408 Request Timeout"; break;
    case Answer::head_too_large: status = "431 Request Header Fields Too Large"; break;
    case Answer::bad_gateway: status = "502 Bad Gateway"; break;
    case Answer::gateway_timeout: status = "504 Gateway Timeout"; break;
    case Answer::unavailable: status = "503 Service Unavailable"; break;
    }
    std::string text = "HTTP/1.1 ";
    text += status;
    text += "\r\nProxy-Agent: Wintainer\r\n";
    if (!reason.empty()) { text += "X-Wintainer-Reason: "; text += reason; text += "\r\n"; }
    if (answer == Answer::method_not_allowed) text += "Allow: CONNECT\r\n";
    text += "Content-Length: 0\r\nConnection: close\r\n\r\n";
    return text;
}

}  // namespace dbi::egress
