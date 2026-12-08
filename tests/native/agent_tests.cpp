// Guest agent logic that does not need a desktop: Desktop Duplication result classification and the
// GuiProbe counter code. Frames are synthetic pixel grids rendered with the same layout GuiProbe draws.
#include "SessionAgent/capture_kind.hpp"
#include "SessionAgent/input_plan.hpp"
#include "common/counter_code.hpp"
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace agent = dbi::guest::agent;
namespace code = dbi::guest::counter_code;
namespace {
void expect(bool value, const char* description) { if (!value) throw std::runtime_error(description); }

// White client area with GuiProbe's cells; true = dark pixel.
struct Image {
    int width, height;
    std::vector<bool> dark;
    Image(int w, int h) : width(w), height(h), dark(static_cast<size_t>(w) * h, false) {}
    void fill(int left, int top, int size, bool value) {
        for (int y = top; y < top + size; ++y)
            for (int x = left; x < left + size; ++x)
                if (x >= 0 && y >= 0 && x < width && y < height) dark[static_cast<size_t>(y) * width + x] = value;
    }
};
// Columns before `split` show value `left`, the rest `right` (a strip painted from two values).
Image render_mixed(uint32_t left, uint32_t right, int split, unsigned dpi, int width = 800, int height = 120) {
    Image image(width, height);
    const code::Layout where = code::layout(width, dpi);
    for (int row = 0; row < code::kRows; ++row)
        for (int column = 0; column < code::kCellsPerRow; ++column)
            image.fill(where.left + column * where.cell, where.top + row * where.cell, where.cell,
                       code::cell_dark(column < split ? left : right, row, column));
    return image;
}
Image render(uint32_t value, unsigned dpi, int width = 800, int height = 120) {
    return render_mixed(value, value, 0, dpi, width, height);
}
// Samples a (possibly cropped) image: offset_x/offset_y are the client coordinates of its first pixel.
code::Decoded read(const Image& image, const code::Layout& where, int offset_x = 0, int offset_y = 0) {
    return code::decode(where, [&](int x, int y) {
        const int px = x - offset_x, py = y - offset_y;
        if (px < 0 || py < 0 || px >= image.width || py >= image.height) return -1;
        return image.dark[static_cast<size_t>(py) * image.width + px] ? 1 : 0;
    });
}
Image crop(const Image& image, int left, int top, int width, int height) {
    Image out(width, height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) out.dark[static_cast<size_t>(y) * width + x] = image.dark[static_cast<size_t>(y + top) * image.width + x + left];
    return out;
}
// A decoder may refuse a damaged strip, but it must never return a different value as "ok".
bool never_wrong(const code::Decoded& decoded, uint32_t expected) {
    return decoded.status != code::Status::ok || decoded.value == expected;
}
}  // namespace

