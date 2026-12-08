#include <winsock2.h>
#include <ws2tcpip.h>
#include <hvsocket.h>
#include "common/workspace_bootstrap.hpp"
#include "common/workspace_png.hpp"
#include "diagnostics.hpp"
#include "bounded_worker.hpp"
#include "run_start.hpp"
#include "display_epoch.hpp"
#include "input_events.hpp"
#include "window_request.hpp"
#include "viewer_account.hpp"
#include "viewer_session.hpp"
#include "view_stream.hpp"
#include "egress_relay.hpp"
#include "proxy_settings.hpp"
#include "share_mount.hpp"
#include "console_logoff.hpp"
#include "console_logon.hpp"
#include "first_logon.hpp"
#include "restore_signal.hpp"
#include "guest_jobs.hpp"
#include "WorkspaceSession/viewer_plan.hpp"  // viewer::contract: the marker both sides agree on
#include "WorkspaceSession/oobe_monitor_plan.hpp"  // the monitor task's name (info.viewer_preparation)
#include "shared/hvbeacon_service.hpp"
#include <tlhelp32.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <nlohmann/json.hpp>
#include <array>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <cstdint>
#include <cstring>
#include <set>

namespace {
using namespace dbi::guest::workspace;
using Json = nlohmann::json;
using Microsoft::WRL::ComPtr;
// One request line. A 16384-byte text escapes to at most six bytes per byte (\u00XX): 128 KiB holds it.
constexpr size_t max_request = 131072;
DWORD agent_session{};
DWORD desktop_start_error{};   // opening or entering WinSta0\Default failed: no GUI path
DWORD switch_desktop_error{};  // making it the input desktop failed: reported only
DWORD journal_playback_error{};  // Default opened without DESKTOP_JOURNALPLAYBACK (SendInput refused): reported only
// first_logon.hpp, done once at start before any logon can happen; written before the request loop starts.
nlohmann::json first_logon_prep = nlohmann::json::object();
// restore_signal.hpp, the same way: the container restore switch cleared and its WNF state published.
nlohmann::json restore_signal_report = nlohmann::json::object();
// P2-GUI-05: moves on when a request, a capture or the observer thread sees a different screen
// geometry (display_epoch.hpp). Static, with detached threads using it: sound because wmain never
// returns once they start (WorkspaceSession ends the agent by terminating its job object, which
// runs no destructors). A return or exit added after the threads start would race ~Epoch.
display::Epoch display_epoch{display::random_start()};

Json failure(const char* operation, DWORD error = GetLastError()) {
    return {{"ok", false}, {"error", operation}, {"win32", error}, {"task_completed", false}};
}
struct Desktop {
    HDESK handle{};
    ~Desktop() { if (handle) CloseDesktop(handle); }
};
bool valid_geometry(int width, int height) {
    return width > 1 && height > 1 && width <= 8192 && height <= 8192 &&
           static_cast<uint64_t>(width) * height <= 16000000;
}
struct Screen {
    int width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    bool valid() const { return valid_geometry(width, height); }
    display::Geometry geometry() const { return {left, top, width, height}; }
};
// The screen and its display epoch, read together under the epoch's lock (display_epoch.hpp): every
// reader goes through this, so no reading is observed out of order.
std::pair<Screen, uint64_t> current_screen() {
    Screen screen;
    const auto sampled = display_epoch.sample([&] { screen = Screen{}; return screen.geometry(); });
    return {screen, sampled.first};
}
std::string bounded_text(const Json& request, const char* field, size_t limit) {
    const auto text = request.at(field).get<std::string>();
    if (text.size() > limit || text.find('\0') != std::string::npos) throw std::runtime_error("invalid_text");
    return text;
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
bool reply(SOCKET socket, const void* memory, size_t count) {
    if (count > 64 * 1024 * 1024) return false;
    const auto length = static_cast<uint32_t>(count);
    return send_all(socket, &length, sizeof(length)) && send_all(socket, memory, count);
}
bool reply_json(SOCKET socket, const Json& value) {
    const auto text = value.dump(-1, ' ', false, Json::error_handler_t::replace);
    return reply(socket, text.data(), text.size());
}
// A top-down 32bpp DIB selected into a memory DC compatible with the screen.
// Default-constructed, then filled by prepare_surface(): if that throws part way,
// the already constructed object's destructor releases what was acquired.
struct Surface {
    HDC screen{}, memory{};
    HBITMAP bitmap{};
    HGDIOBJ old{};
    void* pixels{};
    Surface() = default;
    Surface(const Surface&) = delete;
    Surface& operator=(const Surface&) = delete;
    ~Surface() {
        if (old) SelectObject(memory, old);
        if (bitmap) DeleteObject(bitmap);
        if (memory) DeleteDC(memory);
        if (screen) ReleaseDC(nullptr, screen);
    }
};
void prepare_surface(Surface& surface, int width, int height) {
    surface.screen = GetDC(nullptr);
    if (!surface.screen) throw CaptureError("screen_dc", GetLastError());
    surface.memory = CreateCompatibleDC(surface.screen);
    if (!surface.memory) throw CaptureError("capture_memory_dc", 0, false);
    BITMAPINFO information{};
    information.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    information.bmiHeader.biWidth = width;
    information.bmiHeader.biHeight = -height;
    information.bmiHeader.biPlanes = 1;
    information.bmiHeader.biBitCount = 32;
    information.bmiHeader.biCompression = BI_RGB;
    surface.bitmap = CreateDIBSection(surface.screen, &information, DIB_RGB_COLORS, &surface.pixels, nullptr, 0);
    if (!surface.bitmap) throw CaptureError("capture_surface", GetLastError());
    const auto old = SelectObject(surface.memory, surface.bitmap);
    if (!old || old == HGDI_ERROR) throw CaptureError("capture_select", 0, false);
    surface.old = old;
}
std::vector<BYTE> screenshot() {
    if (desktop_start_error) throw CaptureError("desktop_not_initialized", desktop_start_error);
    // Counted here too: the host brackets a capture with "display" requests and keeps the
    // frame's epoch only when both readings agree, so a change this capture sees must show.
    const Screen screen = current_screen().first;
    if (!screen.valid()) throw CaptureError("screen_geometry_unavailable", ERROR_NOT_READY);
    const auto desktop = diagnostics::assess(diagnostics::observe_desktops());
    if (!desktop.allowed) throw CaptureError(desktop.reason, desktop.error);
    Surface surface;
    prepare_surface(surface, screen.width, screen.height);
    if (!BitBlt(surface.memory, 0, 0, screen.width, screen.height, surface.screen, screen.left, screen.top,
                SRCCOPY | CAPTUREBLT)) throw CaptureError("capture_readback", GetLastError());
    // GdiFlush's return describes queued GDI operations on the thread; it is not
    // proof that pixels changed. Keep failure distinct from successful readback.
    if (!GdiFlush()) throw CaptureError("capture_flush", 0, false);
    return encode_workspace_png(static_cast<const BYTE*>(surface.pixels),
                                static_cast<UINT>(screen.width), static_cast<UINT>(screen.height));
}
// Window-targeted automation. The caller names the exact top-level window by
// hwnd and owning pid (from "win"); nothing is picked by size or title. Capture
// renders that window with PrintWindow and input is posted to its queue, so
// neither needs the console input desktop that winlogon holds when no user is
// logged on (I-34). Delivery is reported as "posted", never as "handled".
struct Target {
    HWND window{};
    DWORD thread{};
    const char* reason{};  // null when the target is acceptable
    DWORD error{};
};
Target resolve_target(const Json& request) {
    const auto raw = window_request::positive_unsigned(request, "hwnd", UINT64_MAX);
    const auto pid = window_request::positive_unsigned(request, "pid", UINT32_MAX);
    const auto gate = diagnostics::assess_window_path(diagnostics::observe_desktops());
    if (!gate.allowed) return {{}, {}, gate.reason, gate.error};
    Target target{reinterpret_cast<HWND>(static_cast<uintptr_t>(raw))};
    if (!IsWindow(target.window)) return {{}, {}, "target_window_not_found", ERROR_INVALID_WINDOW_HANDLE};
    DWORD owner{};
    target.thread = GetWindowThreadProcessId(target.window, &owner);
    if (!target.thread || owner != pid) return {{}, {}, "target_pid_mismatch", ERROR_INVALID_PARAMETER};
    if (GetAncestor(target.window, GA_ROOT) != target.window)
        return {{}, {}, "target_not_top_level", ERROR_INVALID_PARAMETER};
    // The exact-value match against EnumWindows is the key check: it lists only
    // top-level windows on this thread's desktop (WinSta0\Default per the gate),
    // so windows on other desktops, and handle aliases IsWindow still accepts
    // (other upper 32 bits, cleared uniqueness bits), are refused here.
    struct Search { HWND wanted; bool found; } search{target.window, false};
    EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
        auto& state = *reinterpret_cast<Search*>(parameter);
        if (window != state.wanted) return TRUE;
        state.found = true;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&search));
    if (!search.found) return {{}, {}, "target_not_on_default_desktop", ERROR_INVALID_PARAMETER};
    // "win" lists visible windows only; a hidden or minimized window would give
    // an empty or caption-only frame that still looks like a successful capture.
    if (!IsWindowVisible(target.window)) return {{}, {}, "target_not_visible", ERROR_INVALID_PARAMETER};
    if (IsIconic(target.window)) return {{}, {}, "target_minimized", ERROR_INVALID_PARAMETER};
    // Only catches a thread that has not pumped for about 5 s: an early refusal,
    // not a guarantee. window_screenshot() bounds its own wait.
    if (IsHungAppWindow(target.window)) return {{}, {}, "target_not_responding", ERROR_TIMEOUT};
    return target;
}
// PrintWindow is synchronous and can wait on the owner's message loop without a
// time limit. It runs on a worker thread and is waited for a bounded time, so a
// hung application cannot stall this agent. A worker that overran owns its state
// and keeps running; until it returns, further window captures are refused, so
// an overrun holds at most one surface. Input and info stay available meanwhile,
// and info reports the overrun.
// Budget: pre-check 500 ms + wait 2500 ms + PNG encoding stays well inside the
// host's 7 s guest command timeout (workspace_control.cpp), which also covers
// GuestControl accepting this agent's connection (retried every 500 ms), so the
// host normally sees the specific reason rather than its own timeout.
constexpr UINT window_precheck_ms = 500;
constexpr DWORD window_capture_wait_ms = 2500;
HDESK agent_desktop{};  // WinSta0\Default, opened in wmain and kept for the process lifetime
std::atomic<bool> window_capture_busy{false};
std::future<dbi::guest::workspace::viewer_session::Outcome> viewer_logoff_worker;  // at most one logoff in flight
ULONGLONG viewer_logoff_started{};  // GetTickCount64 when that worker was started (serve thread only)
std::future<dbi::guest::workspace::viewer_account::Detach> viewer_detach_worker;  // at most one console detach in flight
std::future<dbi::guest::workspace::console_logon::Outcome> console_logon_worker;  // at most one console logon in flight
ULONGLONG console_logon_started{};  // GetTickCount64 when that worker was started (serve thread only)
// A finished console logon result older than this when it is collected was left by a request the host gave up.
constexpr ULONGLONG console_logon_stale_ms = 15000;
// Moves on whenever another request starts changing the console account's session or password (console_logoff's
// logoff, viewer_detach, a console viewer credential): a console logon result from before such a change is stale.
ULONGLONG console_generation{};
ULONGLONG console_logon_generation{};  // console_generation when the running/last console logon worker started
// Whether the request that started the running/last console logon worker carried the caller's word for an unverified
// part (serve thread only). A worker started without it may have run report-only (D-20261129-01).
bool console_logon_accepted{};
// GetTickCount64 until which a console logon that armed an autologon and did not log on may still be finished by
// Winlogon (console_logon::unsettled_until): console_logoff does not report the console free before then. Set by
// the worker itself when it ends (collected by a request or not) and at start when an armed marker was left.
std::atomic<ULONGLONG> console_logon_unsettled_until{0};
// console_logon.hpp recover(), done once at start before any request: an autologon a previous agent armed and
// never disarmed is undone. Reported by info.
nlohmann::json console_logon_recovery = nlohmann::json::object();
bool console_logon_running() {
    return console_logon_worker.valid() &&
           console_logon_worker.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready;
}
// console_logoff (console_logoff.hpp): the session lookup in flight, the session asked for last and when.
std::future<dbi::guest::workspace::console_logon::Settle> console_state_worker;
ULONGLONG console_state_started{};
std::shared_ptr<dbi::guest::workspace::console_logoff::Attempt> console_logoff_last;  // serve thread only
// True while a viewer_logoff worker has not returned (a WTS call may block on the session manager).
bool viewer_logoff_pending() {
    return viewer_logoff_worker.valid() && viewer_logoff_worker.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready;
}
// A console_logoff lookup or logoff still running: the console account's session may be going.
bool console_logoff_busy() {
    if (console_state_worker.valid() && console_state_worker.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
        return true;
    return console_logoff_last && !console_logoff_last->done.load(std::memory_order_acquire);
}
std::atomic<ULONGLONG> window_capture_started{};  // GetTickCount64 at the last worker start
struct WindowGrab {
    HWND window{};
    int width{}, height{};
    std::vector<BYTE> bgra;      // filled only on success
    const char* error{};         // static literal; null on success
    DWORD code{};
    bool code_known{true};
    Handle done{CreateEventW(nullptr, TRUE, FALSE, nullptr)};  // set when the worker is finished
};
// The handlers below do not allocate, so an out-of-memory failure cannot escape
// the thread (std::terminate) or skip the release of the busy flag and event.
void grab_window(const std::shared_ptr<WindowGrab>& grab) noexcept {
    try {
        // A new thread starts on the process's startup desktop, not on the one wmain set.
        if (!SetThreadDesktop(agent_desktop)) throw CaptureError("capture_thread_desktop", GetLastError());
        Surface surface;
        prepare_surface(surface, grab->width, grab->height);
        const auto* pixels = static_cast<const BYTE*>(surface.pixels);
        const size_t count = static_cast<size_t>(grab->width) * static_cast<size_t>(grab->height);
        // PW_RENDERFULLCONTENT reads the DWM redirection surface but can return
        // TRUE with nothing drawn; plain PrintWindow (WM_PRINT) is the fallback.
        const bool printed = PrintWindow(grab->window, surface.memory, PW_RENDERFULLCONTENT) != FALSE &&
                             GdiFlush() != FALSE;
        if (!printed || window_request::mostly_black(pixels, count)) {
            SetLastError(ERROR_SUCCESS);
            if (!PrintWindow(grab->window, surface.memory, 0)) {
                const DWORD code = GetLastError();  // PrintWindow does not document setting it
                throw CaptureError("print_window", code, code != ERROR_SUCCESS);
            }
            if (!GdiFlush()) throw CaptureError("capture_flush", 0, false);
            if (window_request::mostly_black(pixels, count)) throw CaptureError("print_window_blank", 0, false);
        }
        grab->bgra.assign(pixels, pixels + count * 4);
    } catch (const CaptureError& error) {
        grab->error = error.operation;
        grab->code = error.native_code;
        grab->code_known = error.native_code_known;
    } catch (...) {
        grab->error = "capture_worker_failed";
        grab->code_known = false;
    }
    window_capture_busy = false;
    SetEvent(grab->done.get());
}
std::vector<BYTE> window_screenshot(const Json& request) {
    if (desktop_start_error) throw CaptureError("desktop_not_initialized", desktop_start_error);
    const auto target = resolve_target(request);
    if (target.reason) throw CaptureError(target.reason, target.error);
    // Cheap bounded refusal for an owner that is not pumping messages right now.
    DWORD_PTR ignored{};
    if (!SendMessageTimeoutW(target.window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, window_precheck_ms, &ignored)) {
        const DWORD code = GetLastError();
        if (!IsWindow(target.window)) throw CaptureError("target_window_not_found", ERROR_INVALID_WINDOW_HANDLE);
        throw CaptureError("target_not_responding", code ? code : ERROR_TIMEOUT);
    }
    RECT bounds{};
    if (!GetWindowRect(target.window, &bounds)) throw CaptureError("target_bounds", GetLastError());
    auto grab = std::make_shared<WindowGrab>();
    if (!grab->done) throw CaptureError("capture_event", GetLastError());
    grab->window = target.window;
    grab->width = bounds.right - bounds.left;
    grab->height = bounds.bottom - bounds.top;
    if (!valid_geometry(grab->width, grab->height))
        throw CaptureError("target_geometry_unavailable", ERROR_INVALID_DATA);
    if (window_capture_busy.exchange(true)) throw CaptureError("capture_in_progress", ERROR_BUSY);
    window_capture_started = GetTickCount64();
    // Any failure to start (system_error, bad_alloc) must release the flag, or
    // every later window capture would be refused until the VM restarts.
    try { std::thread(grab_window, grab).detach(); }
    catch (...) {
        window_capture_busy = false;
        throw CaptureError("capture_thread", 0, false);
    }
    const DWORD waited = WaitForSingleObject(grab->done.get(), window_capture_wait_ms);
    if (waited == WAIT_TIMEOUT) throw CaptureError("target_not_responding", WAIT_TIMEOUT);
    if (waited != WAIT_OBJECT_0) throw CaptureError("capture_wait", GetLastError());
    if (grab->error) throw CaptureError(grab->error, grab->code, grab->code_known);
    return encode_workspace_png(grab->bgra.data(), static_cast<UINT>(grab->width), static_cast<UINT>(grab->height));
}
// Keyboard messages go to the control focused in the target's GUI thread when
// that control belongs to the target; otherwise to the target window itself.
HWND keyboard_recipient(const Target& target, const char*& recipient) {
    GUITHREADINFO thread{};
    thread.cbSize = sizeof(thread);
    if (GetGUIThreadInfo(target.thread, &thread) && thread.hwndFocus &&
        GetAncestor(thread.hwndFocus, GA_ROOT) == target.window) {
        recipient = "focused_control";
        return thread.hwndFocus;
    }
    recipient = "target_window";
    return target.window;
}
// win32 is 0 with win32_known false when PostMessage failed without a code.
Json posted(unsigned count, unsigned requested, DWORD error, const char* recipient) {
    const bool complete = count == requested;
    return {{"ok", complete}, {"posted", count}, {"requested", requested},
            {"win32", complete ? 0 : error}, {"win32_known", complete || error != ERROR_SUCCESS},
            {"delivery", "posted"}, {"recipient", recipient}, {"task_completed", false}};
}
// UTF-16 units per window_type: well under the default 10,000-message posted
// queue quota, leaving room for the application's own messages. The host
// broker applies the same limit before it starts GuestControl (workspace.cpp).
constexpr size_t window_type_limit = 4096;
Json window_input(const std::string& command, const Json& request) {
    const auto target = resolve_target(request);
    if (target.reason) return failure(target.reason, target.error);
    // A modal dialog disables its owner; a user could not click or type into it,
    // so neither may posted input (it would re-enter the owner during the modal loop).
    if (!IsWindowEnabled(target.window)) return failure("target_disabled", ERROR_INVALID_PARAMETER);
    unsigned requested{}, count{};
    bool stopped{};
    DWORD error{};
    // Stop at the first refusal (for example the queue quota): posting on after
    // a gap would leave text missing from the middle, or a button held down.
    const auto post = [&](HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (stopped) return;
        if (PostMessageW(window, message, wparam, lparam)) ++count;
        else {
            stopped = true;
            error = GetLastError();
        }
    };
    if (command == "window_click") {
        // x,y are window coordinates, the same space as a window_capture image.
        const int x = window_request::bounded_integer(request, "x", 0, 32767);
        const int y = window_request::bounded_integer(request, "y", 0, 32767);
        const auto button = request.value("button", std::string("left"));
        if (button != "left" && button != "right") throw std::runtime_error("invalid_button");
        RECT bounds{};
        if (!GetWindowRect(target.window, &bounds)) return failure("target_bounds");
        // Coordinates from a capture of another window size are refused before anything is posted.
        if (auto refusal = window_request::window_frame_refusal(request, bounds.right - bounds.left, bounds.bottom - bounds.top))
            return *refusal;
        if (x >= bounds.right - bounds.left || y >= bounds.bottom - bounds.top)
            throw std::runtime_error("coordinates_out_of_range");
        const POINT point{bounds.left + x, bounds.top + y};
        // Client rectangles are mapped with MapWindowPoints, which also handles
        // mirrored (RTL) windows. Title bars, borders and scroll bars are not
        // client input; a click there would carry bogus client coordinates.
        const auto client_contains = [&point](HWND window) {
            RECT client{};
            if (!GetClientRect(window, &client)) return false;
            SetLastError(ERROR_SUCCESS);
            if (!MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&client), 2) && GetLastError())
                return false;
            return PtInRect(&client, point) != FALSE;
        };
        if (!client_contains(target.window)) return failure("click_outside_client_area", ERROR_INVALID_PARAMETER);
        // RealChildWindowFromPoint passes through group boxes the way real mouse
        // input does (HTTRANSPARENT); ChildWindowFromPointEx would stop at them.
        HWND recipient = target.window;
        for (unsigned depth = 0; depth < 32; ++depth) {
            POINT local = point;
            if (!ScreenToClient(recipient, &local)) break;
            const HWND child = RealChildWindowFromPoint(recipient, local);
            if (!child || child == recipient || !IsWindowVisible(child)) break;
            recipient = child;
        }
        for (HWND window = recipient; window && window != target.window; window = GetParent(window))
            if (!IsWindowEnabled(window)) return failure("click_target_disabled", ERROR_INVALID_PARAMETER);
        if (recipient != target.window && !client_contains(recipient))
            return failure("click_outside_control_client_area", ERROR_INVALID_PARAMETER);
        POINT local = point;
        if (!ScreenToClient(recipient, &local)) return failure("click_coordinates");
        const LPARAM where = MAKELPARAM(local.x, local.y);
        const bool right = button == "right";
        // The point was mapped from `bounds`; a window that moved or changed size since then would take
        // it somewhere else. Read again just before posting (the target still handles it later).
        RECT again{};
        if (!GetWindowRect(target.window, &again)) return failure("target_bounds");
        if (!EqualRect(&again, &bounds)) return window_request::window_changed(again.right - again.left, again.bottom - again.top);
        requested = 3;
        post(recipient, WM_MOUSEMOVE, 0, where);
        post(recipient, right ? WM_RBUTTONDOWN : WM_LBUTTONDOWN, right ? MK_RBUTTON : MK_LBUTTON, where);
        post(recipient, right ? WM_RBUTTONUP : WM_LBUTTONUP, 0, where);
        return posted(count, requested, error, recipient == target.window ? "target_window" : "child_control");
    }
    const char* recipient_kind{};
    const HWND recipient = keyboard_recipient(target, recipient_kind);
    if (command == "window_type") {
        const auto text = wide(bounded_text(request, "text", 16384));
        if (text.size() > window_type_limit)
            return failure("text_exceeds_window_queue_limit", ERROR_NOT_ENOUGH_QUOTA);
        requested = static_cast<unsigned>(text.size());
        for (const auto unit : text) post(recipient, WM_CHAR, static_cast<WPARAM>(unit), 1);
    } else {
        const int key = window_request::bounded_integer(request, "vk", 1, 254);
        const auto message = window_request::key_message(static_cast<UINT>(key),
            MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_VSC_EX), request.at("down").get<bool>());
        requested = 1;
        post(recipient, message.message, static_cast<WPARAM>(key), message.lparam);
    }
    return posted(count, requested, error, recipient_kind);
}
// Only the control thread (serve, and the reconnect loop in wmain) sends control-channel input, so the two
// lists below need no lock.
// Releases a partial or interrupted input left down and could not send at the time (input_events.hpp).
// Sent before any later input, and from the reconnect loop; until they go, input is refused with release_pending.
std::vector<INPUT> pending_releases;
// The virtual keys the control channel holds down (input_events::track_keys): what Win+L is judged by.
// Keys a person holds through a viewer are not in it.
std::vector<WORD> held_keys;
// Network mode "proxy" (D-20261103-05): the 127.0.0.1 relay to the host egress proxy, started by the first
// "network" request (only the control thread starts it) and kept for the agent's lifetime.
dbi::agent::egress::Relay egress_relay;
// Always an object (value() on a null Json throws: an "info" before any "network" request broke on it, L1
// 2026-11-03). Control thread only (and wmain before the control loop).
Json egress_settings = Json::object();
// The settings for every kind of program; an exception leaves a record of it rather than a running relay
// without one.
Json apply_proxy_settings() {
    try { return dbi::agent::proxy::apply(dbi::egress::kGuestProxyPort); }
    catch (...) { return {{"complete", false}, {"failed", {"exception"}}}; }
}
input_events::Sent send_input(std::vector<INPUT>& events) {
    if (events.empty()) return {};
    const auto accepted = SendInput(static_cast<UINT>(events.size()), events.data(), sizeof(INPUT));
    const DWORD error = accepted == events.size() ? ERROR_SUCCESS : GetLastError();
    input_events::track_keys(held_keys, events, accepted);
    return {accepted, error};
}
// Releases the reconnect loop sent while no request was open: reported with the next input reply and in info.
input_events::Flush background_flushed;
void report_background_flush(Json& reply) {
    if (!background_flushed.sent) return;
    reply["released_pending_background"] = background_flushed.sent;
    reply["released_pending_background_button"] = background_flushed.button;
    background_flushed = {};
}
// The input gate before SendInput (input_events::input_gate): the input desktop, for screen coordinates the
// geometry and epoch they were checked against at the start of the request (a change undone before this read
// still moved the epoch, so it is refused too), and only then the pending releases.
input_events::Gate input_gate(const display::Geometry* expected, uint64_t request_epoch) {
    const auto desktop = []() -> std::optional<Json> {
        const auto assessed = diagnostics::assess(diagnostics::observe_desktops());
        if (!assessed.allowed) return failure(assessed.reason, assessed.error);
        return std::nullopt;
    };
    input_events::Check geometry;
    if (expected) geometry = [expected, request_epoch]() -> std::optional<Json> {
        const auto [now, current] = current_screen();
        if (auto refusal = display::moved_since_check(*expected, now.geometry(), current)) return *refusal;
        if (request_epoch && current != request_epoch) return display::changed(current, now.geometry());
        return std::nullopt;
    };
    return input_events::input_gate(desktop, geometry, pending_releases, send_input);
}
// expected: for screen coordinates, the geometry they were checked and normalized against (and the epoch
// of that reading). A partly accepted batch lets go of what it left down (partial_input, released).
Json input(std::vector<INPUT>& events, const display::Geometry* expected = nullptr, uint64_t request_epoch = 0) {
    const auto gate = input_gate(expected, request_epoch);
    if (gate.refusal) {
        auto refused = *gate.refusal;
        input_events::report_flush(refused, gate.flushed);
        return refused;
    }
    Json out{{"ok", true}, {"accepted", 0}, {"task_completed", false}};
    if (!events.empty()) {
        const auto delivery = input_events::deliver(events, send_input);
        pending_releases.insert(pending_releases.end(), delivery.pending.begin(), delivery.pending.end());
        out = {{"ok", !delivery.partial}, {"accepted", delivery.accepted}, {"requested", delivery.requested},
               {"win32", delivery.error}, {"task_completed", false}};
        if (delivery.partial) {
            out["error"] = "partial_input";
            out["released"] = delivery.released;
            out["release_pending"] = !delivery.released;
        }
    }
    input_events::report_flush(out, gate.flushed);
    report_background_flush(out);
    return out;
}
// Whether a Windows key the control channel pressed is still down once pending releases have gone in:
// an L then would lock the session (input_events::locks_session).
bool windows_key_held() {
    return input_events::windows_key_down(held_keys, pending_releases);
}
// The refusal of an L while a Windows key is held: says so, and which keys, so the client knows that a
// "key" up of that Windows key (91 or 92) lets the L go.
Json windows_key_refusal() {
    auto out = failure("chord_not_allowed", ERROR_INVALID_PARAMETER);
    out["reason"] = "windows_key_held";
    out["held_keys"] = held_keys;
    return out;
}
// A request integer in [minimum, maximum], or nothing (absent, not an integer, out of range).
std::optional<int> integer_field(const Json& request, const char* field, int minimum, int maximum) {
    if (!request.contains(field)) return std::nullopt;
    try { return window_request::bounded_integer(request, field, minimum, maximum); }
    catch (const std::exception&) { return std::nullopt; }
}
// A screen coordinate pair from a request, inside the current screen; false when absent, not an
// integer or outside (the caller refuses the input).
bool screen_point(const Json& request, const char* fx, const char* fy, const Screen& screen, int& x, int& y) {
    if (!request.contains(fx) || !request.contains(fy) || !request.at(fx).is_number_integer() ||
        !request.at(fy).is_number_integer()) return false;
    const auto rx = request.at(fx).get<int64_t>(), ry = request.at(fy).get<int64_t>();
    if (!screen.valid() || rx < 0 || ry < 0 || rx >= screen.width || ry >= screen.height) return false;
    x = static_cast<int>(rx);
    y = static_cast<int>(ry);
    return true;
}
// Protocol 3 drag: press at (x, y), travel to (x2, y2), release, with a pause between the steps so the
// application sees a held button moving (input_events::run_drag). Before the press a refusal is the plain
// one (display_changed: nothing was sent); after it, drag_interrupted with input_sent:true.
Json drag_input(const Json& request, const Screen& screen, uint64_t epoch) {
    if (auto refusal = display::screen_input_refusal(request, epoch, screen.geometry())) return *refusal;
    if (!screen.valid()) return failure("screen_geometry_unavailable", ERROR_INVALID_DATA);
    int x1{}, y1{}, x2{}, y2{};
    if (!screen_point(request, "x", "y", screen, x1, y1) || !screen_point(request, "x2", "y2", screen, x2, y2))
        return failure("coordinates_out_of_range", ERROR_INVALID_PARAMETER);
    if (request.contains("button") && !request.at("button").is_string()) return failure("invalid_button", ERROR_INVALID_PARAMETER);
    const auto button = input_events::button_named(request.value("button", std::string("left")));
    if (!button || *button == input_events::Button::middle) return failure("invalid_button", ERROR_INVALID_PARAMETER);
    const auto checked = screen.geometry();
    const auto steps = input_events::drag(x1, y1, x2, y2, {screen.width, screen.height}, *button);
    // The release names no coordinates: it goes out even if the screen changed meanwhile. Pending releases
    // (of an earlier input) go in before the first step and are reported with this reply.
    input_events::Flush flushed;
    const auto refuse = [&](size_t, bool release) {
        auto gate = input_gate(release ? nullptr : &checked, release ? 0 : epoch);
        flushed.sent += gate.flushed.sent;
        flushed.button = flushed.button || gate.flushed.button;
        return gate.refusal;
    };
    auto reply = input_events::run_drag(steps, *button, refuse, send_input, [] { Sleep(15); }, pending_releases);
    if (reply.value("ok", false) == true) reply["current_display_epoch"] = epoch;
    input_events::report_flush(reply, flushed);
    report_background_flush(reply);
    return reply;
}
// The clipboard of this agent's window station (WinSta0 of its session): what the applications in the VM
// copy and paste, never the host's. EmptyClipboard (WM_DESTROYCLIPBOARD to the old owner) and GetClipboardData
// of a delay-rendered format (WM_RENDERFORMAT) wait on another program, so the calls run on a worker
// (bounded_worker.hpp) with its own message-only window and the reply waits at most clipboard_wait_ms, as
// window capture does. The worker records only fixed names, codes and the text it read; the reply is built
// here. After a timeout the job is abandoned: a write still waiting in EmptyClipboard then skips
// SetClipboardData (it does not overwrite what an application copied meanwhile), and nothing reads the job.
constexpr DWORD clipboard_wait_ms = 2500;
std::atomic<bool> clipboard_busy{false};
struct ClipboardJob {
    bool set{};
    std::wstring text;              // to write (set); read (get)
    bounded_worker::Stage stage;    // a write commits just before SetClipboardData; a timed-out caller abandons
    const char* error{};            // fixed name; null on success
    DWORD code{};
    bool cleared{};                 // EmptyClipboard went through (the old content is gone)
    bool has_text{};
    size_t length{};
    bool truncated{};
};
bool open_clipboard(HWND owner) {
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (OpenClipboard(owner)) return true;
        Sleep(20);
    }
    return false;
}
void clipboard_write(ClipboardJob& job, HWND owner) {
    if (!open_clipboard(owner)) { job.error = "clipboard_busy"; job.code = GetLastError(); return; }
    struct Opened { ~Opened() { CloseClipboard(); } } opened;
    if (!EmptyClipboard()) { job.error = "clipboard_empty"; job.code = GetLastError(); return; }
    job.cleared = true;
    // The point of no return: after this the caller waits for the real result instead of giving up.
    if (!job.stage.commit()) { job.error = "clipboard_abandoned"; return; }  // the caller stopped waiting
    const size_t bytes = (job.text.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) { job.error = "clipboard_alloc"; job.code = GetLastError(); return; }
    void* target = GlobalLock(memory);
    if (!target) { job.error = "clipboard_lock"; job.code = GetLastError(); GlobalFree(memory); return; }
    std::memcpy(target, job.text.c_str(), bytes);
    GlobalUnlock(memory);
    if (!SetClipboardData(CF_UNICODETEXT, memory)) {  // on success the system owns the memory
        job.error = "clipboard_set";
        job.code = GetLastError();
        GlobalFree(memory);
    }
}
void clipboard_read(ClipboardJob& job) {
    if (!open_clipboard(nullptr)) { job.error = "clipboard_busy"; job.code = GetLastError(); return; }
    struct Opened { ~Opened() { CloseClipboard(); } } opened;
    SetLastError(ERROR_SUCCESS);
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        // FALSE is both "no text" and a failure; only the first is an answer.
        if (const DWORD error = GetLastError()) { job.error = "clipboard_format"; job.code = error; }
        return;
    }
    HANDLE data = GetClipboardData(CF_UNICODETEXT);
    if (!data) { job.error = "clipboard_get"; job.code = GetLastError(); return; }
    const SIZE_T size = GlobalSize(data);
    if (!size) { job.error = "clipboard_size"; job.code = GetLastError(); return; }
    const auto* chars = static_cast<const wchar_t*>(GlobalLock(data));
    if (!chars) { job.error = "clipboard_lock"; job.code = GetLastError(); return; }
    struct Locked { HANDLE handle; ~Locked() { GlobalUnlock(handle); } } locked{data};
    auto read = input_events::clipboard_text(chars, size / sizeof(wchar_t));
    job.text = std::move(read.text);
    job.has_text = true;
    job.length = read.length;
    job.truncated = read.truncated;
}
void clipboard_work(ClipboardJob& job) noexcept {
    try {
        // A new thread starts on the process's startup desktop; the clipboard window belongs on WinSta0\Default.
        if (!SetThreadDesktop(agent_desktop)) { job.error = "clipboard_thread_desktop"; job.code = GetLastError(); return; }
        // EmptyClipboard under a null owner makes SetClipboardData fail, so a message-only window owns the
        // clipboard for the call. The text stays after the window is gone (it is not delay-rendered).
        struct Window { HWND handle; ~Window() { if (handle) DestroyWindow(handle); } } window{
            CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr)};
        if (!window.handle) { job.error = "clipboard_window"; job.code = GetLastError(); return; }
        if (job.set) clipboard_write(job, window.handle);
        else clipboard_read(job);
    } catch (...) {
        job.error = "clipboard_worker_failed";  // a fixed literal: nothing allocates here
        job.code = 0;
    }
}
Json clipboard(const Json& request, bool set) {
    if (desktop_start_error) return failure("desktop_not_initialized", desktop_start_error);
    auto job = std::make_shared<ClipboardJob>();
    job->set = set;
    if (set) {
        if (!request.contains("text") || !request.at("text").is_string()) return failure("invalid_text", ERROR_INVALID_PARAMETER);
        const auto& raw = request.at("text").get_ref<const std::string&>();
        if (raw.empty() || raw.size() > 16384 || raw.find('\0') != std::string::npos) return failure("invalid_text", ERROR_INVALID_PARAMETER);
        try { job->text = wide(raw); } catch (const std::exception&) { return failure("invalid_text", ERROR_INVALID_PARAMETER); }
    }
    // On timeout the caller gives up unless the write already committed (then it waits once more for it).
    const auto waited = bounded_worker::run(clipboard_busy, [job] { clipboard_work(*job); }, clipboard_wait_ms,
                                            [job] { return job->stage.abandon(); });
    switch (waited) {
    case bounded_worker::Wait::busy:
        return failure("clipboard_in_progress", ERROR_BUSY);
    case bounded_worker::Wait::start_failed:
        return {{"ok", false}, {"error", "clipboard_thread"}, {"win32", 0}, {"win32_known", false}, {"task_completed", false}};
    case bounded_worker::Wait::timed_out:
    case bounded_worker::Wait::wait_failed: {
        // Unknown how it ends. A read reports nothing more. A write that had not committed may still empty the
        // clipboard when the other program answers, but no longer puts this text there; one that had committed
        // and still did not finish in the second wait may yet put it there.
        const bool gave_up = job->stage.given_up() || job->stage.abandon();
        auto out = failure(waited == bounded_worker::Wait::timed_out ? "clipboard_owner_not_responding" : "clipboard_wait",
                           waited == bounded_worker::Wait::timed_out ? WAIT_TIMEOUT : GetLastError());
        out["outcome_unknown"] = true;
        if (set) {
            out["may_clear_later"] = true;
            out["may_write_later"] = !gave_up;
        }
        return out;
    }
    case bounded_worker::Wait::done:
        break;
    }
    if (job->error) {
        auto out = failure(job->error, job->code);
        if (job->cleared) out["cleared"] = true;  // the old content is gone
        return out;
    }
    if (set) return {{"ok", true}, {"chars", job->text.size()}, {"task_completed", false}};
    if (!job->has_text) return {{"ok", true}, {"has_text", false}, {"text", nullptr}, {"task_completed", false}};
    return {{"ok", true}, {"has_text", true}, {"text", utf8(job->text)}, {"chars", job->length},
            {"truncated", job->truncated}, {"task_completed", false}};
}
// A program's start (run): on a worker with a bounded reply (run_start.hpp); info reports the last start.
run_start::Outcome create_program(std::wstring& line) {
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.lpDesktop = const_cast<wchar_t*>(L"winsta0\\default");
    PROCESS_INFORMATION process{};
    // CREATE_NEW_CONSOLE: a console program (cmd.exe, powershell.exe) gets a window of its own on the VM's desktop.
    // Without it, it shares this agent's console, which has no window (lab 2026-11-06: cmd.exe ran, no window). A
    // window program is not affected.
    if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, nullptr, &startup, &process)) {
        const DWORD error = GetLastError();
        return {0, error ? error : static_cast<DWORD>(ERROR_GEN_FAILURE)};
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return {process.dwProcessId, 0};
}
run_start::Starter program_starter(create_program, 2000);
// The logged-on shell of this agent's session: an explorer.exe in the same session. The hidden
// logon (workspace viewer --console --hidden) waits for it before it lets the RDP client go, so the
// session that moves to the console is a finished desktop, not one still signing in.
Json shell_running() {
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snapshot || snapshot.get() == INVALID_HANDLE_VALUE) return Json{{"query_error", GetLastError()}};
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(snapshot.get(), &entry); more; more = Process32NextW(snapshot.get(), &entry)) {
        DWORD session{};
        if (_wcsicmp(entry.szExeFile, L"explorer.exe") == 0 && ProcessIdToSessionId(entry.th32ProcessID, &session) &&
            session == agent_session) return Json(true);
    }
    return Json(false);
}
// Whether the User OOBE Health Monitor task is registered, read from where Task Scheduler keeps it
// (its XML under System32\Tasks and its TaskCache\Tree key) instead of calling the synchronous
// Task Scheduler service from a control request. Diagnostic only: qualify's desktop hold reads it
// to see whether a build registers the task after the logon (I-67 restart, D-20261102-03).
Json oobe_monitor_task() {
    namespace monitor = dbi::guest::workspace::oobe_monitor;
    Json out = Json::object();
    wchar_t system[MAX_PATH + 1]{};
    const auto chars = GetSystemDirectoryW(system, MAX_PATH + 1);
    if (chars == 0 || chars > MAX_PATH) {
        out["file"] = Json{{"error", GetLastError()}};
    } else {
        const auto path = std::wstring(system, chars) + L"\\Tasks\\" + monitor::task_name;
        const auto attributes = GetFileAttributesW(path.c_str());
        const auto error = attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
        out["file"] = attributes != INVALID_FILE_ATTRIBUTES ? Json(true)
            : (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) ? Json(false) : Json{{"error", error}};
    }
    const auto tree = std::wstring(LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion\Schedule\TaskCache\Tree\)") + monitor::task_name;
    HKEY key{};
    const auto opened = RegOpenKeyExW(HKEY_LOCAL_MACHINE, tree.c_str(), 0, KEY_READ, &key);
    if (opened == ERROR_SUCCESS) RegCloseKey(key);
    out["registry"] = opened == ERROR_SUCCESS ? Json(true)
        : opened == ERROR_FILE_NOT_FOUND ? Json(false) : Json{{"error", static_cast<DWORD>(opened)}};
    return out;
}
// The viewer preparation of this boot (viewer image marker, its listener and User OOBE results, the OOBE
// monitor, ViewerReady): null when done, else the failure reply. A pending monitor is activated here - only
// an explicit viewer_credential or console_logon request does that. Both logon paths need it: the first
// logon of the console account must not meet the User OOBE (I-67).
// accept_unverified_part: the caller's word that it takes a Windows part the monitor helper has no analyzed row
// for (D-20261129-01). The helper lets such a guest pass when no monitor task is registered, because nothing is
// there to complete - but "no task" was looked up under the analyzed DLLs' task name, so by itself it shows
// little. The desktop then comes only for a caller that sees for itself that the guest stays up (qualify's long
// hold) or has seen it on this PC (the launcher's record of that hold); every other caller is refused as before
// the helper learnt to pass (1306).
Json viewer_unprepared(bool accept_unverified_part = false) {
    DWORD marker{}, bytes = sizeof(marker);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\DBI\WorkspaceRuntime)", L"ViewerListener", RRF_RT_REG_DWORD,
                     nullptr, &marker, &bytes) != ERROR_SUCCESS || marker != viewer::contract)
        return failure("viewer_not_enabled", ERROR_NOT_SUPPORTED);
    DWORD results[3]{};
    size_t result_index{};
    for (const auto* name : {L"ViewerListenerResult", L"ViewerUserOobeResult", L"ViewerOobeMonitorResult"}) {
        DWORD result{}, result_bytes = sizeof(result);
        const auto read = RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\DBI\WorkspaceRuntime)", name,
                                      RRF_RT_REG_DWORD, nullptr, &result, &result_bytes);
        if (read != ERROR_SUCCESS) return failure("viewer_initialization_query", static_cast<DWORD>(read));
        results[result_index++] = result;
    }
    for (size_t i = 0; i < 2; ++i)
        if (results[i] != ERROR_SUCCESS) return failure("viewer_initialization_failed", results[i]);
    if (results[2] == ERROR_IO_PENDING) {
        // Only an explicit viewer request activates the service's owned helper.
        // Image specialization and read-only info never delete the monitor task.
        Handle activation(OpenEventW(EVENT_MODIFY_STATE, FALSE, viewer::activation_event_name));
        if (!activation || !SetEvent(activation.get())) return failure("viewer_activation_failed");
        return failure("viewer_initialization_pending", ERROR_IO_PENDING);
    }
    if (results[2] != ERROR_SUCCESS) return failure("viewer_initialization_failed", results[2]);
    // A persistent result alone is insufficient; Ready belongs to this live
    // service and is committed before its successful monitor result is published.
    DWORD ready{}, ready_bytes = sizeof(ready);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\DBI\WorkspaceRuntime\ThisBoot)", L"ViewerReady",
                     RRF_RT_REG_DWORD, nullptr, &ready, &ready_bytes) != ERROR_SUCCESS)
        return failure("viewer_initialization_unconfirmed", ERROR_NOT_READY);
    if (!viewer::prepared(ready == viewer::contract, results[0], results[1], results[2])) {
        for (const auto result : results)
            if (result != ERROR_SUCCESS) return failure("viewer_initialization_failed", result);
        return failure("viewer_initialization_unconfirmed", ERROR_NOT_READY);
    }
    // Only an explicit 1 from this boot's helper counts as analyzed: an absent or unreadable value does not.
    DWORD analyzed{}, analyzed_bytes = sizeof(analyzed);
    const auto analyzed_read = RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\DBI\WorkspaceRuntime)", L"ViewerOobeMonitorAnalyzed",
                                            RRF_RT_REG_DWORD, nullptr, &analyzed, &analyzed_bytes);
    if (!dbi::guest::workspace::oobe_monitor::part_accepted(analyzed_read == ERROR_SUCCESS, analyzed, accept_unverified_part))
        return failure("viewer_part_unverified", ERROR_REVISION_MISMATCH);
    return Json();
}
// The optional accept_unverified_part of a console_logon request: a boolean, or refused.
bool accepts_unverified_part(const Json& request, bool& accept) {
    accept = false;
    if (!request.contains("accept_unverified_part")) return true;
    if (!request.at("accept_unverified_part").is_boolean()) return false;
    accept = request.at("accept_unverified_part").get<bool>();
    return true;
}
// Programs whose output and exit code the host reads back, and copies through a folder the host shared
// (guest_jobs.hpp). The share end of a copy is built from the share id, like a mount's link target.
jobs::Table agent_jobs(
    [](const std::string& id) { return dbi::agent::mount::valid_share_id(id) ? dbi::agent::mount::share_path(id) : std::wstring(); },
    [](const std::wstring& leaf) { return dbi::agent::mount::valid_file(leaf); }, L"winsta0\\default");
