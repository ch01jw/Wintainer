// DbiView: the Wintainer window for one workspace (D-20261029-02; product name D-20261029-04). It shows the desktop the guest's AI agent
// works on and sends the user's mouse and keyboard to it, over the agent's live-view HvSocket stream
// (shared/view_protocol.hpp). No RDP, no logon, no account: one window per workspace, as many workspaces
// at once as are running, and closing the window changes nothing in the VM or the AI's work.
//
//   DbiView.exe --vmid CONTAINER-GUID [--title TEXT] [--report FILE.json] [--ready-event HANDLE]
//
// --vmid         the workspace's HCS container id; the listener binds that VM only.
// --title        shown in the title bar (dbictl passes the workspace label or a short id).
// --report       created on exit (never overwritten): connections, frames, tiles, bytes, inputs, errors.
// --ready-event  an inherited event handle (dbictl workspace window) set once the channel is bound
//                and the window is up.
// Exit codes: 0 closed normally, or another window already shows this workspace (brought forward);
// 2 usage; 4 report not written; 5 another DbiView for this workspace is starting or closing (no window
// to bring forward); 10000+ the WSA error that kept the live-view channel from binding.
// When the Wintainer overview holds the channel for a thumbnail, it is asked to let go first (host/view_window.hpp).
//
// Everything read from the socket came from the guest and goes through view::Receiver before use; a
// violation drops that connection and the guest reconnects.
#include <winsock2.h>
#include <hvsocket.h>
#include <Windows.h>
#include <windowsx.h>
#include <objbase.h>
#include <shellapi.h>
#include "shared/view_protocol.hpp"
#include "host/view_window.hpp"
#include "host/ui_settings.hpp"
#include "host/ui_theme.hpp"
#include <nlohmann/json.hpp>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")

namespace {
namespace wire = dbi::view;
namespace ui = dbi::ui;
using Json = nlohmann::json;
constexpr wchar_t kClass[] = L"DbiViewWindow";
constexpr UINT kFrameMessage = WM_APP + 1;  // a new frame is in `front`
constexpr UINT kStateMessage = WM_APP + 2;  // connection state changed

// The displayed frame, written by the network thread and read by the UI thread.
struct Front {
    SRWLOCK lock = SRWLOCK_INIT;
    uint32_t width{}, height{}, mode{};
    std::vector<uint8_t> pixels;
};
Front front;
std::atomic<bool> stopping{false}, connected{false}, frame_posted{false};
std::atomic<bool> channel_closed{false};  // the listener failed: no guest can connect to this window any more
std::atomic<SOCKET> active{INVALID_SOCKET};
std::atomic<uint64_t> connections{0}, frames{0}, tiles{0}, bytes{0}, inputs{0}, violations{0};
std::mutex send_lock;
std::mutex error_lock;
std::string last_error;  // guarded by error_lock
GUID vmid{};
HWND main_window{};
int first_bind_error = 0;      // the live-view bind's first result (WSA code), before any retry
bool yield_signalled = false;  // the Wintainer overview was asked to let the channel go

std::string narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(size > 0 ? size : 0), '\0');
    if (size > 0) WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}
