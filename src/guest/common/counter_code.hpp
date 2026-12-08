// Counter code: a machine-readable copy of GuiProbe's counter so a captured frame shows which counter
// value it holds (gate P2-GUI-02). GuiProbe draws two rows of square cells at the top-right of its
// client area; SessionAgent samples the centre pixel of each cell in a captured frame.
//
//   row 0: [dark guard] [bit 31 .. bit 0 of the counter's low 32 bits]  [light guard]
//   row 1: [dark guard] [bit 31 .. bit 0 of check_word(value)]           [light guard]
//
// check_word is a bijective 32-bit mix, so every cell of row 1 depends on every bit of the value. A strip
// that is misplaced, scaled, occluded, torn or painted from two values (left columns from N+1, right
// columns from N) is read with the same wrong mapping in both rows and fails the check. This is a hash
// check, not a proof: an arbitrarily damaged strip passes with probability about 2^-32. Plain C++ so
// both programs and the unit tests share one definition.
#pragma once
#include <cstdint>

namespace dbi::guest::counter_code {

// Recorded by GuiProbe and SessionAgent: a probe drawing another version decodes as check_mismatch on
// every frame, so the versions are compared before an experiment. 1 = complement row (2026-09-29, never
// used in an experiment), 2 = check_word row.
constexpr int kVersion = 2;
constexpr int kBits = 32;
constexpr int kCellsPerRow = kBits + 2;
constexpr int kRows = 2;
constexpr int kCellAt96Dpi = 6;
constexpr int kMarginAt96Dpi = 8;

// Same rounding as MulDiv(value, dpi, 96), which GuiProbe uses for the rest of its layout.
constexpr int scaled(int value, unsigned dpi) {
    return static_cast<int>((static_cast<long long>(value) * dpi + 48) / 96);
}

// murmur3 fmix32 of the value xor a constant: bijective, and neither 0 nor 0xFFFFFFFF maps to an
// all-light or all-dark row.
constexpr uint32_t check_word(uint32_t value) {
    uint32_t h = value ^ 0x9E3779B9u;
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    h *= 0xC2B2AE35u;
    h ^= h >> 16;
    return h;
}

// Client-area pixel position of cell (0, 0) and the cell size.
struct Layout {
    int left = 0;
    int top = 0;
    int cell = 0;
};

constexpr Layout layout(int client_width, unsigned dpi) {
    const int cell = scaled(kCellAt96Dpi, dpi);
    const int margin = scaled(kMarginAt96Dpi, dpi);
    return {client_width - margin - kCellsPerRow * cell, margin, cell};
}

constexpr bool cell_dark(uint32_t value, int row, int column) {
    if (column == 0) return true;
    if (column == kCellsPerRow - 1) return false;
    const uint32_t word = row == 0 ? value : check_word(value);
    return ((word >> (kBits - column)) & 1u) != 0;
}

enum class Status { ok, outside, guard_mismatch, check_mismatch };

constexpr const char* status_name(Status status) {
    switch (status) {
    case Status::ok: return "ok";
    case Status::outside: return "outside";
    case Status::guard_mismatch: return "guard_mismatch";
    case Status::check_mismatch: return "check_mismatch";
    }
    return "unknown";
}

struct Decoded {
    Status status = Status::outside;
    uint32_t value = 0;
};

// sample(x, y) gets client-area pixel coordinates and returns 1 for a dark pixel, 0 for a light one
// and -1 when the pixel was not captured.
template <class Sample>
Decoded decode(const Layout& where, Sample&& sample) {
    if (where.cell <= 0) return {Status::outside, 0};
    uint32_t words[kRows]{};
    for (int row = 0; row < kRows; ++row) {
        for (int column = 0; column < kCellsPerRow; ++column) {
            const int value = sample(where.left + column * where.cell + where.cell / 2, where.top + row * where.cell + where.cell / 2);
            if (value < 0) return {Status::outside, 0};
            const bool dark = value != 0;
            if (column == 0 || column == kCellsPerRow - 1) {
                if (dark != cell_dark(0, row, column)) return {Status::guard_mismatch, 0};
            } else {
                words[row] = (words[row] << 1) | (dark ? 1u : 0u);
            }
        }
    }
    if (words[1] != check_word(words[0])) return {Status::check_mismatch, 0};
    return {Status::ok, words[0]};
}

}  // namespace dbi::guest::counter_code
