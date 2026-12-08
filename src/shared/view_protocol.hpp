#pragma once
// DbiView live-view protocol (D-20261029-02). The guest WorkspaceAgent streams the desktop it automates as
// changed tiles; the host DbiView window draws them and sends mouse and keyboard back. No RDP logon, no
// account, no password: the window shows the AI's own desktop, and any number of workspaces can each have
// one open at the same time.
//
// Transport: one AF_HYPERV stream per viewer. The guest connects out to the host (VmId = parent), the same
// direction as the control beacon; the host viewer binds the workspace's container id, so it only ever
// accepts that VM. Every value the host reads came from the guest and is validated here before use.
//
// Wire: Header (12 bytes, little-endian) + payload of exactly Header.length bytes.
//   guest -> host: hello, frame_begin, tile (Tile + width*height BGRA), frame_end
//   host -> guest: mouse, key, character, ack (one frame in flight), refresh (send every tile next frame)
#include <guiddef.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace dbi::view {
// {b12dca23-f604-47a2-8b5f-e2f023ecdc53}: our own id, listed in each workspace container's HvSocket
// ServiceTable (cms_container.cpp). Not a platform id.
constexpr GUID kDbiViewService = {0xb12dca23, 0xf604, 0x47a2, {0x8b, 0x5f, 0xe2, 0xf0, 0x23, 0xec, 0xdc, 0x53}};
constexpr uint32_t kMagic = 0x31564244;  // "DBV1"
constexpr uint32_t kVersion = 1;
constexpr uint16_t kTile = 64;           // tile edge; edge tiles are smaller

enum class Type : uint16_t {
    hello = 1, frame_begin = 2, tile = 3, frame_end = 4,
    mouse = 16, key = 17, character = 18, ack = 19, refresh = 20,
};
// screen: the Default desktop is the input desktop (a logged-on console); the frame is the real screen and
// input is SendInput. windows: winlogon holds the input desktop (pre-logon console, I-34); the frame is the
// Default desktop's top-level windows composed with PrintWindow and input is posted to the window under it.
enum class Mode : uint32_t { screen = 1, windows = 2 };
enum class MouseAction : uint16_t {
    move = 0, left_down = 1, left_up = 2, right_down = 3, right_up = 4, middle_down = 5, middle_up = 6, wheel = 7,
};

#pragma pack(push, 1)
struct Header { uint32_t magic; uint16_t type; uint16_t reserved; uint32_t length; };
struct Hello { uint32_t version; uint32_t width; uint32_t height; uint32_t mode; };
struct FrameBegin { uint32_t width; uint32_t height; uint32_t mode; uint32_t tiles; };
struct Tile { uint16_t x; uint16_t y; uint16_t width; uint16_t height; };
struct Mouse { int32_t x; int32_t y; uint16_t action; int16_t wheel; };
struct Key { uint16_t vk; uint16_t scan; uint8_t down; uint8_t extended; uint16_t reserved; };
struct Character { uint16_t unit; uint16_t reserved; };
#pragma pack(pop)
static_assert(sizeof(Header) == 12 && sizeof(Hello) == 16 && sizeof(FrameBegin) == 16 && sizeof(Tile) == 8);
static_assert(sizeof(Mouse) == 12 && sizeof(Key) == 8 && sizeof(Character) == 4);

constexpr uint32_t kMaxTileBytes = uint32_t{kTile} * kTile * 4;
constexpr uint32_t kMaxPayload = sizeof(Tile) + kMaxTileBytes;

