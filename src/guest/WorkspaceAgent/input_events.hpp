#pragma once
// Input for agent protocol 3 (scroll, multi-click, drag, key chords) and the rules around delivering it,
// kept out of main.cpp so they can be tested with a fake SendInput, without a desktop or a VM.
// Coordinates are screen pixels the agent has already checked against the current geometry (and the
// request's display epoch); they are normalized to the virtual desktop the way move and click always were.
#include <Windows.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace dbi::guest::workspace::input_events {
using Json = nlohmann::json;

struct Screen {
    int width{}, height{};
};

inline INPUT move_to(int x, int y, const Screen& screen) {
    INPUT event{};
    event.type = INPUT_MOUSE;
    event.mi.dx = MulDiv(x, 65535, screen.width - 1);
    event.mi.dy = MulDiv(y, 65535, screen.height - 1);
    event.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    return event;
}

enum class Button { left, right, middle };
inline std::optional<Button> button_named(const std::string& name) {
    if (name == "left") return Button::left;
    if (name == "right") return Button::right;
    if (name == "middle") return Button::middle;
    return std::nullopt;
}
inline INPUT button_event(Button button, bool down) {
    INPUT event{};
    event.type = INPUT_MOUSE;
    switch (button) {
    case Button::left: event.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; break;
    case Button::right: event.mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP; break;
    case Button::middle: event.mi.dwFlags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP; break;
    }
    return event;
}

// The pointer moved to (x, y), then `count` presses and releases. One SendInput call keeps a second
// click inside the double-click time and rectangle, so count 2 is a double click.
inline constexpr int max_clicks = 2;
inline std::vector<INPUT> clicks(int x, int y, const Screen& screen, Button button, int count) {
    std::vector<INPUT> events{move_to(x, y, screen)};
    for (int i = 0; i < count; ++i) {
        events.push_back(button_event(button, true));
        events.push_back(button_event(button, false));
    }
    return events;
}

// The pointer moved to (x, y), then the wheel turned `notches` detents, one event per detent as a
// physical wheel reports them (some applications read only one WHEEL_DELTA per message). Positive
// turns away from the user (content scrolls up) or, horizontal, to the right.
inline constexpr int max_notches = 30;
inline std::vector<INPUT> wheel(int x, int y, const Screen& screen, int notches, bool horizontal) {
    std::vector<INPUT> events{move_to(x, y, screen)};
    INPUT event{};
    event.type = INPUT_MOUSE;
    event.mi.dwFlags = horizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL;
    event.mi.mouseData = static_cast<DWORD>(notches > 0 ? WHEEL_DELTA : -WHEEL_DELTA);
    for (int i = 0; i < (notches > 0 ? notches : -notches); ++i) events.push_back(event);
    return events;
}

// A drag as steps sent with a short pause between them, so the application sees the button held while
// the pointer travels: press at the start, `drag_moves` points along the straight line, then the release.
inline constexpr int drag_moves = 12;
inline std::vector<std::vector<INPUT>> drag(int x1, int y1, int x2, int y2, const Screen& screen, Button button) {
    std::vector<std::vector<INPUT>> steps;
    steps.push_back({move_to(x1, y1, screen), button_event(button, true)});
    for (int i = 1; i <= drag_moves; ++i)
        steps.push_back({move_to(x1 + MulDiv(x2 - x1, i, drag_moves), y1 + MulDiv(y2 - y1, i, drag_moves), screen)});
    steps.push_back({button_event(button, false)});
    return steps;
}

// Whether SendInput needs KEYEVENTF_EXTENDEDKEY: the scan code carries the E0 prefix in
// MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX). Without it an arrow, Home or Delete arrives as its numeric-pad
// twin and a right Ctrl or Alt as the left one. E1 (Pause) is not an extended key: with the flag and its
// low byte 0x1D it would read as right Ctrl. Keys the mapper does not know (0) use the documented E0 set.
inline bool extended_key(int vk, WORD scan_ex) {
    const WORD prefix = scan_ex & 0xFF00;
    if (prefix == 0xE000) return true;
    if (scan_ex) return false;
    switch (vk) {
    case VK_LWIN: case VK_RWIN: case VK_APPS: case VK_RCONTROL: case VK_RMENU:
    case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
    case VK_LEFT: case VK_UP: case VK_RIGHT: case VK_DOWN: case VK_DIVIDE: case VK_NUMLOCK:
    case VK_SNAPSHOT: case VK_CANCEL:
        return true;
    default:
        return false;
    }
}

