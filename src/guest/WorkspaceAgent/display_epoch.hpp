#pragma once
// Display epoch (P2-GUI-05). The agent reads the screen geometry on every control request, every
// screen capture and from a 200 ms observer thread; when a reading differs from the previous one
// the epoch moves on. A client keeps the display_epoch of the screen capture it computed
// coordinates on and sends it with a screen click or move. The agent refuses that input
// (display_changed) when the screen has changed since, so a coordinate meant for an old geometry
// never lands on the new one. The refusal names the current epoch only as current_display_epoch
// with recapture:true: the way back is a new capture, not the old coordinates with a new number.
//
// Not covered: a change undone between two readings (about 200 ms apart; longer under load), and
// windows that move on an unchanged screen; neither is a change of the display.
//
// Each agent process starts at its own random value. WorkspaceSession starts a new agent when the
// agent moves to another session (the hidden logon does), and a new agent counting from 1 could
// repeat a value a client still holds from the old one. Clients compare for equality only.
#include <nlohmann/json.hpp>
#include <cstdint>
#include <mutex>
#include <optional>
#include <random>
#include <utility>

namespace dbi::guest::workspace::display {
using Json = nlohmann::json;

struct Geometry {
    int left{}, top{}, width{}, height{};
    bool operator==(const Geometry&) const = default;
};

// JSON readers that hold numbers as doubles (JavaScript, PowerShell's ConvertFrom-Json for large
// values) lose integers above 2^53, so an epoch never goes past it.
inline constexpr uint64_t max_epoch = (uint64_t{1} << 53) - 1;
inline constexpr uint64_t min_start = uint64_t{1} << 20;
inline constexpr uint64_t start_span = (uint64_t{1} << 40) - min_start;

class Epoch {
public:
    explicit Epoch(uint64_t start) : value_(start < min_start || start > max_epoch ? min_start : start) {}
    Epoch(const Epoch&) = delete;
    Epoch& operator=(const Epoch&) = delete;
    // The epoch that describes `current`; it moves on when `current` differs from the last reading.
    uint64_t observe(const Geometry& current) {
        std::lock_guard lock(mutex_);
        if (seen_ && !(current == last_)) value_ = value_ >= max_epoch ? min_start : value_ + 1;
        last_ = current;
        seen_ = true;
        return value_;
    }
    // The geometry `read` returns and its epoch, read under the lock. Readers that read outside it can
    // observe out of order (the observer reads A before a change, a request observes B, then the observer
    // observes its stale A): the epoch moves twice for a change already in place and a request checked
    // against B is refused for nothing. The agent reads the screen through this.
    template <class Read>
    std::pair<uint64_t, Geometry> sample(Read read) {
        std::lock_guard lock(mutex_);
        const Geometry current = read();
        if (seen_ && !(current == last_)) value_ = value_ >= max_epoch ? min_start : value_ + 1;
        last_ = current;
        seen_ = true;
        return {value_, current};
    }

private:
    std::mutex mutex_;
    Geometry last_{};
    bool seen_{};
    uint64_t value_;
};

// A start in [2^20, 2^40): away from small counters, far below max_epoch.
inline uint64_t random_start() {
    std::random_device device;  // MSVC: the operating system's cryptographic generator
    const uint64_t high = device(), low = device();
    return min_start + ((high << 32) | low) % start_span;
}

// Agent protocol 2: "display", epoch on screen click/move, frame size on window_click. The host
// sends a request carrying a freshness field only to an agent that names this protocol.
// Protocol 3 (input_events.hpp): click "count", "scroll", "drag" (screen coordinates, epoch like click),
// "keys" (a chord), "clipboard_set" / "clipboard_get" (the VM's clipboard). An agent below 3 would
// ignore count or refuse the rest, so the host sends them only to an agent naming 3 or more.
inline constexpr int protocol = 3;

// A screen click or move may name the epoch of the frame its coordinates come from.
enum class Freshness { unspecified, current, stale, invalid };
inline Freshness freshness(const Json& request, uint64_t current) {
    if (!request.contains("epoch")) return Freshness::unspecified;
    const auto& value = request.at("epoch");
    // Requests cross the host/guest boundary: only a non-negative JSON integer (not a boolean, a
    // float or a string) names an epoch, and only in the range an agent hands out.
    if (!value.is_number_unsigned()) return Freshness::invalid;
    const auto named = value.get<uint64_t>();
    if (named < min_start || named > max_epoch) return Freshness::invalid;
    return named == current ? Freshness::current : Freshness::stale;
}

// The current display for a read ("display"). Named current_display_epoch, like every value the agent
// gives about the present: only a capture result names a display_epoch, the one a click may send.
inline Json describe(uint64_t epoch, const Geometry& geometry) {
    return {{"current_display_epoch", epoch}, {"left", geometry.left}, {"top", geometry.top},
            {"width", geometry.width}, {"height", geometry.height}, {"protocol", protocol}};
}
// A refused screen input: no input was sent; the client captures again before it retries.
inline Json changed(uint64_t current, const Geometry& geometry) {
    return {{"ok", false}, {"error", "display_changed"}, {"recapture", true},
            {"current_display_epoch", current}, {"left", geometry.left}, {"top", geometry.top},
            {"width", geometry.width}, {"height", geometry.height}, {"task_completed", false}};
}
// Just before SendInput: the screen read again against the geometry the input was checked against.
inline std::optional<Json> moved_since_check(const Geometry& checked, const Geometry& now, uint64_t current) {
    if (now == checked) return std::nullopt;
    return changed(current, now);
}
// The reply refusing a screen click/move before any input is built, or none when it may go on.
inline std::optional<Json> screen_input_refusal(const Json& request, uint64_t current, const Geometry& geometry) {
    switch (freshness(request, current)) {
    case Freshness::invalid:
        return Json{{"ok", false}, {"error", "invalid_epoch"}, {"win32", 87 /* ERROR_INVALID_PARAMETER */},
                    {"task_completed", false}};
    case Freshness::stale:
        return changed(current, geometry);
    case Freshness::unspecified:
    case Freshness::current:
        break;
    }
    return std::nullopt;
}
}
