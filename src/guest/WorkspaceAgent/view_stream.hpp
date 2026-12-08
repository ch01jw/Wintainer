#pragma once
// Live view for the host DbiView window (D-20261029-02, protocol in shared/view_protocol.hpp). A thread of
// its own connects out to the host on kDbiViewService, sends the desktop this agent automates as changed
// tiles and injects the viewer's mouse and keyboard. The control channel is not involved, so a viewer that
// stalls or closes never holds up an AI command, and closing the window changes nothing in the guest.
//
// Frame source, chosen per frame:
//   screen  - WinSta0\Default is the input desktop (logged-on console): BitBlt the virtual screen, SendInput.
//   windows - winlogon holds the input desktop (pre-logon console, I-34), where a screen BitBlt shows the
//             logon surface, not the AI's windows. The frame is composed from this desktop's top-level
//             windows with PrintWindow, bottom to top, and input is posted to the window under the pointer,
//             the same message path the window_* commands use.
// Nothing here may wait on another process without a bound: PrintWindow runs on a worker with a deadline
// (as window_capture does), SetWindowPos is asynchronous, and hit tests use SendMessageTimeout.
#include <winsock2.h>
#include <hvsocket.h>
#include <Windows.h>
#include <dwmapi.h>
#include "shared/view_protocol.hpp"
#include "diagnostics.hpp"
#include "window_request.hpp"
#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <thread>
#include <vector>

namespace dbi::guest::workspace::view_stream {
namespace wire = dbi::view;

// A top-down 32bpp DIB section selected into a memory DC; reallocated when the size changes.
class Dib {
public:
    Dib() = default;
    Dib(const Dib&) = delete;
    Dib& operator=(const Dib&) = delete;
    ~Dib() { reset(); }
    bool ensure(int width, int height) {
        if (bitmap_ && width == width_ && height == height_) return true;
        reset();
        HDC screen = GetDC(nullptr);
        if (!screen) return false;
        memory_ = CreateCompatibleDC(screen);
        BITMAPINFO information{};
        information.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        information.bmiHeader.biWidth = width;
        information.bmiHeader.biHeight = -height;
        information.bmiHeader.biPlanes = 1;
        information.bmiHeader.biBitCount = 32;
        information.bmiHeader.biCompression = BI_RGB;
        if (memory_) bitmap_ = CreateDIBSection(screen, &information, DIB_RGB_COLORS, &bits_, nullptr, 0);
        ReleaseDC(nullptr, screen);
        if (!bitmap_) { reset(); return false; }
        old_ = SelectObject(memory_, bitmap_);
        if (!old_ || old_ == HGDI_ERROR) { old_ = nullptr; reset(); return false; }
        width_ = width;
        height_ = height;
        return true;
    }
    HDC dc() const { return memory_; }
    const uint8_t* bits() const { return static_cast<const uint8_t*>(bits_); }
    uint8_t* bits() { return static_cast<uint8_t*>(bits_); }
private:
    void reset() {
        if (old_) SelectObject(memory_, old_);
        if (bitmap_) DeleteObject(bitmap_);
        if (memory_) DeleteDC(memory_);
        old_ = nullptr; bitmap_ = nullptr; memory_ = nullptr; bits_ = nullptr;
        width_ = height_ = 0;
    }
    HDC memory_{};
    HBITMAP bitmap_{};
    HGDIOBJ old_{};
    void* bits_{};
    int width_{}, height_{};
};

struct Layer { HWND window; RECT bounds; RECT visible; };  // window rect, and the part DWM draws
// GetWindowRect includes the invisible resize borders (about 7 px left, right and bottom on Windows 10+),
// which PrintWindow renders black; the extended frame bounds are what a user sees.
inline bool visible_rect(HWND window, RECT& bounds, RECT& visible) {
    if (!GetWindowRect(window, &bounds)) return false;
    RECT frame{};
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))) ||
        !IntersectRect(&visible, &bounds, &frame)) visible = bounds;
    return true;
}
// The frame: virtual-screen origin, BGRA top-down. In windows mode it can be larger than the screen
// (a window may extend past a 640x480 console) and only grows within one connection.
struct Canvas {
    uint32_t width{}, height{};
    int left{}, top{};
    wire::Mode mode{wire::Mode::windows};
    std::vector<uint8_t> pixels;
    std::vector<Layer> stack;  // windows mode: what was drawn, top to bottom (hit testing)
};

