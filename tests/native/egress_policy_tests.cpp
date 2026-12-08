// Controlled-network rules (shared/egress_policy.hpp): the allow list, the CONNECT head the host reads from a
// guest, and which resolved addresses the host may connect to. Pure data; no socket, DNS or VM.
#include <Windows.h>
#include "shared/egress_policy.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace dbi::egress;
int checks = 0;
void expect(bool condition, const char* what) {
    ++checks;
    if (!condition) throw std::runtime_error(what);
}
std::string why_of(std::string_view text) {
    std::string why;
    (void)parse_rule(text, &why);
    return why;
}
std::array<std::uint8_t, 4> v4(int a, int b, int c, int d) {
    return {static_cast<std::uint8_t>(a), static_cast<std::uint8_t>(b), static_cast<std::uint8_t>(c), static_cast<std::uint8_t>(d)};
}
std::array<std::uint8_t, 16> v6(std::initializer_list<int> words) {
    std::array<std::uint8_t, 16> a{};
    std::size_t i = 0;
    for (int w : words) { a[i++] = static_cast<std::uint8_t>(w >> 8); a[i++] = static_cast<std::uint8_t>(w & 0xFF); }
    return a;
}
}

int main() {
    try {
        // ---- names ----
        expect(normalize_host("Example.COM") == std::optional<std::string>("example.com"), "names are lowercased");
        expect(normalize_host("example.com.") == std::optional<std::string>("example.com"), "one trailing dot is dropped");
        expect(!normalize_host("example.com.."), "two trailing dots refused");
        expect(!normalize_host("localhost"), "single-label name refused");
        expect(!normalize_host("10.0.0.1"), "dotted IPv4 is not a name");
        expect(!normalize_host("0x7f.0.0.1"), "numeric forms are not names");
        expect(!normalize_host("127.0.0.0x1"), "hex last label is not a name");
        expect(!normalize_host("example.123"), "numeric top label refused");
        expect(!normalize_host("[::1]"), "bracketed IPv6 refused");
        expect(!normalize_host("::1"), "bare IPv6 refused");
        expect(!normalize_host("-bad.example.com"), "label starting with '-' refused");
        expect(!normalize_host("bad-.example.com"), "label ending with '-' refused");
        expect(!normalize_host("a..example.com"), "empty label refused");
        expect(!normalize_host(".example.com"), "leading dot refused");
        expect(!normalize_host("ex ample.com"), "space refused");
        expect(!normalize_host("ex%41mple.com"), "percent refused");
        expect(!normalize_host("exa\xC3\xA9mple.com"), "non-ASCII refused (IDN must be xn--)");
        expect(normalize_host("xn--bcher-kva.example") == std::optional<std::string>("xn--bcher-kva.example"), "punycode accepted");
        expect(normalize_host("_dmarc.example.com").has_value(), "underscore label accepted");
        expect(!normalize_host(std::string(64, 'a') + ".com"), "64-character label refused");
        expect(normalize_host(std::string(63, 'a') + ".com").has_value(), "63-character label accepted");
        {
            const std::string three = std::string(63, 'a') + "." + std::string(63, 'b') + "." + std::string(63, 'c') + ".";
            const std::string longest = three + std::string(61, 'd'), over = three + std::string(62, 'd');
            expect(longest.size() == 253 && normalize_host(longest).has_value(), "253-character name accepted");
            expect(normalize_host(longest + ".").has_value(), "253 characters plus the trailing dot accepted");
            expect(over.size() == 254 && !normalize_host(over), "254-character name refused");
        }
        expect(!normalize_host(""), "empty name refused");

        // ---- allow-list entries ----
        expect(parse_rule("example.com") == std::optional<Rule>(Rule{"example.com", false, 443}), "plain name, port 443");
        expect(parse_rule("*.Example.com") == std::optional<Rule>(Rule{"example.com", true, 443}), "wildcard, lowercased");
        expect(parse_rule("example.com:8443") == std::optional<Rule>(Rule{"example.com", false, 8443}), "explicit port");
        expect(parse_rule("*.example.com:80") == std::optional<Rule>(Rule{"example.com", true, 80}), "wildcard with port");
        expect(why_of("*.*.example.com") == "wildcard_only_as_leading_label", "nested wildcard refused");
        expect(why_of("exa*mple.com") == "wildcard_only_as_leading_label", "inner wildcard refused");
        expect(why_of("*") == "invalid_host" || why_of("*") == "wildcard_only_as_leading_label", "bare wildcard refused");
        expect(why_of("*.com") == "invalid_host", "wildcard over a top-level domain refused");
        expect(why_of("[::1]:443") == "ip_literal", "IPv6 literal refused");
        expect(why_of("1.2.3.4") == "invalid_host", "IPv4 literal refused");
        expect(why_of("1.2.3.4:443") == "invalid_host", "IPv4 literal with port refused");
        expect(why_of("example.com:0") == "invalid_port", "port 0 refused");
        expect(why_of("example.com:65536") == "invalid_port", "port 65536 refused");
        expect(why_of("example.com:0443") == "invalid_port", "leading-zero port refused");
        expect(why_of("example.com:") == "invalid_port", "empty port refused");
        expect(why_of("example.com:+443") == "invalid_port", "signed port refused");
        expect(why_of("example.com.") == "trailing_dot", "trailing dot in a rule refused");
        expect(why_of("localhost") == "invalid_host", "single label refused");
        expect(why_of("") == "invalid_host", "empty entry refused");
        {
            std::string why;
            auto rules = parse_rules({"example.com", "EXAMPLE.com", "*.example.com"}, &why);
            expect(rules && rules->size() == 2, "duplicates collapse");
            expect(!parse_rules({"example.com", "bad host"}, &why) && why.starts_with("bad host: "), "a bad entry names itself");
            std::vector<std::string> many;
            for (int i = 0; i < 65; ++i) many.push_back("h" + std::to_string(i) + ".example.com");
            expect(!parse_rules(many, &why) && why == "too_many_rules", "65 rules refused");
            many.pop_back();
            expect(parse_rules(many, &why).has_value(), "64 rules accepted");
            expect(parse_rules({}, &why) && parse_rules({}, &why)->empty(), "an empty list is valid (allows nothing)");
        }

        // ---- matching ----
        {
            const Rule exact{"example.com", false, 443}, wild{"example.com", true, 443};
            expect(matches(exact, "example.com", 443), "exact name matches");
            expect(!matches(exact, "www.example.com", 443), "exact rule does not cover subdomains");
            expect(!matches(exact, "example.com", 80), "exact rule is port-specific");
            expect(matches(wild, "www.example.com", 443), "wildcard covers a subdomain");
            expect(matches(wild, "a.b.example.com", 443), "wildcard covers deeper names");
            expect(!matches(wild, "example.com", 443), "wildcard does not cover the apex");
            expect(!matches(wild, "badexample.com", 443), "suffix must start at a label");
            expect(!matches(wild, "example.com.evil.net", 443), "prefix is not a match");
            expect(!allowed({}, "example.com", 443), "empty list allows nothing");
            expect(allowed({exact, Rule{"github.com", true, 443}}, "api.github.com", 443), "any rule may allow");
        }

        // ---- the CONNECT head ----
        {
            auto head = parse_head("CONNECT Example.com:443 HTTP/1.1\r\nHost: example.com:443\r\nUser-Agent: x\r\n\r\n");
            expect(head.status == HeadStatus::connect && head.host == "example.com" && head.port == 443, "CONNECT parsed and normalized");
            const std::string with_data = "CONNECT example.com:443 HTTP/1.1\r\n\r\n\x16\x03\x01";
            head = parse_head(with_data);
            expect(head.status == HeadStatus::connect && head.consumed == with_data.size() - 3, "early tunnel bytes are left for the tunnel");
            expect(parse_head("CONNECT example.com:443 HTTP/1.0\r\n\r\n").status == HeadStatus::connect, "HTTP/1.0 accepted");
            expect(parse_head("CONNECT example.com:443 HTTP/1.1\r\nHost: x\r\n").status == HeadStatus::incomplete, "head without its end waits");
            expect(parse_head("CONNECT example.com:443 HT").status == HeadStatus::incomplete, "partial line waits");
            auto get = parse_head("GET http://example.com/ HTTP/1.1\r\nHost: example.com\r\n\r\n");
            expect(get.status == HeadStatus::not_connect && std::string_view(get.reason) == "http_not_supported", "plain HTTP refused");
            expect(parse_head("connect example.com:443 HTTP/1.1\r\n\r\n").status == HeadStatus::not_connect, "method is case-sensitive");
            expect(parse_head("CONNECT 10.0.0.1:443 HTTP/1.1\r\n\r\n").status == HeadStatus::bad_request, "IPv4 target refused");
            expect(parse_head("CONNECT [::1]:443 HTTP/1.1\r\n\r\n").status == HeadStatus::bad_request, "IPv6 target refused");
            expect(parse_head("CONNECT localhost:443 HTTP/1.1\r\n\r\n").status == HeadStatus::bad_request, "single-label target refused");
            expect(parse_head("CONNECT example.com HTTP/1.1\r\n\r\n").status == HeadStatus::bad_request, "target needs a port");
            expect(parse_head("CONNECT example.com:99999 HTTP/1.1\r\n\r\n").status == HeadStatus::bad_request, "port out of range refused");
            expect(parse_head("CONNECT  example.com:443 HTTP/1.1\r\n\r\n").status == HeadStatus::bad_request, "double space refused");
            expect(parse_head("CONNECT example.com:443 HTTP/1.1 x\r\n\r\n").status == HeadStatus::bad_request, "extra token refused");
            expect(parse_head("CONNECT example.com:443 HTTP/2\r\n\r\n").status == HeadStatus::bad_request, "unknown version refused");
            expect(parse_head("CONNECT example.com:443 HTTP/1.1\nHost: x\r\n\r\n").status == HeadStatus::bad_request, "bare LF refused");
            expect(parse_head("CONNECT example.com:443 HTTP/1.1\r\nHo\rst: x\r\n\r\n").status == HeadStatus::bad_request, "bare CR refused");
            static constexpr char nul_head[] = "CONNECT example.com:443 HTTP/1.1\r\nHost: a\0b\r\n\r\n";
            expect(parse_head(std::string_view(nul_head, sizeof(nul_head) - 1)).status == HeadStatus::bad_request, "NUL refused");
            expect(parse_head("CONNECT example.com:443 HTTP/1.1\r\n folded\r\n\r\n").status == HeadStatus::bad_request, "line folding refused");
            expect(parse_head("CONNECT example.com:443 HTTP/1.1\r\nNoColon\r\n\r\n").status == HeadStatus::bad_request, "field without colon refused");
            expect(parse_head("\r\n\r\n").status == HeadStatus::bad_request, "empty request line refused");
            const std::string big = "CONNECT example.com:443 HTTP/1.1\r\nX: " + std::string(kMaxHead, 'a');
            expect(parse_head(big).status == HeadStatus::too_large, "endless head refused at the limit");
            const std::string just_over = "CONNECT example.com:443 HTTP/1.1\r\nX: " + std::string(kMaxHead - 40, 'a') + "\r\n\r\n";
            expect(just_over.size() > kMaxHead && parse_head(just_over).status == HeadStatus::too_large, "complete head over the limit refused");
            const std::string just_under = "CONNECT example.com:443 HTTP/1.1\r\nX: " + std::string(kMaxHead - 60, 'a') + "\r\n\r\n";
            expect(just_under.size() <= kMaxHead && parse_head(just_under).status == HeadStatus::connect, "complete head under the limit accepted");
        }

        // ---- addresses ----
        expect(public_v4(v4(8, 8, 8, 8)) && public_v4(v4(1, 1, 1, 1)) && public_v4(v4(93, 184, 216, 34)), "public IPv4 accepted");
        for (const auto& a : {v4(0, 0, 0, 0), v4(0, 1, 2, 3), v4(10, 1, 2, 3), v4(100, 64, 0, 1), v4(100, 127, 255, 255), v4(127, 0, 0, 1),
                              v4(169, 254, 169, 254), v4(172, 16, 0, 1), v4(172, 31, 255, 255), v4(192, 0, 0, 8), v4(192, 0, 2, 1),
                              v4(192, 88, 99, 1), v4(192, 168, 1, 1), v4(198, 18, 0, 1), v4(198, 19, 255, 255), v4(198, 51, 100, 1),
                              v4(203, 0, 113, 1), v4(224, 0, 0, 1), v4(239, 255, 255, 250), v4(240, 0, 0, 1), v4(255, 255, 255, 255)})
            expect(!public_v4(a), "special-purpose IPv4 refused");
        expect(public_v4(v4(100, 128, 0, 1)) && public_v4(v4(172, 32, 0, 1)) && public_v4(v4(198, 20, 0, 1)) && public_v4(v4(11, 0, 0, 1)),
               "neighbours of refused ranges accepted");
        expect(public_v6(v6({0x2606, 0x4700, 0, 0, 0, 0, 0, 0x1111})) && public_v6(v6({0x2001, 0x4860, 0x4860, 0, 0, 0, 0, 0x8888})),
               "public IPv6 accepted");
        for (const auto& a : {v6({0, 0, 0, 0, 0, 0, 0, 0}), v6({0, 0, 0, 0, 0, 0, 0, 1}), v6({0, 0, 0, 0, 0, 0xffff, 0x7f00, 1}),
                              v6({0x64, 0xff9b, 0, 0, 0, 0, 0x0a00, 1}), v6({0xfc00, 0, 0, 0, 0, 0, 0, 1}), v6({0xfd12, 0x3456, 0, 0, 0, 0, 0, 1}),
                              v6({0xfe80, 0, 0, 0, 0, 0, 0, 1}), v6({0xfec0, 0, 0, 0, 0, 0, 0, 1}), v6({0xff02, 0, 0, 0, 0, 0, 0, 1}),
                              v6({0x2002, 0x0a00, 0x0001, 0, 0, 0, 0, 1}), v6({0x2001, 0, 0x4136, 0xe378, 0, 0, 0, 1}),
                              v6({0x2001, 0x0db8, 0, 0, 0, 0, 0, 1}), v6({0x2001, 0x0010, 0, 0, 0, 0, 0, 1}), v6({0x2001, 0x0020, 0, 0, 0, 0, 0, 1}),
                              v6({0x2001, 0x0002, 0, 0, 0, 0, 0, 1}), v6({0x3fff, 0x0fff, 0, 0, 0, 0, 0, 1})})
            expect(!public_v6(a), "special-purpose IPv6 refused");
        expect(public_v6(v6({0x2001, 0x0002, 0x0001, 0, 0, 0, 0, 1})) && public_v6(v6({0x3fff, 0x1000, 0, 0, 0, 0, 0, 1})),
               "neighbours of refused IPv6 ranges accepted");

        // ---- answers ----
        expect(response(Answer::established) == "HTTP/1.1 200 Connection Established\r\nProxy-Agent: Wintainer\r\n\r\n", "200 has no body headers");
        {
            const std::string refused = response(Answer::forbidden, "not_allowed");
            expect(refused.starts_with("HTTP/1.1 403 Forbidden\r\n") && refused.find("X-Wintainer-Reason: not_allowed\r\n") != std::string::npos &&
                       refused.ends_with("Content-Length: 0\r\nConnection: close\r\n\r\n"), "403 names the reason and closes");
            expect(response(Answer::method_not_allowed, "http_not_supported").find("Allow: CONNECT\r\n") != std::string::npos, "405 lists CONNECT");
        }
        std::cout << "egress policy checks passed: " << checks << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED after " << checks << " checks: " << error.what() << "\n";
        return 1;
    }
}
