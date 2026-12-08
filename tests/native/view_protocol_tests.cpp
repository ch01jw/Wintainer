// Live-view protocol rules (shared/view_protocol.hpp): what the host accepts from a guest, tile diffing,
// and the window <-> frame mapping. Pure data; no socket, desktop or VM.
#include <Windows.h>
#include "shared/view_protocol.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace dbi::view;
int checks = 0;
void expect(bool condition, const char* what) {
    ++checks;
    if (!condition) throw std::runtime_error(what);
}
Header header(Type type, uint32_t length, uint32_t magic = kMagic, uint16_t reserved = 0) {
    return {magic, static_cast<uint16_t>(type), reserved, length};
}
}

int main() {
    try {
        // Headers: magic, reserved bits, direction and exact lengths.
        expect(valid_header(header(Type::hello, sizeof(Hello)), true), "guest hello accepted");
        expect(!valid_header(header(Type::hello, sizeof(Hello)), false), "hello refused from the host side");
        expect(!valid_header(header(Type::hello, sizeof(Hello) + 1), true), "hello with extra bytes refused");
        expect(!valid_header(header(Type::hello, sizeof(Hello), 0x12345678), true), "wrong magic refused");
        expect(!valid_header(header(Type::hello, sizeof(Hello), kMagic, 1), true), "reserved bits refused");
        expect(valid_header(header(Type::frame_end, 0), true), "empty frame_end accepted");
        expect(!valid_header(header(Type::frame_end, 4), true), "frame_end with payload refused");
        expect(valid_header(header(Type::tile, kMaxPayload), true), "largest tile accepted");
        expect(!valid_header(header(Type::tile, kMaxPayload + 1), true), "oversized tile refused");
        expect(!valid_header(header(Type::tile, sizeof(Tile)), true), "pixel-less tile refused");
        expect(!valid_header(header(Type::mouse, sizeof(Mouse)), true), "input type refused from the guest");
        expect(valid_header(header(Type::mouse, sizeof(Mouse)), false), "host mouse accepted");
        expect(valid_header(header(Type::key, sizeof(Key)), false), "host key accepted");
        expect(valid_header(header(Type::character, sizeof(Character)), false), "host character accepted");
        expect(valid_header(header(Type::ack, 0), false), "host ack accepted");
        expect(!valid_header(header(Type::ack, 1), false), "ack with payload refused");
        expect(!valid_header(header(static_cast<Type>(99), 0), false), "unknown type refused");

        // Sizes and modes.
        expect(valid_size(640, 480) && valid_size(8192, 1953), "ordinary sizes accepted");
        expect(!valid_size(0, 480) && !valid_size(8193, 10) && !valid_size(8192, 8192), "zero, wide and huge sizes refused");
        expect(valid_mode(1) && valid_mode(2) && !valid_mode(0) && !valid_mode(3), "only screen and windows modes");
        expect(tile_count(640, 480) == 10 * 8 && tile_count(650, 1) == 11, "tile grid count");

        // Tiles: on the grid, inside, full or edge-sized, exact payload.
        const auto tile_bytes = [](uint32_t w, uint32_t h) { return static_cast<uint32_t>(sizeof(Tile)) + w * h * 4; };
        expect(valid_tile({0, 0, 64, 64}, 640, 480, tile_bytes(64, 64)), "full tile accepted");
        expect(valid_tile({640, 448, 10, 32}, 650, 480, tile_bytes(10, 32)), "edge tile accepted");
        expect(!valid_tile({640, 448, 64, 32}, 650, 480, tile_bytes(64, 32)), "edge tile wider than the frame refused");
        expect(!valid_tile({32, 0, 64, 64}, 640, 480, tile_bytes(64, 64)), "off-grid tile refused");
        expect(!valid_tile({640, 0, 64, 64}, 640, 480, tile_bytes(64, 64)), "tile outside the frame refused");
        expect(!valid_tile({0, 0, 64, 64}, 640, 480, tile_bytes(64, 64) - 4), "short tile payload refused");
        expect(!valid_tile({0, 0, 32, 64}, 640, 480, tile_bytes(32, 64)), "partial inner tile refused");
        expect(!valid_tile({0, 0, 64, 64}, 0, 480, tile_bytes(64, 64)), "tile of an invalid frame refused");

        // Diff: every tile without a previous frame, then only what changed.
        const uint32_t width = 130, height = 70;  // 3 x 2 tiles, edge remainders 2 and 6
        std::vector<uint8_t> previous(static_cast<size_t>(width) * height * 4, 0), current = previous;
        expect(changed_tiles(current.data(), nullptr, width, height).size() == 6, "first frame sends every tile");
        expect(changed_tiles(current.data(), previous.data(), width, height).empty(), "unchanged frame sends nothing");
        current[(static_cast<size_t>(69) * width + 129) * 4 + 2] = 255;  // last pixel: bottom-right edge tile
        auto tiles = changed_tiles(current.data(), previous.data(), width, height);
        expect(tiles.size() == 1 && tiles[0].x == 128 && tiles[0].y == 64 && tiles[0].width == 2 && tiles[0].height == 6,
               "a changed edge pixel sends exactly its edge tile");
        expect(valid_tile(tiles[0], width, height, tile_bytes(tiles[0].width, tiles[0].height)), "diff output passes validation");
        current[(static_cast<size_t>(10) * width + 70) * 4] = 1;  // middle top tile
        tiles = changed_tiles(current.data(), previous.data(), width, height);
        expect(tiles.size() == 2 && tiles[0].x == 64 && tiles[0].y == 0, "tiles listed in grid order");

        // Placement and mapping.
        auto place_640 = place(1280, 960, 640, 480);
        expect(place_640.width == 640 && place_640.height == 480 && place_640.left == 320 && place_640.top == 240,
               "no upscale at 100%: centered 1:1");
        place_640 = place(1280, 960, 640, 480, 1.5);
        expect(place_640.width == 960 && place_640.height == 720, "upscale up to the DPI factor");
        const auto small = place(320, 480, 640, 480);
        expect(small.width == 320 && small.height == 240 && small.top == 120, "downscale keeps the aspect ratio");
        int x = 0, y = 0;
        expect(to_frame(small, 640, 480, 0, 120, x, y) && x == 0 && y == 0, "top-left maps to the origin");
        expect(to_frame(small, 640, 480, 319, 359, x, y) && x == 638 && y == 478, "bottom-right maps inside the frame");
        expect(to_frame(small, 640, 480, 160, 240, x, y) && x == 320 && y == 240, "center maps to the center");
        expect(!to_frame(small, 640, 480, 10, 50, x, y), "letterbox is outside the frame");
        expect(!to_frame(place(0, 0, 640, 480), 640, 480, 0, 0, x, y), "an empty client area maps nothing");

        // Receiver: the host's state machine for every guest byte.
        using R = Receiver::Result;
        const auto bytes_of = [](const auto& value) {
            std::vector<uint8_t> out(sizeof(value));
            std::memcpy(out.data(), &value, sizeof(value));
            return out;
        };
        const auto tile_message = [&](Tile tile) {
            auto out = bytes_of(tile);
            out.resize(sizeof(Tile) + static_cast<size_t>(tile.width) * tile.height * 4, 0x7F);
            return out;
        };
        const auto hello = bytes_of(Hello{kVersion, 130, 70, 2});
        const auto begin2 = bytes_of(FrameBegin{130, 70, 2, 2});
        const auto tile_a = tile_message({0, 0, 64, 64}), tile_edge = tile_message({128, 64, 2, 6});
        {
            Receiver receiver;
            expect(receiver.accept(header(Type::frame_begin, sizeof(FrameBegin)), begin2.data()) == R::violation,
                   "frame before hello refused");
        }
        {
            Receiver receiver;
            expect(receiver.accept(header(Type::hello, sizeof(Hello)), hello.data()) == R::more, "hello accepted");
            expect(receiver.accept(header(Type::hello, sizeof(Hello)), hello.data()) == R::violation, "second hello refused");
        }
        {
            Receiver receiver;
            receiver.accept(header(Type::hello, sizeof(Hello)), hello.data());
            expect(receiver.accept(header(Type::tile, static_cast<uint32_t>(tile_a.size())), tile_a.data()) == R::violation,
                   "tile outside a frame refused");
        }
        {
            Receiver receiver;
            receiver.accept(header(Type::hello, sizeof(Hello)), hello.data());
            expect(receiver.accept(header(Type::frame_begin, sizeof(FrameBegin)), begin2.data()) == R::more, "frame_begin accepted");
            expect(receiver.accept(header(Type::frame_begin, sizeof(FrameBegin)), begin2.data()) == R::violation,
                   "frame_begin inside a frame refused");
        }
        {
            Receiver receiver;
            receiver.accept(header(Type::hello, sizeof(Hello)), hello.data());
            receiver.accept(header(Type::frame_begin, sizeof(FrameBegin)), begin2.data());
            receiver.accept(header(Type::tile, static_cast<uint32_t>(tile_a.size())), tile_a.data());
            expect(receiver.accept(header(Type::frame_end, 0), nullptr) == R::violation, "early frame_end refused");
        }
        {
            Receiver receiver;
            receiver.accept(header(Type::hello, sizeof(Hello)), hello.data());
            receiver.accept(header(Type::frame_begin, sizeof(FrameBegin)), begin2.data());
            receiver.accept(header(Type::tile, static_cast<uint32_t>(tile_a.size())), tile_a.data());
            expect(receiver.accept(header(Type::tile, static_cast<uint32_t>(tile_edge.size())), tile_edge.data()) == R::more,
                   "declared tiles accepted");
            expect(receiver.accept(header(Type::tile, static_cast<uint32_t>(tile_a.size())), tile_a.data()) == R::violation,
                   "a tile beyond the declared count refused");
        }
        {
            Receiver receiver;
            receiver.accept(header(Type::hello, sizeof(Hello)), hello.data());
            receiver.accept(header(Type::frame_begin, sizeof(FrameBegin)), begin2.data());
            receiver.accept(header(Type::tile, static_cast<uint32_t>(tile_a.size())), tile_a.data());
            receiver.accept(header(Type::tile, static_cast<uint32_t>(tile_edge.size())), tile_edge.data());
            expect(receiver.accept(header(Type::frame_end, 0), nullptr) == R::frame, "complete frame reported");
            expect(receiver.width() == 130 && receiver.height() == 70 && receiver.frame_tiles().size() == 2, "frame geometry kept");
            expect(receiver.pixels()[0] == 0x7F && receiver.pixels()[(static_cast<size_t>(69) * 130 + 129) * 4] == 0x7F &&
                   receiver.pixels()[(static_cast<size_t>(10) * 130 + 100) * 4] == 0, "tiles written where they belong, nothing else");
            const auto begin_small = bytes_of(FrameBegin{64, 64, 1, 1});
            expect(receiver.accept(header(Type::frame_begin, sizeof(FrameBegin)), begin_small.data()) == R::more &&
                   receiver.width() == 64 && receiver.pixels().size() == 64u * 64 * 4 && receiver.pixels()[0] == 0,
                   "a size change starts from a cleared buffer");
            expect(receiver.accept(header(Type::tile, static_cast<uint32_t>(tile_edge.size())), tile_edge.data()) == R::violation,
                   "a tile from the old geometry is refused after a size change");
        }
        {
            Receiver receiver;
            receiver.accept(header(Type::hello, sizeof(Hello)), hello.data());
            const auto too_many = bytes_of(FrameBegin{130, 70, 2, 7});
            const auto bad_mode = bytes_of(FrameBegin{130, 70, 9, 1});
            expect(receiver.accept(header(Type::frame_begin, sizeof(FrameBegin)), too_many.data()) == R::violation,
                   "more tiles than the grid refused");
            Receiver other;
            other.accept(header(Type::hello, sizeof(Hello)), hello.data());
            expect(other.accept(header(Type::frame_begin, sizeof(FrameBegin)), bad_mode.data()) == R::violation, "unknown mode refused");
        }

        // Clip: windows partly or wholly off a 640x480 canvas at origin (0,0).
        Blit blit{};
        expect(clip(100, 50, 300, 150, 0, 0, 640, 480, blit) && blit.target_x == 100 && blit.source_x == 0 && blit.width == 200,
               "inside window copied whole");
        expect(clip(-20, -10, 100, 50, 0, 0, 640, 480, blit) && blit.target_x == 0 && blit.target_y == 0 && blit.source_x == 20 &&
               blit.source_y == 10 && blit.width == 100 && blit.height == 50, "left/top overhang skipped in the source");
        expect(clip(600, 400, 700, 500, 0, 0, 640, 480, blit) && blit.width == 40 && blit.height == 80, "right/bottom overhang cut");
        expect(clip(-100, -100, 900, 900, 0, 0, 640, 480, blit) && blit.width == 640 && blit.height == 480 && blit.source_x == 100,
               "window larger than the canvas fills it");
        expect(!clip(700, 0, 800, 100, 0, 0, 640, 480, blit) && !clip(-200, 0, -100, 100, 0, 0, 640, 480, blit),
               "windows entirely off the canvas skipped");
        expect(clip(-50, 0, 50, 10, -100, 0, 640, 480, blit) && blit.target_x == 50 && blit.source_x == 0,
               "a negative virtual-screen origin shifts the target");
        expect(valid_size(4000, 4000), "the guest's largest composed canvas is a valid frame");

        std::cout << checks << " live-view protocol checks passed (synthetic data only)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED after " << checks << " checks: " << error.what() << "\n";
        return 1;
    }
}