Json execute(const Json& request) {
    if (!request.is_object()) throw std::runtime_error("object_required");
    const auto command = request.at("cmd").get<std::string>();
    const auto [screen, epoch] = current_screen();
    if (command == "display") {
        // The cheap read the host brackets a screen capture with (GuestControl --capture), and the
        // protocol probe before a click carrying a freshness field.
        auto reply = display::describe(epoch, screen.geometry());
        reply["ok"] = screen.valid();
        reply["session"] = agent_session;
        reply["task_completed"] = false;
        if (!screen.valid()) reply["error"] = "screen_geometry_unavailable";
        return reply;
    }
    if (command == "info") {
        const auto desktop = diagnostics::observe_desktops();
        const bool capturing = window_capture_busy.load();  // read once: both fields describe one state
        // WorkspaceSession's utility-account password rotation (D-20261028-02). null only when
        // the value is absent; any other read failure is reported, not folded into absence.
        const auto runtime_dword = [](const wchar_t* name) -> Json {
            DWORD value{}, bytes = sizeof(value);
            const auto read = RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\DBI\WorkspaceRuntime)", name,
                                           RRF_RT_REG_DWORD, nullptr, &value, &bytes);
            if (read == ERROR_SUCCESS) return Json(value);
            if (read == ERROR_FILE_NOT_FOUND) return Json(nullptr);
            return Json{{"read_error", static_cast<DWORD>(read)}};
        };
        // DbiBoot's payload hand-off (src/guest/DbiBoot), same absence/error rule.
        const auto runtime_text = [](const wchar_t* name) -> Json {
            wchar_t text[128]{};
            DWORD bytes = sizeof(text);
            const auto read = RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\DBI\WorkspaceRuntime)", name,
                                           RRF_RT_REG_SZ, nullptr, text, &bytes);
            if (read == ERROR_SUCCESS) return Json(utf8(std::wstring(text)));
            if (read == ERROR_FILE_NOT_FOUND) return Json(nullptr);
            return Json{{"read_error", static_cast<DWORD>(read)}};
        };
        // protocol 3 (display_epoch.hpp): display epoch ("display", epoch on screen input, frame size on
        // window_click) and the protocol-3 input (click count, scroll, drag, keys, clipboard).
        // uptime_ms with pid tells the host the guest has not restarted between two reads.
        return {{"ok", true}, {"agent", "WorkspaceAgent"}, {"protocol", display::protocol}, {"session", agent_session},
                {"pid", GetCurrentProcessId()}, {"uptime_ms", GetTickCount64()}, {"width", screen.width}, {"height", screen.height},
                {"left", screen.left}, {"top", screen.top}, {"current_display_epoch", epoch},
                {"desktop_initialized", desktop_start_error == ERROR_SUCCESS},
                {"desktop_start_error", desktop_start_error},
                {"switch_desktop_error", switch_desktop_error},
                {"journal_playback_error", journal_playback_error},
                {"input_desktop", diagnostics::assess(desktop).allowed},
                {"shell_running", shell_running()},
                {"window_automation_available", desktop_start_error == ERROR_SUCCESS &&
                                                diagnostics::assess_window_path(desktop).allowed},
                // An overrunning PrintWindow worker refuses further window captures until it returns.
                {"window_capture_in_progress", capturing},
                {"clipboard_in_progress", clipboard_busy.load()},  // a clipboard worker still waits on another program
                {"last_run", program_starter.last()},              // the last run: pending, or its pid or error
                {"runs", program_starter.runs()},                  // the last 8 runs by run_id (match with this pid)
                {"pending_releases", pending_releases.size()},     // keys/buttons left down that could not be released yet
                {"held_keys", held_keys},                          // virtual keys the control channel holds down
                {"network", {{"relay", egress_relay.running()}, {"retrying", egress_relay.retrying()}, {"port", dbi::egress::kGuestProxyPort},
                             {"start_error", egress_relay.last_error()}, {"settings_complete", egress_settings.value("complete", false)},
                             {"accepted", egress_relay.accepted()}, {"active", egress_relay.active()},
                             {"host_unreachable", egress_relay.host_unreachable()}, {"over_limit", egress_relay.over_limit()}}},
                {"first_logon_prep", first_logon_prep},  // the app store entries taken off before the first logon
                {"restore_signal", restore_signal_report},
                {"console_logon_recovery", console_logon_recovery},  // an autologon left armed by a previous agent, undone at start
                {"console_logon_in_progress", console_logon_running()},  // a console_logon worker is running  // the container restore switch cleared, its WNF state published
                {"background_released", background_flushed.sent},  // releases sent between requests, not yet reported
                {"window_capture_elapsed_ms", capturing
                    ? Json(GetTickCount64() - window_capture_started.load()) : Json(nullptr)},
                // A viewer_logoff worker that never returned (blocked WTS call) is visible here.
                {"viewer_logoff_in_progress", viewer_logoff_pending()},
                // A console detach whose WTS call never returned keeps console credentials refused.
                {"viewer_detach_in_progress", viewer_detach_worker.valid() &&
                    viewer_detach_worker.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready},
                {"viewer_logoff_elapsed_ms", viewer_logoff_pending() ? Json(GetTickCount64() - viewer_logoff_started) : Json(nullptr)},
                {"desktop_observation", diagnostics::serialize(desktop)},
                {"session_observation", diagnostics::observe_session()},
                {"setup_observation", diagnostics::observe_setup()},
                {"boot", {{"result", runtime_dword(L"BootResult")}, {"step", runtime_text(L"BootStep")},
                          {"manifest_sha256", runtime_text(L"BootManifestSha256")},
                          {"viewer_prepared", runtime_dword(L"BootViewerPrepared")}}},
                // Viewer preparation as WorkspaceSession recorded it (listener, user OOBE switch,
                // OOBE-monitor completion with its failing step), so a refused viewer is explained.
                {"viewer_preparation", {{"listener", runtime_dword(L"ViewerListenerResult")},
                                        {"listener_action", runtime_text(L"ViewerListenerAction")},
                                        {"listeners", runtime_dword(L"ViewerListenerListeners")},
                                        {"user_oobe", runtime_dword(L"ViewerUserOobeResult")},
                                        {"monitor", runtime_dword(L"ViewerOobeMonitorResult")},
                                        {"monitor_step", runtime_text(L"ViewerOobeMonitorStep")},
                                        {"monitor_detail", runtime_dword(L"ViewerOobeMonitorDetail")},
                                        // What the OOBE-monitor pin was checked against (D-20261102-03).
                                        {"monitor_build", runtime_text(L"ViewerOobeMonitorBuild")},
                                        {"monitor_ubr", runtime_dword(L"ViewerOobeMonitorUbr")},
                                        {"monitor_dll", runtime_text(L"ViewerOobeMonitorDll")},
                                        // 1: the guest has an analyzed row for that build family and DLL; 0: it has
                                        // none (qualify holds the desktop longer, D-20261129-01); null: not checked yet.
                                        {"monitor_analyzed", runtime_dword(L"ViewerOobeMonitorAnalyzed")},
                                        {"monitor_task", oobe_monitor_task()}}},
                {"utility_account", {{"rotation", runtime_dword(L"UtilityAccountRotation")},
                                     {"session", runtime_dword(L"UtilityAccountSession")},
                                     {"query_error", runtime_dword(L"UtilityAccountQueryError")},
                                     {"start_tick", runtime_dword(L"UtilityAccountStartTick")},
                                     {"decision_tick", runtime_dword(L"UtilityAccountDecisionTick")},
                                     {"now_tick", static_cast<DWORD>(GetTickCount64() & 0xFFFFFFFF)},
                                     {"autologon_start", {{"admin", runtime_dword(L"UtilityAccountAutoAdminLogonStart")},
                                                          {"count", runtime_dword(L"UtilityAccountAutoLogonCountStart")}}},
                                     {"autologon_decided", {{"admin", runtime_dword(L"UtilityAccountAutoAdminLogonDecided")},
                                                            {"count", runtime_dword(L"UtilityAccountAutoLogonCountDecided")}}}}},
                // The last move of the agent into a console viewer's session: the session it
                // left and how many programs it had started there (ended with the move).
                {"agent_moved", {{"from_session", runtime_dword(L"AgentSessionMoved")},
                                 {"ended_programs", runtime_dword(L"AgentSessionMovedProcesses")}}},
                {"automation_ready", false}};
    }
    // Keep read-only diagnostics reachable after a desktop failure, without
    // acknowledging or executing GUI commands on an uninitialized desktop.
    if (command == "viewer_credential") {
        if (const auto error = viewer::stop_error()) return failure("viewer_service_unavailable", error);
        // "account":"console" re-keys the console account (the session the agent follows,
        // Windows Sandbox's way, D-20261029-01) instead of DbiViewer; nothing else is
        // accepted. Checked before anything below can activate the viewer monitor.
        bool console = false;
        if (request.contains("account")) {
            if (!request.at("account").is_string() || request.at("account").get<std::string>() != "console")
                return failure("viewer_account_unknown", ERROR_INVALID_PARAMETER);
            console = true;
        }
        // The console logon re-keys the console account and logs it on, and a viewer logon of any account would
        // be a second logon on this host's one slot: never alongside it.
        if (console_logon_running()) return failure("console_logon_in_progress", ERROR_BUSY);
        // One-time viewer account (I-45): only on viewer images (marker contract 3), and
        // independent of the desktop state - the viewer brings its own session. The reply
        // is the only place the password exists outside this process; the caller (host
        // broker over the control channel) hands it to WindowsSandboxClient and drops it.
        // No caller's word is taken here: a viewer credential on a Windows part without an analyzed row stays
        // refused (D-20261129-01 opens only the console logon, whose callers hold or have held the desktop).
        if (auto refused = viewer_unprepared(); !refused.is_null()) return refused;
        // The console marker is removed again on every way out that hands no credential out,
        // a thrown one included; keep() leaves it once the reply carries the password.
        struct Marker {
            HKEY key{};
            ~Marker() { (void)drop(); }
            void keep() { if (key) { RegCloseKey(key); key = nullptr; } }
            LSTATUS drop() {
                if (!key) return ERROR_SUCCESS;
                const auto removed = RegDeleteValueW(key, viewer_credential::console_issued_value);
                RegCloseKey(key);
                key = nullptr;
                return removed == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : removed;
            }
        } issued_marker;
        if (console) {
            // A detach still running from the previous window would re-key the account after
            // this issue; a finished one belongs to that window and is dropped here.
            if (viewer_detach_worker.valid()) {
                if (viewer_detach_worker.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
                    return failure("viewer_detach_in_progress", ERROR_BUSY);
                try { (void)viewer_detach_worker.get(); } catch (...) {}
            }
            // WorkspaceSession's deadline rotation must not replace the password between this
            // issue and the client's logon (utility_account::console_viewer_issued). Written
            // into the service's existing ThisBoot key only (never created here).
            const auto opened = RegOpenKeyExW(HKEY_LOCAL_MACHINE, viewer_credential::console_issued_key, 0, KEY_SET_VALUE, &issued_marker.key);
            if (opened != ERROR_SUCCESS) { issued_marker.key = nullptr; return failure("viewer_account_marker", static_cast<DWORD>(opened)); }
            const DWORD marker_value = 1;
            const auto marked = RegSetValueExW(issued_marker.key, viewer_credential::console_issued_value, 0, REG_DWORD,
                                               reinterpret_cast<const BYTE*>(&marker_value), sizeof(marker_value));
            if (marked != ERROR_SUCCESS) return failure("viewer_account_marker", static_cast<DWORD>(marked));
        }
        if (console) ++console_generation;  // the console account's password changes: an older console logon result is stale
        auto issued = viewer_account::issue(console);
        if (issued.error) {
            // A failed issue hands nothing out: the rotation keeps its say over the password.
            Json reply{{"ok", false}, {"error", std::string("viewer_account_") + issued.step}, {"win32", issued.error}};
            if (const auto dropped = issued_marker.drop()) reply["marker_drop_error"] = static_cast<DWORD>(dropped);
            return reply;
        }
        if (const auto error = viewer::stop_error()) {
            SecureZeroMemory(issued.password.data(), issued.password.size() * sizeof(wchar_t));
            return failure("viewer_service_unavailable", error);
        }
        Json reply{{"ok", true}, {"account", utf8(console ? viewer_credential::console_account : viewer_credential::account)}, {"domain", "."},
                   {"password", utf8(issued.password)}, {"created", issued.created}, {"task_completed", false}};
        SecureZeroMemory(issued.password.data(), issued.password.size() * sizeof(wchar_t));
        issued_marker.keep();  // handed out: the viewer steps own the password now
        return reply;
    }
    if (command == "console_logon") {
        // The logged-on desktop by the console account's own one-time autologon (console_logon.hpp,
        // D-20261105-03 (b)): no host viewer client, the password never leaves this VM. The host holds the
        // viewer slot for this workspace before asking (one logged-on desktop per host, I-156). The logon
        // takes seconds and the broker allows 7 s per command, so it runs on a worker that the host asks
        // again until it answers in_progress false.
        using namespace std::chrono_literals;
        // Every answer says whether an armed autologon marker is there now (the host reports an answer without it
        // as unknown, not as clean).
        const auto marked = [](Json reply) { reply["armed_marker_present"] = console_logon::armed_marker_present(); return reply; };
        bool accept_unverified_part = false;
        if (!accepts_unverified_part(request, accept_unverified_part)) return marked(failure("viewer_request_invalid", ERROR_INVALID_PARAMETER));
        console_logon::Outcome result;
        for (int round = 0;; ++round) {
            if (!console_logon_worker.valid()) {
                if (const auto error = viewer::stop_error()) return marked(failure("viewer_service_unavailable", error));
                const auto refused = viewer_unprepared(accept_unverified_part);
                // The part judgement is about STARTING a logon. A request refused for the part alone still goes to
                // the logon step, told to report only: it answers "already" for a desktop that is there (taken
                // earlier with the caller's word) and refuses (console_logon_part_unverified, 1306) without arming
                // anything otherwise. Whether a desktop is there is asked by that worker, not here: a session query
                // has no time limit and this thread also serves info, capture and input (native review 2026-11-29).
                const bool report_only = !refused.is_null() &&
                    dbi::guest::workspace::oobe_monitor::refusal_reports_only(refused.value("error", std::string()));
                if (!refused.is_null() && !report_only) return marked(refused);
                // Nothing else may touch the console account meanwhile (password, session).
                if (viewer_detach_worker.valid() && viewer_detach_worker.wait_for(0ms) != std::future_status::ready)
                    return marked(failure("viewer_detach_in_progress", ERROR_BUSY));
                if (viewer_logoff_pending()) return marked(failure("viewer_logoff_in_progress", ERROR_BUSY));
                if (console_logoff_busy()) return marked(failure("console_logoff_in_progress", ERROR_BUSY));
                try {
                    console_logon_worker = std::async(std::launch::async, [report_only] {
                        try {
                            auto outcome = console_logon::log_on(console_logon::default_timeout_ms, !report_only);
                            console_logon_unsettled_until.store(console_logon::unsettled_until(outcome, console_logon_unsettled_until.load()));
                            return outcome;
                        } catch (...) {
                            // How far it got is unknown: an autologon may have been armed and LogonUI ended.
                            console_logon_unsettled_until.store(GetTickCount64() + console_logon::unsettled_grace_ms);
                            throw;
                        }
                    });
                }
                catch (const std::exception&) { return marked(failure("console_logon_thread", ERROR_NOT_ENOUGH_MEMORY)); }
                console_logon_started = GetTickCount64();
                console_logon_generation = console_generation;
                console_logon_accepted = accept_unverified_part;
            }
            if (console_logon_worker.wait_for(2500ms) != std::future_status::ready)
                return marked({{"ok", true}, {"in_progress", true}, {"logged_on", false},
                               {"elapsed_ms", GetTickCount64() - console_logon_started}, {"task_completed", false}});
            try { result = console_logon_worker.get(); }  // the future is now empty: the next call starts a new worker
            catch (const std::exception&) { return marked(failure("console_logon_worker", ERROR_NOT_ENOUGH_MEMORY)); }
            // A result nobody collected in time (the host gave up on that request) says nothing about now:
            // asked again from the start. log_on itself answers at once when the account is already logged on.
            // So is a result of a worker that another kind of request started: one without the caller's word may
            // have run report-only, and its part_unverified is not this caller's answer.
            if (round == 0 && (GetTickCount64() - result.finished > console_logon_stale_ms ||
                               console_logon_generation != console_generation ||
                               console_logon_accepted != accept_unverified_part)) continue;
            break;
        }
        // An armed marker still there (an earlier attempt or this one could not undo everything) is a cleanup
        // that is not done, whatever this answer is.
        const bool armed_left = console_logon::armed_marker_present();
        Json reply{{"ok", result.error == ERROR_SUCCESS && result.cleanup.empty() && !armed_left}, {"in_progress", false},
                   {"logged_on", result.logged_on}, {"already", result.already}, {"issued", result.issued},
                   {"released_safe", result.released_safe && !armed_left}, {"armed_marker_present", armed_left},
                   {"session", result.session}, {"waited_ms", result.waited_ms}, {"logonui_ended", result.logonui_ended},
                   {"shell_running", result.shell_running}, {"shell_waited_ms", result.shell_waited_ms},
                   {"input_desktop_default", result.input_default < 0 ? Json() : Json(result.input_default == 1)},
                   {"elapsed_ms", GetTickCount64() - console_logon_started}, {"task_completed", false}};
        if (result.error) { reply["error"] = std::string("console_logon_") + result.step; reply["win32"] = result.error; }
        if (result.input_error) reply["input_desktop_win32"] = result.input_error;
        if (result.logonui_mismatch) {
            // A LogonUI.exe that is not System32's was left alone: its path tells a path-format difference apart.
            reply["logonui_mismatch"] = result.logonui_mismatch;
            reply["logonui_path"] = utf8(result.logonui_path);
        }
        if (!result.cleanup.empty() || armed_left) {
            // Every step that could not be undone (the autologon or a valid password may be left armed).
            Json steps = Json::array();
            for (const auto& [step, error] : result.cleanup) steps.push_back({{"step", step}, {"win32", error}});
            reply["cleanup_incomplete"] = true;
            reply["cleanup_failures"] = steps;
            if (!result.error) {
                reply["error"] = "console_logon_cleanup_incomplete";
                reply["win32"] = result.cleanup.empty() ? static_cast<DWORD>(ERROR_INVALID_STATE) : result.cleanup.front().second;
            }
        }
        return reply;
    }
    if (command == "viewer_logoff") {
        // Viewer session release (D-20261024-01, I-55): the host asks for this when its
        // viewer window closes, because a logged-on viewer session on this VM keeps every
        // other VM on the same host from logging its viewer on. Only the viewer account's
        // sessions are logged off; the automation session (this one) is never a candidate.
        // The WTS calls may block on the session manager (diagnostics.hpp excludes them
        // from the control path for that reason), so they run on a worker: one in flight
        // at most, and a reply within the broker's 7 s command budget either way. The
        // host repeats the request until `gone`.
        // Budget: the broker allows 7 s per command including GuestControl's accept (3 s);
        // 2.5 s here keeps a slow accept from turning a pending logoff into a timeout.
        using namespace std::chrono_literals;
        if (!viewer_logoff_worker.valid()) {
            try { viewer_logoff_worker = std::async(std::launch::async, [] { return viewer_session::logoff(agent_session); }); }
            catch (const std::exception&) { return failure("viewer_session_thread", ERROR_NOT_ENOUGH_MEMORY); }
            viewer_logoff_started = GetTickCount64();
        }
        if (viewer_logoff_worker.wait_for(2500ms) != std::future_status::ready)
            return {{"ok", true}, {"in_progress", true}, {"gone", false}, {"logged_off", 0}, {"ended", 0}, {"end_failed", 0},
                    {"unresolved", 0}, {"sessions", Json::array()}, {"waited_ms", 0},
                    {"elapsed_ms", GetTickCount64() - viewer_logoff_started}, {"task_completed", false}};
        viewer_session::Outcome result;
        try { result = viewer_logoff_worker.get(); }  // the future is now empty: the next call starts a new worker
        catch (const std::exception&) { return failure("viewer_session_worker", ERROR_NOT_ENOUGH_MEMORY); }
        Json sessions = Json::array();
        for (const auto& session : result.sessions)
            sessions.push_back({{"id", session.id}, {"state", session.state}, {"viewer", session.viewer},
                                {"logoff_error", session.logoff_error}});
        Json reply{{"ok", result.error == ERROR_SUCCESS}, {"in_progress", false}, {"sessions", sessions},
                   {"logged_off", result.logged_off}, {"ended", result.ended}, {"end_failed", result.end_failed},
                   {"unresolved", result.unresolved}, {"gone", result.gone}, {"waited_ms", result.waited_ms},
                   {"elapsed_ms", GetTickCount64() - viewer_logoff_started}, {"task_completed", false}};
        if (result.end_error) { reply["end_error"] = std::string("viewer_end_") + result.end_step; reply["end_win32"] = result.end_error; }
        if (result.error) { reply["error"] = std::string("viewer_session_") + result.step; reply["win32"] = result.error; }
        return reply;
    }
    if (command == "viewer_detach") {
        if (console_logon_running()) return failure("console_logon_in_progress", ERROR_BUSY);
        // Console viewer closed (D-20261029-01): keep the console account's session as the
        // automation desktop, put it back on the console terminal while one exists, and
        // replace the password the viewer used (viewer_account::detach_console). Same worker
        // rule as viewer_logoff: the WTS calls never hold the control channel past 2.5 s.
        using namespace std::chrono_literals;
        if (!viewer_detach_worker.valid()) {
            ++console_generation;  // the console session moves and the account is re-keyed
            try { viewer_detach_worker = std::async(std::launch::async, [] { return viewer_account::detach_console(agent_session); }); }
            catch (const std::exception&) { return failure("viewer_detach_thread", ERROR_NOT_ENOUGH_MEMORY); }
        }
        if (viewer_detach_worker.wait_for(2500ms) != std::future_status::ready)
            return {{"ok", true}, {"in_progress", true}, {"task_completed", false}};
        viewer_account::Detach result;
        try { result = viewer_detach_worker.get(); }
        catch (const std::exception&) { return failure("viewer_detach_worker", ERROR_NOT_ENOUGH_MEMORY); }
        // relocating: this agent still sits on the console terminal the session would take;
        // WorkspaceSession moves it within seconds and the host asks again.
        return {{"ok", !result.query_error && !result.attach_error && !result.rekey_error}, {"in_progress", result.relocating},
                {"relocating", result.relocating}, {"session", result.session}, {"console_session", result.console},
                {"attach_requested", result.attach_requested}, {"console_attached", result.attached},
                {"attach_error", result.attach_error}, {"query_error", result.query_error}, {"rekey_error", result.rekey_error},
                {"task_completed", false}};
    }
    if (command == "console_logoff") {
        if (console_logon_running()) return failure("console_logon_in_progress", ERROR_BUSY);
        // The logged-on desktop handed to another VM (D-20261104-04, console_logoff.hpp): the console
        // account's session is logged off, usually the one this agent runs in, so the logoff runs on a
        // worker a moment after this reply. The lookup is a WTS call (same worker rule as viewer_detach).
        // The host asks again until `gone`.
        using namespace std::chrono_literals;
        if (!console_state_worker.valid()) {
            // The lookup and, with no console account session, the two looks at whether the console settled.
            try { console_state_worker = std::async(std::launch::async, [] { return console_logon::settle_console(); }); }
            catch (const std::exception&) { return failure("console_logoff_thread", ERROR_NOT_ENOUGH_MEMORY); }
            console_state_started = GetTickCount64();
        }
        if (console_state_worker.wait_for(2500ms) != std::future_status::ready)
            return {{"ok", true}, {"in_progress", true}, {"gone", false}, {"task_completed", false}};
        console_logon::Settle looked;
        try { looked = console_state_worker.get(); }
        catch (const std::exception&) { return failure("console_logoff_worker", ERROR_NOT_ENOUGH_MEMORY); }
        const auto& state = looked.state;
        const auto now = GetTickCount64();
        // A lookup that outlived an earlier request is too old to decide on: the next request looks again.
        if (now - console_state_started > 5000)
            return {{"ok", true}, {"in_progress", true}, {"gone", false}, {"stale_lookup", true}, {"task_completed", false}};
        bool ask = false;
        const auto unsettled_ms = console_logon::unsettled_left(console_logon_unsettled_until.load(), now);
        auto reply = console_logoff::answer(state, console_logoff_last.get(), now, agent_session, ask, looked.settled, unsettled_ms);
        if (reply.value("settling", false)) {
            // Why not settled: both looks (a LogonUI.exe outside System32 shows here with its path).
            const auto looked_json = [](const console_logon::ConsoleCheck& check) {
                Json out{{"ok", check.ok}, {"account_session", check.account_session}, {"idle_logon_screen", check.idle_logon_screen},
                         {"no_console", check.no_console}};
                if (check.logonui_mismatch) { out["logonui_mismatch"] = check.logonui_mismatch; out["logonui_path"] = utf8(check.logonui_path); }
                return out;
            };
            reply["looks"] = Json::array({looked_json(looked.first), looked_json(looked.second)});
        }
        if (ask) {
            auto attempt = std::make_shared<console_logoff::Attempt>();
            attempt->session = state.session;
            ++console_generation;  // the console account's session is being logged off
            attempt->at = now;
            try {
                std::thread([attempt] {
                    Sleep(700);  // the reply is on its way to the host before this session (maybe this agent's) ends
                    attempt->outcome = console_logoff::end(attempt->session);
                    attempt->done.store(true, std::memory_order_release);
                }).detach();
            } catch (const std::exception&) { return failure("console_logoff_thread", ERROR_NOT_ENOUGH_MEMORY); }
            console_logoff_last = std::move(attempt);
        }
        return reply;
    }
    if (command == "mount") {
        // A folder the host shared (workspace share) as C:\Users\Public\Desktop\<name>. The host checked that the
        // share belongs to this workspace and is attached; the link target is built from the id here.
        const auto share = bounded_text(request, "share", 36);
        const auto name = wide(bounded_text(request, "name", 256));
        const auto file = request.contains("file") ? wide(bounded_text(request, "file", 256)) : std::wstring();
        if (!dbi::agent::mount::valid_share_id(share) || !dbi::agent::mount::valid_name(name) ||
            (request.contains("file") && !dbi::agent::mount::valid_file(file)))
            return failure("invalid_mount", ERROR_INVALID_PARAMETER);
        auto result = dbi::agent::mount::link(share, name, file);
        result["task_completed"] = false;
        return result;
    }
    if (command == "network") {
        // Idempotent: the relay starts once (or keeps trying while the port is taken); the settings are written
        // again (a program may have changed them). The host decides every connection; this only gives programs
        // a way to reach it. The marker comes first: a restarted agent (session move) starts the relay by itself.
        const DWORD on = 1;
        const LSTATUS marker = RegSetKeyValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\DBI\WorkspaceRuntime)", L"NetworkRelay", REG_DWORD, &on, sizeof(on));
        egress_relay.ensure(dbi::egress::kGuestProxyPort);
        egress_settings = apply_proxy_settings();
        const bool complete = egress_settings.value("complete", false);
        // ok: the relay runs or keeps trying to; the settings are reported apart (a failed step is a warning for
        // the caller, not a failed request).
        return {{"ok", egress_relay.running() || egress_relay.retrying()}, {"relay", egress_relay.running()}, {"retrying", egress_relay.retrying()},
                {"port", dbi::egress::kGuestProxyPort}, {"start_error", egress_relay.last_error()},
                {"settings_complete", complete}, {"settings_failed", egress_settings.value("failed", Json::array())},
                {"settings", egress_settings}, {"restart_marker_win32", marker}, {"task_completed", false}};
    }
    // Not GUI commands: a program read back through pipes and a copy do not need this agent's desktop.
    if (command == "exec_start" || command == "copy_start" || command == "job_status" || command == "job_kill" || command == "job_release")
        return agent_jobs.handle(command, request);
    if (desktop_start_error) return failure("desktop_not_initialized", desktop_start_error);
    if (command == "run") {
        auto line = wide(bounded_text(request, "exe", 8192));
        if (line.empty()) throw std::runtime_error("empty_command");
        return program_starter.run(std::move(line));
    }
    if (command == "win") {
        struct WindowList { Json values = Json::array(); bool failed{}, truncated{}; } list;
        const BOOL enumerated = EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
            auto& state = *reinterpret_cast<WindowList*>(parameter);
            if (state.values.size() >= 128) { state.truncated = true; return FALSE; }
            if (!IsWindowVisible(window)) return TRUE;
            wchar_t title[1024]{}, class_name[256]{};
            GetWindowTextW(window, title, 1024);
            GetClassNameW(window, class_name, 256);
            DWORD pid{};
            GetWindowThreadProcessId(window, &pid);
            RECT bounds{};
            GetWindowRect(window, &bounds);
            try { state.values.push_back({{"hwnd", reinterpret_cast<uintptr_t>(window)}, {"pid", pid},
                {"title", utf8(title)}, {"class", utf8(class_name)},
                {"left", bounds.left}, {"top", bounds.top}, {"right", bounds.right}, {"bottom", bounds.bottom}}); }
            catch (...) { state.failed = true; return FALSE; }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&list));
        return {{"ok", !list.failed && (enumerated || list.truncated)},
                {"windows", list.values}, {"truncated", list.truncated}};
    }
    if (command == "window_click" || command == "window_type" || command == "window_key")
        return window_input(command, request);
    // Protocol 3: drag (several SendInput steps), the VM's clipboard.
    if (command == "drag") return drag_input(request, screen, epoch);
    if (command == "clipboard_set") return clipboard(request, true);
    if (command == "clipboard_get") return clipboard(request, false);
    std::vector<INPUT> events;
    if (command == "type") {
        const auto text = wide(bounded_text(request, "text", 16384));
        for (const auto character : text) {
            INPUT down{};
            down.type = INPUT_KEYBOARD;
            down.ki.wScan = character;
            down.ki.dwFlags = KEYEVENTF_UNICODE;
            events.push_back(down);
            down.ki.dwFlags |= KEYEVENTF_KEYUP;
            events.push_back(down);
        }
    } else if (command == "key") {
        const auto key = integer_field(request, "vk", 1, 254);
        if (!key || !request.contains("down") || !request.at("down").is_boolean()) return failure("invalid_key", ERROR_INVALID_PARAMETER);
        const bool down = request.at("down").get<bool>();
        // A single L press while a Windows key is down is the Win+L chord (input_events::locks_session).
        if (down && *key == 'L' && windows_key_held()) return windows_key_refusal();
        INPUT event{};
        event.type = INPUT_KEYBOARD;
        event.ki.wVk = static_cast<WORD>(*key);
        event.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
        events.push_back(event);
    } else if (command == "keys") {
        // Protocol 3: a chord (all keys down in order, then up in reverse) in one SendInput call.
        const auto list = request.find("vks");
        if (list == request.end() || !list->is_array() || list->empty() || list->size() > input_events::max_chord)
            return failure("invalid_chord", ERROR_INVALID_PARAMETER);
        std::vector<int> keys;
        for (const auto& item : *list) {
            if (!item.is_number_integer()) return failure("invalid_chord", ERROR_INVALID_PARAMETER);
            const bool in_range = item.is_number_unsigned() ? item.get<uint64_t>() <= 255 : (item.get<int64_t>() >= 0 && item.get<int64_t>() <= 255);
            keys.push_back(in_range ? static_cast<int>(item.get<int64_t>()) : -1);  // -1: chord_refusal says invalid_key
        }
        if (auto refusal = input_events::chord_refusal(keys)) return failure(refusal->c_str(), ERROR_INVALID_PARAMETER);
        if (std::find(keys.begin(), keys.end(), 'L') != keys.end() && windows_key_held()) return windows_key_refusal();
        events = input_events::chord(keys, [](int vk) { return static_cast<WORD>(MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC_EX)); });
    } else if (command == "move" || command == "click" || command == "scroll") {
        // Coordinates computed on a frame of another screen geometry are refused, never rescaled:
        // the window under them may have moved with the change (P2-GUI-05).
        if (auto refusal = display::screen_input_refusal(request, epoch, screen.geometry())) return *refusal;
        if (!screen.valid()) return failure("screen_geometry_unavailable", ERROR_INVALID_DATA);
        int x{}, y{};
        if (!screen_point(request, "x", "y", screen, x, y)) return failure("coordinates_out_of_range", ERROR_INVALID_PARAMETER);
        const input_events::Screen extent{screen.width, screen.height};
        if (command == "move") {
            events.push_back(input_events::move_to(x, y, extent));
        } else if (command == "click") {
            if (request.contains("button") && !request.at("button").is_string()) return failure("invalid_button", ERROR_INVALID_PARAMETER);
            const auto button = input_events::button_named(request.value("button", std::string("left")));
            if (!button || *button == input_events::Button::middle) return failure("invalid_button", ERROR_INVALID_PARAMETER);
            // Protocol 3: count 2 is a double click.
            const auto count = request.contains("count") ? integer_field(request, "count", 1, input_events::max_clicks) : std::optional<int>(1);
            if (!count) return failure("invalid_count", ERROR_INVALID_PARAMETER);
            events = input_events::clicks(x, y, extent, *button, *count);
        } else {
            // Protocol 3: wheel detents, positive away from the user (up) or to the right when horizontal.
            const auto notches = integer_field(request, "delta", -input_events::max_notches, input_events::max_notches);
            if (!notches || !*notches || (request.contains("horizontal") && !request.at("horizontal").is_boolean()))
                return failure("invalid_scroll", ERROR_INVALID_PARAMETER);
            events = input_events::wheel(x, y, extent, *notches, request.value("horizontal", false));
        }
    } else return failure("unknown_command", ERROR_INVALID_PARAMETER);
    if (command != "move" && command != "click" && command != "scroll") return input(events);
    const auto checked = screen.geometry();
    auto result = input(events, &checked, epoch);
    // Which display the coordinates were applied to. Not an epoch to send: a client's epoch comes
    // from the capture it computed coordinates on.
    if (result.value("ok", false) == true) result["current_display_epoch"] = epoch;
    return result;
}
void serve(SOCKET socket) {
    std::string line;
    for (;;) {
        char character{};
        if (recv(socket, &character, 1, 0) != 1) return;
        if (character != '\n') {
            if (line.size() >= max_request) { reply_json(socket, failure("request_too_large", 0)); return; }
            line += character;
            continue;
        }
        try {
            auto request = Json::parse(line, [](int depth, Json::parse_event_t, Json&) {
                if (depth > 16) throw std::runtime_error("request_too_deep");
                return true;
            });
            const auto command = request.value("cmd", std::string());
            if (command == "capture" || command == "window_capture") {
                const auto png = command == "capture" ? screenshot() : window_screenshot(request);
                if (!reply(socket, png.data(), png.size())) return;
            } else if (!reply_json(socket, execute(request))) return;
        } catch (const CaptureError& error) {
            // Fixed operation names and numeric native codes, never request text.
            if (!reply_json(socket, {{"ok", false}, {"error", error.what()},
                    {"native_code", error.native_code_known ? Json(error.native_code) : Json(nullptr)},
                    {"native_code_known", error.native_code_known}, {"task_completed", false}})) return;
        } catch (const std::exception& error) {
            // Parser messages can contain submitted text; never echo them. No Windows error goes with it:
            // whatever GetLastError holds here belongs to some earlier call.
            (void)error;
            if (!reply_json(socket, {{"ok", false}, {"error", "request_or_operation_failed"}, {"win32", 0},
                                     {"win32_known", false}, {"task_completed", false}})) return;
        }
        line.clear();
    }
}
}
int wmain(int argc, wchar_t** argv) {
    if (argc != 2 || std::wstring(argv[1]) != L"--workspace-agent" || !enabled_image() ||
        !ProcessIdToSessionId(GetCurrentProcessId(), &agent_session) || !agent_session) return 2;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com)) return 1;
    struct Com { ~Com() { CoUninitialize(); } } com_guard;
    // Before anything can log on, first the step that releases what already waits: out-of-process activations must
    // not wait for a snapshot restore that never comes (restore_signal.hpp; the services already waiting are woken by
    // the publish). Then app readiness must not hold the first logon's shell (first_logon.hpp).
    try { restore_signal_report = dbi::agent::restore_signal::release(); }
    catch (...) { restore_signal_report = {{"complete", false}, {"error", "exception"}}; }
    try { first_logon_prep = dbi::agent::first_logon::prepare(); }
    catch (...) { first_logon_prep = {{"complete", false}, {"error", "exception"}}; }
    // An autologon a previous agent armed and never disarmed (console_logon.hpp) is undone before any request.
    try {
        const auto recovery = dbi::guest::workspace::console_logon::recover();
        // A marker left means a logon may have been under way when the previous agent ended: the grace starts now.
        if (recovery.armed)
            console_logon_unsettled_until.store(GetTickCount64() + dbi::guest::workspace::console_logon::unsettled_grace_ms);
        console_logon_recovery = {{"armed", recovery.armed}, {"recovered", recovery.recovered}, {"win32", recovery.error}};
        if (!recovery.undo.cleanup.empty()) {
            nlohmann::json steps = nlohmann::json::array();
            for (const auto& [step, error] : recovery.undo.cleanup) steps.push_back({{"step", step}, {"win32", error}});
            console_logon_recovery["cleanup_failures"] = steps;
        }
    } catch (...) {
        console_logon_recovery = {{"armed", true}, {"recovered", false}, {"error", "exception"}};
        console_logon_unsettled_until.store(GetTickCount64() + dbi::guest::workspace::console_logon::unsettled_grace_ms);
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // SendInput is refused (5) on a thread whose desktop handle lacks DESKTOP_JOURNALPLAYBACK: seen on
    // the logged-on console of a hidden logon (L1 2026-10-29) with the input desktop gate open.
    Desktop desktop{OpenDesktopW(L"Default", 0, FALSE,
        DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_SWITCHDESKTOP | DESKTOP_CREATEWINDOW | DESKTOP_JOURNALPLAYBACK)};
    if (!desktop.handle) {
        // Without journal playback the window path (PrintWindow, posted messages) still works; only
        // screen-mode SendInput needs it, so a refusal is reported instead of disabling the GUI path.
        journal_playback_error = GetLastError();
        desktop.handle = OpenDesktopW(L"Default", 0, FALSE,
            DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_SWITCHDESKTOP | DESKTOP_CREATEWINDOW);
    }
    if (!desktop.handle || !SetThreadDesktop(desktop.handle))
        desktop_start_error = GetLastError() ? GetLastError() : ERROR_NOT_READY;
    else {
        agent_desktop = desktop.handle;
        // Making Default the input desktop serves only the screen/SendInput path,
        // which re-checks the input desktop on every request; the window path does
        // not need it. Record the failure apart so it cannot disable both.
        if (!SwitchDesktop(desktop.handle))
            switch_desktop_error = GetLastError() ? GetLastError() : ERROR_NOT_READY;
    }
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 1;
    struct Winsock { ~Winsock() { WSACleanup(); } } winsock;
    // Network mode "proxy": an agent that restarts (it follows the session) brings the relay back once a
    // "network" request turned it on in this VM. The host still decides every connection.
    {
        DWORD relay = 0, bytes = sizeof(relay);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\DBI\WorkspaceRuntime)", L"NetworkRelay", RRF_RT_REG_DWORD, nullptr,
                         &relay, &bytes) == ERROR_SUCCESS && relay == 1) {
            // The agent this one replaces may still hold the port: ensure() keeps trying in the background.
            egress_relay.ensure(dbi::egress::kGuestProxyPort);
            egress_settings = apply_proxy_settings();
        }
    }
    // Live view for DbiView (D-20261029-02): its own thread and HvSocket service, so a viewer never
    // holds up the control channel below. Without a GUI desktop there is nothing to show.
    if (!desktop_start_error) {
        try { std::thread(dbi::guest::workspace::view_stream::run, agent_desktop).detach(); }
        catch (const std::exception&) {}
    }
    // Display epoch observer (display_epoch.hpp): a change between two requests still moves the epoch
    // unless it is undone within one interval. Requests and captures observe on their own as well.
    try {
        std::thread([] {
            for (;;) {
                (void)current_screen();
                Sleep(200);
            }
        }).detach();
    } catch (const std::exception&) {}
    // Room for a drag's release and a few residual ones, so keeping them pending does not allocate later.
    pending_releases.reserve(16);
    held_keys.reserve(16);  // tracking after a SendInput should not need to allocate
    for (;;) {
        // Releases left pending go in as soon as the input desktop allows, also when no request comes:
        // a key or button held between requests also holds for a person using a viewer.
        if (!pending_releases.empty()) {
            try {
                if (diagnostics::assess(diagnostics::observe_desktops()).allowed) {
                    const auto flushed = input_events::flush_pending(pending_releases, send_input);
                    background_flushed.sent += flushed.sent;
                    background_flushed.button = background_flushed.button || flushed.button;
                }
            } catch (...) {}
        }
        SOCKET socket = ::socket(AF_HYPERV, SOCK_STREAM, HV_PROTOCOL_RAW);
        if (socket != INVALID_SOCKET) {
            const DWORD timeout = 15000;
            setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
            setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
            SOCKADDR_HV address{};
            address.Family = AF_HYPERV;
            address.VmId = HV_GUID_PARENT;
            address.ServiceId = dbi::kDbiBeaconService;
            if (connect(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) serve(socket);
            closesocket(socket);
        }
        Sleep(500);
    }
}
