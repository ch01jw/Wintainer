// Pure logic for SessionAgent's `input` command (gate P2-GUI-03): where a click lands, what a SendInput
// return value means, and whether an action actually reached the target. Kept out of main.cpp so the unit
// tests can check it on the host without moving the host's real cursor (tests/native/agent_tests.cpp).
//
// Observed in the lab on 2026-10-01 19:20 (L1, 26200.9457): clicking a window that belongs to an elevated
// process returned sent == requested with last error 0, the target logged nothing and the foreground did
// not move. SendInput therefore cannot be trusted as a delivery signal; UIPI drops the input silently.
#pragma once

#include <cstdint>
#include <cstdlib>
#include <string>

namespace dbi::guest::agent {

struct Rect {
    long left = 0;
    long top = 0;
    long right = 0;   // exclusive
    long bottom = 0;  // exclusive

    long width() const { return right - left; }
    long height() const { return bottom - top; }
    bool empty() const { return width() <= 0 || height() <= 0; }
};

struct Point {
    long x = 0;
    long y = 0;
};

// Screen point for a position given in client fractions (0.0 = left/top edge, 1.0 = right/bottom edge).
// The fraction is clamped to [0,1] (NaN becomes 0) and the result stays inside the rectangle, so 1.0 is
// the last pixel and never the first pixel of the next window.
inline Point point_in_rect(const Rect& rect, double fraction_x, double fraction_y) {
    auto clamp01 = [](double v) {
        if (!(v == v)) return 0.0;  // NaN: casting it to an integer is undefined
        return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
    };
    auto pick = [&](double fraction, long origin, long size) -> long {
        if (size <= 0) return origin;
        const double scaled = clamp01(fraction) * static_cast<double>(size - 1);
        return origin + static_cast<long>(scaled + 0.5);
    };
    return {pick(fraction_x, rect.left, rect.width()), pick(fraction_y, rect.top, rect.height())};
}

// SendInput with MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK takes 0..65535 over the virtual desktop.
// A one-pixel desktop (or an empty one) maps everything to 0: there is no range to scale into.
inline Point absolute_from_screen(const Rect& virtual_desktop, const Point& screen) {
    auto map = [](long value, long origin, long size) -> long {
        if (size <= 1) return 0;
        long long offset = static_cast<long long>(value) - origin;
        const long long span = static_cast<long long>(size) - 1;
        if (offset < 0) offset = 0;
        if (offset > span) offset = span;
        return static_cast<long>((offset * 65535 + span / 2) / span);  // 64-bit: a wide desktop would overflow long
    };
    return {map(screen.x, virtual_desktop.left, virtual_desktop.width()),
            map(screen.y, virtual_desktop.top, virtual_desktop.height())};
}

inline bool contains(const Rect& rect, const Point& point) {
    return point.x >= rect.left && point.x < rect.right && point.y >= rect.top && point.y < rect.bottom;
}

// "FX,FY" with both parts in 0..1. Lives here (not in main.cpp) so the parser itself is unit tested: the
// first version read the pointer wcstod left behind in a temporary string that was already destroyed.
inline bool parse_fraction_pair(const std::wstring& value, double& fraction_x, double& fraction_y) {
    const size_t comma = value.find(L',');
    if (comma == std::wstring::npos || comma == 0 || comma + 1 >= value.size()) return false;
    const std::wstring first = value.substr(0, comma);  // named, so the buffer outlives the wcstod call
    const std::wstring second = value.substr(comma + 1);
    auto number = [](const std::wstring& text, double& out) {
        wchar_t* end = nullptr;
        const double parsed = wcstod(text.c_str(), &end);
        if (!end || end == text.c_str() || *end != 0) return false;
        if (!(parsed == parsed) || parsed < 0.0 || parsed > 1.0) return false;  // NaN or out of range
        out = parsed;
        return true;
    };
    return number(first, fraction_x) && number(second, fraction_y);
}

// What one SendInput call did with the events. This says nothing about delivery: a call that returns the
// full count can still have been dropped by UIPI (see the file header).
enum class SendOutcome { ok, blocked_by_other_thread, partial, failed };

// A short count with ERROR_ACCESS_DENIED is the documented "another thread blocked input" case
// (BlockInput or a low-level hook), not UIPI.
inline SendOutcome classify_send(unsigned requested, unsigned sent, unsigned long last_error) {
    if (requested == 0) return SendOutcome::failed;
    if (sent == requested) return SendOutcome::ok;
    if (sent == 0) return last_error == 5 ? SendOutcome::blocked_by_other_thread : SendOutcome::failed;
    return SendOutcome::partial;
}

inline const char* send_outcome_name(SendOutcome outcome) {
    switch (outcome) {
        case SendOutcome::ok: return "queued";
        case SendOutcome::blocked_by_other_thread: return "blocked_by_other_thread";
        case SendOutcome::partial: return "partial";
        case SendOutcome::failed: return "failed";
    }
    return "failed";
}

// What a click did, judged from where it landed and whether the target then had the foreground. A normal
// window takes the foreground when it is clicked, so "the point was over the target but the foreground did
// not move there" is the signal that the input never arrived (inference; the gate evidence shows the UIPI
// case). `off_screen` means the point had to be clamped into the virtual desktop and never reached it.
enum class Delivery { reached_target, foreground_elsewhere, missed_target, off_screen, higher_integrity_target };

inline Delivery classify_click_delivery(bool point_hits_target, bool target_is_foreground_after, bool off_screen) {
    if (off_screen) return Delivery::off_screen;
    if (!point_hits_target) return Delivery::missed_target;
    return target_is_foreground_after ? Delivery::reached_target : Delivery::foreground_elsewhere;
}

inline const char* delivery_name(Delivery delivery) {
    switch (delivery) {
        case Delivery::reached_target: return "reached_target";
        case Delivery::foreground_elsewhere: return "foreground_elsewhere";
        case Delivery::missed_target: return "missed_target";
        case Delivery::off_screen: return "off_screen";
        case Delivery::higher_integrity_target: return "higher_integrity_target";
    }
    return "missed_target";
}

// UIPI blocks input from a lower-integrity sender to a higher-integrity window, and neither SendInput's
// return value nor the foreground window shows it: the click can still activate the target while the
// messages are dropped (observed in the lab, see the file header). The levels decide it, so the agent
// compares them before sending. Unknown levels (0) are treated as "cannot tell" and do not block.
inline bool target_out_of_reach(unsigned long own_integrity, unsigned long target_integrity) {
    return own_integrity != 0 && target_integrity != 0 && target_integrity > own_integrity;
}

struct InputTally {
    unsigned actions = 0;
    unsigned reached = 0;        // sent and, as far as we can tell, delivered to the target
    unsigned planned = 0;        // --dry-run: computed but not sent
    unsigned blocked = 0;        // another thread blocks input
    unsigned partial = 0;
    unsigned failed = 0;
    unsigned not_delivered = 0;  // queued but the target never got it (covered window, off screen)
    unsigned refused = 0;        // not sent: the target runs at a higher integrity level (UIPI)
    unsigned skipped = 0;        // keys not sent because the target did not have the focus
    bool window_found = true;
    bool window_usable = true;
    bool session_problem = false;
    bool dry_run = false;
};

// Exit codes share the meaning of the capture command where they overlap:
//   0 every action reached the target (or, with --dry-run, was planned), 2 usage, 3 session problem,
//   5 window not found, 6 window not usable, 7 at least one action was blocked, failed, skipped or not
//   delivered, 1 nothing was attempted or a fatal error.
inline int input_exit_code(const InputTally& tally) {
    if (tally.session_problem) return 3;
    if (!tally.window_found) return 5;
    if (!tally.window_usable) return 6;
    if (tally.actions == 0) return 1;
    if (tally.blocked > 0 || tally.failed > 0 || tally.partial > 0 || tally.not_delivered > 0 ||
        tally.skipped > 0 || tally.refused > 0) return 7;
    if (tally.dry_run) return tally.planned == tally.actions ? 0 : 7;
    return tally.reached == tally.actions ? 0 : 7;
}

inline const char* input_outcome_name(const InputTally& tally) {
    if (tally.session_problem) return "session_problem";
    if (!tally.window_found) return "target_not_found";
    if (!tally.window_usable) return "target_unusable";
    if (tally.actions == 0) return "nothing_attempted";
    if (tally.dry_run) return "planned_only";
    if (tally.refused > 0) return "refused_higher_integrity";
    if (tally.not_delivered > 0) return "not_delivered";
    if (tally.skipped > 0) return "skipped_no_focus";
    if (tally.blocked > 0 || tally.failed > 0 || tally.partial > 0) return "send_failed";
    return "reached_target";
}

}  // namespace dbi::guest::agent