constexpr uint32_t background = 0xFF2D2D30;  // BGRA dark gray behind composed windows
constexpr int max_canvas = 4000;             // 4000 x 4000 stays inside valid_size's 16 M pixels
constexpr DWORD print_wait_ms = 300;
constexpr int max_overrun_prints = 4;        // PrintWindow workers still running past their deadline

inline bool screen_mode_allowed() {
    return diagnostics::assess(diagnostics::observe_desktops()).allowed;
}
// No "looks black" refusal here: when Default is the input desktop the screen is what it is, and a
// maximized console or a dark wallpaper must not flip the view to the composed mode.
inline bool capture_screen(Canvas& canvas, Dib& dib) {
    const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN), height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN), top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    if (!wire::valid_size(static_cast<uint32_t>(width), static_cast<uint32_t>(height)) || !dib.ensure(width, height))
        return false;
    HDC screen = GetDC(nullptr);
    if (!screen) return false;
    const BOOL copied = BitBlt(dib.dc(), 0, 0, width, height, screen, left, top, SRCCOPY | CAPTUREBLT);
    ReleaseDC(nullptr, screen);
    if (!copied || !GdiFlush()) return false;
    const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
    canvas.mode = wire::Mode::screen;
    canvas.width = static_cast<uint32_t>(width);
    canvas.height = static_cast<uint32_t>(height);
    canvas.left = left;
    canvas.top = top;
    canvas.pixels.assign(dib.bits(), dib.bits() + count * 4);
    canvas.stack.clear();
    return true;
}
// Visible, non-minimized, non-cloaked top-level windows of this thread's desktop, top of the z-order first.
inline std::vector<Layer> visible_layers() {
    std::vector<Layer> layers;
    EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
        auto& list = *reinterpret_cast<std::vector<Layer>*>(parameter);
        if (list.size() >= 64) return FALSE;
        RECT bounds{}, visible{};
        if (!IsWindowVisible(window) || IsIconic(window) || !visible_rect(window, bounds, visible)) return TRUE;
        if (visible.right - visible.left < 2 || visible.bottom - visible.top < 2) return TRUE;
        if (bounds.right - bounds.left > max_canvas || bounds.bottom - bounds.top > max_canvas) return TRUE;
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return TRUE;
        // Click-through and fully transparent overlays are not something a user sees or clicks.
        const auto extended = GetWindowLongPtrW(window, GWL_EXSTYLE);
        if (extended & WS_EX_TRANSPARENT) return TRUE;
        BYTE alpha = 255;
        DWORD flags = 0;
        if ((extended & WS_EX_LAYERED) && GetLayeredWindowAttributes(window, nullptr, &alpha, &flags) &&
            (flags & LWA_ALPHA) && alpha == 0) return TRUE;
        try { list.push_back({window, bounds, visible}); } catch (...) { return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&layers));
    return layers;
}

