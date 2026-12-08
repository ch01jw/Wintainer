// Live-view Injector bookkeeping (src/guest/WorkspaceAgent/view_stream.hpp) with a fake SendInput: what
// the viewer pressed is released with the same scan code and extended bit, a refused release is kept
// and retried, and nothing is released that was never pressed. Screen mode only; no input reaches the
// desktop, no window is touched.
#include <winsock2.h>
#include "WorkspaceAgent/view_stream.hpp"
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace dbi::guest::workspace::view_stream;
namespace wire = dbi::view;
std::vector<INPUT> sent;
bool refuse = false;
UINT WINAPI fake_send_input(UINT count, LPINPUT inputs, int size) {
    if (size != static_cast<int>(sizeof(INPUT))) throw std::runtime_error("wrong INPUT size");
    if (refuse) return 0;
    sent.insert(sent.end(), inputs, inputs + count);
    return count;
}
int checks = 0;
void expect(bool condition, const char* what) {
    ++checks;
    if (!condition) throw std::runtime_error(what);
}
wire::Key key(uint16_t vk, uint16_t scan, bool down, bool extended = false) {
    return {vk, scan, static_cast<uint8_t>(down), static_cast<uint8_t>(extended), 0};
}
bool is_key(const INPUT& input, uint16_t scan, bool up, bool extended) {
    return input.type == INPUT_KEYBOARD && input.ki.wScan == scan &&
           ((input.ki.dwFlags & KEYEVENTF_KEYUP) != 0) == up &&
           ((input.ki.dwFlags & KEYEVENTF_EXTENDEDKEY) != 0) == extended &&
           (input.ki.dwFlags & KEYEVENTF_SCANCODE) != 0;
}
}

int main() {
    try {
        Canvas screen;
        screen.mode = wire::Mode::screen;
        screen.width = 640;
        screen.height = 480;
        {
            Injector injector(fake_send_input);
            injector.key(key('A', 0x1E, true), screen);
            injector.key(key('A', 0x1E, false), screen);
            expect(sent.size() == 2 && is_key(sent[0], 0x1E, false, false) && is_key(sent[1], 0x1E, true, false),
                   "a key goes down and up by scan code");
            expect(injector.held() == 0 && injector.stale() == 0, "nothing held after a full press");
            injector.key(key('B', 0x30, false), screen);
            expect(sent.size() == 2, "an up for a key this viewer never pressed is not sent");
        }
        sent.clear();
        {
            Injector injector(fake_send_input);
            injector.key(key(VK_SHIFT, 0x2A, true), screen);           // left Shift
            injector.key(key(VK_SHIFT, 0x36, true), screen);           // right Shift: same vk, other key
            injector.key(key(VK_CONTROL, 0x1D, true, true), screen);   // right Ctrl (extended)
            injector.key(key(VK_UP, 0x48, true, true), screen);        // arrow up (extended), not Numpad 8
            injector.key(key(VK_SHIFT, 0x2A, false), screen);
            expect(injector.held() == 3, "left Shift released alone; right Shift, Ctrl and Up still held");
            sent.clear();
            injector.release();
            expect(sent.size() == 3 && is_key(sent[0], 0x36, true, false) && is_key(sent[1], 0x1D, true, true) &&
                   is_key(sent[2], 0x48, true, true), "release lifts each held key with its own scan and extended bit");
            expect(injector.held() == 0 && injector.stale() == 0, "nothing left after release");
        }
        sent.clear();
        {
            Injector injector(fake_send_input);
            injector.key(key(VK_CONTROL, 0x1D, true), screen);
            refuse = true;  // the input desktop moved (Win+L): SendInput refuses
            injector.key(key(VK_CONTROL, 0x1D, false), screen);
            expect(injector.held() == 0 && injector.stale() == 1, "a refused release is kept");
            injector.release();
            expect(injector.stale() == 1, "release while still refused keeps it");
            refuse = false;
            sent.clear();
            injector.retry();
            expect(sent.size() == 1 && is_key(sent[0], 0x1D, true, false) && injector.stale() == 0,
                   "the retry on a screen-mode frame lifts it");
            injector.key(key(VK_MENU, 0x38, true), screen);
            refuse = true;
            injector.key(key(VK_MENU, 0x38, false), screen);
            refuse = false;
            injector.key(key(VK_MENU, 0x38, true), screen);  // pressed again: held, no longer pending release
            expect(injector.held() == 1 && injector.stale() == 0, "pressing a pending key again makes it held");
            sent.clear();
        }
        expect(sent.size() == 1 && is_key(sent[0], 0x38, true, false), "the destructor lifts what is still held");
        sent.clear();
        {
            Injector injector(fake_send_input);
            injector.key(key(0x41, 0, true), screen);  // no scan code: identified by vk
            expect(injector.held() == 1 && sent.size() == 1 && sent[0].ki.wVk == 0x41 && !(sent[0].ki.dwFlags & KEYEVENTF_SCANCODE),
                   "a vk-only key goes by vk");
            refuse = true;
            sent.clear();
        }
        expect(sent.empty(), "a destructor release refused leaves nothing sent");
        refuse = false;
        if (GetSystemMetrics(SM_CXVIRTUALSCREEN) > 1 && GetSystemMetrics(SM_CYVIRTUALSCREEN) > 1) {
            sent.clear();
            {
                Injector injector(fake_send_input);
                injector.mouse({10, 10, static_cast<uint16_t>(wire::MouseAction::left_down), 0}, screen);
                injector.mouse({10, 10, static_cast<uint16_t>(wire::MouseAction::right_down), 0}, screen);
                expect(injector.held() == 2, "two mouse buttons held");
                injector.mouse({10, 10, static_cast<uint16_t>(wire::MouseAction::right_up), 0}, screen);
                expect(injector.held() == 1, "right button released");
                sent.clear();
            }
            expect(sent.size() == 1 && sent[0].type == INPUT_MOUSE && (sent[0].mi.dwFlags & MOUSEEVENTF_LEFTUP),
                   "the destructor lifts the held left button");
        }
        std::cout << checks << " live-view injector checks passed (fake SendInput, screen mode)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED after " << checks << " checks: " << error.what() << "\n";
        return 1;
    }
}