void set_error(const char* text) {
    if (stopping) return;  // our own shutdown, not a fault
    std::lock_guard guard(error_lock);
    last_error = text;
}
bool send_all(SOCKET socket, const void* memory, size_t count) {
    const auto* data = static_cast<const char*>(memory);
    while (count) {
        const int sent = send(socket, data, static_cast<int>(count), 0);
        if (sent <= 0) return false;
        data += sent;
        count -= static_cast<size_t>(sent);
    }
    return true;
}
bool recv_all(SOCKET socket, void* memory, size_t count) {
    auto* data = static_cast<char*>(memory);
    while (count) {
        const int got = recv(socket, data, static_cast<int>(count), 0);
        if (got <= 0) return false;
        data += got;
        count -= static_cast<size_t>(got);
    }
    return true;
}
// Called from the UI thread (input) and the network thread (ack). A failed send shuts the socket down so
// the network thread notices and waits for the guest to reconnect.
void send_message(wire::Type type, const void* payload, uint32_t length) {
    std::lock_guard guard(send_lock);
    const SOCKET socket = active.load();
    if (socket == INVALID_SOCKET) return;
    uint8_t buffer[sizeof(wire::Header) + 16]{};
    const wire::Header header{wire::kMagic, static_cast<uint16_t>(type), 0, length};
    std::memcpy(buffer, &header, sizeof(header));
    if (length) std::memcpy(buffer + sizeof(header), payload, length);
    if (!send_all(socket, buffer, sizeof(header) + length)) shutdown(socket, SD_BOTH);
    else if (type == wire::Type::mouse || type == wire::Type::key || type == wire::Type::character) ++inputs;
}
void post_frame() {
    if (frame_posted.exchange(true)) return;
    if (!PostMessageW(main_window, kFrameMessage, 0, 0)) frame_posted = false;  // queue full: try next frame
}
// Publishes a complete frame: only its tiles are copied under the lock. A size change builds the new
// buffer outside the lock (it can throw) and swaps it in.
void publish(const wire::Receiver& receiver) {
    const auto& back = receiver.pixels();
    AcquireSRWLockShared(&front.lock);
    const bool same_size = front.width == receiver.width() && front.height == receiver.height();
    ReleaseSRWLockShared(&front.lock);
    if (!same_size) {
        std::vector<uint8_t> copy(back);
        AcquireSRWLockExclusive(&front.lock);
        front.pixels.swap(copy);
        front.width = receiver.width();
        front.height = receiver.height();
        front.mode = receiver.mode();
        ReleaseSRWLockExclusive(&front.lock);
        return;
    }
    const size_t stride = static_cast<size_t>(receiver.width()) * 4;
    AcquireSRWLockExclusive(&front.lock);
    front.mode = receiver.mode();
    for (const auto& tile : receiver.frame_tiles())
        for (uint32_t row = 0; row < tile.height; ++row) {
            const size_t offset = (tile.y + row) * stride + static_cast<size_t>(tile.x) * 4;
            std::memcpy(front.pixels.data() + offset, back.data() + offset, static_cast<size_t>(tile.width) * 4);
        }
    ReleaseSRWLockExclusive(&front.lock);
}

// One guest connection: hello, then frames until either side closes it or the guest breaks the protocol.
void serve(SOCKET socket) {
    wire::Receiver receiver;
    std::vector<uint8_t> payload(wire::kMaxPayload);
    for (;;) {
        if (stopping) return;
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(socket, &readable);
        timeval wait{0, 500000};
        const int ready = select(0, &readable, nullptr, nullptr, &wait);
        if (ready == SOCKET_ERROR) return set_error("select_failed");
        if (!ready) continue;  // the guest sends nothing while its desktop does not change
        wire::Header header{};
        if (!recv_all(socket, &header, sizeof(header))) return set_error("guest_closed");
        if (!wire::valid_header(header, true)) { ++violations; return set_error("invalid_header"); }
        if (header.length && !recv_all(socket, payload.data(), header.length)) return set_error("guest_closed");
        bytes += sizeof(header) + header.length;
        const auto result = receiver.accept(header, payload.data());
        if (result == wire::Receiver::Result::violation) { ++violations; return set_error(receiver.error()); }
        if (static_cast<wire::Type>(header.type) == wire::Type::tile) ++tiles;
        if (result == wire::Receiver::Result::frame) {
            publish(receiver);
            ++frames;
            post_frame();
            send_message(wire::Type::ack, nullptr, 0);
        }
    }
}