// Same bound the agent's capture uses (8192 per side, 16 M pixels).
inline bool valid_size(uint32_t width, uint32_t height) {
    return width >= 1 && height >= 1 && width <= 8192 && height <= 8192 &&
           static_cast<uint64_t>(width) * height <= 16000000;
}
inline uint32_t tile_count(uint32_t width, uint32_t height) {
    return ((width + kTile - 1) / kTile) * ((height + kTile - 1) / kTile);
}
// A header is acceptable only with the magic, no reserved bits, a type allowed in that direction and the
// exact payload length that type has (a tile's length is checked again against its own geometry).
inline bool valid_header(const Header& header, bool from_guest) {
    if (header.magic != kMagic || header.reserved != 0) return false;
    const auto type = static_cast<Type>(header.type);
    if (from_guest) {
        switch (type) {
        case Type::hello: return header.length == sizeof(Hello);
        case Type::frame_begin: return header.length == sizeof(FrameBegin);
        case Type::tile: return header.length > sizeof(Tile) && header.length <= kMaxPayload;
        case Type::frame_end: return header.length == 0;
        default: return false;
        }
    }
    switch (type) {
    case Type::mouse: return header.length == sizeof(Mouse);
    case Type::key: return header.length == sizeof(Key);
    case Type::character: return header.length == sizeof(Character);
    case Type::ack: case Type::refresh: return header.length == 0;
    default: return false;
    }
}
inline bool valid_mode(uint32_t mode) {
    return mode == static_cast<uint32_t>(Mode::screen) || mode == static_cast<uint32_t>(Mode::windows);
}
// A tile must lie on the tile grid, inside the frame, be the full tile or the frame's edge remainder,
// and carry exactly its pixels.
inline bool valid_tile(const Tile& tile, uint32_t frame_width, uint32_t frame_height, uint32_t payload_length) {
    if (!valid_size(frame_width, frame_height) || tile.width == 0 || tile.height == 0) return false;
    if (tile.x % kTile || tile.y % kTile || tile.x >= frame_width || tile.y >= frame_height) return false;
    const uint32_t width = (std::min)(uint32_t{kTile}, frame_width - tile.x);
    const uint32_t height = (std::min)(uint32_t{kTile}, frame_height - tile.y);
    if (tile.width != width || tile.height != height) return false;
    return payload_length == sizeof(Tile) + width * height * 4;
}

// Tiles of `current` that differ from `previous` (both width*height BGRA, top-down). With no previous
// frame every tile is listed.
inline std::vector<Tile> changed_tiles(const uint8_t* current, const uint8_t* previous, uint32_t width, uint32_t height) {
    std::vector<Tile> tiles;
    const size_t stride = static_cast<size_t>(width) * 4;
    for (uint32_t y = 0; y < height; y += kTile) {
        const uint32_t rows = (std::min)(uint32_t{kTile}, height - y);
        for (uint32_t x = 0; x < width; x += kTile) {
            const uint32_t columns = (std::min)(uint32_t{kTile}, width - x);
            bool changed = previous == nullptr;
            for (uint32_t row = 0; row < rows && !changed; ++row) {
                const size_t offset = (y + row) * stride + static_cast<size_t>(x) * 4;
                changed = std::memcmp(current + offset, previous + offset, static_cast<size_t>(columns) * 4) != 0;
            }
            if (changed)
                tiles.push_back({static_cast<uint16_t>(x), static_cast<uint16_t>(y),
                                 static_cast<uint16_t>(columns), static_cast<uint16_t>(rows)});
        }
    }
    return tiles;
}

