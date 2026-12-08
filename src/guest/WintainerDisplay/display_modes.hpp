#pragma once
// The modes the Wintainer Display monitor offers (D-20261110-02). Pure rules, shared by the driver (WintainerDisplay.dll)
// and its setup tool (WintainerDisplay.exe), unit-tested in tests/native.
//
// The VM asks for one size (HKLM\SOFTWARE\Wintainer\Display: Width, Height). The monitor offers that size first - as its
// preferred mode, so Windows takes it when the monitor arrives - and then the common sizes, so a running VM can switch
// among them without plugging the monitor again.
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace dbi::display {
struct Size {
    uint32_t width = 0, height = 0;
    friend bool operator==(const Size&, const Size&) = default;
};

inline constexpr Size kDefault{1920, 1080};
inline constexpr Size kMinimum{640, 480};
inline constexpr Size kMaximum{7680, 4320};
inline constexpr uint32_t kRefreshHz = 60;

// Common sizes offered next to the requested one, largest first.
inline constexpr Size kCommon[] = {{3840, 2160}, {2560, 1600}, {2560, 1440}, {2048, 1152}, {1920, 1200}, {1920, 1080},
                                   {1680, 1050}, {1600, 900},  {1440, 900},  {1366, 768},  {1280, 1024}, {1280, 800},
                                   {1280, 720},  {1024, 768},  {800, 600},   {640, 480}};

// A size the monitor can offer: within the bounds, and even in width (a scan-out stride requirement of many
// consumers; odd widths are rejected rather than rounded so the caller knows what it gets).
inline bool allowed(Size size) {
    return size.width >= kMinimum.width && size.height >= kMinimum.height && size.width <= kMaximum.width &&
           size.height <= kMaximum.height && size.width % 2 == 0;
}

// "1920x1080" (also "1920X1080"); nothing else - no spaces, signs or leading zeros beyond the digits themselves.
inline std::optional<Size> parse(std::string_view text) {
    const auto x = text.find_first_of("xX");
    if (x == std::string_view::npos || x == 0 || x + 1 >= text.size()) return std::nullopt;
    const auto number = [](std::string_view digits) -> std::optional<uint32_t> {
        if (digits.empty() || digits.size() > 5) return std::nullopt;
        uint32_t value = 0;
        for (const char c : digits) {
            if (c < '0' || c > '9') return std::nullopt;
            value = value * 10 + static_cast<uint32_t>(c - '0');
        }
        return value;
    };
    const auto w = number(text.substr(0, x)), h = number(text.substr(x + 1));
    if (!w || !h) return std::nullopt;
    const Size size{*w, *h};
    return allowed(size) ? std::optional<Size>(size) : std::nullopt;
}

// IddCx's two-call buffers (mode lists): a call with no buffer asks for the count; a buffer smaller than the list is
// refused (STATUS_BUFFER_TOO_SMALL) rather than half filled; otherwise the list is copied.
enum class Fill { count_only, too_small, copy };
inline Fill fill_rule(size_t capacity, size_t count) {
    if (capacity == 0) return Fill::count_only;
    return capacity < count ? Fill::too_small : Fill::copy;
}

// The requested size (or the default when the request is missing or not allowed) followed by the common sizes,
// without repeats. The first entry is the preferred mode.
inline std::vector<Size> offered(std::optional<Size> requested) {
    std::vector<Size> modes;
    modes.push_back(requested && allowed(*requested) ? *requested : kDefault);
    for (const auto& size : kCommon)
        if (std::find(modes.begin(), modes.end(), size) == modes.end()) modes.push_back(size);
    return modes;
}
}  // namespace dbi::display
