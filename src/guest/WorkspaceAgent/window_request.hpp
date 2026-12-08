#pragma once
// Pure helpers for the window-targeted commands, kept out of main.cpp so the
// rules can be tested without a desktop, a target window or a VM.
#include <Windows.h>
#include <nlohmann/json.hpp>
#include <cstdint>
#include <optional>
#include <stdexcept>

namespace dbi::guest::workspace::window_request {
using Json = nlohmann::json;

// Requests cross the host/guest boundary. nlohmann's get<>() casts without a
// range check and accepts booleans and floats, so read numbers explicitly.
inline uint64_t positive_unsigned(const Json& request, const char* field, uint64_t maximum) {
    const auto& value = request.at(field);
    if (!value.is_number_unsigned()) throw std::invalid_argument("invalid_number");
    const auto number = value.get<uint64_t>();
    if (!number || number > maximum) throw std::out_of_range("number_out_of_range");
    return number;
}
inline int bounded_integer(const Json& request, const char* field, int minimum, int maximum) {
    const auto& value = request.at(field);
    if (!value.is_number_integer()) throw std::invalid_argument("invalid_number");  // not bool, not float
    if (value.is_number_unsigned()) {
        const auto number = value.get<uint64_t>();
        if (maximum < 0 || number > static_cast<uint64_t>(maximum) ||
            static_cast<int64_t>(number) < minimum) throw std::out_of_range("number_out_of_range");
        return static_cast<int>(number);
    }
    const auto number = value.get<int64_t>();
    if (number < minimum || number > maximum) throw std::out_of_range("number_out_of_range");
    return static_cast<int>(number);
}

// Window coordinates are only as good as the window_capture they came from (P2-GUI-05). A
// window_click may name that frame's size (frame_width, frame_height: the capture is the whole
// window rectangle). When the window is another size now - a maximized window when the session
// moves to the 640x480 console, a user resize - the click is refused before anything is posted
// and the client captures again. A moved window of the same size keeps its window coordinates.
inline constexpr int max_frame_side = 16384;
// The refusal for window coordinates that no longer fit the window; the client captures again.
inline Json window_changed(int width, int height) {
    return {{"ok", false}, {"error", "window_changed"}, {"recapture", true},
            {"width", width}, {"height", height}, {"task_completed", false}};
}
inline std::optional<Json> window_frame_refusal(const Json& request, int width, int height) {
    const bool has_width = request.contains("frame_width"), has_height = request.contains("frame_height");
    if (!has_width && !has_height) return std::nullopt;
    const auto side = [&](const char* field) -> int {
        if (!request.contains(field)) return 0;
        const auto& value = request.at(field);
        if (!value.is_number_unsigned()) return 0;  // not bool, float, negative or text
        const auto number = value.get<uint64_t>();
        return number >= 1 && number <= static_cast<uint64_t>(max_frame_side) ? static_cast<int>(number) : 0;
    };
    const int frame_width = side("frame_width"), frame_height = side("frame_height");
    if (!frame_width || !frame_height)
        return Json{{"ok", false}, {"error", "invalid_frame_size"}, {"win32", ERROR_INVALID_PARAMETER},
                    {"task_completed", false}};
    if (frame_width == width && frame_height == height) return std::nullopt;
    return window_changed(width, height);
}

// A posted key message as TranslateMessage and the target's window procedure
// expect it. scan_ex is MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX): a 0xE0/0xE1
// prefix marks an extended key (arrows, Home/End, Ins/Del, PgUp/PgDn, right
// Ctrl/Alt). Alt and F10 arrive as WM_SYSKEY*. Posted modifiers do not change
// GetKeyState, so chords such as Ctrl+S or accelerators are out of reach here.
struct KeyMessage {
    UINT message;
    LPARAM lparam;
};
inline KeyMessage key_message(UINT vk, UINT scan_ex, bool down) {
    const bool alt = vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU;
    const bool system = alt || vk == VK_F10;
    LPARAM lparam = 1 | (static_cast<LPARAM>(scan_ex & 0xFF) << 16);
    const UINT prefix = scan_ex & 0xFF00;
    // E0 marks an extended key. E1 (Pause) does not: with the bit and its low byte 0x1D it reads as right Ctrl.
    if (prefix == 0xE000) lparam |= LPARAM{1} << 24;
    if (alt && down) lparam |= LPARAM{1} << 29;  // context code: Alt held; real Alt-up reports 0
    if (!down) lparam |= (LPARAM{1} << 30) | (LPARAM{1} << 31);
    const UINT message = down ? (system ? WM_SYSKEYDOWN : WM_KEYDOWN) : (system ? WM_SYSKEYUP : WM_KEYUP);
    return {message, lparam};
}

// PrintWindow can return TRUE with nothing drawn; the DIB starts zeroed, so an
// unrendered window reads as (near) black. Same threshold GuestBridge uses.
// The resulting "print_window_blank" means "looks black", not "rendering
// failed for certain": a window whose content really is black (video, a
// full-window console) is refused too, which errs on the side of not
// reporting an empty frame as a successful capture.
inline bool mostly_black(const BYTE* bgra, size_t pixel_count) {
    if (!bgra || !pixel_count) return true;
    size_t black = 0;
    for (size_t i = 0; i < pixel_count; ++i) {
        const BYTE* pixel = bgra + i * 4;
        if (pixel[0] < 12 && pixel[1] < 12 && pixel[2] < 12) ++black;
    }
    return static_cast<double>(black) / static_cast<double>(pixel_count) >= 0.985;
}
}