// Host side: every guest message in order, applied to a back buffer. Pure (no socket), so the state
// machine all guest bytes go through is unit-tested. accept() takes a header that passed
// valid_header(header, true) and exactly header.length payload bytes; it may throw std::bad_alloc when a
// frame_begin changes the size.
class Receiver {
public:
    enum class Result { more, frame, violation };
    Result accept(const Header& header, const uint8_t* payload) {
        if (!valid_header(header, true)) return fail("invalid_header");
        switch (static_cast<Type>(header.type)) {
        case Type::hello: {
            Hello message{};
            std::memcpy(&message, payload, sizeof(message));
            if (hello_ || message.version != kVersion) return fail("unsupported_hello");
            hello_ = true;
            return Result::more;
        }
        case Type::frame_begin: {
            FrameBegin message{};
            std::memcpy(&message, payload, sizeof(message));
            if (!hello_ || in_frame_ || !valid_size(message.width, message.height) || !valid_mode(message.mode) ||
                message.tiles == 0 || message.tiles > tile_count(message.width, message.height))
                return fail("invalid_frame_begin");
            if (message.width != width_ || message.height != height_) {
                back_.assign(static_cast<size_t>(message.width) * message.height * 4, 0);
                width_ = message.width;
                height_ = message.height;
            }
            mode_ = message.mode;
            expected_ = message.tiles;
            tiles_.clear();
            in_frame_ = true;
            return Result::more;
        }
        case Type::tile: {
            Tile tile{};
            std::memcpy(&tile, payload, sizeof(tile));
            if (!in_frame_ || tiles_.size() >= expected_ || !valid_tile(tile, width_, height_, header.length))
                return fail("invalid_tile");
            const size_t stride = static_cast<size_t>(width_) * 4, row_bytes = static_cast<size_t>(tile.width) * 4;
            for (uint32_t row = 0; row < tile.height; ++row)
                std::memcpy(back_.data() + (tile.y + row) * stride + static_cast<size_t>(tile.x) * 4,
                            payload + sizeof(tile) + row * row_bytes, row_bytes);
            tiles_.push_back(tile);
            return Result::more;
        }
        case Type::frame_end:
            if (!in_frame_ || tiles_.size() != expected_) return fail("incomplete_frame");
            in_frame_ = false;
            return Result::frame;
        default: return fail("unexpected_type");
        }
    }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    uint32_t mode() const { return mode_; }
    const std::vector<uint8_t>& pixels() const { return back_; }
    const std::vector<Tile>& frame_tiles() const { return tiles_; }  // the last complete frame's tiles
    const char* error() const { return error_; }
private:
    Result fail(const char* what) { error_ = what; return Result::violation; }
    std::vector<uint8_t> back_;
    std::vector<Tile> tiles_;
    uint32_t width_{}, height_{}, mode_{}, expected_{};
    bool hello_{}, in_frame_{};
    const char* error_{};
};

// Guest side: the part of a window (screen rectangle) that lands on a canvas whose top-left is the
// screen point (origin_x, origin_y). False when nothing of it is on the canvas.
struct Blit { int target_x; int target_y; int source_x; int source_y; int width; int height; };
inline bool clip(int left, int top, int right, int bottom, int origin_x, int origin_y,
                 int canvas_width, int canvas_height, Blit& blit) {
    const int x0 = (std::max)(0, left - origin_x), y0 = (std::max)(0, top - origin_y);
    const int x1 = (std::min)(canvas_width, right - origin_x), y1 = (std::min)(canvas_height, bottom - origin_y);
    if (x0 >= x1 || y0 >= y1) return false;
    blit = {x0, y0, x0 - (left - origin_x), y0 - (top - origin_y), x1 - x0, y1 - y0};
    return true;
}

// Where the frame sits in the window's client area: centered, scaled down to fit, scaled up at most by
// max_scale (the host display's DPI factor, so a 640x480 console is not a stamp on a 150% screen).
struct Placement { int left; int top; int width; int height; };
inline Placement place(int client_width, int client_height, uint32_t frame_width, uint32_t frame_height,
                       double max_scale = 1.0) {
    if (client_width <= 0 || client_height <= 0 || !valid_size(frame_width, frame_height)) return {0, 0, 0, 0};
    double scale = (std::min)(static_cast<double>(client_width) / frame_width,
                              static_cast<double>(client_height) / frame_height);
    if (max_scale < 1.0) max_scale = 1.0;
    if (scale > max_scale) scale = max_scale;
    const int width = (std::max)(1, static_cast<int>(frame_width * scale + 0.5));
    const int height = (std::max)(1, static_cast<int>(frame_height * scale + 0.5));
    return {(client_width - width) / 2, (client_height - height) / 2, width, height};
}
// Client point -> frame pixel. False outside the drawn frame; clamped to the frame's last pixel at the edge.
inline bool to_frame(const Placement& placement, uint32_t frame_width, uint32_t frame_height,
                     int client_x, int client_y, int& x, int& y) {
    if (placement.width <= 0 || placement.height <= 0) return false;
    const int dx = client_x - placement.left, dy = client_y - placement.top;
    if (dx < 0 || dy < 0 || dx >= placement.width || dy >= placement.height) return false;
    x = (std::min)(static_cast<int>(frame_width) - 1,
                   static_cast<int>(static_cast<int64_t>(dx) * frame_width / placement.width));
    y = (std::min)(static_cast<int>(frame_height) - 1,
                   static_cast<int>(static_cast<int64_t>(dy) * frame_height / placement.height));
    return true;
}
}  // namespace dbi::view