// Why a chord is refused, or nothing. Win+L locks the session the automation works in: the input
// desktop becomes Winlogon and every later input is refused until someone signs in again. The agent
// also refuses an L while a Windows key is already held (a single "key" or a key left down).
inline constexpr size_t max_chord = 6;
inline bool locks_session(const std::vector<int>& keys) {
    const auto has = [&](int vk) { return std::find(keys.begin(), keys.end(), vk) != keys.end(); };
    return (has(VK_LWIN) || has(VK_RWIN)) && has('L');
}
inline std::optional<std::string> chord_refusal(const std::vector<int>& keys) {
    if (keys.empty() || keys.size() > max_chord) return std::string("invalid_chord");
    for (size_t i = 0; i < keys.size(); ++i) {
        if (keys[i] < 1 || keys[i] > 254) return std::string("invalid_key");
        for (size_t j = 0; j < i; ++j)
            if (keys[j] == keys[i]) return std::string("invalid_chord");
    }
    if (locks_session(keys)) return std::string("chord_not_allowed");
    return std::nullopt;
}

// Every key pressed in the given order, then released in reverse, in one SendInput call: Ctrl+Shift+Esc,
// Win+R, Alt+F4. scan_ex maps a virtual key to MAPVK_VK_TO_VSC_EX (prefix in the high byte); the low
// byte goes with the key so applications that read scan codes see the same key.
inline std::vector<INPUT> chord(const std::vector<int>& keys, const std::function<WORD(int)>& scan_ex) {
    std::vector<INPUT> events;
    const auto key = [&](int vk, bool up) {
        const WORD code = scan_ex(vk);
        INPUT event{};
        event.type = INPUT_KEYBOARD;
        event.ki.wVk = static_cast<WORD>(vk);
        // An E1 sequence has no single scan byte to give; the virtual key alone identifies it.
        event.ki.wScan = (code & 0xFF00) == 0xE100 ? WORD{0} : static_cast<WORD>(code & 0xFF);
        event.ki.dwFlags = (extended_key(vk, code) ? KEYEVENTF_EXTENDEDKEY : 0u) | (up ? KEYEVENTF_KEYUP : 0u);
        return event;
    };
    for (const int vk : keys) events.push_back(key(vk, false));
    for (auto it = keys.rbegin(); it != keys.rend(); ++it) events.push_back(key(*it, true));
    return events;
}

// --- Delivery -------------------------------------------------------------------------------------
// SendInput may take only a prefix of a batch (another desktop got the input, UIPI, a full queue). A
// prefix that pressed a key or a button without its release leaves it down: Ctrl or Win held turns every
// later "type" into shortcuts, a held button turns the next move into a drag. So the agent lets go of
// what the prefix left down, and keeps the releases it could not send pending until it can.
struct Sent {
    UINT accepted{};
    DWORD error{};  // GetLastError right after a short SendInput; 0 when all were accepted
};
using Send = std::function<Sent(std::vector<INPUT>&)>;