// One PrintWindow on a worker thread. A worker past its deadline owns the job (and its DIB) until it
// returns; meanwhile its window is left out, and it is drawn again once that worker has finished.
struct PrintJob {
    HWND window{};
    int width{}, height{};
    HDESK desktop{};
    Dib dib;
    bool ok{};
    HANDLE done{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    PrintJob() = default;
    PrintJob(const PrintJob&) = delete;
    PrintJob& operator=(const PrintJob&) = delete;
    ~PrintJob() { if (done) CloseHandle(done); }
};
inline std::atomic<int> running_prints{0};
inline void print_job(std::shared_ptr<PrintJob> job) noexcept {
    // A new thread starts on the process's startup desktop; PrintWindow needs the window's desktop.
    if (SetThreadDesktop(job->desktop) && job->dib.ensure(job->width, job->height)) {
        const size_t count = static_cast<size_t>(job->width) * static_cast<size_t>(job->height);
        std::memset(job->dib.bits(), 0, count * 4);
        // PW_RENDERFULLCONTENT reads the DWM surface but can return TRUE with nothing drawn; plain
        // PrintWindow (WM_PRINT) then draws what the window itself paints, black or not (a console).
        if (PrintWindow(job->window, job->dib.dc(), PW_RENDERFULLCONTENT) && GdiFlush() &&
            !window_request::mostly_black(job->dib.bits(), count)) job->ok = true;
        else {
            std::memset(job->dib.bits(), 0, count * 4);
            job->ok = PrintWindow(job->window, job->dib.dc(), 0) && GdiFlush();
        }
    }
    --running_prints;
    SetEvent(job->done);
}
using Overruns = std::map<HWND, std::shared_ptr<PrintJob>>;  // per connection: workers past their deadline
inline std::shared_ptr<PrintJob> render_window(HWND window, int width, int height, HDESK desktop, Overruns& slow) {
    if (const auto overrun = slow.find(window); overrun != slow.end()) {
        if (WaitForSingleObject(overrun->second->done, 0) != WAIT_OBJECT_0) return nullptr;  // still printing
        slow.erase(overrun);  // that print returned; try the window again
    }
    if (IsHungAppWindow(window)) return nullptr;
    DWORD_PTR ignored{};
    if (!SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 100, &ignored)) return nullptr;
    if (running_prints.load() >= max_overrun_prints) return nullptr;
    auto job = std::make_shared<PrintJob>();
    if (!job->done) return nullptr;
    job->window = window;
    job->width = width;
    job->height = height;
    job->desktop = desktop;
    ++running_prints;
    try { std::thread(print_job, job).detach(); }
    catch (...) { --running_prints; return nullptr; }
    if (WaitForSingleObject(job->done, print_wait_ms) != WAIT_OBJECT_0) {
        try { slow[window] = job; } catch (...) {}
        return nullptr;
    }
    return job->ok ? job : nullptr;
}
inline bool compose_windows(Canvas& canvas, HDESK desktop, Overruns& slow) {
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN), top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int right = left + GetSystemMetrics(SM_CXVIRTUALSCREEN), bottom = top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    auto layers = visible_layers();
    for (const auto& layer : layers) {
        right = (std::max)(right, static_cast<int>(layer.visible.right));
        bottom = (std::max)(bottom, static_cast<int>(layer.visible.bottom));
    }
    int width = (std::min)(right - left, max_canvas), height = (std::min)(bottom - top, max_canvas);
    if (canvas.mode == wire::Mode::windows && canvas.left == left && canvas.top == top) {
        width = (std::max)(width, static_cast<int>(canvas.width));   // grow only: no jitter as windows move
        height = (std::max)(height, static_cast<int>(canvas.height));
    }
    if (!wire::valid_size(static_cast<uint32_t>(width), static_cast<uint32_t>(height))) return false;
    canvas.mode = wire::Mode::windows;
    canvas.width = static_cast<uint32_t>(width);
    canvas.height = static_cast<uint32_t>(height);
    canvas.left = left;
    canvas.top = top;
    const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
    canvas.pixels.resize(count * 4);
    auto* pixels = reinterpret_cast<uint32_t*>(canvas.pixels.data());
    std::fill(pixels, pixels + count, background);
    canvas.stack.clear();
    for (auto layer = layers.rbegin(); layer != layers.rend(); ++layer) {
        const auto& bounds = layer->bounds;
        const auto& visible = layer->visible;
        wire::Blit blit{};
        if (!wire::clip(visible.left, visible.top, visible.right, visible.bottom, left, top, width, height, blit)) continue;
        const int window_width = bounds.right - bounds.left, window_height = bounds.bottom - bounds.top;
        const auto job = render_window(layer->window, window_width, window_height, desktop, slow);
        if (!job) continue;
        // PrintWindow draws the whole window rect; the visible part starts inside it.
        const int inset_x = visible.left - bounds.left, inset_y = visible.top - bounds.top;
        for (int row = 0; row < blit.height; ++row) {
            const auto* source = job->dib.bits() +
                (static_cast<size_t>(inset_y + blit.source_y + row) * window_width + inset_x + blit.source_x) * 4;
            auto* target = canvas.pixels.data() + (static_cast<size_t>(blit.target_y + row) * width + blit.target_x) * 4;
            std::memcpy(target, source, static_cast<size_t>(blit.width) * 4);
        }
        canvas.stack.insert(canvas.stack.begin(), *layer);  // drawn bottom first; keep top first
    }
    return true;
}

