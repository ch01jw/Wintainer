#pragma once
// Display epoch of a screen capture (P2-GUI-05). The guest's capture reply is the PNG alone, so a
// screen --capture asks the agent's "display" before and after it on the same connection. The frame
// gets an epoch only when both readings name the same epoch and the PNG has that geometry's size;
// otherwise the frame is still saved but its coordinates are not vouched for (display_epoch null).
// An agent without "display" (an older WorkspaceAgent payload) answers unknown_command: the capture
// works as before and says the epoch is unsupported. GuestBridge's own "display" reply has another
// shape and reads as display_unavailable.
// Guest replies are untrusted input: nothing here may throw on their content.
#include <nlohmann/json.hpp>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace dbi::guest_control {
inline constexpr uint64_t max_reply_epoch = (uint64_t{1} << 53) - 1;

struct DisplayReading {
    bool supported{};  // false: the agent does not know "display"
    bool ok{};         // a usable epoch and geometry were read
    uint64_t epoch{};
    int left{}, top{}, width{}, height{};
};

inline DisplayReading read_display(const std::vector<unsigned char>& reply) {
    DisplayReading reading;
    try {
        const auto value = nlohmann::json::parse(reply.begin(), reply.end());
        if (!value.is_object()) { reading.supported = true; return reading; }
        const auto error = value.find("error");
        if (error != value.end() && error->is_string() && error->get<std::string>() == "unknown_command") return reading;
        reading.supported = true;
        const auto integer = [&](const char* key, int& out) {
            const auto found = value.find(key);
            if (found == value.end() || !found->is_number_integer()) return false;
            if (found->is_number_unsigned()) {
                const auto number = found->get<uint64_t>();
                if (number > static_cast<uint64_t>(std::numeric_limits<int>::max())) return false;
                out = static_cast<int>(number);
                return true;
            }
            const auto number = found->get<int64_t>();
            if (number < std::numeric_limits<int>::min() || number > std::numeric_limits<int>::max()) return false;
            out = static_cast<int>(number);
            return true;
        };
        const auto ok = value.find("ok");
        const auto epoch = value.find("current_display_epoch");
        if (ok == value.end() || !ok->is_boolean() || !ok->get<bool>() || error != value.end() ||
            epoch == value.end() || !epoch->is_number_unsigned() || !integer("left", reading.left) ||
            !integer("top", reading.top) || !integer("width", reading.width) || !integer("height", reading.height))
            return reading;
        const auto number = epoch->get<uint64_t>();
        if (number < 1 || number > max_reply_epoch) return reading;
        reading.epoch = number;
        reading.ok = true;
    } catch (const nlohmann::json::exception&) {
        reading.supported = true;
        reading.ok = false;
    }
    return reading;
}

// The agent enforces freshness fields (display epoch on screen click/move, frame size on window
// click) when its "display" reply names protocol 2 or later. An older agent - or GuestBridge, whose
// "display" has another shape - would ignore the field and act on stale coordinates, so a request
// carrying one is not sent to it.
// The protocol a "display" reply names: 0 for an older agent, GuestBridge or anything that is not one
// integer field. Protocol 3 adds click count, scroll, drag, key chords and the VM's clipboard.
inline int64_t agent_protocol(const std::vector<unsigned char>& display_reply) {
    try {
        const auto value = nlohmann::json::parse(display_reply.begin(), display_reply.end());
        if (!value.is_object()) return 0;
        const auto protocol = value.find("protocol");
        if (protocol == value.end() || !protocol->is_number_integer()) return 0;
        // A negative or absurd value is no protocol (and never the gate's "not asked yet" -1).
        if (protocol->is_number_unsigned()) return protocol->get<uint64_t>() <= 1000000 ? static_cast<int64_t>(protocol->get<uint64_t>()) : 0;
        const auto signed_value = protocol->get<int64_t>();
        return signed_value >= 0 && signed_value <= 1000000 ? signed_value : 0;
    } catch (const nlohmann::json::exception&) { return 0; }
}
inline bool supports_freshness(const std::vector<unsigned char>& display_reply) {
    return agent_protocol(display_reply) >= 2;
}

inline bool is_png(const std::vector<unsigned char>& reply) {
    static const unsigned char signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    return reply.size() > 8 && std::memcmp(reply.data(), signature, 8) == 0;
}

