#include "host/GuestControl/prep_report.hpp"
#include "host/GuestControl/commands.hpp"
#include "host/GuestControl/display_frame.hpp"
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <iostream>
#include <optional>
#include <vector>

int main() {
    using dbi::guest_control::prep_summary;
    const auto summary = prep_summary(R"({"dbi_prep":true, "password" : "fixture-sentinel", "pass\u0077ord":"other-sentinel", "accounts":[{"secret":"fixture-sentinel"}], "logon_ok":1, "logon_err":0, "set_result":0, "arbitrary":"fixture-sentinel"})");
    if (summary.size() != 5 || summary.at("logon_ok") != 1 ||
        summary.dump().find("sentinel") != std::string::npos || summary.contains("password")) return 1;
    bool rejected = false;
    try { (void)prep_summary(R"({"password":"fixture-sentinel"})"); }
    catch (const std::exception&) { rejected = true; }
    if (!rejected) return 2;
    const auto invalid_fields = prep_summary(R"({"dbi_prep":true,"logon_ok":"fixture-sentinel","logon_err":{},"set_result":[]})");
    if (invalid_fields.size() != 2) return 3;
    using dbi::guest_control::valid_commands;
    if (valid_commands({L"--info",L"--vmid",L"22222222-2222-2222-2222-222222222222"}) ||
        valid_commands({L"--capture"}) || valid_commands({L"--info",L"--register"})) return 4;
    if (!valid_commands({L"--type",L"--vmid",L"--key",L"13",L"up",L"--info"})) return 5;
    if (valid_commands({L"--move",L"10",L"--info"}) || valid_commands({L"--key",L"256"}) ||
        valid_commands({L"--setres",L"0",L"1080"}) || valid_commands({L"--click",L"2147483648",L"1"})) return 6;
    if (!valid_commands({L"--move",L"-10",L"+20",L"--setres",L"1920",L"1080"})) return 7;
    if (!valid_commands({L"--stream"}) || !valid_commands({L"--click",L"5",L"5",L"--stream"})) return 8;
    // --target names one window for the following capture/click/type/key; no screen fallback after it.
    if (!valid_commands({L"--target",L"131234",L"3628",L"--capture",L"f.png",L"--click",L"300",L"200",
                         L"--type",L"--target",L"--key",L"13",L"up"})) return 9;
    if (valid_commands({L"--target",L"0",L"3628",L"--capture",L"f.png"}) ||
        valid_commands({L"--target",L"131234",L"0",L"--capture",L"f.png"}) ||
        valid_commands({L"--target",L"-5",L"3628"}) || valid_commands({L"--target",L"0x1F",L"3628"}) ||
        valid_commands({L"--target",L"131234",L"4294967296"}) ||
        valid_commands({L"--target",L"18446744073709551616",L"1"}) ||
        valid_commands({L"--target",L"131234"})) return 10;
    // After --target only window verbs and read-only queries: no screen, SendInput or other-window command.
    for (const auto* command : {L"--move", L"--stream", L"--inputtest", L"--setres", L"--run", L"--runuser",
                                L"--diag", L"--display", L"--target"}) {
        std::vector<std::wstring> args{L"--target", L"131234", L"3628", command};
        if (std::wstring(command) == L"--move" || std::wstring(command) == L"--setres" ||
            std::wstring(command) == L"--target") { args.push_back(L"1"); args.push_back(L"1"); }
        else if (std::wstring(command) == L"--run" || std::wstring(command) == L"--runuser") args.push_back(L"x");
        if (valid_commands(args)) return 11;
    }
    if (!valid_commands({L"--target",L"18446744073709551615",L"4294967295",L"--info",L"--win"})) return 12;
    // The request is rebuilt from the parsed numbers, never from operand text.
    using dbi::guest_control::target_fields;
    if (target_fields(L"0131234", L"03628") != ",\"hwnd\":131234,\"pid\":3628" ||
        target_fields(L"18446744073709551615", L"4294967295") != ",\"hwnd\":18446744073709551615,\"pid\":4294967295" ||
        !target_fields(L"0", L"1").empty() || !target_fields(L"1", L"4294967296").empty() ||
        !target_fields(L"1\"}", L"1").empty()) return 13;
    // --viewer-credential: a plain read of the guest's one-time account; never after --target.
    if (!valid_commands({L"--viewer-credential"}) || !valid_commands({L"--info",L"--viewer-credential",L"--win"}) ||
        !valid_commands({L"--viewer-credential",L"console"}) || !valid_commands({L"--viewer-credential",L"console",L"--info"}) ||
        !valid_commands({L"--viewer-detach"}) || valid_commands({L"--viewer-detach",L"console"}) ||
        valid_commands({L"--target",L"131234",L"3628",L"--viewer-detach"}) ||
        !valid_commands({L"--console-logoff"}) || valid_commands({L"--console-logoff",L"x"}) ||
        valid_commands({L"--target",L"131234",L"3628",L"--console-logoff"}) ||
        !valid_commands({L"--console-logon"}) || valid_commands({L"--console-logon",L"x"}) ||
        valid_commands({L"--target",L"131234",L"3628",L"--console-logon"}) ||
        valid_commands({L"--viewer-credential",L"x"}) || valid_commands({L"--viewer-credential",L"console",L"console"}) ||
        valid_commands({L"--target",L"131234",L"3628",L"--viewer-credential"})) return 14;
    // accept-unverified (D-20261129-01): only after --console-logon, once; a viewer credential never takes it.
    if (!valid_commands({L"--console-logon",L"accept-unverified"}) ||
        !valid_commands({L"--console-logon",L"accept-unverified",L"--info"}) ||
        valid_commands({L"--viewer-credential",L"accept-unverified"}) ||
        valid_commands({L"--viewer-credential",L"console",L"accept-unverified"}) ||
        valid_commands({L"--console-logon",L"accept-unverified",L"accept-unverified"}) ||
        valid_commands({L"--console-logoff",L"accept-unverified"}) || valid_commands({L"--viewer-detach",L"accept-unverified"}) ||
        valid_commands({L"--info",L"accept-unverified"}) ||
        valid_commands({L"--target",L"131234",L"3628",L"--console-logon",L"accept-unverified"})) return 24;
    // The connection-option prefix ends at any command word (main.cpp uses is_command), so the
    // two viewer commands must be in the same table as the window commands.
    using dbi::guest_control::is_command;
    if (!is_command(L"--viewer-logoff") || !is_command(L"--viewer-credential") || !is_command(L"--info") || !is_command(L"--console-logon") ||
        !is_command(L"--target") || is_command(L"--vmid") || is_command(L"--accept-timeout-ms") || is_command(L"info")) return 16;
    // --viewer-logoff: the session release; plain, no operand, never after --target.
    if (!valid_commands({L"--viewer-logoff"}) || !valid_commands({L"--info",L"--viewer-logoff"}) ||
        valid_commands({L"--viewer-logoff",L"2"}) ||
        valid_commands({L"--target",L"131234",L"3628",L"--viewer-logoff"})) return 15;
    // --epoch N (P2-GUI-05): a positive decimal below 2^53, for the following screen click/move only.
    using dbi::guest_control::epoch_field;
    if (!valid_commands({L"--epoch",L"1048576",L"--click",L"5",L"5"}) ||
        !valid_commands({L"--epoch",L"9007199254740991",L"--move",L"1",L"1",L"--capture",L"f.png"}) ||
        valid_commands({L"--epoch",L"0",L"--click",L"5",L"5"}) || valid_commands({L"--epoch",L"-1"}) ||
        valid_commands({L"--epoch",L"9007199254740992"}) || valid_commands({L"--epoch",L"0x10"}) ||
        valid_commands({L"--epoch"}) || valid_commands({L"--epoch",L"1",L"--target",L"131234",L"3628",L"--click",L"1",L"1"}) ||
        valid_commands({L"--target",L"131234",L"3628",L"--epoch",L"1",L"--click",L"1",L"1"})) return 17;
    if (epoch_field(L"01048576") != ",\"epoch\":1048576" || !epoch_field(L"1\"}").empty() || !epoch_field(L"").empty() ||
        !is_command(L"--epoch")) return 18;
    // A screen frame's epoch: both "display" reads agree and the PNG has that size.
    using namespace dbi::guest_control;
    const auto bytes = [](const std::string& text) { return std::vector<unsigned char>(text.begin(), text.end()); };
    const auto png = [](uint32_t width, uint32_t height) {
        std::vector<unsigned char> data{0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A, 0,0,0,13, 'I','H','D','R'};
        for (const auto value : {width, height})
            for (int shift = 24; shift >= 0; shift -= 8) data.push_back(static_cast<unsigned char>(value >> shift));
        data.resize(33, 0);
        return data;
    };
    const auto reading = read_display(bytes(R"({"ok":true,"current_display_epoch":1073741824,"left":0,"top":0,"width":640,"height":480,"session":2})"));
    const auto moved = read_display(bytes(R"({"ok":true,"current_display_epoch":1073741825,"left":0,"top":0,"width":1076,"height":537})"));
    const auto old_agent = read_display(bytes(R"({"ok":false,"error":"unknown_command","win32":87})"));
    const auto garbled = read_display(bytes("not json"));
    const auto partial = read_display(bytes(R"({"ok":true,"current_display_epoch":1073741824,"width":640})"));
    const auto signed_epoch = read_display(bytes(R"({"ok":true,"current_display_epoch":-1,"left":0,"top":0,"width":640,"height":480})"));
    if (!reading.supported || !reading.ok || reading.epoch != 1073741824 || reading.width != 640 || reading.height != 480 ||
        old_agent.supported || old_agent.ok || !garbled.supported || garbled.ok || partial.ok || signed_epoch.ok) return 19;
    uint32_t width = 0, height = 0;
    if (!png_size(png(640, 480), width, height) || width != 640 || height != 480 ||
        png_size(bytes("\x89PNG"), width, height) || png_size(std::vector<unsigned char>(40, 0), width, height)) return 20;
    const auto vouched = frame_display(reading, reading, png(640, 480));
    if (!vouched.vouched || vouched.retry || vouched.fields.at("display_epoch") != 1073741824 ||
        vouched.fields.at("width") != 640 || vouched.fields.at("height") != 480) return 21;
    const auto changed = frame_display(reading, moved, png(640, 480));
    const auto mismatch = frame_display(reading, reading, png(1076, 537));
    const auto unsupported = frame_display(old_agent, old_agent, png(640, 480));
    const auto unavailable = frame_display(reading, partial, png(640, 480));
    if (changed.vouched || !changed.retry || !changed.fields.at("display_epoch").is_null() ||
        changed.fields.value("display_changed_during_capture", false) != true ||
        mismatch.vouched || !mismatch.retry || mismatch.fields.value("display_frame_mismatch", false) != true ||
        unsupported.vouched || unsupported.retry || unsupported.fields.value("display_epoch_supported", true) != false ||
        unavailable.vouched || unavailable.retry || unavailable.fields.value("display_unavailable", false) != true) return 22;
    // Guest replies are untrusted: odd types and ranges read as "no usable epoch", never as an exception.
    for (const auto* odd : {R"({"ok":1,"current_display_epoch":1073741824,"left":0,"top":0,"width":640,"height":480})",
                            R"({"ok":null,"current_display_epoch":1073741824,"left":0,"top":0,"width":640,"height":480})",
                            R"({"ok":"true","current_display_epoch":1073741824,"left":0,"top":0,"width":640,"height":480})",
                            R"({"ok":true,"current_display_epoch":1073741824,"left":18446744073709551615,"top":0,"width":640,"height":480})",
                            R"({"ok":true,"current_display_epoch":0,"left":0,"top":0,"width":640,"height":480})",
                            R"({"ok":true,"current_display_epoch":9007199254740992,"left":0,"top":0,"width":640,"height":480})",
                            R"({"ok":true,"current_display_epoch":1073741824,"left":0,"top":0,"width":640,"height":480,"error":"x"})",
                            R"({"ok":true,"error":5})", R"([1,2])"}) {
        const auto read = read_display(bytes(odd));
        if (!read.supported || read.ok) return 23;
    }
    // Freshness fields go only to an agent naming protocol 2: not an older WorkspaceAgent, not GuestBridge.
    if (!supports_freshness(bytes(R"({"ok":true,"current_display_epoch":1073741824,"left":0,"top":0,"width":640,"height":480,"protocol":2})")) ||
        supports_freshness(bytes(R"({"ok":true,"current_display_epoch":1073741824,"left":0,"top":0,"width":640,"height":480})")) ||
        supports_freshness(bytes(R"({"ok":true,"protocol":1})")) || supports_freshness(bytes(R"({"ok":true,"protocol":"2"})")) ||
        supports_freshness(bytes(R"({"ok":false,"error":"unknown_command"})")) || supports_freshness(bytes("x")) ||
        supports_freshness(bytes(R"({"ok":true,"current":"640x480","bpp":32,"modes":"|640x480|"})"))) return 24;  // GuestBridge
    {
        // One probe per connection, remembered; nothing is sent when it says no or the connection is lost.
        int sends = 0;
        const auto probe_with = [&](std::optional<std::vector<unsigned char>> reply) {
            return [&sends, reply](const std::string& request, std::vector<unsigned char>& out) {
                ++sends;
                if (request != R"({"cmd":"display"})" || !reply) return false;
                out = *reply;
                return true;
            };
        };
        FreshnessGate modern, older, lost;
        const auto modern_reply = bytes(R"({"ok":true,"current_display_epoch":1073741824,"left":0,"top":0,"width":640,"height":480,"protocol":2})");
        if (modern.allow(probe_with(modern_reply)) != 1 || modern.allow(probe_with(modern_reply)) != 1 || sends != 1) return 33;
        sends = 0;
        if (older.allow(probe_with(bytes(R"({"ok":false,"error":"unknown_command","win32":87})"))) != 0 ||
            older.allow(probe_with(std::nullopt)) != 0 || sends != 1) return 34;
        sends = 0;
        if (lost.allow(probe_with(std::nullopt)) != -1 || sends != 1) return 35;
    }
    // The capture loop with scripted replies (std::nullopt = the connection is lost at that request).
    using Script = std::vector<std::optional<std::vector<unsigned char>>>;
    const auto capture = [](Script replies, std::vector<std::string>& sent) {
        size_t at = 0;
        return screen_capture([&](const std::string& request, std::vector<unsigned char>& out) {
            sent.push_back(request);
            if (at >= replies.size() || !replies[at]) { ++at; return false; }
            out = *replies[at++];
            return true;
        });
    };
    const auto D = bytes(R"({"ok":true,"current_display_epoch":1073741824,"left":0,"top":0,"width":640,"height":480})");
    const auto D2 = bytes(R"({"ok":true,"current_display_epoch":1073741825,"left":0,"top":0,"width":1076,"height":537})");
    const auto U = bytes(R"({"ok":false,"error":"unknown_command","win32":87})");
    const auto E = bytes(R"({"ok":false,"error":"input_desktop_not_active"})");
    const auto P = png(640, 480), P2 = png(1076, 537);
    auto P_later = png(640, 480);
    P_later.back() = 0x5A;  // same size, other bytes: tells which of two frames was kept
    {
        std::vector<std::string> sent;
        const auto old = capture({U, P, U}, sent);
        if (old.lost || old.png != P || old.fields.value("display_epoch_supported", true) != false || sent.size() != 3 ||
            sent[0] != R"({"cmd":"display"})" || sent[1] != R"({"cmd":"capture"})") return 25;
    }
    {
        std::vector<std::string> sent;
        const auto first = capture({D, P, D}, sent);
        if (first.lost || first.png != P || first.fields.at("display_epoch") != 1073741824 || sent.size() != 3) return 26;
    }
    {
        std::vector<std::string> sent;
        const auto retried = capture({D, P, D2, D2, P2, D2}, sent);
        if (retried.png != P2 || retried.fields.at("display_epoch") != 1073741825 || retried.fields.at("width") != 1076 ||
            sent.size() != 6) return 27;
    }
    {
        std::vector<std::string> sent;
        const auto kept = capture({D, P, D2, D2, E}, sent);
        if (kept.lost || kept.png != P || !kept.error.empty() ||
            kept.fields.value("display_changed_during_capture", false) != true) return 28;
    }
    {
        std::vector<std::string> sent;
        const auto lost = capture({std::nullopt}, sent);
        const auto after_lost = capture({D, P, std::nullopt}, sent);
        const auto retry_lost = capture({D, P, D2, std::nullopt}, sent);
        if (!lost.lost || !lost.png.empty() || after_lost.lost || after_lost.png != P ||
            after_lost.fields.value("display_unavailable", false) != true || retry_lost.lost || retry_lost.png != P ||
            retry_lost.fields.value("display_changed_during_capture", false) != true) return 29;
    }
    {
        std::vector<std::string> sent;
        const auto refused = capture({D, E}, sent);
        const auto twice = capture({D, P, D2, D, P_later, D2}, sent);
        if (refused.lost || !refused.png.empty() || refused.error != E || twice.png != P_later ||
            twice.fields.value("display_changed_during_capture", false) != true) return 30;
    }
    // --frame W H (after --target): the window capture size for the following window click.
    if (!valid_commands({L"--target",L"131234",L"3628",L"--frame",L"640",L"480",L"--click",L"5",L"5"}) ||
        valid_commands({L"--frame",L"640",L"480",L"--target",L"131234",L"3628",L"--click",L"5",L"5"}) ||
        valid_commands({L"--target",L"131234",L"3628",L"--frame",L"0",L"480"}) ||
        valid_commands({L"--target",L"131234",L"3628",L"--frame",L"16385",L"1"}) ||
        valid_commands({L"--target",L"131234",L"3628",L"--frame",L"-1",L"1"}) ||
        valid_commands({L"--target",L"131234",L"3628",L"--frame",L"640"}) || !is_command(L"--frame")) return 31;
    if (frame_fields(L"0640", L"480") != ",\"frame_width\":640,\"frame_height\":480" || !frame_fields(L"1", L"").empty()) return 32;
    // Agent protocol 3 words: screen only, operands checked before any socket.
    if (!valid_commands({L"--dblclick",L"10",L"20",L"--scroll",L"10",L"20",L"-3",L"--scroll",L"5",L"5",L"30",L"h",
                         L"--drag",L"1",L"2",L"300",L"200",L"right",L"--keys",L"ctrl+shift+esc",L"--clip-set",L"a\r\nb",
                         L"--clip-get",L"--epoch",L"1048576",L"--drag",L"1",L"1",L"2",L"2"})) return 36;
    if (valid_commands({L"--scroll",L"1",L"1",L"0"}) || valid_commands({L"--scroll",L"1",L"1",L"31"}) ||
        valid_commands({L"--scroll",L"1",L"1"}) || valid_commands({L"--drag",L"1",L"1",L"2"}) ||
        valid_commands({L"--dblclick",L"x",L"1"}) || valid_commands({L"--keys",L"ctrl+nokey"}) ||
        valid_commands({L"--keys"}) || valid_commands({L"--clip-set"})) return 37;
    for (const auto* command : {L"--dblclick", L"--scroll", L"--drag", L"--keys", L"--clip-set", L"--clip-get"}) {
        std::vector<std::wstring> args{L"--target", L"131234", L"3628", command};
        const std::wstring word(command);
        if (word == L"--dblclick") args.insert(args.end(), {L"1", L"1"});
        if (word == L"--scroll") args.insert(args.end(), {L"1", L"1", L"1"});
        if (word == L"--drag") args.insert(args.end(), {L"1", L"1", L"2", L"2"});
        if (word == L"--keys") args.push_back(L"ctrl+c");
        if (word == L"--clip-set") args.push_back(L"x");
        if (valid_commands(args)) return 38;  // never after --target
        if (!dbi::guest_control::needs_protocol3(word)) return 39;
    }
    using dbi::guest_control::chord_keys;
    if (chord_keys(L"ctrl+c") != std::vector<int>{0x11, 'C'} || chord_keys(L"Ctrl+Shift+Esc") != std::vector<int>{0x11, 0x10, 0x1B} ||
        chord_keys(L"win+r") != std::vector<int>{0x5B, 'R'} || chord_keys(L"alt+f4") != std::vector<int>{0x12, 0x73} ||
        chord_keys(L"f24") != std::vector<int>{0x87} || chord_keys(L"shift+009") != std::vector<int>{0x10, 9} ||
        chord_keys(L"17+67") != std::vector<int>{17, 67} || chord_keys(L"1") != std::vector<int>{'1'}) return 40;
    if (!chord_keys(L"").empty() || !chord_keys(L"ctrl++c").empty() || !chord_keys(L"ctrl+c+").empty() ||
        !chord_keys(L"f25").empty() || !chord_keys(L"f0").empty() || !chord_keys(L"ctrl+ctrl").empty() ||
        !chord_keys(L"255").empty() || !chord_keys(L"a+b+c+d+e+f+g").empty() || !chord_keys(L"0x11").empty()) return 41;
    if (dbi::guest_control::chord_field({17, 67}) != ",\"vks\":[17,67]") return 42;
    {
        // One display probe per connection serves both gates; protocol 2 allows freshness, not protocol-3 input.
        using dbi::guest_control::ProtocolGate;
        int sends = 0;
        const auto reply_of = [&](const char* text) {
            return [&sends, text](const std::string& request, std::vector<unsigned char>& out) {
                ++sends;
                if (request != R"({"cmd":"display"})") return false;
                out.assign(text, text + std::strlen(text));
                return true;
            };
        };
        ProtocolGate two, three;
        if (two.at_least(2, reply_of(R"({"ok":true,"protocol":2})")) != 1 || two.at_least(3, reply_of("")) != 0 || sends != 1) return 43;
        sends = 0;
        if (three.at_least(3, reply_of(R"({"ok":true,"protocol":3})")) != 1 || three.at_least(2, reply_of("")) != 1 || sends != 1) return 44;
        if (dbi::guest_control::agent_protocol(bytes(R"({"protocol":"3"})")) != 0 ||
            dbi::guest_control::agent_protocol(bytes("[]")) != 0) return 45;
        // A negative or absurd protocol is no protocol, and never the gate's own "not asked yet" value.
        if (dbi::guest_control::agent_protocol(bytes(R"({"protocol":-1})")) != 0 ||
            dbi::guest_control::agent_protocol(bytes(R"({"protocol":18446744073709551615})")) != 0 ||
            dbi::guest_control::agent_protocol(bytes(R"({"protocol":3})")) != 3) return 46;
        sends = 0;
        ProtocolGate negative;
        if (negative.at_least(3, reply_of(R"({"protocol":-1})")) != 0 || negative.at_least(3, reply_of("")) != 0 || sends != 1) return 47;
    }
    // Every three-digit code dbictl sends (workspace_control.cpp) reads back as that one key.
    for (int vk = 1; vk <= 254; ++vk) {
        wchar_t code[8]{};
        swprintf_s(code, L"%03d", vk);
        if (chord_keys(code) != std::vector<int>{vk}) return 48;
    }
    if (!chord_keys(L"menu").empty() || chord_keys(L"apps") != std::vector<int>{0x5D}) return 49;  // VK_MENU is Alt: no "menu" alias
    // JSON escaping: every control character survives a parse, quotes and backslashes too.
    {
        std::string all;
        for (int c = 1; c < 0x20; ++c) all += static_cast<char>(c);
        all += "\"\\ plain \xEC\x95\x88";  // and UTF-8 text stays as it is
        const auto escaped = dbi::guest_control::json_escape(all);
        for (const char c : escaped) if (static_cast<unsigned char>(c) < 0x20) return 50;
        const auto parsed = nlohmann::json::parse("\"" + escaped + "\"");
        if (parsed.get<std::string>() != all) return 51;
        if (dbi::guest_control::json_escape("a\r\nb\tc") != "a\\r\\nb\\tc") return 52;
    }
    std::cout << "prep credential filtering: passed\n";
    return 0;
}