// Mouse and keyboard from the viewer. What it pressed it also releases: release() runs on every mode
// change and when the connection ends, so a viewer that vanishes with Ctrl held cannot leave the guest's
// keyboard state changed for the AI's own SendInput typing on the control channel. A release SendInput
// refused (the input desktop was elsewhere) is kept and retried on the next screen-mode frame.
// SendInput is a parameter so the bookkeeping is unit-tested with a fake (view_stream_tests.cpp).
class Injector {
public:
    using SendInputFn = UINT(WINAPI*)(UINT, LPINPUT, int);
    explicit Injector(SendInputFn send_input = ::SendInput) : send_input_(send_input) {}
    Injector(const Injector&) = delete;
    Injector& operator=(const Injector&) = delete;
    ~Injector() { release(); }
    void mouse(const wire::Mouse& event, const Canvas& canvas) {
        if (event.x < 0 || event.y < 0 || static_cast<uint32_t>(event.x) >= canvas.width ||
            static_cast<uint32_t>(event.y) >= canvas.height) return;
        const POINT point{canvas.left + event.x, canvas.top + event.y};
        const auto action = static_cast<wire::MouseAction>(event.action);
        if (canvas.mode == wire::Mode::screen) screen_mouse(point, action, event.wheel);
        else window_mouse(point, action, event.wheel, canvas);
    }
    void key(const wire::Key& event, const Canvas& canvas) {
        if (!event.vk || event.vk > 254) return;
        const bool down = event.down != 0;
        if (event.vk == VK_CONTROL || event.vk == VK_LCONTROL || event.vk == VK_RCONTROL) control_ = down;
        if (event.vk == VK_MENU || event.vk == VK_LMENU || event.vk == VK_RMENU) alt_ = down;
        if (canvas.mode == wire::Mode::screen) {
            const uint32_t id = key_id(event);
            const auto same = [id](const wire::Key& k) { return key_id(k) == id; };
            const auto held = std::find_if(held_keys_.begin(), held_keys_.end(), same);
            if (!down) {
                if (held == held_keys_.end()) return;  // never pressed by this viewer
                const auto key = *held;
                held_keys_.erase(held);
                if (!send_key(key, false)) stale_keys_.push_back(key);
                return;
            }
            stale_keys_.erase(std::remove_if(stale_keys_.begin(), stale_keys_.end(), same), stale_keys_.end());
            if (send_key(event, true) && held == held_keys_.end()) held_keys_.push_back(event);
            return;
        }
        const HWND recipient = keyboard_recipient(canvas);
        if (!recipient) return;
        // Posted modifiers do not change the target's key state, so Ctrl+letter is delivered as the
        // control character edit controls act on (Ctrl+C/V/X/Z) instead of a key TranslateMessage
        // would turn into a plain letter.
        if (control_ && !alt_ && event.vk >= 'A' && event.vk <= 'Z') {
            if (down) PostMessageW(recipient, WM_CHAR, static_cast<WPARAM>(event.vk - 'A' + 1), 1);
            return;
        }
        const UINT scan = event.scan ? (event.extended ? 0xE000u : 0u) | event.scan
                                     : MapVirtualKeyW(event.vk, MAPVK_VK_TO_VSC_EX);
        auto message = window_request::key_message(event.vk, scan, down);
        if (alt_ && !control_ && message.message != WM_SYSKEYDOWN && message.message != WM_SYSKEYUP) {
            // Alt+letter as a real keyboard delivers it: WM_SYSKEY* with the context bit, for menu mnemonics.
            message.message = down ? WM_SYSKEYDOWN : WM_SYSKEYUP;
            message.lparam |= LPARAM{1} << 29;
        }
        PostMessageW(recipient, message.message, event.vk, message.lparam);
    }
    void character(uint16_t unit, const Canvas& canvas) {
        if (!unit) return;
        if (canvas.mode == wire::Mode::screen) {
            INPUT input[2]{};
            input[0].type = input[1].type = INPUT_KEYBOARD;
            input[0].ki.wScan = input[1].ki.wScan = unit;
            input[0].ki.dwFlags = KEYEVENTF_UNICODE;
            input[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
            send_input_(2, input, sizeof(INPUT));
            return;
        }
        if (const HWND recipient = keyboard_recipient(canvas)) PostMessageW(recipient, WM_CHAR, unit, 1);
    }
    // Release everything this viewer holds down, in either mode, and forget the drag state.
    void release() noexcept {
        try {
            for (const auto& key : held_keys_) stale_keys_.push_back(key);
        } catch (...) {}
        held_keys_.clear();
        stale_buttons_ |= held_buttons_;
        held_buttons_ = 0;
        retry();
        if (pressed_ && IsWindow(pressed_)) {
            // Cancel the press where it is and lift the button outside the control: a connection that
            // dropped mid-press must not complete a click (buttons click on release inside them).
            PostMessageW(pressed_, WM_CANCELMODE, 0, 0);
            const LPARAM outside = MAKELPARAM(static_cast<WORD>(0xFFFF), static_cast<WORD>(0xFFFF));  // (-1,-1)
            if (buttons_ & MK_LBUTTON) PostMessageW(pressed_, WM_LBUTTONUP, 0, outside);
            if (buttons_ & MK_RBUTTON) PostMessageW(pressed_, WM_RBUTTONUP, 0, outside);
            if (buttons_ & MK_MBUTTON) PostMessageW(pressed_, WM_MBUTTONUP, 0, outside);
        }
        pressed_ = moving_ = nc_window_ = nullptr;
        buttons_ = 0;
        control_ = alt_ = false;
    }
    // Send the key and button releases SendInput refused before; called again on screen-mode frames.
    void retry() noexcept {
        std::vector<wire::Key> refused;
        for (const auto& key : stale_keys_)
            if (!send_key(key, false)) { try { refused.push_back(key); } catch (...) {} }
        stale_keys_.swap(refused);
        for (const auto& [bit, flag] : {std::pair{1u, MOUSEEVENTF_LEFTUP}, std::pair{2u, MOUSEEVENTF_RIGHTUP},
                                        std::pair{4u, MOUSEEVENTF_MIDDLEUP}}) {
            if (!(stale_buttons_ & bit)) continue;
            INPUT input{};
            input.type = INPUT_MOUSE;
            input.mi.dwFlags = static_cast<DWORD>(flag);
            if (send_input_(1, &input, sizeof(input)) == 1) stale_buttons_ &= ~bit;
        }
    }
    size_t held() const { return held_keys_.size() + static_cast<size_t>(std::popcount(held_buttons_)); }
    size_t stale() const { return stale_keys_.size() + static_cast<size_t>(std::popcount(stale_buttons_)); }

private:
    static uint32_t key_id(const wire::Key& key) {
        return key.scan ? (0x10000u | (key.extended ? 0x100u : 0u) | key.scan) : key.vk;
    }
    bool send_key(const wire::Key& key, bool down) {
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        if (key.scan) {
            input.ki.wScan = key.scan;
            input.ki.dwFlags = KEYEVENTF_SCANCODE | (key.extended ? KEYEVENTF_EXTENDEDKEY : 0);
        } else input.ki.wVk = key.vk;
        if (!down) input.ki.dwFlags |= KEYEVENTF_KEYUP;
        return send_input_(1, &input, sizeof(input)) == 1;
    }
    void screen_mouse(POINT point, wire::MouseAction action, int16_t wheel) {
        const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN), height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if (width < 2 || height < 2) return;
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dx = MulDiv(point.x - GetSystemMetrics(SM_XVIRTUALSCREEN), 65535, width - 1);
        input.mi.dy = MulDiv(point.y - GetSystemMetrics(SM_YVIRTUALSCREEN), 65535, height - 1);
        input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
        unsigned press = 0, lift = 0;
        switch (action) {
        case wire::MouseAction::move: break;
        case wire::MouseAction::left_down: input.mi.dwFlags |= MOUSEEVENTF_LEFTDOWN; press = 1; break;
        case wire::MouseAction::left_up: input.mi.dwFlags |= MOUSEEVENTF_LEFTUP; lift = 1; break;
        case wire::MouseAction::right_down: input.mi.dwFlags |= MOUSEEVENTF_RIGHTDOWN; press = 2; break;
        case wire::MouseAction::right_up: input.mi.dwFlags |= MOUSEEVENTF_RIGHTUP; lift = 2; break;
        case wire::MouseAction::middle_down: input.mi.dwFlags |= MOUSEEVENTF_MIDDLEDOWN; press = 4; break;
        case wire::MouseAction::middle_up: input.mi.dwFlags |= MOUSEEVENTF_MIDDLEUP; lift = 4; break;
        case wire::MouseAction::wheel:
            input.mi.dwFlags |= MOUSEEVENTF_WHEEL;
            input.mi.mouseData = static_cast<DWORD>(static_cast<int>(wheel));
            break;
        default: return;
        }
        if (send_input_(1, &input, sizeof(input)) == 1) {
            held_buttons_ |= press;
            stale_buttons_ &= ~press;
            held_buttons_ &= ~lift;
        } else if (lift & held_buttons_) {
            held_buttons_ &= ~lift;
            stale_buttons_ |= lift;  // released by the user, refused by SendInput: retried later
        }
    }
    static HWND top_layer_at(POINT point, const Canvas& canvas) {
        for (const auto& layer : canvas.stack) {
            RECT bounds{}, visible{};
            if (IsWindow(layer.window) && IsWindowVisible(layer.window) && visible_rect(layer.window, bounds, visible) &&
                PtInRect(&visible, point)) return layer.window;
        }
        return nullptr;
    }
    // The deepest visible child under the point, as real mouse input would find it (window_click's walk).
    static HWND child_at(HWND top, POINT point) {
        HWND recipient = top;
        for (unsigned depth = 0; depth < 32; ++depth) {
            POINT local = point;
            if (!ScreenToClient(recipient, &local)) break;
            const HWND child = RealChildWindowFromPoint(recipient, local);
            if (!child || child == recipient || !IsWindowVisible(child)) break;
            recipient = child;
        }
        return recipient;
    }
    static LPARAM client_point(HWND window, POINT point) {
        ScreenToClient(window, &point);
        return MAKELPARAM(static_cast<short>(point.x), static_cast<short>(point.y));
    }
    void window_mouse(POINT point, wire::MouseAction action, int16_t wheel, const Canvas& canvas) {
        if (moving_) {  // title-bar drag: move the window with the pointer, without waiting on its thread
            if (!IsWindow(moving_)) { moving_ = nullptr; return; }
            if (action == wire::MouseAction::move)
                SetWindowPos(moving_, nullptr, point.x - grab_.x, point.y - grab_.y, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
            if (action == wire::MouseAction::left_up) moving_ = nullptr;
            return;
        }
        if (nc_window_ && action == wire::MouseAction::left_up) {  // close/maximize act on release, over the same window
            const HWND window = nc_window_;
            nc_window_ = nullptr;
            if (IsWindow(window) && top_layer_at(point, canvas) == window)
                PostMessageW(window, WM_SYSCOMMAND, nc_hit_ == HTCLOSE ? SC_CLOSE : IsZoomed(window) ? SC_RESTORE : SC_MAXIMIZE, 0);
            return;
        }
        if (pressed_ && !IsWindow(pressed_)) { pressed_ = nullptr; buttons_ = 0; }
        if (pressed_) {  // a button is held: the press's recipient gets moves and the release (drag)
            const LPARAM where = client_point(pressed_, point);
            switch (action) {
            case wire::MouseAction::move: PostMessageW(pressed_, WM_MOUSEMOVE, buttons_, where); break;
            case wire::MouseAction::left_up: buttons_ &= ~MK_LBUTTON; PostMessageW(pressed_, WM_LBUTTONUP, buttons_, where); break;
            case wire::MouseAction::right_up: buttons_ &= ~MK_RBUTTON; PostMessageW(pressed_, WM_RBUTTONUP, buttons_, where); break;
            case wire::MouseAction::middle_up: buttons_ &= ~MK_MBUTTON; PostMessageW(pressed_, WM_MBUTTONUP, buttons_, where); break;
            default: break;
            }
            if (!buttons_) pressed_ = nullptr;
            return;
        }
        const HWND top = top_layer_at(point, canvas);
        if (!top) return;
        if (action == wire::MouseAction::move) {
            const HWND child = child_at(top, point);
            PostMessageW(child, WM_MOUSEMOVE, 0, client_point(child, point));
            return;
        }
        if (action == wire::MouseAction::wheel) {
            PostMessageW(child_at(top, point), WM_MOUSEWHEEL, MAKEWPARAM(0, wheel), MAKELPARAM(point.x, point.y));
            return;
        }
        const bool left = action == wire::MouseAction::left_down, right = action == wire::MouseAction::right_down;
        const bool middle = action == wire::MouseAction::middle_down;
        if (!left && !right && !middle) return;
        if (!IsWindowEnabled(top)) return;  // owner of a modal dialog: a user could not click it either
        // Bounded check first: a window that does not answer in 200 ms gets nothing that could wait on it.
        DWORD_PTR hit = HTCLIENT;
        if (!SendMessageTimeoutW(top, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y), SMTO_ABORTIFHUNG | SMTO_BLOCK, 200, &hit))
            return;
        keyboard_window_ = top;
        SetWindowPos(top, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        if (hit == HTCLIENT) {
            const HWND child = child_at(top, point);
            if (!IsWindowEnabled(child)) return;
            const LPARAM where = client_point(child, point);
            buttons_ = left ? MK_LBUTTON : right ? MK_RBUTTON : MK_MBUTTON;
            PostMessageW(child, WM_MOUSEMOVE, 0, where);
            PostMessageW(child, left ? WM_LBUTTONDOWN : right ? WM_RBUTTONDOWN : WM_MBUTTONDOWN, buttons_, where);
            pressed_ = child;
            return;
        }
        if (!left) return;
        RECT bounds{};
        if (hit == HTCAPTION && GetWindowRect(top, &bounds)) {
            moving_ = top;
            grab_ = {point.x - bounds.left, point.y - bounds.top};
        } else if (hit == HTCLOSE || hit == HTMAXBUTTON) {
            nc_window_ = top;
            nc_hit_ = hit;
        }
        // Minimize is left alone: with no taskbar the window could not be brought back from the viewer.
    }
    // The window last clicked, else the top window of the last frame; then its thread's focused control.
    HWND keyboard_recipient(const Canvas& canvas) {
        if (keyboard_window_ && !IsWindow(keyboard_window_)) keyboard_window_ = nullptr;
        if (!keyboard_window_) {
            if (canvas.stack.empty() || !IsWindow(canvas.stack.front().window)) return nullptr;
            keyboard_window_ = canvas.stack.front().window;
        }
        GUITHREADINFO thread{};
        thread.cbSize = sizeof(thread);
        const DWORD id = GetWindowThreadProcessId(keyboard_window_, nullptr);
        if (id && GetGUIThreadInfo(id, &thread) && thread.hwndFocus && GetAncestor(thread.hwndFocus, GA_ROOT) == keyboard_window_)
            return thread.hwndFocus;
        return keyboard_window_;
    }
    SendInputFn send_input_;
    std::vector<wire::Key> held_keys_;   // screen mode: sent down with SendInput, not yet up
    std::vector<wire::Key> stale_keys_;  // releases SendInput refused; retried
    unsigned held_buttons_{}, stale_buttons_{};  // screen mode: 1 left, 2 right, 4 middle
    HWND pressed_{}, moving_{}, keyboard_window_{}, nc_window_{};
    DWORD_PTR nc_hit_{};
    POINT grab_{};
    WPARAM buttons_{};
    bool control_{}, alt_{};
};

inline bool send_all(SOCKET socket, const void* memory, size_t count) {
    const auto* data = static_cast<const char*>(memory);
    while (count) {
        const int sent = send(socket, data, static_cast<int>((std::min)(count, size_t{1} << 20)), 0);
        if (sent <= 0) return false;
        data += sent;
        count -= static_cast<size_t>(sent);
    }
    return true;
}
inline bool recv_all(SOCKET socket, void* memory, size_t count) {
    auto* data = static_cast<char*>(memory);
    while (count) {
        const int got = recv(socket, data, static_cast<int>(count), 0);
        if (got <= 0) return false;
        data += got;
        count -= static_cast<size_t>(got);
    }
    return true;
}
inline void append(std::vector<uint8_t>& buffer, wire::Type type, const void* payload, uint32_t length) {
    const wire::Header header{wire::kMagic, static_cast<uint16_t>(type), 0, length};
    const auto* head = reinterpret_cast<const uint8_t*>(&header);
    buffer.insert(buffer.end(), head, head + sizeof(header));
    if (length) buffer.insert(buffer.end(), static_cast<const uint8_t*>(payload), static_cast<const uint8_t*>(payload) + length);
}

// One viewer connection, until either side closes it or the host stops acknowledging frames. The
// Injector's destructor releases what the viewer still holds on every way out, exceptions included.
inline void session(SOCKET socket, HDESK desktop) {
    Canvas canvas;
    Dib screen_dib;
    Injector injector;
    Overruns slow;  // windows whose PrintWindow is past its deadline; left out until it returns
    std::vector<uint8_t> previous, buffer;
    bool full = true, waiting = false;
    ULONGLONG next_due = 0, sent_at = 0;
    {
        const wire::Hello hello{wire::kVersion, static_cast<uint32_t>(GetSystemMetrics(SM_CXVIRTUALSCREEN)),
                                static_cast<uint32_t>(GetSystemMetrics(SM_CYVIRTUALSCREEN)),
                                static_cast<uint32_t>(screen_mode_allowed() ? wire::Mode::screen : wire::Mode::windows)};
        append(buffer, wire::Type::hello, &hello, sizeof(hello));
        if (!send_all(socket, buffer.data(), buffer.size())) return;
    }
    for (;;) {
        const ULONGLONG now = GetTickCount64();
        if (waiting && now - sent_at > 15000) return;  // the host stopped reading; reconnect later
        const ULONGLONG wait = waiting ? 1000 : (next_due > now ? next_due - now : 0);
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(socket, &readable);
        timeval timeout{static_cast<long>(wait / 1000), static_cast<long>((wait % 1000) * 1000)};
        const int ready = select(0, &readable, nullptr, nullptr, &timeout);
        if (ready == SOCKET_ERROR) return;
        if (ready > 0) {
            wire::Header header{};
            if (!recv_all(socket, &header, sizeof(header)) || !wire::valid_header(header, false)) return;
            uint8_t payload[16]{};
            if (header.length && !recv_all(socket, payload, header.length)) return;
            switch (static_cast<wire::Type>(header.type)) {
            case wire::Type::ack: waiting = false; break;
            case wire::Type::refresh: full = true; break;
            case wire::Type::mouse: {
                wire::Mouse event{};
                std::memcpy(&event, payload, sizeof(event));
                injector.mouse(event, canvas);
                break;
            }
            case wire::Type::key: {
                wire::Key event{};
                std::memcpy(&event, payload, sizeof(event));
                injector.key(event, canvas);
                break;
            }
            case wire::Type::character: {
                wire::Character event{};
                std::memcpy(&event, payload, sizeof(event));
                injector.character(event.unit, canvas);
                break;
            }
            default: return;
            }
            continue;  // drain input before the next frame
        }
        if (waiting || GetTickCount64() < next_due) continue;
        const auto old_mode = canvas.mode;
        const auto old_width = canvas.width, old_height = canvas.height;
        const bool captured = (screen_mode_allowed() && capture_screen(canvas, screen_dib)) || compose_windows(canvas, desktop, slow);
        next_due = GetTickCount64() + (canvas.mode == wire::Mode::screen ? 50 : 100);
        if (!captured) continue;
        if (canvas.mode != old_mode) injector.release();  // keys held in one input path mean nothing in the other
        if (canvas.mode == wire::Mode::screen && injector.stale()) injector.retry();
        if (canvas.mode != old_mode || canvas.width != old_width || canvas.height != old_height) full = true;
        const auto tiles = wire::changed_tiles(canvas.pixels.data(), full ? nullptr : previous.data(), canvas.width, canvas.height);
        if (tiles.empty()) continue;
        buffer.clear();
        const wire::FrameBegin begin{canvas.width, canvas.height, static_cast<uint32_t>(canvas.mode), static_cast<uint32_t>(tiles.size())};
        append(buffer, wire::Type::frame_begin, &begin, sizeof(begin));
        const size_t stride = static_cast<size_t>(canvas.width) * 4;
        for (const auto& tile : tiles) {
            const uint32_t length = sizeof(tile) + uint32_t{tile.width} * tile.height * 4;
            const wire::Header header{wire::kMagic, static_cast<uint16_t>(wire::Type::tile), 0, length};
            const auto* head = reinterpret_cast<const uint8_t*>(&header);
            buffer.insert(buffer.end(), head, head + sizeof(header));
            const auto* rect = reinterpret_cast<const uint8_t*>(&tile);
            buffer.insert(buffer.end(), rect, rect + sizeof(tile));
            for (uint32_t row = 0; row < tile.height; ++row) {
                const auto* line = canvas.pixels.data() + (tile.y + row) * stride + static_cast<size_t>(tile.x) * 4;
                buffer.insert(buffer.end(), line, line + static_cast<size_t>(tile.width) * 4);
            }
        }
        append(buffer, wire::Type::frame_end, nullptr, 0);
        if (!send_all(socket, buffer.data(), buffer.size())) return;
        previous = canvas.pixels;
        full = false;
        waiting = true;
        sent_at = GetTickCount64();
    }
}

// Thread body: connect to the host viewer whenever one listens for this VM; one connection at a time.
inline void run(HDESK desktop) noexcept {
    // A new thread starts on the process's startup desktop; the stream needs WinSta0\Default.
    if (!desktop || !SetThreadDesktop(desktop)) return;
    for (;;) {
        SOCKET socket = ::socket(AF_HYPERV, SOCK_STREAM, HV_PROTOCOL_RAW);
        if (socket != INVALID_SOCKET) {
            const DWORD connect_timeout = 2000, io_timeout = 15000;
            setsockopt(socket, HV_PROTOCOL_RAW, HVSOCKET_CONNECT_TIMEOUT, reinterpret_cast<const char*>(&connect_timeout), sizeof(connect_timeout));
            setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&io_timeout), sizeof(io_timeout));
            setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&io_timeout), sizeof(io_timeout));
            SOCKADDR_HV address{};
            address.Family = AF_HYPERV;
            address.VmId = HV_GUID_PARENT;
            address.ServiceId = wire::kDbiViewService;
            // Out of memory for a frame ends this connection only; the viewer reconnects and the
            // control channel is untouched.
            try { if (connect(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) session(socket, desktop); }
            catch (...) {}
            closesocket(socket);
        }
        Sleep(1000);
    }
}
}  // namespace dbi::guest::workspace::view_stream