// Width and height from the PNG header (signature, then the IHDR chunk). False when absent.
inline bool png_size(const std::vector<unsigned char>& png, uint32_t& width, uint32_t& height) {
    if (png.size() < 24 || !is_png(png) || std::memcmp(png.data() + 12, "IHDR", 4) != 0) return false;
    const auto big_endian = [&](size_t at) {
        return (uint32_t{png[at]} << 24) | (uint32_t{png[at + 1]} << 16) | (uint32_t{png[at + 2]} << 8) | uint32_t{png[at + 3]};
    };
    width = big_endian(16);
    height = big_endian(20);
    return true;
}

struct FrameDisplay {
    nlohmann::json fields;  // merged into the capture report
    bool vouched{};         // the frame's coordinates belong to fields["display_epoch"]
    bool retry{};           // the screen moved during this capture: worth one more try
};
inline FrameDisplay frame_display(const DisplayReading& before, const DisplayReading& after,
                                  const std::vector<unsigned char>& png) {
    FrameDisplay result;
    result.fields["display_epoch"] = nullptr;
    if (!before.supported || !after.supported) {
        result.fields["display_epoch_supported"] = false;
        return result;
    }
    if (!before.ok || !after.ok) {
        result.fields["display_unavailable"] = true;
        return result;
    }
    if (before.epoch != after.epoch) {
        result.fields["display_changed_during_capture"] = true;
        result.retry = true;
        return result;
    }
    uint32_t width = 0, height = 0;
    if (!png_size(png, width, height) || before.width <= 0 || before.height <= 0 ||
        width != static_cast<uint32_t>(before.width) || height != static_cast<uint32_t>(before.height)) {
        result.fields["display_frame_mismatch"] = true;
        result.retry = true;
        return result;
    }
    result.fields = {{"display_epoch", before.epoch}, {"left", before.left}, {"top", before.top},
                     {"width", before.width}, {"height", before.height}};
    result.vouched = true;
    return result;
}

// One screen capture with its display epoch: display, capture, display on one connection, and one
// more try when the screen moved during it. A frame once received is kept: a failed retry or a lost
// connection afterwards never turns a received frame into a failed capture.
using Exchange = std::function<bool(const std::string& request, std::vector<unsigned char>& reply)>;
struct ScreenCapture {
    bool lost{};                       // the connection failed before any frame arrived
    std::vector<unsigned char> png;    // the kept frame, or empty
    std::vector<unsigned char> error;  // the agent's reply when it sent no frame at all
    nlohmann::json fields;             // display fields for the kept frame
};
inline ScreenCapture screen_capture(const Exchange& exchange) {
    ScreenCapture kept;
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::vector<unsigned char> before, frame, after;
        if (!exchange("{\"cmd\":\"display\"}", before) || !exchange("{\"cmd\":\"capture\"}", frame)) {
            kept.lost = kept.png.empty();
            break;
        }
        if (!is_png(frame)) {
            if (kept.png.empty()) kept.error = std::move(frame);
            break;
        }
        if (!exchange("{\"cmd\":\"display\"}", after)) {
            // The frame arrived; only its epoch is unknown. The connection is gone.
            kept.png = std::move(frame);
            kept.fields = {{"display_epoch", nullptr}, {"display_unavailable", true}};
            break;
        }
        const auto framed = frame_display(read_display(before), read_display(after), frame);
        kept.png = std::move(frame);
        kept.fields = framed.fields;
        if (!framed.retry) break;
    }
    return kept;
}

// Whether a request carrying a freshness field may go out on this connection: one "display" probe
// per connection, remembered. 1 yes, 0 no (nothing is sent), -1 the connection was lost.
// The agent's protocol, asked once per connection with "display": 1 when it names `minimum` or
// later, 0 when it does not, -1 when the connection is lost (asked again next time).
struct ProtocolGate {
    int64_t protocol = -1;
    int at_least(int64_t minimum, const Exchange& exchange) {
        if (protocol < 0) {
            std::vector<unsigned char> probe;
            if (!exchange("{\"cmd\":\"display\"}", probe)) return -1;
            protocol = agent_protocol(probe);
        }
        return protocol >= minimum ? 1 : 0;
    }
};
// Freshness fields (protocol 2): a screen click/move with an epoch, a window click with a frame size.
struct FreshnessGate {
    ProtocolGate gate;
    int allow(const Exchange& exchange) { return gate.at_least(2, exchange); }
};
}
