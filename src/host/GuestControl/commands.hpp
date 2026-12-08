#pragma once
#include <cstdint>
#include <map>
#include <limits>
#include <string>
#include <vector>

namespace dbi::guest_control {
inline bool command_number(const std::wstring& raw, int& value) {
    size_t first = (!raw.empty() && (raw.front() == L'+' || raw.front() == L'-')) ? 1 : 0;
    if (first == raw.size()) return false;
    for (size_t j = first; j < raw.size(); ++j) if (raw[j] < L'0' || raw[j] > L'9') return false;
    try {
        const auto parsed = std::stoll(raw);
        if (parsed < std::numeric_limits<int>::min() || parsed > std::numeric_limits<int>::max()) return false;
        value = static_cast<int>(parsed);
        return true;
    } catch (const std::exception&) { return false; }
}
// Unsigned decimal only: a window handle or process id is never signed or hex here.
inline bool target_number(const std::wstring& raw, uint64_t maximum, uint64_t& value) {
    if (raw.empty() || raw.size() > 20) return false;
    uint64_t parsed = 0;
    for (const auto c : raw) {
        if (c < L'0' || c > L'9') return false;
        const uint64_t digit = static_cast<uint64_t>(c - L'0');
        if (parsed > (maximum - digit) / 10) return false;
        parsed = parsed * 10 + digit;
    }
    if (!parsed) return false;
    value = parsed;
    return true;
}
// The JSON fields naming a --target window, rebuilt from the parsed numbers so
// the request never carries the operand text (for example leading zeros, which
// would make invalid JSON). Empty when either operand is invalid.
inline std::string target_fields(const std::wstring& window, const std::wstring& process) {
    uint64_t hwnd = 0, pid = 0;
    if (!target_number(window, std::numeric_limits<uint64_t>::max(), hwnd) ||
        !target_number(process, std::numeric_limits<uint32_t>::max(), pid)) return {};
    return ",\"hwnd\":" + std::to_string(hwnd) + ",\"pid\":" + std::to_string(pid);
}
// Connection options are never accepted in command positions, but text operands
// remain data even when they look like options. Validate before opening any socket.
// --target HWND PID sends the following --capture/--click/--type/--key to that
// window only. After it only those and the read-only --info/--win are accepted,
// so a targeted call cannot emit a screen, SendInput or other-window command.
// --viewer-credential asks the guest for its one-time viewer account (the reply
// carries a password: printed once, never logged here), --viewer-credential console
// for the console account instead; --viewer-logoff asks it to log the viewer
// account's session off. Neither is a window command.
// Every command word with its operand count. The connection-option prefix in main()
// ends at the first of these, so a command added here is never mistaken for an
// unsupported connection option.
inline const std::map<std::wstring, size_t>& command_arity() {
    static const std::map<std::wstring, size_t> arity{
        {L"--info",0}, {L"--win",0}, {L"--diag",0}, {L"--inputtest",0}, {L"--display",0}, {L"--stream",0},
        {L"--viewer-credential",0}, {L"--viewer-logoff",0}, {L"--viewer-detach",0}, {L"--console-logoff",0},
        {L"--console-logon",0},  // the console account's own autologon (D-20261105-03 (b))
        {L"--capture",1}, {L"--type",1}, {L"--run",1}, {L"--runuser",1},
        {L"--move",2}, {L"--click",2}, {L"--key",1}, {L"--setres",2}, {L"--target",2}, {L"--epoch",1},
        {L"--frame",2},
        // Agent protocol 3 (screen only, never after --target): double click, wheel, drag, a key chord,
        // the VM's clipboard.
        {L"--dblclick",2}, {L"--scroll",3}, {L"--drag",4}, {L"--keys",1}, {L"--clip-set",1}, {L"--clip-get",0},
        // Network mode "proxy" (D-20261103-05): start the guest relay and its proxy settings.
        {L"--network",0},
        // A shared folder (workspace share) as a link on the guest's Public Desktop: share id, display name.
        {L"--mount",2}, {L"--mount-file",3},
        // One request of the job family (exec_start, copy_start, job_status, job_kill, job_release) as its JSON object.
        {L"--request",1}};
    return arity;
}
// Protocol-3 words: sent only to an agent that names protocol 3 (an older one would ignore a click
// count, or refuse the rest).
inline bool needs_protocol3(const std::wstring& word) {
    return word == L"--dblclick" || word == L"--scroll" || word == L"--drag" || word == L"--keys" ||
           word == L"--clip-set" || word == L"--clip-get" || word == L"--network" || word == L"--mount" || word == L"--mount-file";
}
// The guest commands --request may carry: work the agent starts and the host reads back later
// (guest/WorkspaceAgent/guest_jobs.hpp). Nothing else goes through --request.
inline bool job_command(const std::string& cmd) {
    return cmd == "exec_start" || cmd == "copy_start" || cmd == "job_status" || cmd == "job_kill" || cmd == "job_release";
}
inline constexpr int max_scroll_notches = 30;
inline constexpr size_t max_chord_keys = 6;
// --keys CHORD: names or decimal virtual-key codes joined by '+' ("ctrl+shift+esc", "win+r", "17+67"),
// pressed in that order and released in reverse by the guest. Letters and digits are their own keys,
// f1-f24 the function keys. Empty when the text is not such a chord (unknown name, a code outside
// 1-254, a repeated key, more than six keys). Numeric codes so this header needs no Windows headers.
inline std::vector<int> chord_keys(const std::wstring& spec) {
    static const std::map<std::wstring, int> names{
        {L"ctrl",0x11}, {L"control",0x11}, {L"shift",0x10}, {L"alt",0x12}, {L"win",0x5B}, {L"windows",0x5B},
        {L"enter",0x0D}, {L"return",0x0D}, {L"esc",0x1B}, {L"escape",0x1B}, {L"tab",0x09}, {L"space",0x20},
        {L"backspace",0x08}, {L"delete",0x2E}, {L"del",0x2E}, {L"insert",0x2D}, {L"ins",0x2D},
        {L"home",0x24}, {L"end",0x23}, {L"pageup",0x21}, {L"pgup",0x21}, {L"pagedown",0x22}, {L"pgdn",0x22},
        // "apps" is the context-menu key (VK_APPS); Win32's VK_MENU is Alt, so no "menu" alias.
        {L"up",0x26}, {L"down",0x28}, {L"left",0x25}, {L"right",0x27}, {L"apps",0x5D},
        {L"printscreen",0x2C}, {L"prtsc",0x2C}};
    std::vector<int> keys;
    if (spec.empty() || spec.size() > 64) return {};
    size_t start = 0;
    for (;;) {
        const size_t plus = spec.find(L'+', start);
        std::wstring part = spec.substr(start, plus == std::wstring::npos ? std::wstring::npos : plus - start);
        for (auto& c : part) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        int key = 0;
        if (part.size() == 1 && part[0] >= L'a' && part[0] <= L'z') key = 'A' + (part[0] - L'a');
        else if (part.size() == 1 && part[0] >= L'0' && part[0] <= L'9') key = part[0];
        else if (part.size() >= 2 && part.size() <= 3 && part[0] == L'f' && part[1] >= L'1' && part[1] <= L'9') {
            int n = 0;
            if (!command_number(part.substr(1), n) || n < 1 || n > 24) return {};
            key = 0x70 + n - 1;
        } else if (const auto named = names.find(part); named != names.end()) key = named->second;
        else if (!part.empty() && part.size() <= 3 && part.find_first_not_of(L"0123456789") == std::wstring::npos) {
            if (!command_number(part, key) || key < 1 || key > 254) return {};
        } else return {};
        for (const int seen : keys) if (seen == key) return {};
        keys.push_back(key);
        if (keys.size() > max_chord_keys) return {};
        if (plus == std::wstring::npos) break;
        start = plus + 1;
    }
    return keys;
}
// The "vks" JSON array for a parsed chord.
inline std::string chord_field(const std::vector<int>& keys) {
    std::string out = ",\"vks\":[";
    for (size_t i = 0; i < keys.size(); ++i) out += (i ? "," : "") + std::to_string(keys[i]);
    return out + "]";
}
// A JSON string body: quotes, backslashes and every control character escaped. JSON forbids control
// characters raw in a string, and a copied text usually holds CR LF and tabs (the agent's parser would
// refuse the whole request).
inline std::string json_escape(const std::string& in) {
    static const char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(in.size());
    for (const char c : in) {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (byte < 0x20) { out += "\\u00"; out += hex[byte >> 4]; out += hex[byte & 0x0F]; }
        else out += c;
    }
    return out;
}
// The agent reads one request line of at most this many bytes (WorkspaceAgent max_request, 128 KiB);
// a longer one is refused here, before it is sent.
inline constexpr size_t max_agent_request = 131072 - 1;
// --frame W H (after --target): the size of the window capture the following window --click
// coordinates came from; the guest refuses the click when the window is another size now.
inline constexpr uint64_t max_frame_side = 16384;
inline std::string frame_fields(const std::wstring& width, const std::wstring& height) {
    uint64_t w = 0, h = 0;
    if (!target_number(width, max_frame_side, w) || !target_number(height, max_frame_side, h)) return {};
    return ",\"frame_width\":" + std::to_string(w) + ",\"frame_height\":" + std::to_string(h);
}
// --epoch N: the display epoch (display_frame.hpp) the following screen --click/--move
// coordinates were computed on; the guest refuses them once the screen has changed.
// JSON readers holding doubles lose integers above 2^53, so no epoch goes past it.
inline constexpr uint64_t max_display_epoch = (uint64_t{1} << 53) - 1;
inline std::string epoch_field(const std::wstring& raw) {
    uint64_t epoch = 0;
    if (!target_number(raw, max_display_epoch, epoch)) return {};
    return ",\"epoch\":" + std::to_string(epoch);
}
inline bool is_command(const std::wstring& word) { return command_arity().contains(word); }

inline bool valid_commands(const std::vector<std::wstring>& args) {
    const auto& arity = command_arity();
    bool targeted = false, epoched = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const auto found = arity.find(args[i]);
        if (found == arity.end() || found->second > args.size() - i - 1) return false;
        const auto& command = args[i];
        if (command == L"--epoch") {
            // Screen coordinates only: never with a window target, before or after it.
            if (targeted || epoch_field(args[i+1]).empty()) return false;
            epoched = true;
            ++i;
            continue;
        }
        if (command == L"--frame") {
            // Window coordinates only: after --target.
            if (!targeted || frame_fields(args[i+1], args[i+2]).empty()) return false;
            i += 2;
            continue;
        }
        if (command == L"--target") {
            uint64_t window = 0, process = 0;
            if (targeted || epoched || !target_number(args[i+1], std::numeric_limits<uint64_t>::max(), window) ||
                !target_number(args[i+2], std::numeric_limits<uint32_t>::max(), process)) return false;
            targeted = true;
            i += 2;
            continue;
        }
        if (targeted && command != L"--capture" && command != L"--click" && command != L"--type" &&
            command != L"--key" && command != L"--info" && command != L"--win") return false;
        if (command == L"--move" || command == L"--click" || command == L"--key" || command == L"--setres" ||
            command == L"--dblclick" || command == L"--scroll" || command == L"--drag") {
            for (size_t j = 1; j <= found->second; ++j) {
                int value = 0;
                if (!command_number(args[i+j], value)) return false;
                if (command == L"--key" && (value < 0 || value > 255)) return false;
                if (command == L"--setres" && (value < 1 || value > 16384)) return false;
                // The third --scroll operand is wheel detents: nonzero, at most 30 either way.
                if (command == L"--scroll" && j == 3 && (value == 0 || value < -max_scroll_notches || value > max_scroll_notches)) return false;
            }
        }
        if (command == L"--keys" && chord_keys(args[i+1]).empty()) return false;
        i += found->second;
        if (i + 1 < args.size() && ((command == L"--click" && args[i+1] == L"right") ||
                                  (command == L"--key" && args[i+1] == L"up") ||
                                  (command == L"--scroll" && args[i+1] == L"h") ||
                                  (command == L"--drag" && args[i+1] == L"right") ||
                                  (command == L"--viewer-credential" && args[i+1] == L"console"))) ++i;
        // The caller takes a Windows part the guest has no analyzed row for (D-20261129-01): the console logon only.
        if (i + 1 < args.size() && command == L"--console-logon" && args[i+1] == L"accept-unverified") ++i;
    }
    return true;
}
}