void network(SOCKET listener) {
    while (!stopping) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(listener, &readable);
        timeval wait{0, 500000};
        const int ready = select(0, &readable, nullptr, nullptr, &wait);
        if (ready == SOCKET_ERROR) { set_error("listener_failed"); break; }
        if (!ready) continue;
        SOCKADDR_HV peer{};
        int length = sizeof(peer);
        // The listener is non-blocking: a connection that went away between select and accept must not
        // hold this thread (and the window's close) here.
        SOCKET socket = accept(listener, reinterpret_cast<sockaddr*>(&peer), &length);
        if (socket == INVALID_SOCKET) continue;
        if (!IsEqualGUID(peer.VmId, vmid)) { closesocket(socket); continue; }  // defense in depth after the bind
        u_long blocking = 0;  // the accepted socket inherits non-blocking; serve() relies on SO_RCVTIMEO
        if (ioctlsocket(socket, FIONBIO, &blocking) == SOCKET_ERROR) { closesocket(socket); continue; }
        const DWORD timeout = 10000;  // per message once its header arrived; idle waits use select
        setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        const DWORD send_timeout = 2000;  // input sends run on the UI thread
        setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&send_timeout), sizeof(send_timeout));
        ++connections;
        active = socket;
        connected = true;
        PostMessageW(main_window, kStateMessage, 0, 0);
        try { serve(socket); }
        catch (...) { set_error("out_of_memory"); }  // a guest-sized frame we could not hold: drop this connection
        {
            std::lock_guard guard(send_lock);
            active = INVALID_SOCKET;
        }
        connected = false;
        closesocket(socket);
        PostMessageW(main_window, kStateMessage, 0, 0);
    }
    closesocket(listener);
    // The channel is gone for good (not our own close): the window says so instead of waiting forever.
    if (!stopping) {
        channel_closed = true;
        PostMessageW(main_window, kStateMessage, 0, 0);
    }
}

// UI thread state.
std::wstring title_base, title_shown;
std::map<uint32_t, uint16_t> keys_down;  // key_id -> vk: keys sent down, released exactly as pressed
uint16_t mouse_buttons = 0;              // 1 left, 2 right, 4 middle (held in the guest)
uint32_t sized_width = 0, sized_height = 0;  // the frame size the window was last fitted to
bool user_sized = false;                      // the user dragged a border: keep their size
// Language (host/ui_settings.hpp): WINTAINER_LANG from whoever started this window (the overview or the launcher
// via dbictl), else Windows' display language. This window has no root, so it reads no settings file.
ui::Language language = ui::Language::ko;
const wchar_t* T(const wchar_t* ko, const wchar_t* en) { return ui::pick(language, ko, en); }
ui::Palette colors = ui::palette(false);
HFONT wait_font{};
ui::Icons window_icons;

