// Wintainer Display mode rules (src/guest/WintainerDisplay/display_modes.hpp, D-20261110-02).
#include "display_modes.hpp"

#include <cstdio>
#include <string>

namespace {
int failures = 0, checks = 0;
void check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}
}  // namespace

int main() {
    using dbi::display::Size;
    using dbi::display::parse;
    // parse: WxH within bounds, even width
    check(parse("1920x1080") == Size{1920, 1080}, "1920x1080");
    check(parse("1600X900") == Size{1600, 900}, "capital X");
    check(parse("640x480") == Size{640, 480}, "minimum");
    check(parse("7680x4320") == Size{7680, 4320}, "maximum");
    check(!parse("638x480"), "below minimum width");
    check(!parse("640x479"), "below minimum height");
    check(!parse("7682x4320"), "above maximum width");
    check(!parse("1921x1080"), "odd width");
    check(!parse("1920x"), "missing height");
    check(!parse("x1080"), "missing width");
    check(!parse("1920 x 1080"), "spaces");
    check(!parse("-1920x1080"), "sign");
    check(!parse("1920x1080x60"), "extra part");
    check(!parse("192000x1080"), "too many digits");
    check(!parse(""), "empty");
    check(parse("1720x960") == Size{1720, 960}, "uncommon size");
    // offered: the requested size first, then the common sizes without repeats
    const auto a = dbi::display::offered(Size{1920, 1080});
    check(!a.empty() && a.front() == Size{1920, 1080}, "requested first");
    int count_1080 = 0;
    for (const auto& s : a) count_1080 += s == Size{1920, 1080};
    check(count_1080 == 1, "no repeat of a common size");
    check(a.size() == std::size(dbi::display::kCommon), "requested common size adds nothing");
    const auto b = dbi::display::offered(Size{1720, 960});
    check(b.front() == Size{1720, 960} && b.size() == std::size(dbi::display::kCommon) + 1, "uncommon size first, plus the common ones");
    check(dbi::display::offered(std::nullopt).front() == dbi::display::kDefault, "no request: default first");
    check(dbi::display::offered(Size{100, 100}).front() == dbi::display::kDefault, "disallowed request: default first");
    check(dbi::display::offered(Size{1921, 1080}).front() == dbi::display::kDefault, "odd width request: default first");
    for (const auto& s : dbi::display::kCommon) check(dbi::display::allowed(s), "every common size is allowed");
    // IddCx two-call buffers
    using dbi::display::Fill;
    check(dbi::display::fill_rule(0, 16) == Fill::count_only, "no buffer: count only");
    check(dbi::display::fill_rule(15, 16) == Fill::too_small, "short buffer: too small, not half filled");
    check(dbi::display::fill_rule(16, 16) == Fill::copy, "exact buffer: copy");
    check(dbi::display::fill_rule(32, 16) == Fill::copy, "larger buffer: copy");
    std::printf("display mode rules: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