inline constexpr DWORD mouse_downs[] = {MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_XDOWN};
inline constexpr DWORD mouse_ups[] = {MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_XUP};
// Alt or a Windows key released with nothing pressed while it was down opens the menu bar or the Start
// menu, and the next "type" goes there. A tap of an unassigned key first (0xE8, as AutoHotkey's
// MenuMaskKey) makes it a chord, so the release opens nothing.
inline constexpr WORD menu_mask_key = 0xE8;
inline bool opens_menu_alone(WORD vk) {
    return vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU || vk == VK_LWIN || vk == VK_RWIN;
}
// The releases for what the first `accepted` events pressed and did not release, latest press first.
inline std::vector<INPUT> residual_releases(const std::vector<INPUT>& events, size_t accepted) {
    std::vector<INPUT> held;  // each entry is the release of one press still down
    const auto same_key = [](const INPUT& a, const INPUT& b) {
        const DWORD identity = KEYEVENTF_UNICODE | KEYEVENTF_SCANCODE | KEYEVENTF_EXTENDEDKEY;
        return a.type == INPUT_KEYBOARD && b.type == INPUT_KEYBOARD && a.ki.wVk == b.ki.wVk && a.ki.wScan == b.ki.wScan &&
               (a.ki.dwFlags & identity) == (b.ki.dwFlags & identity);
    };
    for (size_t i = 0; i < accepted && i < events.size(); ++i) {
        const INPUT& event = events[i];
        if (event.type == INPUT_KEYBOARD) {
            INPUT release = event;
            release.ki.dwFlags |= KEYEVENTF_KEYUP;
            release.ki.time = 0;
            release.ki.dwExtraInfo = 0;
            const auto found = std::find_if(held.begin(), held.end(), [&](const INPUT& h) { return same_key(h, release); });
            if (event.ki.dwFlags & KEYEVENTF_KEYUP) { if (found != held.end()) held.erase(found); }
            else if (found == held.end()) held.push_back(release);
        } else if (event.type == INPUT_MOUSE) {
            for (size_t b = 0; b < std::size(mouse_downs); ++b) {
                const bool x_button = mouse_downs[b] == MOUSEEVENTF_XDOWN;
                const auto matches = [&](const INPUT& h) {
                    return h.type == INPUT_MOUSE && h.mi.dwFlags == mouse_ups[b] && (!x_button || h.mi.mouseData == event.mi.mouseData);
                };
                // A press and a release of the same button in one event: the press first, then the release.
                if ((event.mi.dwFlags & mouse_downs[b]) && std::find_if(held.begin(), held.end(), matches) == held.end()) {
                    INPUT release{};
                    release.type = INPUT_MOUSE;
                    release.mi.dwFlags = mouse_ups[b];
                    if (x_button) release.mi.mouseData = event.mi.mouseData;
                    held.push_back(release);
                }
                if (event.mi.dwFlags & mouse_ups[b]) {
                    const auto found = std::find_if(held.begin(), held.end(), matches);
                    if (found != held.end()) held.erase(found);
                }
            }
        }
    }
    std::reverse(held.begin(), held.end());
    if (std::any_of(held.begin(), held.end(), [](const INPUT& h) { return h.type == INPUT_KEYBOARD && opens_menu_alone(h.ki.wVk); })) {
        INPUT mask{};
        mask.type = INPUT_KEYBOARD;
        mask.ki.wVk = menu_mask_key;
        INPUT mask_up = mask;
        mask_up.ki.dwFlags = KEYEVENTF_KEYUP;
        held.insert(held.begin(), {mask, mask_up});
    }
    return held;
}
// The keys the control channel holds down after `accepted` events of a batch went in (no characters:
// KEYEVENTF_UNICODE has no virtual key). The agent judges Win+L by this, not by GetAsyncKeyState, which
// reads 0 for it (its desktop handle has no DESKTOP_HOOKCONTROL / JOURNALRECORD and the foreground
// window belongs to another process).
// Left and right Shift, Ctrl and Alt count as their generic key (a VK_LSHIFT down and a VK_SHIFT up are one
// key); the Windows keys have no generic key and stay apart.
inline WORD tracked_key(WORD vk) {
    switch (vk) {
    case VK_LSHIFT: case VK_RSHIFT: return VK_SHIFT;
    case VK_LCONTROL: case VK_RCONTROL: return VK_CONTROL;
    case VK_LMENU: case VK_RMENU: return VK_MENU;
    default: return vk;
    }
}
inline void track_keys(std::vector<WORD>& held, const std::vector<INPUT>& events, size_t accepted) {
    for (size_t i = 0; i < accepted && i < events.size(); ++i) {
        const auto& event = events[i];
        if (event.type != INPUT_KEYBOARD || (event.ki.dwFlags & KEYEVENTF_UNICODE) || !event.ki.wVk) continue;
        const WORD vk = tracked_key(event.ki.wVk);
        const auto found = std::find(held.begin(), held.end(), vk);
        if (event.ki.dwFlags & KEYEVENTF_KEYUP) { if (found != held.end()) held.erase(found); }
        else if (found == held.end()) held.push_back(vk);
    }
}
// Whether a Windows key is down once the pending releases (sent first) have gone in.
inline bool windows_key_down(const std::vector<WORD>& held, const std::vector<INPUT>& pending) {
    const auto released_first = [&](WORD vk) {
        return std::any_of(pending.begin(), pending.end(), [&](const INPUT& p) {
            return p.type == INPUT_KEYBOARD && p.ki.wVk == vk && (p.ki.dwFlags & KEYEVENTF_KEYUP); });
    };
    for (const WORD vk : {static_cast<WORD>(VK_LWIN), static_cast<WORD>(VK_RWIN)})
        if (std::find(held.begin(), held.end(), vk) != held.end() && !released_first(vk)) return true;
    return false;
}
struct Delivery {
    UINT requested{}, accepted{};
    DWORD error{};
    bool partial{};              // only a prefix went in
    bool released{true};         // what that prefix left down was let go (true when nothing was left down)
    std::vector<INPUT> pending;  // releases that could not be sent either
};
inline Delivery deliver(std::vector<INPUT>& events, const Send& send) {
    Delivery out;
    out.requested = static_cast<UINT>(events.size());
    if (events.empty()) return out;
    const auto sent = send(events);
    out.accepted = (std::min)(sent.accepted, out.requested);
    out.error = sent.error;
    if (out.accepted == out.requested) return out;
    out.partial = true;
    auto releases = residual_releases(events, out.accepted);
    if (releases.empty()) return out;
    const auto let_go = send(releases);
    const size_t done = (std::min)(static_cast<size_t>(let_go.accepted), releases.size());
    if (done < releases.size()) {
        out.released = false;
        out.pending.assign(releases.begin() + static_cast<std::ptrdiff_t>(done), releases.end());
    }
    return out;
}
// Sends the releases kept pending. They go in at the pointer's current position (a held button's release
// ends a drag there), so the request that sent them reports how many (released_pending).
struct Flush {
    bool clear{true};   // nothing is left pending: new input may go
    UINT sent{};        // releases that went in now
    bool button{};      // one of them was a mouse button
    DWORD error{};      // SendInput's error when some did not go in
};
inline Flush flush_pending(std::vector<INPUT>& pending, const Send& send) {
    Flush out;
    if (pending.empty()) return out;
    const auto sent = send(pending);
    const size_t done = (std::min)(static_cast<size_t>(sent.accepted), pending.size());
    out.sent = static_cast<UINT>(done);
    out.button = std::any_of(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(done), [](const INPUT& p) { return p.type == INPUT_MOUSE; });
    out.error = sent.error;
    pending.erase(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(done));
    out.clear = pending.empty();
    return out;
}
// The reply when pending releases still cannot be sent: no new input until they are.
inline Json release_pending(size_t count, DWORD error) {
    return {{"ok", false}, {"error", "release_pending"}, {"pending_releases", count}, {"win32", error}, {"task_completed", false}};
}
// The order of the checks before any input goes in: the input desktop, then (for screen coordinates) the
// geometry and epoch, and only then the pending releases. A refusal from the first two therefore still
// means that nothing at all was sent; a flush that sent releases is reported with the request (`flushed`).
struct Gate {
    std::optional<Json> refusal;
    Flush flushed;
};
using Check = std::function<std::optional<Json>()>;
inline Gate input_gate(const Check& desktop, const Check& geometry, std::vector<INPUT>& pending, const Send& send) {
    Gate gate;
    gate.refusal = desktop();
    if (gate.refusal) return gate;
    if (geometry) {
        gate.refusal = geometry();
        if (gate.refusal) return gate;
    }
    gate.flushed = flush_pending(pending, send);
    if (!gate.flushed.clear) gate.refusal = release_pending(pending.size(), gate.flushed.error);
    return gate;
}
// Adds what a flush sent to a reply.
inline void report_flush(Json& reply, const Flush& flushed) {
    if (!flushed.sent) return;
    reply["released_pending"] = flushed.sent;
    reply["released_pending_button"] = flushed.button;
}