double dpi_scale(HWND window) {
    const UINT dpi = GetDpiForWindow(window);
    return dpi ? dpi / 96.0 : 1.0;
}
// Called for every frame: the title is set only when its text changes.
void update_title(HWND window) {
    std::wstring state;
    if (channel_closed) state = T(L"연결 끊김, 창을 닫고 다시 여세요", L"disconnected, close and reopen this window");
    else if (!connected) state = frames ? T(L"다시 연결하는 중", L"reconnecting") : T(L"VM 화면을 기다리는 중", L"waiting for the screen");
    else {
        AcquireSRWLockShared(&front.lock);
        const auto mode = front.mode;
        ReleaseSRWLockShared(&front.lock);
        state = mode == static_cast<uint32_t>(wire::Mode::screen) ? T(L"화면", L"desktop") : mode ? T(L"AI 창 보기", L"AI windows")
                                                                                                    : T(L"연결됨", L"connected");
    }
    const auto title = title_base + L" (" + state + L") - Wintainer";
    if (title == title_shown) return;
    title_shown = title;
    SetWindowTextW(window, title.c_str());
}
void make_font(HWND window) {
    HFONT made = ui::make_font(ui::text_face(language == ui::Language::ko), 11, FW_NORMAL, GetDpiForWindow(window));
    if (wait_font) DeleteObject(wait_font);
    wait_font = made;
}
// WINTAINER_THEME (light|dark) from whoever started this window, else the Windows app mode.
std::string environment(const wchar_t* name) {
    wchar_t value[16]{};
    const DWORD length = GetEnvironmentVariableW(name, value, 16);
    if (!length || length >= 16) return {};
    std::string ascii;
    for (DWORD i = 0; i < length; ++i) ascii += value[i] < 0x80 ? static_cast<char>(value[i]) : '?';
    return ascii;
}
void apply_theme(HWND window) {
    colors = ui::palette(ui::resolve_dark(ui::parse_dark(environment(L"WINTAINER_THEME")), "auto", ui::system_dark()));
    ui::title_bar(window, colors.dark);
}
wire::Placement placement(HWND window, uint32_t width, uint32_t height) {
    RECT client{};
    GetClientRect(window, &client);
    return wire::place(client.right, client.bottom, width, height, dpi_scale(window));
}
// Client point -> guest frame pixel, clamped to the frame while a button is held so drags reach the edge.
bool frame_point(HWND window, int x, int y, int& frame_x, int& frame_y) {
    AcquireSRWLockShared(&front.lock);
    const uint32_t width = front.width, height = front.height;
    ReleaseSRWLockShared(&front.lock);
    if (!width || !height) return false;
    const auto place = placement(window, width, height);
    if (mouse_buttons && place.width > 0 && place.height > 0) {
        x = (std::min)((std::max)(x, place.left), place.left + place.width - 1);
        y = (std::min)((std::max)(y, place.top), place.top + place.height - 1);
    }
    return wire::to_frame(place, width, height, x, y, frame_x, frame_y);
}
void send_mouse(HWND window, int x, int y, wire::MouseAction action, int16_t wheel = 0) {
    int frame_x = 0, frame_y = 0;
    if (!frame_point(window, x, y, frame_x, frame_y)) return;
    const wire::Mouse event{frame_x, frame_y, static_cast<uint16_t>(action), wheel};
    send_message(wire::Type::mouse, &event, sizeof(event));
}
void send_key(uint16_t vk, uint16_t scan, bool down, bool extended) {
    const wire::Key event{vk, scan, static_cast<uint8_t>(down), static_cast<uint8_t>(extended), 0};
    send_message(wire::Type::key, &event, sizeof(event));
}
// A key's identity: scan code and extended bit, or (for input with no scan code) 0x10000 | vk, the
// guest Injector's rule. Left and right Shift differ by scan code; arrows by the extended bit.
uint32_t key_id(WPARAM vk, LPARAM lparam) {
    const auto scan = static_cast<uint32_t>((lparam >> 16) & 0xFF);
    if (!scan) return 0x10000u | static_cast<uint32_t>(vk & 0xFF);
    return scan | (static_cast<uint32_t>((lparam >> 24) & 1) << 8);
}
uint16_t id_scan(uint32_t id) { return id & 0x10000u ? 0 : static_cast<uint16_t>(id & 0xFF); }
bool id_extended(uint32_t id) { return !(id & 0x10000u) && (id & 0x100u); }
void release_all(HWND window) {
    for (const auto& [id, vk] : keys_down) send_key(vk, id_scan(id), false, id_extended(id));
    keys_down.clear();
    POINT point{};
    GetCursorPos(&point);
    ScreenToClient(window, &point);
    if (mouse_buttons & 1) send_mouse(window, point.x, point.y, wire::MouseAction::left_up);
    if (mouse_buttons & 2) send_mouse(window, point.x, point.y, wire::MouseAction::right_up);
    if (mouse_buttons & 4) send_mouse(window, point.x, point.y, wire::MouseAction::middle_up);
    mouse_buttons = 0;
    // Without this a capture left over from a drag would keep the title bar and close button from the mouse.
    // mouse_buttons is already 0, so the WM_CAPTURECHANGED this sends does nothing more.
    if (GetCapture() == window) ReleaseCapture();
}
void size_to_frame(HWND window) {
    AcquireSRWLockShared(&front.lock);
    const uint32_t width = front.width, height = front.height;
    ReleaseSRWLockShared(&front.lock);
    if (!width || !height) return;
    const double scale = dpi_scale(window);
    RECT rect{0, 0, static_cast<LONG>(width * scale), static_cast<LONG>(height * scale)};
    AdjustWindowRectExForDpi(&rect, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(window));
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
    const RECT& work = monitor.rcWork;
    const LONG window_width = (std::min)(rect.right - rect.left, work.right - work.left);
    const LONG window_height = (std::min)(rect.bottom - rect.top, work.bottom - work.top);
    // Kept inside the work area: a window grown to the work area's height must not hang below the taskbar.
    RECT now{};
    GetWindowRect(window, &now);
    const LONG left = (std::max)(work.left, (std::min)(now.left, work.right - window_width));
    const LONG top = (std::max)(work.top, (std::min)(now.top, work.bottom - window_height));
    SetWindowPos(window, nullptr, left, top, window_width, window_height, SWP_NOZORDER | SWP_NOACTIVATE);
}
void paint(HWND window) {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(window, &ps);
    RECT client{};
    GetClientRect(window, &client);
    HBRUSH dark = CreateSolidBrush(RGB(32, 32, 34));
    AcquireSRWLockShared(&front.lock);
    if (front.width && front.height && front.pixels.size() == static_cast<size_t>(front.width) * front.height * 4) {
        const auto place = wire::place(client.right, client.bottom, front.width, front.height, dpi_scale(window));
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = static_cast<LONG>(front.width);
        info.bmiHeader.biHeight = -static_cast<LONG>(front.height);
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        const bool scaled = place.width != static_cast<int>(front.width) || place.height != static_cast<int>(front.height);
        SetStretchBltMode(dc, scaled ? HALFTONE : COLORONCOLOR);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchDIBits(dc, place.left, place.top, place.width, place.height, 0, 0, static_cast<int>(front.width),
                      static_cast<int>(front.height), front.pixels.data(), &info, DIB_RGB_COLORS, SRCCOPY);
        ReleaseSRWLockShared(&front.lock);
        // Letterbox around the frame.
        const RECT bands[4] = {{0, 0, client.right, place.top}, {0, place.top + place.height, client.right, client.bottom},
                               {0, place.top, place.left, place.top + place.height},
                               {place.left + place.width, place.top, client.right, place.top + place.height}};
        for (const auto& band : bands) if (band.right > band.left && band.bottom > band.top) FillRect(dc, &band, dark);
    } else {
        ReleaseSRWLockShared(&front.lock);
        FillRect(dc, &client, dark);
        // The Wintainer mark above one line of text, centred.
        const int mark = static_cast<int>(28 * dpi_scale(window)), middle = client.bottom / 2;
        ui::mark(dc, (client.right - mark) / 2, middle - mark - static_cast<int>(10 * dpi_scale(window)), mark, colors.dark ? RGB(76, 194, 255) : RGB(0, 120, 212),
                 RGB(90, 90, 94));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(200, 200, 204));
        HGDIOBJ old = SelectObject(dc, wait_font);
        RECT line{0, middle, client.right, middle + static_cast<int>(32 * dpi_scale(window))};
        const std::wstring text = channel_closed ? T(L"VM과 연결이 끊겼습니다. 창을 닫고 다시 여세요.", L"The connection to the VM is gone. Close and reopen this window.")
            : connected || !frames ? T(L"VM 화면을 기다리는 중입니다...", L"Waiting for the VM's screen...")
                                   : T(L"VM과 다시 연결하는 중입니다...", L"Reconnecting to the VM...");
        DrawTextW(dc, text.c_str(), -1, &line, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, old);
    }
    DeleteObject(dark);
    EndPaint(window, &ps);
}
bool is_ime_key(WPARAM vk) {
    return vk == VK_PROCESSKEY || vk == VK_HANGUL || vk == VK_HANJA || vk == VK_JUNJA || vk == VK_FINAL ||
           vk == VK_CONVERT || vk == VK_NONCONVERT;
}
std::wstring prop_name;
LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case kFrameMessage:
        frame_posted = false;
        // Fit the window to the frame on the first frame and whenever the guest's size changes (the
        // composed 640x480 view becoming the logged-on desktop), unless the user has sized it.
        if (!user_sized && !IsZoomed(window) && !IsIconic(window)) {
            AcquireSRWLockShared(&front.lock);
            const uint32_t width = front.width, height = front.height;
            ReleaseSRWLockShared(&front.lock);
            if (width != sized_width || height != sized_height) {
                sized_width = width;
                sized_height = height;
                size_to_frame(window);
            }
        }
        InvalidateRect(window, nullptr, FALSE);
        update_title(window);
        return 0;
    case kStateMessage:
        if (!connected) release_all(window);
        update_title(window);
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_PAINT: paint(window); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEMOVE: send_mouse(window, GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), wire::MouseAction::move); return 0;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: {
        const uint16_t bit = message == WM_LBUTTONDOWN ? 1 : message == WM_RBUTTONDOWN ? 2 : 4;
        const auto action = bit == 1 ? wire::MouseAction::left_down : bit == 2 ? wire::MouseAction::right_down : wire::MouseAction::middle_down;
        int x = 0, y = 0;
        if (!frame_point(window, GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), x, y)) return 0;  // letterbox
        SetFocus(window);
        SetCapture(window);
        send_mouse(window, GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), action);
        mouse_buttons |= bit;
        return 0;
    }
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: {
        const uint16_t bit = message == WM_LBUTTONUP ? 1 : message == WM_RBUTTONUP ? 2 : 4;
        if (!(mouse_buttons & bit)) return 0;
        const auto action = bit == 1 ? wire::MouseAction::left_up : bit == 2 ? wire::MouseAction::right_up : wire::MouseAction::middle_up;
        send_mouse(window, GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), action);
        mouse_buttons &= static_cast<uint16_t>(~bit);
        if (!mouse_buttons) ReleaseCapture();
        return 0;
    }
    case WM_MOUSEWHEEL: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window, &point);
        send_mouse(window, point.x, point.y, wire::MouseAction::wheel, GET_WHEEL_DELTA_WPARAM(wparam));
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (mouse_buttons && reinterpret_cast<HWND>(lparam) != window) release_all(window);
        return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN: {
        if (is_ime_key(wparam)) break;  // the host IME composes; the result arrives as WM_CHAR
        if (message == WM_SYSKEYDOWN && wparam == VK_F4) break;  // Alt+F4 closes this window, as in other viewers
        const bool control = GetKeyState(VK_CONTROL) < 0, alt = GetKeyState(VK_MENU) < 0;
        // TranslateMessage has already queued the character this key makes, if any. Plain printable keys
        // travel as that character (layout and IME stay on the host); everything else, Space included
        // (buttons and check boxes act on its key), as the key itself.
        MSG next{};
        const bool pending = PeekMessageW(&next, window, WM_CHAR, WM_CHAR, PM_NOREMOVE) != FALSE;
        const bool character = pending && next.wParam > 0x20 && next.wParam != 0x7F;
        if (character && wparam != VK_SPACE && !control && !alt) return 0;
        // The key goes as itself, so the character it made (Space; Ctrl+Alt on AltGr layouts) must not
        // follow. Removed here, from this key's own queue entry, so nothing is left to mis-drop later.
        if (character || (pending && wparam == VK_SPACE && next.wParam == 0x20))
            PeekMessageW(&next, window, WM_CHAR, WM_CHAR, PM_REMOVE);
        const auto vk = static_cast<uint16_t>(wparam);
        const auto id = key_id(wparam, lparam);
        send_key(vk, id_scan(id), true, id_extended(id));
        keys_down[id] = vk;
        return 0;  // no DefWindowProc: Alt or F10 would put this window's menu mode in the way
    }
    case WM_KEYUP: case WM_SYSKEYUP: {
        const auto id = key_id(wparam, lparam);
        if (const auto held = keys_down.find(id); held != keys_down.end()) {
            send_key(held->second, id_scan(id), false, id_extended(id));
            keys_down.erase(held);
        }
        if (is_ime_key(wparam)) break;
        return 0;
    }
    case WM_CHAR: {
        const auto unit = static_cast<uint16_t>(wparam);
        if (unit >= 0x20 && unit != 0x7F) {  // a space reaching here came from the IME (composition commit)
            const wire::Character event{unit, 0};
            send_message(wire::Type::character, &event, sizeof(event));
        }
        return 0;
    }
    case WM_SYSCHAR: return 0;  // Alt+key went as keys; no beep
    case WM_KILLFOCUS: release_all(window); return 0;
    // Only a border drag is the user's size from now on: moving the window to a monitor with another
    // scale changes the client size too (WM_DPICHANGED) and must not stop the fit to the guest's frame.
    case WM_SIZING: user_sized = true; break;
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
        info->ptMinTrackSize = {320, 240};
        return 0;
    }
    case WM_DPICHANGED: {
        make_font(window);
        const auto old = window_icons;
        window_icons = ui::set_mark_icons(window);
        if (old.big) DestroyIcon(old.big);
        if (old.little) DestroyIcon(old.little);
        const auto* suggested = reinterpret_cast<const RECT*>(lparam);
        SetWindowPos(window, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lparam && std::wstring_view(reinterpret_cast<const wchar_t*>(lparam)) == L"ImmersiveColorSet") {
            apply_theme(window);
            InvalidateRect(window, nullptr, FALSE);
        }
        break;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    case WM_NCDESTROY: RemovePropW(window, prop_name.c_str()); break;
    default: break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

// Created, never overwritten. False when the file could not be written.
bool write_report(const std::wstring& path) {
    if (path.empty()) return true;
    wchar_t text[64]{};
    StringFromGUID2(vmid, text, 64);
    AcquireSRWLockShared(&front.lock);
    Json report{{"vmid", narrow(text)}, {"width", front.width}, {"height", front.height},
                {"mode", front.mode == static_cast<uint32_t>(wire::Mode::screen) ? "screen" : front.mode ? "windows" : "none"}};
    ReleaseSRWLockShared(&front.lock);
    report["connections"] = connections.load();
    report["frames"] = frames.load();
    report["tiles"] = tiles.load();
    report["bytes"] = bytes.load();
    report["inputs"] = inputs.load();
    report["violations"] = violations.load();
    report["first_bind_error"] = first_bind_error;
    report["yield_signalled"] = yield_signalled;
    {
        std::lock_guard guard(error_lock);
        report["last_error"] = last_error;
    }
    const auto text_out = report.dump(2) + "\n";
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, text_out.data(), static_cast<DWORD>(text_out.size()), &written, nullptr) &&
                    written == text_out.size();
    CloseHandle(file);
    return ok;
}
// The window already showing this workspace, if any (one window per workspace).
HWND existing_window(const std::wstring& property) {
    struct Search { const std::wstring* name; HWND found; } search{&property, nullptr};
    EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
        auto& state = *reinterpret_cast<Search*>(parameter);
        wchar_t name[64]{};
        if (GetClassNameW(window, name, 64) && wcscmp(name, kClass) == 0 && GetPropW(window, state.name->c_str())) {
            state.found = window;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.found;
}
}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 2;
    std::wstring vmid_text, report_path, ready_text;
    bool valid = true;
    for (int i = 1; i < argc; ++i) {
        const std::wstring option = argv[i];
        if (i + 1 >= argc) { valid = false; break; }
        const std::wstring value = argv[++i];
        if (option == L"--vmid") vmid_text = value;
        else if (option == L"--title") title_base = value.substr(0, 128);
        else if (option == L"--report") report_path = value;
        else if (option == L"--ready-event") ready_text = value;
        else valid = false;
    }
    LocalFree(argv);
    language = ui::resolve_language(ui::parse_language(std::string_view(environment(L"WINTAINER_LANG"))), "auto",
                                    PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_KOREAN);
    HANDLE ready = nullptr;
    if (!ready_text.empty()) {
        // Digits only, and a value that fits: a number too large for 64 bits is a usage error, not a crash.
        errno = 0;
        wchar_t* end = nullptr;
        const unsigned long long number = ready_text.size() <= 20 && ready_text.find_first_not_of(L"0123456789") == std::wstring::npos
            ? std::wcstoull(ready_text.c_str(), &end, 10) : 0;
        if (!number || errno == ERANGE || !end || *end) valid = false;
        else ready = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(number));
    }
    const GUID empty{};
    if (!valid || vmid_text.empty() || CLSIDFromString((L"{" + vmid_text + L"}").c_str(), &vmid) != NOERROR ||
        IsEqualGUID(vmid, empty)) {
        MessageBoxW(nullptr, T(L"사용법: DbiView.exe --vmid CONTAINER-GUID [--title TEXT] [--report FILE]",
                               L"Usage: DbiView.exe --vmid CONTAINER-GUID [--title TEXT] [--report FILE]"), L"DbiView", MB_ICONERROR);
        return 2;
    }
    struct Ready { HANDLE& h; ~Ready() { if (h) CloseHandle(h); } } ready_guard{ready};
    if (title_base.empty()) title_base = vmid_text;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // One window per workspace: a second launch brings the first one forward. The Wintainer overview reads
    // the same mutex to know this window shows the workspace.
    prop_name = L"DbiView" + dbi::view::host::canonical(vmid);
    HANDLE single = CreateMutexW(nullptr, FALSE, dbi::view::host::window_mutex(vmid).c_str());
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
        // The holder may be still binding (no window yet) or already closing (window gone, mutex held
        // until its report is written): look for its window a little while, and say so if there is none.
        HWND other = nullptr;
        for (int attempt = 0; attempt < 20 && !(other = existing_window(prop_name)); ++attempt) Sleep(100);
        CloseHandle(single);
        if (!other) return 5;
        if (IsIconic(other)) ShowWindow(other, SW_RESTORE);
        SetForegroundWindow(other);
        return 0;
    }
    struct Single { HANDLE h; ~Single() { if (h) CloseHandle(h); } } single_guard{single};
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 1;
    struct Winsock { ~Winsock() { WSACleanup(); } } winsock;
    // Bind before there is a window: a channel that cannot open is reported to dbictl as an exit code.
    SOCKET listener = INVALID_SOCKET;
    const auto bind_listener = [&listener]() -> int {
        listener = socket(AF_HYPERV, SOCK_STREAM, HV_PROTOCOL_RAW);
        if (listener == INVALID_SOCKET) return WSAGetLastError();
        SOCKADDR_HV address{};
        address.Family = AF_HYPERV;
        address.VmId = vmid;  // this workspace only; another VM's agent cannot reach this window
        address.ServiceId = wire::kDbiViewService;
        u_long nonblocking = 1;
        if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR ||
            listen(listener, 1) == SOCKET_ERROR || ioctlsocket(listener, FIONBIO, &nonblocking) == SOCKET_ERROR) {
            const int error = WSAGetLastError();
            closesocket(listener);
            listener = INVALID_SOCKET;
            return error;
        }
        return 0;
    };
    int bind_error = bind_listener();
    first_bind_error = bind_error;
    if (bind_error) {
        // The Wintainer overview may hold this workspace's listener for its thumbnail: ask it to let go, then
        // retry for up to 5 s (its listener may also be closing just now, with the event already gone).
        if (HANDLE yield = OpenEventW(EVENT_MODIFY_STATE, FALSE, dbi::view::host::yield_event(vmid).c_str())) {
            SetEvent(yield);
            CloseHandle(yield);
            yield_signalled = true;
        }
        for (int attempt = 0; attempt < 25 && bind_error; ++attempt) {
            Sleep(200);
            bind_error = bind_listener();
        }
    }
    if (bind_error) return 10000 + bind_error % 10000;
    ui::GdiplusSession gdiplus;
    WNDCLASSEXW window_class{sizeof(window_class)};
    window_class.style = CS_HREDRAW | CS_VREDRAW;  // the frame's placement depends on the client size
    window_class.lpfnWndProc = procedure;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    window_class.lpszClassName = kClass;
    RegisterClassExW(&window_class);
    main_window = CreateWindowExW(0, kClass, L"Wintainer", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 820, 640,
                                  nullptr, nullptr, instance, nullptr);
    if (!main_window) { closesocket(listener); return 1; }
    SetPropW(main_window, prop_name.c_str(), reinterpret_cast<HANDLE>(1));
    apply_theme(main_window);
    make_font(main_window);
    window_icons = ui::set_mark_icons(main_window);
    update_title(main_window);
    ShowWindow(main_window, show == SW_HIDE ? SW_SHOWNORMAL : show);
    UpdateWindow(main_window);
    std::thread worker;
    try { worker = std::thread(network, listener); }
    catch (const std::exception&) { closesocket(listener); return 1; }
    if (ready) SetEvent(ready);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    stopping = true;
    {
        std::lock_guard guard(send_lock);
        const SOCKET socket = active.load();
        if (socket != INVALID_SOCKET) shutdown(socket, SD_BOTH);  // wake the network thread's recv
    }
    worker.join();
    if (wait_font) DeleteObject(wait_font);
    if (window_icons.big) DestroyIcon(window_icons.big);
    if (window_icons.little) DestroyIcon(window_icons.little);
    return write_report(report_path) ? 0 : 4;
}