int main() {
    int passed = 0;
    auto test = [&](const char* name, const std::function<void()>& body) {
        try { body(); ++passed; std::cout << "PASS " << name << '\n'; }
        catch (const std::exception& e) { std::cerr << "FAIL " << name << ": " << e.what() << '\n'; throw; }
    };
    try {
        test("timeout means no change, not a session problem", [] {
            const auto kind = agent::classify(agent::Stage::acquire, DXGI_ERROR_WAIT_TIMEOUT);
            expect(kind == agent::Kind::timeout, "timeout misclassified");
            expect(!agent::needs_recreate(kind), "timeout must keep the duplication");
        });
        test("pointer-only acquisition is not an image frame", [] {
            expect(agent::classify(agent::Stage::acquire, S_OK, 0) == agent::Kind::pointer_only, "LastPresentTime 0 counted as frame");
            expect(agent::classify(agent::Stage::acquire, S_OK, 12345) == agent::Kind::frame, "updated image not a frame");
            expect(!agent::needs_recreate(agent::Kind::pointer_only) && !agent::needs_recreate(agent::Kind::frame), "success recreates");
        });
        test("session and access problems are distinct and recreate", [] {
            expect(agent::classify(agent::Stage::acquire, DXGI_ERROR_ACCESS_LOST) == agent::Kind::access_lost, "access lost");
            expect(agent::classify(agent::Stage::acquire, DXGI_ERROR_DEVICE_REMOVED) == agent::Kind::access_lost, "device removed");
            expect(agent::classify(agent::Stage::acquire, DXGI_ERROR_SESSION_DISCONNECTED) == agent::Kind::session_disconnected, "disconnected");
            expect(agent::classify(agent::Stage::duplicate, DXGI_ERROR_SESSION_DISCONNECTED) == agent::Kind::session_disconnected, "disconnected at create");
            expect(agent::classify(agent::Stage::duplicate, E_ACCESSDENIED) == agent::Kind::unavailable, "secure desktop");
            expect(agent::classify(agent::Stage::duplicate, DXGI_ERROR_NOT_CURRENTLY_AVAILABLE) == agent::Kind::unavailable, "duplication limit");
            for (auto kind : {agent::Kind::access_lost, agent::Kind::session_disconnected, agent::Kind::unavailable, agent::Kind::error})
                expect(agent::needs_recreate(kind), "problem keeps a dead duplication");
        });
        test("unknown and misplaced results are errors", [] {
            expect(agent::classify(agent::Stage::acquire, E_FAIL) == agent::Kind::error, "E_FAIL");
            expect(agent::classify(agent::Stage::acquire, DXGI_ERROR_INVALID_CALL) == agent::Kind::error, "invalid call");
            expect(agent::classify(agent::Stage::duplicate, DXGI_ERROR_WAIT_TIMEOUT) == agent::Kind::error, "timeout while duplicating");
            expect(agent::classify(agent::Stage::acquire, DXGI_ERROR_UNSUPPORTED) == agent::Kind::error, "unsupported while acquiring");
        });
        test("documented transient creation failures are unavailable", [] {
            expect(agent::classify(agent::Stage::duplicate, DXGI_ERROR_UNSUPPORTED) == agent::Kind::unavailable, "unsupported mode");
            expect(agent::classify(agent::Stage::acquire, DXGI_ERROR_DEVICE_RESET) == agent::Kind::access_lost, "device reset");
        });
        test("outcome: session problems are not hidden by the target", [] {
            agent::Tally t;
            t.problems = 5;  // e.g. only session_disconnected, window never looked up
            expect(agent::decide(t) == agent::Outcome::session_problem && agent::exit_code(agent::decide(t)) == 3, "session problem");
            t.problems = 0;  // only timeouts
            expect(agent::decide(t) == agent::Outcome::no_new_frames && agent::exit_code(agent::decide(t)) == 4, "timeouts only");
        });
        test("outcome: target problems only when new frames arrived", [] {
            agent::Tally t;
            t.new_frames = 4; t.target_not_found = 4;
            expect(agent::decide(t) == agent::Outcome::target_not_found && agent::exit_code(agent::decide(t)) == 5, "not found");
            t.target_not_found = 2; t.target_unusable = 2;  // window found but minimized part of the time
            expect(agent::decide(t) == agent::Outcome::target_unusable && agent::exit_code(agent::decide(t)) == 6, "unusable");
            t.read_errors = 1;
            expect(agent::decide(t) == agent::Outcome::read_failed && agent::exit_code(agent::decide(t)) == 7, "read failed");
        });
        test("outcome: every read failing is not success", [] {
            agent::Tally t;
            t.new_frames = 10; t.read_errors = 10; t.problems = 10;
            expect(agent::decide(t) == agent::Outcome::read_failed, "all reads failed reported as success");
        });
        test("outcome: reads failing on every first acquisition are not timeouts", [] {
            // duplicate -> first frame -> read fails -> recreate, again and again: no new frame ever.
            agent::Tally t;
            t.first_read_errors = 8;
            expect(agent::decide(t) == agent::Outcome::read_failed && agent::exit_code(agent::decide(t)) == 7, "reported as only timeouts");
            t.problems = 1;
            expect(agent::decide(t) == agent::Outcome::session_problem, "session problem hidden by read failures");
        });
        test("outcome: one frame read at the target is success", [] {
            agent::Tally t;
            t.new_frames = 10; t.target_frames = 1; t.problems = 3; t.read_errors = 2; t.target_not_found = 7;
            expect(agent::decide(t) == agent::Outcome::frames_acquired && agent::exit_code(agent::decide(t)) == 0, "success");
            expect(std::string(agent::outcome_name(agent::Outcome::target_unusable)) == "target_unusable", "name");
        });
        test("kind names are stable record values", [] {
            expect(std::string(agent::kind_name(agent::Kind::session_disconnected)) == "session_disconnected", "name");
            expect(std::string(agent::kind_name(agent::Kind::pointer_only)) == "pointer_only", "name");
        });
        test("layout scales with DPI like MulDiv", [] {
            expect(code::scaled(6, 96) == 6 && code::scaled(6, 120) == 8 && code::scaled(6, 144) == 9 && code::scaled(8, 120) == 10, "scale");
            const auto where = code::layout(800, 96);
            expect(where.cell == 6 && where.top == 8 && where.left == 800 - 8 - code::kCellsPerRow * 6, "layout");
        });
        test("guard cells, bit order and check row", [] {
            expect(code::cell_dark(0, 0, 0) && code::cell_dark(0, 1, 0), "left guard dark");
            expect(!code::cell_dark(0xFFFFFFFFu, 0, code::kCellsPerRow - 1) && !code::cell_dark(0xFFFFFFFFu, 1, code::kCellsPerRow - 1), "right guard light");
            expect(code::cell_dark(0x80000000u, 0, 1) && !code::cell_dark(0x80000000u, 0, 2), "bit order");
            const uint32_t check = code::check_word(0x80000000u);
            expect(code::cell_dark(0x80000000u, 1, 1) == ((check >> 31) & 1u) && code::cell_dark(0x80000000u, 1, 32) == (check & 1u), "check row");
        });
        test("check word has no degenerate rows and differs for neighbours", [] {
            for (uint32_t value : {0u, 0xFFFFFFFFu}) {
                const uint32_t check = code::check_word(value);
                expect(check != 0u && check != 0xFFFFFFFFu, "all-light or all-dark check row");
            }
            for (uint32_t value : {0u, 1u, 0xFFFFu, 0x7FFFFFFFu, 123456789u}) {
                expect(code::check_word(value) != code::check_word(value + 1), "neighbours share a check word");
                expect(code::check_word(value) != value, "check word equals the value");
            }
        });
        test("rendered values decode at common DPI values", [] {
            for (unsigned dpi : {96u, 120u, 144u, 168u, 192u})
                for (uint32_t value : {0u, 1u, 2u, 0x12345678u, 0x7FFFFFFFu, 0xFFFFFFFFu}) {
                    const auto decoded = read(render(value, dpi), code::layout(800, dpi));
                    expect(decoded.status == code::Status::ok && decoded.value == value, "round trip failed");
                }
        });
        test("cropped capture with client offset still decodes", [] {
            const Image full = render(4242u, 96);
            const auto where = code::layout(800, 96);
            const auto decoded = read(crop(full, 500, 0, 300, 40), where, 500, 0);
            expect(decoded.status == code::Status::ok && decoded.value == 4242u, "offset ignored");
        });
        test("strip outside the capture is reported as outside", [] {
            const Image full = render(7u, 96);
            const auto decoded = read(crop(full, 0, 0, 700, 40), code::layout(800, 96));
            expect(decoded.status == code::Status::outside, "partial strip decoded");
        });
        test("one flipped cell is rejected", [] {
            for (int row = 0; row < code::kRows; ++row)
                for (int column = 0; column < code::kCellsPerRow; ++column) {
                    Image image = render(0x0F0F1234u, 96);
                    const auto where = code::layout(800, 96);
                    image.fill(where.left + column * where.cell, where.top + row * where.cell, where.cell, !code::cell_dark(0x0F0F1234u, row, column));
                    expect(read(image, where).status != code::Status::ok, "damaged strip accepted");
                }
        });
        test("blank and fully dark areas are rejected", [] {
            Image blank(800, 120);
            expect(read(blank, code::layout(800, 96)).status == code::Status::guard_mismatch, "blank accepted");
            Image black(800, 120);
            black.fill(0, 0, 800, true);
            expect(read(black, code::layout(800, 96)).status == code::Status::guard_mismatch, "black accepted");
        });
        test("strip painted from two neighbouring values never yields a third", [] {
            // Left columns already show N+1, the right ones still N (or the reverse).
            for (uint32_t value : {41u, 0x0000FFFFu, 0x12345678u, 0x7FFFFFFFu, 0xFFFFFFFEu}) {
                for (int split = 1; split < code::kCellsPerRow; ++split) {
                    for (const auto& [left, right] : {std::pair{value + 1, value}, std::pair{value, value + 1}}) {
                        const auto decoded = read(render_mixed(left, right, split, 96), code::layout(800, 96));
                        expect(decoded.status != code::Status::ok || decoded.value == left || decoded.value == right, "mixed strip decoded to another value");
                    }
                }
            }
        });
        test("wrong DPI or any shift up to two cells never yields a wrong value", [] {
            const unsigned dpis[] = {96u, 120u, 144u, 168u, 192u};
            int checked = 0, accepted = 0;
            for (unsigned actual : dpis) {
                for (uint32_t value : {99u, 0xAAAAAAAAu, 0xDEADBEEFu}) {
                    const Image image = render(value, actual);
                    for (unsigned assumed : dpis) {
                        const auto base = code::layout(800, assumed);
                        for (int dy = -2 * base.cell; dy <= 2 * base.cell; ++dy) {
                            for (int dx = -2 * base.cell; dx <= 2 * base.cell; ++dx) {
                                auto where = base;
                                where.left += dx;
                                where.top += dy;
                                const auto decoded = read(image, where);
                                expect(never_wrong(decoded, value), "misplaced or rescaled strip decoded to a wrong value");
                                ++checked;
                                if (decoded.status == code::Status::ok) ++accepted;
                            }
                        }
                    }
                }
            }
            expect(checked > 100000 && accepted > 0, "property test did not run");
        });
        test("click fractions land inside the client rectangle", [] {
            const agent::Rect client{100, 200, 420, 440};  // 320x240
            expect(agent::point_in_rect(client, 0.0, 0.0).x == 100 && agent::point_in_rect(client, 0.0, 0.0).y == 200, "top-left");
            const auto last = agent::point_in_rect(client, 1.0, 1.0);
            expect(last.x == 419 && last.y == 439, "bottom-right is the last pixel, not the next window");
            const auto middle = agent::point_in_rect(client, 0.5, 0.5);
            expect(middle.x == 260 && middle.y == 320, "centre");
            for (double fx : {-5.0, -0.1, 0.0, 0.25, 0.5, 0.75, 1.0, 1.1, 7.0}) {
                for (double fy : {-5.0, 0.0, 0.33, 1.0, 9.0}) {
                    expect(agent::contains(client, agent::point_in_rect(client, fx, fy)), "fraction outside the rectangle");
                }
            }
            const agent::Rect one{7, 9, 8, 10};
            expect(agent::point_in_rect(one, 1.0, 1.0).x == 7 && agent::point_in_rect(one, 1.0, 1.0).y == 9, "one-pixel rectangle");
            const agent::Rect empty{5, 5, 5, 5};
            expect(agent::point_in_rect(empty, 0.5, 0.5).x == 5, "empty rectangle keeps the origin");
        });
        test("absolute mouse coordinates map the virtual desktop onto 0..65535", [] {
            const agent::Rect desktop{0, 0, 1024, 768};
            expect(agent::absolute_from_screen(desktop, {0, 0}).x == 0, "left edge");
            expect(agent::absolute_from_screen(desktop, {1023, 767}).x == 65535, "right edge");
            expect(agent::absolute_from_screen(desktop, {1023, 767}).y == 65535, "bottom edge");
            const auto centre = agent::absolute_from_screen(desktop, {512, 384});
            expect(centre.x > 32700 && centre.x < 32840, "centre near half range");
            // A desktop that does not start at the origin (second monitor to the left/above).
            const agent::Rect shifted{-1920, -200, 0, 880};
            expect(agent::absolute_from_screen(shifted, {-1920, -200}).x == 0, "shifted origin");
            expect(agent::absolute_from_screen(shifted, {-1, 879}).x == 65535, "shifted end");
            // Points outside are clamped, never wrapped into another part of the desktop.
            expect(agent::absolute_from_screen(desktop, {-50, -50}).x == 0, "clamp low");
            expect(agent::absolute_from_screen(desktop, {5000, 5000}).y == 65535, "clamp high");
            // Monotonic: one pixel to the right never maps to a smaller absolute value.
            long previous = -1;
            for (long x = 0; x < 1024; ++x) {
                const long value = agent::absolute_from_screen(desktop, {x, 0}).x;
                expect(value >= previous, "absolute mapping is not monotonic");
                previous = value;
            }
            const agent::Rect single{3, 3, 4, 4};
            expect(agent::absolute_from_screen(single, {3, 3}).x == 0, "one-pixel desktop");
        });
        test("SendInput result classification only says what the call returned", [] {
            using agent::SendOutcome;
            // A full count means the events were queued, not that the target got them: UIPI drops input
            // for a higher-integrity window with no error at all (observed in the lab, see input_plan.hpp).
            expect(agent::classify_send(4, 4, 0) == SendOutcome::ok, "all queued");
            expect(std::string(agent::send_outcome_name(SendOutcome::ok)) == "queued", "queued, not delivered");
            expect(agent::classify_send(4, 0, 5) == SendOutcome::blocked_by_other_thread, "another thread blocks input");
            expect(agent::classify_send(4, 0, 0) == SendOutcome::failed, "nothing inserted without ERROR_ACCESS_DENIED");
            expect(agent::classify_send(4, 2, 5) == SendOutcome::partial, "short count");
            expect(agent::classify_send(0, 0, 0) == SendOutcome::failed, "nothing requested");
        });
        test("click fraction parser keeps its own buffer alive", [] {
            double x = -1, y = -1;
            expect(agent::parse_fraction_pair(L"0.5,0.25", x, y) && x == 0.5 && y == 0.25, "simple pair");
            // Longer than the small-string buffer: the first version read a destroyed temporary here.
            expect(agent::parse_fraction_pair(L"0.3333333333333333,0.6666666666666666", x, y)
                   && x > 0.333 && x < 0.334 && y > 0.666 && y < 0.667, "long fractions");
            expect(agent::parse_fraction_pair(L"0,1", x, y) && x == 0.0 && y == 1.0, "edges");
            for (const wchar_t* bad : {L"", L",", L"0.5", L"0.5,", L",0.5", L"2,0.5", L"0.5,-0.1", L"a,b",
                                       L"0.5,0.5x", L"nan,0.5", L"inf,0.5", L"0.5,0.5,0.5"}) {
                expect(!agent::parse_fraction_pair(bad, x, y), "bad pair accepted");
            }
        });
        test("a click that leaves the focus elsewhere is not a delivery", [] {
            using agent::Delivery;
            expect(agent::classify_click_delivery(true, true, false) == Delivery::reached_target, "hit and focused");
            expect(agent::classify_click_delivery(true, false, false) == Delivery::foreground_elsewhere, "hit but focus elsewhere");
            expect(agent::classify_click_delivery(false, false, false) == Delivery::missed_target, "point not over the target");
            expect(agent::classify_click_delivery(false, true, false) == Delivery::missed_target, "point not over the target even if focused");
            expect(agent::classify_click_delivery(true, true, true) == Delivery::off_screen, "clamped into the desktop");
            expect(std::string(agent::delivery_name(Delivery::foreground_elsewhere)) == "foreground_elsewhere", "name");
            agent::InputTally blocked_silently;
            blocked_silently.actions = 3;
            blocked_silently.reached = 2;
            blocked_silently.not_delivered = 1;
            expect(agent::input_exit_code(blocked_silently) == 7, "silently dropped input is not a success");
            agent::InputTally skipped;
            skipped.actions = 2;
            skipped.reached = 1;
            skipped.skipped = 1;
            expect(agent::input_exit_code(skipped) == 7, "skipped keys are not a success");
        });
        test("a higher-integrity target is out of reach", [] {
            expect(agent::target_out_of_reach(0x2000, 0x3000), "medium sender, high target");
            expect(!agent::target_out_of_reach(0x3000, 0x3000), "same level");
            expect(!agent::target_out_of_reach(0x3000, 0x2000), "higher sender");
            expect(!agent::target_out_of_reach(0, 0x3000) && !agent::target_out_of_reach(0x2000, 0),
                   "unknown level does not block");
            agent::InputTally refused;
            refused.actions = 3;
            refused.refused = 3;
            expect(agent::input_exit_code(refused) == 7, "refused input is not a success");
            expect(std::string(agent::input_outcome_name(refused)) == "refused_higher_integrity", "outcome name");
            expect(std::string(agent::delivery_name(agent::Delivery::higher_integrity_target)) == "higher_integrity_target", "name");
        });
        test("input exit code reports the first real problem", [] {
            agent::InputTally tally;
            tally.actions = 3; tally.reached = 3;
            expect(agent::input_exit_code(tally) == 0, "all reached");
            expect(std::string(agent::input_outcome_name(tally)) == "reached_target", "outcome name");
            agent::InputTally planned;
            planned.actions = 2; planned.planned = 2; planned.dry_run = true;
            expect(agent::input_exit_code(planned) == 0 && std::string(agent::input_outcome_name(planned)) == "planned_only",
                   "a planned run is not a delivery");
            tally.reached = 2; tally.blocked = 1;
            expect(agent::input_exit_code(tally) == 7, "blocked action");
            tally.blocked = 0; tally.partial = 1;
            expect(agent::input_exit_code(tally) == 7, "partial action");
            agent::InputTally missing;
            missing.window_found = false;
            expect(agent::input_exit_code(missing) == 5, "window not found");
            agent::InputTally unusable;
            unusable.window_usable = false;
            expect(agent::input_exit_code(unusable) == 6, "window not usable");
            agent::InputTally session;
            session.session_problem = true;
            session.window_found = false;  // a session problem outranks a missing window
            expect(agent::input_exit_code(session) == 3, "session problem first");
            agent::InputTally nothing;
            expect(agent::input_exit_code(nothing) == 1, "no action attempted");
        });
        test("zero-size layout is outside", [] {
            expect(read(Image(10, 10), code::Layout{0, 0, 0}).status == code::Status::outside, "zero cell");
        });
    } catch (...) { return 1; }
    std::cout << passed << " agent invariants passed\n"; return 0;
}