// The steps of a drag (drag() above), each checked by `refuse` before it is sent: a refusal before
// anything went in is returned as it is (display_changed with recapture:true means nothing was sent).
// Once the button is down a stop is reported as drag_interrupted with input_sent:true, the reason, the
// step and the events accepted so far, and the button is let go (or the release kept in `pending`).
// After drag_interrupted the caller captures and looks before it tries again: part of the drag happened.
using Refuse = std::function<std::optional<Json>(size_t step, bool release)>;
inline Json run_drag(const std::vector<std::vector<INPUT>>& steps, Button button, const Refuse& refuse, const Send& send,
                     const std::function<void()>& pause, std::vector<INPUT>& pending) {
    unsigned accepted = 0;
    bool pressed = false;
    // Made before the press, so letting go after an interruption needs no allocation.
    std::vector<INPUT> release{button_event(button, false)};
    pending.reserve(pending.size() + 1);
    for (size_t i = 0; i < steps.size(); ++i) {
        const bool last = i + 1 == steps.size();
        std::optional<Json> refusal;
        const char* own_reason = nullptr;  // static literals: nothing to allocate before the release
        try {
            if (i) pause();
            refusal = refuse(i, last);
            if (!refusal) {
                const UINT size = static_cast<UINT>(steps[i].size());
                auto batch = steps[i];
                const auto sent = send(batch);
                const UINT got = (std::min)(sent.accepted, size);
                accepted += got;
                if (i == 0 && got >= 2) pressed = true;   // the move, then the press
                if (last && got == size) pressed = false;
                if (got < size) own_reason = "partial_input";
            }
        } catch (...) {
            own_reason = "operation_failed";
        }
        if (!refusal && !own_reason) continue;
        if (!pressed && accepted == 0 && refusal) return *refusal;
        // Let go first; the reply is built only after that.
        bool let_go = false;
        if (pressed) {
            try { let_go = send(release).accepted == 1; } catch (...) {}
            if (!let_go) pending.push_back(release.front());  // reserved above
        }
        const std::string reason = own_reason ? own_reason : refusal->value("error", std::string("refused"));
        Json out{{"ok", false}, {"error", "drag_interrupted"}, {"reason", reason}, {"input_sent", accepted > 0},
                 {"pressed", pressed}, {"step", i}, {"steps", steps.size()}, {"accepted", accepted}, {"task_completed", false}};
        if (pressed) {
            out["released"] = let_go;
            out["release_pending"] = !let_go;
        }
        return out;
    }
    return {{"ok", true}, {"accepted", accepted}, {"steps", steps.size()}, {"task_completed", false}};
}

// Text read from the VM's clipboard (CF_UNICODETEXT): up to the terminating zero but never past the
// allocation, at most `limit` code units, and an unpaired surrogate (a cut pair, or one an application
// stored) replaced by U+FFFD so the reply is valid UTF-8.
struct ClipboardText {
    std::wstring text;
    size_t length{};  // code units before the terminator (or the allocation's end)
    bool truncated{};
};
inline constexpr size_t clipboard_limit = 16384;
inline ClipboardText clipboard_text(const wchar_t* data, size_t capacity, size_t limit = clipboard_limit) {
    ClipboardText out;
    while (out.length < capacity && data[out.length]) ++out.length;
    out.truncated = out.length > limit;
    out.text.assign(data, (std::min)(out.length, limit));
    for (size_t i = 0; i < out.text.size(); ++i) {
        const wchar_t unit = out.text[i];
        const bool high = unit >= 0xD800 && unit <= 0xDBFF, low = unit >= 0xDC00 && unit <= 0xDFFF;
        if (high && i + 1 < out.text.size() && out.text[i + 1] >= 0xDC00 && out.text[i + 1] <= 0xDFFF) { ++i; continue; }
        if (high || low) out.text[i] = 0xFFFD;
    }
    return out;
}
}
