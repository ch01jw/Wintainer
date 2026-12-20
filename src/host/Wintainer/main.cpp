// Wintainer.exe: the overview of the Wintainer workspaces on this PC (D-20261029-04). Every workspace in
// progress gets a card with a live thumbnail of its desktop (the agent's live-view stream, about two frames
// a second). Double-clicking a card (or 열기) opens that workspace's own DbiView window; 새 VM starts a
// workspace and 끄기 stops the selected one after a confirmation. Closing the overview changes nothing in
// any VM. The window follows the Windows app theme (light or dark) and speaks Korean or English (the 설정 menu,
// host/ui_settings.hpp).
//
//   Wintainer.exe --root DIR [--launcher FILE.ps1] [--trial] [--report FILE.json] [--snapshot FILE.bmp]
//
// --root      the product root (the launcher's wintainer.json root); not a drive root.
// --launcher  the launcher script. 새 VM runs its `start -NoViewer`, which also prepares the logged-on
//             desktop when no other workspace has it. Without it 새 VM calls `dbictl workspace start`.
//             With it the overview also runs the launcher's `prepare` in the background - a few seconds after opening,
//             every 30 minutes and soon after a stop (2026-11-13) - so a Windows update is applied before 새 VM needs
//             it, and shows what that does from <root>.launcher\prepare-state.json.
// --trial     passes the trial consent (-Trial / --trial-unverified-build) to 새 VM (D-20261028-01).
// --report    rewritten every second: cards with their screen rectangles, states and stream counters.
// --snapshot  rewritten every two seconds: the overview's drawing as a BMP, buttons included.
//             Both must not exist at start; afterwards only the overview's own file is replaced.
//
// Every workspace operation goes through dbictl.exe next to this program; the overview has no broker
// access of its own. The guest streams to one listener at a time, so the overview takes a workspace's
// stream only while no DbiView window shows it, lets it go before opening one, and steps aside when a
// DbiView launched elsewhere asks (host/view_window.hpp). It never sends input. Everything read from a
// socket came from the guest and goes through view::Receiver before use.
#include <winsock2.h>
#include <hvsocket.h>
#include <Windows.h>
#include <windowsx.h>
#include <objbase.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <commctrl.h>
#include "shared/view_protocol.hpp"
#include "host/view_window.hpp"
#include "host/ui_settings.hpp"
#include "host/ui_theme.hpp"
#include "host/Wintainer/hub_model.hpp"
#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {
namespace wire = dbi::view;
namespace hub = dbi::hub;
namespace ui = dbi::ui;
using Json = nlohmann::json;
using ui::Language;
constexpr wchar_t kClass[] = L"WintainerOverview";
constexpr UINT kListMessage = WM_APP + 1;    // a list result is waiting in shared.list
constexpr UINT kStreamMessage = WM_APP + 2;  // a stream got a frame or changed state
constexpr UINT kActionMessage = WM_APP + 3;  // an action finished; its result is in shared.finished
constexpr UINT_PTR kTimer = 1;
constexpr int kNewButton = 101, kOpenButton = 102, kStopButton = 103, kSettingsButton = 104;
constexpr int kButtons = 4;
// The 새 VM menu: a plain VM, or one with this PC's folders or files put in it (launcher -Share / -ShareWritable).
constexpr int kMenuPlain = 201, kMenuFolders = 202, kMenuFiles = 203;
// The 설정 menu and a card's menu.
constexpr int kMenuLanguageAuto = 211, kMenuLanguageKo = 212, kMenuLanguageEn = 213, kMenuRefresh = 214;
constexpr int kMenuThemeAuto = 215, kMenuThemeLight = 216, kMenuThemeDark = 217;
constexpr int kMenuOpen = 221, kMenuStop = 222, kMenuCopyId = 223;
// Screen sizes offered by 새 VM and a card's menu (D-20261110-02); any other size goes through `wintainer resolution`.
constexpr const wchar_t* kResolutions[] = {L"1280x720", L"1600x900", L"1920x1080", L"2560x1440", L"3840x2160"};
constexpr int kDefaultResolution = 2;  // 1920x1080
constexpr int kMenuResolution = 231;   // .. kMenuResolution + size of kResolutions - 1
bool com_ready = false;  // the folder/file pickers need COM on the UI thread
// Paths for a new VM: read_only (-Share) and writable (-ShareWritable). Windows paths cannot contain '|' or '"',
// so the launcher takes several joined by '|'.
struct Mounts {
    std::vector<std::wstring> read_only, writable;
    bool empty() const { return read_only.empty() && writable.empty(); }
};
constexpr ULONGLONG kAckInterval = 500;          // the guest sends its next frame only after an ack
constexpr ULONGLONG kMessageBudget = 10000;      // one guest message, once its header arrived
constexpr uint32_t kThumbWidth = 640, kThumbHeight = 480;  // kept per workspace; the full frame is not
constexpr size_t kMaxOutput = 4 * 1024 * 1024;

// The language of every text below, fixed per message on the UI thread. Worker threads get a copy when they
// start, so a change while they run only affects the next action.
Language language = Language::ko;
std::string language_setting = "auto";  // what settings.json says: "auto", "ko" or "en"
std::string theme_setting = "auto";     // and "auto", "light" or "dark" (host/ui_settings.hpp)
const wchar_t* T(const wchar_t* ko, const wchar_t* en) { return ui::pick(language, ko, en); }

std::wstring wide(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(size > 0 ? size : 0), L'\0');
    if (size > 0) MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}
std::string narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(size > 0 ? size : 0), '\0');
    if (size > 0) WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}
std::wstring quote(std::wstring_view text) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (const wchar_t c : text) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(slashes * (c == L'"' ? 2 : 1), L'\\');
        slashes = 0;
        if (c == L'"') out += L'\\';
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L"\"";
}

// What worker threads hand back to the UI thread. Allocated once and never destroyed: a worker still
// waiting on a child process when the overview closes may post into it during process exit.
enum class Action { open, stop, start, resize, prepare };
struct Finished { Action action; std::string id; bool ok; std::wstring text; };
struct Shared {
    std::mutex lock;
    bool list_ready = false;
    Json list;                       // guarded by lock: the last `workspace list` output
    std::vector<Finished> finished;  // guarded by lock
    std::atomic<bool> polling{false};
    std::atomic<int> starting{0};    // 새 VM requests still running
    std::atomic<bool> repaint_posted{false};
    std::atomic<HWND> window{nullptr};
};
Shared& shared = *new Shared;

// Runs a command with no window. With capture, stdout and stderr come back (up to 4 MiB); otherwise they
// go to `log` (may be null). The child inherits only that one handle. Waits up to timeout_ms; a child
// still running then is left alone, never terminated.
// `started`, when given, is called with the child's process handle and id once it runs.
struct Outcome { bool started = false, finished = false; DWORD code = 0; std::string output; };
Outcome run(std::wstring command, DWORD timeout_ms, bool capture, HANDLE log = nullptr,
            const std::function<void(HANDLE, DWORD)>& started = {}) {
    Outcome outcome;
    SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
    HANDLE read_end = nullptr, write_end = nullptr;
    if (capture) {
        if (!CreatePipe(&read_end, &write_end, &inheritable, 65536)) return outcome;
        SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);
    }
    HANDLE output = capture ? write_end : log;
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<unsigned char> storage(bytes);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    bool listed = false;
    if (output && InitializeProcThreadAttributeList(attributes, 1, 0, &bytes)) {
        listed = UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &output, sizeof(output), nullptr, nullptr) != FALSE;
        if (!listed) DeleteProcThreadAttributeList(attributes);
    }
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    if (listed) {
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdOutput = output;
        startup.StartupInfo.hStdError = output;
        startup.lpAttributeList = attributes;
    }
    PROCESS_INFORMATION child{};
    const BOOL created = (!output || listed) &&
        CreateProcessW(nullptr, command.data(), nullptr, nullptr, listed ? TRUE : FALSE,
                       CREATE_NO_WINDOW | (listed ? EXTENDED_STARTUPINFO_PRESENT : 0), nullptr, nullptr, &startup.StartupInfo, &child);
    if (listed) DeleteProcThreadAttributeList(attributes);
    if (write_end) CloseHandle(write_end);
    if (!created) {
        if (read_end) CloseHandle(read_end);
        return outcome;
    }
    outcome.started = true;
    CloseHandle(child.hThread);
    if (started) {
        try { started(child.hProcess, child.dwProcessId); } catch (...) {}
    }
    char buffer[4096];
    const auto drain = [&] {
        DWORD available = 0;
        while (read_end && PeekNamedPipe(read_end, nullptr, 0, nullptr, &available, nullptr) && available) {
            DWORD got = 0;
            if (!ReadFile(read_end, buffer, (std::min)(available, static_cast<DWORD>(sizeof(buffer))), &got, nullptr) || !got) break;
            if (outcome.output.size() < kMaxOutput) outcome.output.append(buffer, got);
        }
    };
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        drain();
        // The child may have started a process that inherited the pipe (dbictl starting its broker), so
        // its exit, not the pipe's end, ends the wait.
        if (WaitForSingleObject(child.hProcess, 50) == WAIT_OBJECT_0) {
            drain();
            outcome.finished = GetExitCodeProcess(child.hProcess, &outcome.code) != FALSE;
            break;
        }
        if (GetTickCount64() >= deadline) break;
    }
    CloseHandle(child.hProcess);
    if (read_end) CloseHandle(read_end);
    return outcome;
}
Json parse(const std::string& text) {
    auto json = Json::parse(text, nullptr, false);
    return json.is_discarded() ? Json() : json;
}
// The reason in a dbictl refusal ({"error":{"code","message"}} or {"ok":false,"error":...}).
std::wstring reason(const Json& json, const Outcome& outcome, Language lang) {
    const auto code = hub::error_code(json);
    if (!code.empty()) {
        const auto message = json.contains("error") ? hub::text_field(json["error"], "message") : std::string();
        return wide(message.empty() ? code : code + ": " + message);
    }
    if (!outcome.started) return ui::pick(lang, L"실행하지 못했습니다", L"could not run it");
    if (!outcome.finished) return ui::pick(lang, L"응답 시간 초과", L"no answer in time");
    return ui::pick(lang, L"종료 코드 ", L"exit code ") + std::to_wstring(outcome.code);
}

// Settings and paths, fixed after startup.
std::wstring root, launcher, report_path, snapshot_path, dbictl;
bool trial = false;

void post(UINT message) {
    if (HWND window = shared.window) PostMessageW(window, message, 0, 0);
}
void finish(Action action, const std::string& id, bool ok, std::wstring text) {
    try {
        std::lock_guard guard(shared.lock);
        shared.finished.push_back({action, id, ok, std::move(text)});
    } catch (...) { return; }
    post(kActionMessage);
}
// Starts a detached worker; false when no thread could be made. A body that throws reports a failure.
template <class Body> bool spawn(Action action, std::string id, Body body) {
    const Language lang = language;
    try {
        std::thread([action, id, lang, body = std::move(body)]() mutable {
            try { body(); }
            catch (...) { finish(action, id, false, ui::pick(lang, L"내부 오류로 작업을 끝내지 못했습니다.", L"An internal error stopped the action.")); }
        }).detach();
        return true;
    } catch (...) { return false; }
}

// ---------------------------------------------------------------- live-view streams (one per VM)

struct Stream {
    GUID vmid{};
    std::atomic<bool> stop{false}, ended{false}, connected{false}, bound{false}, dirty{false};
    std::atomic<bool> yielded{false};  // a DbiView asked for the channel
    std::atomic<uint64_t> frames{0}, connections{0};
    std::atomic<int> bind_error{0};
    std::atomic<const char*> error{nullptr};
    std::mutex socket_lock;
    SOCKET active = INVALID_SOCKET;      // guarded by socket_lock: shut down by retire() to wake a blocked recv
    SRWLOCK lock = SRWLOCK_INIT;
    uint32_t width{}, height{}, mode{};  // guarded by lock: the thumbnail, not the guest frame
    hub::Size frame{};                   // original size of the same frame, under the same lock
    std::vector<uint8_t> pixels;         // guarded by lock
    std::thread thread;
};
void notify(Stream& stream) {
    stream.dirty = true;
    if (shared.repaint_posted.exchange(true)) return;
    HWND window = shared.window;
    if (!window || !PostMessageW(window, kStreamMessage, 0, 0)) shared.repaint_posted = false;
}
// True once the stream should end: told to stop, or a DbiView signalled the (auto-reset) yield event.
bool leaving(Stream& stream, HANDLE yield) {
    if (stream.stop || stream.yielded) return true;
    if (WaitForSingleObject(yield, 0) == WAIT_OBJECT_0) stream.yielded = true;
    return stream.yielded;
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
// Reads exactly `count` bytes, waiting in 200 ms steps so stop and yield are noticed even in the middle
// of a frame, and giving up after kMessageBudget.
bool recv_all(Stream& stream, HANDLE yield, SOCKET socket, void* memory, size_t count) {
    auto* data = static_cast<char*>(memory);
    const ULONGLONG deadline = GetTickCount64() + kMessageBudget;
    while (count) {
        if (leaving(stream, yield) || GetTickCount64() > deadline) return false;
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(socket, &readable);
        timeval wait{0, 200000};
        const int ready = select(0, &readable, nullptr, nullptr, &wait);
        if (ready == SOCKET_ERROR) return false;
        if (!ready) continue;
        const int got = recv(socket, data, static_cast<int>(count), 0);
        if (got <= 0) return false;
        data += got;
        count -= static_cast<size_t>(got);
    }
    return true;
}
// The completed frame, scaled once here to the kept thumbnail size (GDI on this thread's own DC).
class Thumbnailer {
public:
    ~Thumbnailer() { reset(); }
    bool make(const wire::Receiver& receiver, Stream& stream) {
        const auto size = hub::thumbnail_size(receiver.width(), receiver.height(), kThumbWidth, kThumbHeight);
        if (!size.width) return false;
        if (size.width != width_ || size.height != height_) {
            reset();
            BITMAPINFO info = header(size.width, size.height);
            dc_ = CreateCompatibleDC(nullptr);
            bitmap_ = dc_ ? CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits_, nullptr, 0) : nullptr;
            if (!dc_ || !bitmap_ || !bits_) { reset(); return false; }
            old_ = SelectObject(dc_, bitmap_);
            SetStretchBltMode(dc_, HALFTONE);
            SetBrushOrgEx(dc_, 0, 0, nullptr);
            width_ = size.width;
            height_ = size.height;
        }
        BITMAPINFO source = header(receiver.width(), receiver.height());
        StretchDIBits(dc_, 0, 0, static_cast<int>(width_), static_cast<int>(height_), 0, 0, static_cast<int>(receiver.width()),
                      static_cast<int>(receiver.height()), receiver.pixels().data(), &source, DIB_RGB_COLORS, SRCCOPY);
        GdiFlush();
        const size_t count = static_cast<size_t>(width_) * height_ * 4;
        std::vector<uint8_t> copy(static_cast<const uint8_t*>(bits_), static_cast<const uint8_t*>(bits_) + count);
        AcquireSRWLockExclusive(&stream.lock);
        stream.pixels.swap(copy);
        stream.width = width_;
        stream.height = height_;
        stream.frame = {receiver.width(), receiver.height()};
        stream.mode = receiver.mode();
        ReleaseSRWLockExclusive(&stream.lock);
        return true;
    }
private:
    static BITMAPINFO header(uint32_t width, uint32_t height) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = static_cast<LONG>(width);
        info.bmiHeader.biHeight = -static_cast<LONG>(height);
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        return info;
    }
    void reset() {
        if (dc_ && old_) SelectObject(dc_, old_);
        if (bitmap_) DeleteObject(bitmap_);
        if (dc_) DeleteDC(dc_);
        dc_ = nullptr; bitmap_ = nullptr; old_ = nullptr; bits_ = nullptr;
        width_ = height_ = 0;
    }
    HDC dc_{};
    HBITMAP bitmap_{};
    HGDIOBJ old_{};
    void* bits_{};
    uint32_t width_{}, height_{};
};
// One guest connection. Frames are acknowledged no faster than kAckInterval; nothing but acks is ever
// sent. True when the stream should end (stop or yield).
bool serve(Stream& stream, SOCKET socket, HANDLE yield, Thumbnailer& thumbnailer) {
    wire::Receiver receiver;
    std::vector<uint8_t> payload(wire::kMaxPayload);
    bool ack_pending = false;
    ULONGLONG last_ack = 0;
    for (;;) {
        if (leaving(stream, yield)) return true;
        const ULONGLONG now = GetTickCount64();
        if (ack_pending && now - last_ack >= kAckInterval) {
            const wire::Header ack{wire::kMagic, static_cast<uint16_t>(wire::Type::ack), 0, 0};
            if (!send_all(socket, &ack, sizeof(ack))) { stream.error = "send_failed"; return false; }
            ack_pending = false;
            last_ack = now;
        }
        const ULONGLONG wait = ack_pending ? (std::min<ULONGLONG>)(200, kAckInterval - (now - last_ack)) : 200;
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(socket, &readable);
        timeval timeout{0, static_cast<long>(wait * 1000)};
        const int ready = select(0, &readable, nullptr, nullptr, &timeout);
        if (ready == SOCKET_ERROR) { stream.error = "select_failed"; return false; }
        if (!ready) continue;
        wire::Header header{};
        if (!recv_all(stream, yield, socket, &header, sizeof(header))) { stream.error = "guest_closed"; return leaving(stream, yield); }
        if (!wire::valid_header(header, true)) { stream.error = "invalid_header"; return false; }
        if (header.length && !recv_all(stream, yield, socket, payload.data(), header.length)) {
            stream.error = "guest_closed";
            return leaving(stream, yield);
        }
        const auto result = receiver.accept(header, payload.data());
        if (result == wire::Receiver::Result::violation) { stream.error = receiver.error(); return false; }
        if (result == wire::Receiver::Result::frame) {
            if (thumbnailer.make(receiver, stream)) ++stream.frames;
            notify(stream);
            ack_pending = true;
        }
    }
}
void stream_main(Stream* stream) {
    // The yield event exists exactly while this thread holds the listener (host/view_window.hpp).
    HANDLE yield = CreateEventW(nullptr, FALSE, FALSE, dbi::view::host::yield_event(stream->vmid).c_str());
    if (yield && GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(yield); yield = nullptr; }  // another holder still alive
    SOCKET listener = yield ? socket(AF_HYPERV, SOCK_STREAM, HV_PROTOCOL_RAW) : INVALID_SOCKET;
    if (listener != INVALID_SOCKET) {
        SOCKADDR_HV address{};
        address.Family = AF_HYPERV;
        address.VmId = stream->vmid;  // this workspace only
        address.ServiceId = wire::kDbiViewService;
        u_long nonblocking = 1;  // accept() after select() must not hang on a connection that went away
        stream->bound = bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != SOCKET_ERROR &&
                        listen(listener, 1) != SOCKET_ERROR && ioctlsocket(listener, FIONBIO, &nonblocking) != SOCKET_ERROR;
    }
    if (!stream->bound) stream->bind_error = yield ? WSAGetLastError() : -1;
    notify(*stream);
    Thumbnailer thumbnailer;
    while (stream->bound && !leaving(*stream, yield)) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(listener, &readable);
        timeval wait{0, 200000};
        const int ready = select(0, &readable, nullptr, nullptr, &wait);
        if (ready == SOCKET_ERROR) { stream->error = "listener_failed"; break; }
        if (!ready) continue;
        SOCKADDR_HV peer{};
        int length = sizeof(peer);
        SOCKET socket = accept(listener, reinterpret_cast<sockaddr*>(&peer), &length);
        if (socket == INVALID_SOCKET) continue;
        if (!IsEqualGUID(peer.VmId, stream->vmid)) { closesocket(socket); continue; }  // defense in depth after the bind
        u_long blocking = 0;
        ioctlsocket(socket, FIONBIO, &blocking);
        const DWORD timeout = 2000;  // sends (acks) only; receives wait with select
        setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        {
            std::lock_guard guard(stream->socket_lock);
            stream->active = socket;
        }
        ++stream->connections;
        stream->connected = true;
        notify(*stream);
        bool leave = false;
        try { leave = serve(*stream, socket, yield, thumbnailer); }
        catch (...) { stream->error = "out_of_memory"; }  // a guest-sized frame we could not hold: drop this connection
        {
            std::lock_guard guard(stream->socket_lock);
            stream->active = INVALID_SOCKET;
        }
        // The next connection must deliver its own first frame before the card can show a live picture.
        AcquireSRWLockExclusive(&stream->lock);
        stream->connected = false;
        stream->width = stream->height = stream->mode = 0;
        stream->frame = {};
        stream->pixels.clear();
        ReleaseSRWLockExclusive(&stream->lock);
        closesocket(socket);
        notify(*stream);
        if (leave) break;
    }
    if (listener != INVALID_SOCKET) closesocket(listener);
    if (yield) CloseHandle(yield);
    stream->ended = true;
    notify(*stream);
}

// ---------------------------------------------------------------- UI thread state

struct Vm {
    hub::VmRow row;
    GUID vmid{};
    bool has_vmid = false;
    std::unique_ptr<Stream> stream;
    bool opening = false, window_open = false, stop_requested = false;
    bool resizing = false;  // a screen size change runs (one at a time per VM; the tool in the VM also serializes)
    ULONGLONG stop_requested_at = 0;  // a VM still Running 3 minutes after a stop is offered 끄기 again
    bool busy = false;  // the last bind found the channel taken (WSAEADDRINUSE)
    unsigned failures = 0;
    ULONGLONG retry_at = 0;
};
std::map<std::string, Vm> vms;
std::vector<std::string> order;                 // display order
std::vector<hub::Rect> cells;                   // client coordinates, same order: picture + caption
std::vector<hub::Rect> cards;                   // the same cells with the card's padding: what a click hits
std::vector<std::unique_ptr<Stream>> retiring;  // told to stop; joined once ended
std::string selected;
int hovered = -1;              // the card under the mouse
std::wstring status;           // the last action's result, shown until status_until
ULONGLONG status_until = 0;
std::wstring list_problem;     // why the last list failed (cards kept)
hub::ListState list = hub::ListState::failed;
bool list_seen = false;        // a list answer arrived at least once
DWORD other_start = 0;         // refreshed every second: the pid of a recorded start this overview is not running
unsigned start_sequence = 0;
ULONGLONG start_tick = 0;  // elapsed time in the overview footer, owned by the UI thread
HWND buttons[kButtons]{};
bool button_hot[kButtons]{};
HWND tooltip{};

// Look: fonts and colors, remade on a DPI, theme or language change.
ui::Palette colors = ui::palette(false);
struct Fonts { HFONT text{}, strong{}, note{}, title{}, heading{}, icon{}, icon_large{}; } fonts;
ui::Icons window_icons;

void say(std::wstring text) {
    status = std::move(text);
    status_until = GetTickCount64() + 15000;
}
// The launcher's prepare (2026-11-13): run by this overview when it opens, every 30 minutes and once its last VM is gone
// after a stop, so a Windows update is applied (this PC checked again, old layers deleted under the layer policy) before
// 새 VM needs it. The worker thread may outlive the window, so what it touches is atomic.
std::atomic<bool> prepare_running{false};      // this overview's prepare child still runs
std::atomic<ULONGLONG> prepare_started{0};     // GetTickCount64 when it started
std::atomic<uint32_t> prepare_runs{0};         // children started (report)
std::atomic<int64_t> prepare_last_exit{-1};    // the last one's exit code; -1 none yet or end unseen, -2 it did not
                                                // start, -3 the overview's own handling of it failed
std::atomic<uint32_t> prepare_generation{0};   // the current child's number: only its worker clears the flag
ULONGLONG next_prepare = 0;                     // GetTickCount64 of the next one; 0 when this overview runs none
bool prepare_after_stop = false;                // a stop of this overview succeeded: look again once no VM is left
std::wstring prepare_line;                      // what a running prepare does, for the status line; else empty
hub::PrepareNotices prepare_notices;            // which done message to show (UI thread only)
std::wstring prepare_notice;                    // that message, in its own slot so an action result does not erase it
ULONGLONG prepare_notice_until = 0;
constexpr ULONGLONG kPrepareEvery = 30ull * 60 * 1000;
constexpr ULONGLONG kPrepareGiveUp = 3ull * 3600 * 1000;  // a child older than this no longer holds the next one back
// The bottom line: a recent action's result, then a prepare notice, otherwise what the list says.
std::wstring status_line() {
    std::wstring line;
    const ULONGLONG now = GetTickCount64();
    if (!status.empty() && now < status_until) line = status;
    else if (!prepare_notice.empty() && now < prepare_notice_until) line = prepare_notice;
    else if (list == hub::ListState::failed) line = list_problem.empty() ? T(L"VM 목록을 읽는 중...", L"Reading the VM list...") : list_problem;
    else if (order.empty()) line.clear();  // the empty body says it already
    else line = T(L"VM을 더블클릭하면 그 VM 창이 내 화면에 뜹니다.", L"Double-click a VM to open its window on this screen.");
    std::wstring prefix;
    if (shared.starting > 0) prefix = hub::start_caption((now - start_tick) / 1000, language);
    else if (other_start)
        prefix = (language == Language::ko ? L"앞서 시작한 새 VM이 아직 준비 중입니다(PowerShell pid " : L"A new VM started earlier is still being prepared (PowerShell pid ") +
                 std::to_wstring(other_start) + L")";
    if (!prepare_line.empty()) prefix = prefix.empty() ? prepare_line : prefix + L" · " + prepare_line;
    if (!prefix.empty()) line = line.empty() ? prefix : prefix + L" · " + line;
    return line;
}
double scale(HWND window) {
    const UINT dpi = GetDpiForWindow(window);
    return dpi ? dpi / 96.0 : 1.0;
}
int scaled(HWND window, int value) { return static_cast<int>(value * scale(window) + 0.5); }
// Layout in DIPs.
constexpr int kHeader = 60, kFooter = 32, kMargin = 16, kButtonHeight = 32, kCardPad = 8, kCaption = 50, kGap = 28;

// Whether a DbiView window holds this workspace. Only a mutex that does not exist means no: when it
// cannot be opened for another reason the overview stays away rather than fight for the channel.
bool window_exists(const GUID& vmid) {
    HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, dbi::view::host::window_mutex(vmid).c_str());
    if (mutex) { CloseHandle(mutex); return true; }
    return GetLastError() != ERROR_FILE_NOT_FOUND;
}
// Tells a stream to end without waiting for it: the flag is seen within 200 ms, and a recv waiting in the
// middle of a frame is woken by the shutdown. Joined later by join_retired().
void retire(std::unique_ptr<Stream>& stream) {
    if (!stream) return;
    stream->stop = true;
    {
        std::lock_guard guard(stream->socket_lock);
        if (stream->active != INVALID_SOCKET) shutdown(stream->active, SD_BOTH);
    }
    retiring.push_back(std::move(stream));
}
void join_retired(bool all) {
    for (auto it = retiring.begin(); it != retiring.end();) {
        if (all || (*it)->ended) {
            if ((*it)->thread.joinable()) (*it)->thread.join();
            it = retiring.erase(it);
        } else ++it;
    }
}
bool retiring_holds(const GUID& vmid) {
    for (const auto& stream : retiring)
        if (!stream->ended && IsEqualGUID(stream->vmid, vmid)) return true;
    return false;
}
void start_stream(Vm& vm) {
    auto stream = std::make_unique<Stream>();
    stream->vmid = vm.vmid;
    try { stream->thread = std::thread(stream_main, stream.get()); }
    catch (const std::exception&) { return; }
    vm.stream = std::move(stream);
}
// Takes, keeps or gives up each VM's stream: only Running VMs that no DbiView window shows. A failed bind
// is retried with a growing wait. True when a card's text may have changed.
bool sync_streams() {
    const ULONGLONG now = GetTickCount64();
    bool changed = false;
    for (auto& [id, vm] : vms) {
        (void)id;
        const bool window_open = vm.has_vmid && window_exists(vm.vmid);
        const bool had_stream = static_cast<bool>(vm.stream);
        changed = changed || window_open != vm.window_open;
        vm.window_open = window_open;
        if (vm.stream && vm.stream->ended) {
            if (vm.stream->bound) vm.failures = 0;
            else {
                ++vm.failures;
                vm.busy = vm.stream->bind_error == WSAEADDRINUSE;
                vm.retry_at = now + hub::retry_ms(vm.failures);
            }
            retire(vm.stream);
        }
        if (vm.stream && vm.stream->bound) vm.busy = false;
        const bool want = vm.has_vmid && hub::should_stream(vm.row, vm.window_open, vm.opening);
        if (want && !vm.stream && now >= vm.retry_at && !retiring_holds(vm.vmid)) start_stream(vm);
        else if (!want && vm.stream) retire(vm.stream);
        if (!want) { vm.failures = 0; vm.retry_at = 0; vm.busy = false; }
        changed = changed || had_stream != static_cast<bool>(vm.stream);
    }
    join_retired(false);
    return changed;
}
Vm* selected_vm() {
    const auto found = vms.find(selected);
    return found == vms.end() ? nullptr : &found->second;
}
// A window needs a running VM with a container (DbiView binds to it) that is not being stopped.
bool can_open(const Vm* vm) { return vm && vm->row.state == "Running" && vm->has_vmid && !vm->opening && !vm->stop_requested; }
bool can_stop(const Vm* vm) { return vm && vm->row.state != "Stopping" && !vm->stop_requested; }

// A launcher start (새 VM) still running, by this overview or one closed before: <root>.launcher\hub-start.json
// holds the PowerShell's pid and creation time while it runs. An overview opened again meanwhile must not start a
// second one (concurrent starts race for the logged-on desktop, I-99).
std::wstring start_record_path() { return root + L".launcher\\hub-start.json"; }
uint64_t creation_time(HANDLE process) {
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return 0;
    return (static_cast<uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}
// Worker thread: `path` is its own copy (the overview's globals may be gone when a launcher outlives it).
void write_start_record(const std::wstring& path, HANDLE process, DWORD pid) {
    const auto text = hub::start_record_text({pid, creation_time(process)});
    HANDLE out = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(out, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(out);
}
std::optional<std::string> read_small_file(const std::wstring& path, bool missing_is_empty);
// Worker thread: removes the record only when it is still the one for `pid` (this overview's child).
void remove_start_record(const std::wstring& path, DWORD pid) {
    const auto text = read_small_file(path, true);
    const auto record = text ? hub::parse_start_record(*text) : std::nullopt;
    if (record && record->pid == pid) DeleteFileW(path.c_str());
}
uint64_t filetime_now() {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    return (static_cast<uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
}
// The pid of a recorded start that still runs, else 0. A process this overview may not open (another user's,
// one with higher rights) counts as running while the record is young (hub::start_blocks).
DWORD recorded_start() {
    const auto text = read_small_file(start_record_path(), true);
    const auto record = text ? hub::parse_start_record(*text) : std::nullopt;
    if (!record) return 0;
    auto probe = hub::ProcessProbe::unknown;
    if (HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, record->pid)) {
        probe = creation_time(process) != record->created ? hub::ProcessProbe::other_process
              : WaitForSingleObject(process, 0) == WAIT_TIMEOUT ? hub::ProcessProbe::running
                                                                 : hub::ProcessProbe::exited;
        CloseHandle(process);
    } else if (GetLastError() == ERROR_INVALID_PARAMETER) {
        probe = hub::ProcessProbe::gone;
    }
    return hub::start_blocks(*record, probe, filetime_now()) ? record->pid : 0;
}

// The launcher's prepare: one hidden PowerShell at a time from this overview (the launcher's own lock keeps a second
// overview's, or a person's, from running beside it), as `prepare -Background`. Each run writes its own log,
// hub-prepare-<time>-<pid>-<n>.log; it is kept when the run did something (its own done state with a notice) or went
// wrong, else deleted, and only the newest kPrepareLogsKept are kept. A failure its own state does not say is reported
// as an action (status line and report).
std::wstring prepare_state_path() { return root + L".launcher\\prepare-state.json"; }
constexpr size_t kPrepareLogsKept = 10;
// Worker thread: deletes the oldest kept prepare logs beyond kPrepareLogsKept (names start with their time).
void prune_prepare_logs(const std::wstring& folder) {
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW found{};
    HANDLE find = FindFirstFileW((folder + L"\\hub-prepare-*.log").c_str(), &found);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) names.emplace_back(found.cFileName);
    } while (FindNextFileW(find, &found));
    FindClose(find);
    std::sort(names.begin(), names.end());
    for (size_t i = 0; i + kPrepareLogsKept < names.size(); ++i) DeleteFileW((folder + L"\\" + names[i]).c_str());
}
unsigned prepare_sequence = 0;
void start_prepare() {
    if (launcher.empty()) return;
    // One still running (younger than kPrepareGiveUp), or a 새 VM start (it qualifies by itself when it has to): again in
    // a minute instead.
    const ULONGLONG now = GetTickCount64();
    if ((prepare_running && now - prepare_started < kPrepareGiveUp) || shared.starting > 0 || other_start) {
        next_prepare = now + 60000;
        return;
    }
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    std::wstring command = quote(std::wstring(system) + L"\\WindowsPowerShell\\v1.0\\powershell.exe") +
                           L" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + quote(launcher) + L" prepare -Background -Root " + quote(root);
    if (trial) command += L" -Trial";
    const auto folder = root + L".launcher";
    CreateDirectoryW(folder.c_str(), nullptr);
    SYSTEMTIME local{};
    GetLocalTime(&local);
    wchar_t name[96]{};
    swprintf_s(name, L"\\hub-prepare-%04u%02u%02u-%02u%02u%02u-%lu-%u.log", local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute,
               local.wSecond, GetCurrentProcessId(), ++prepare_sequence);
    const std::wstring log_path = folder + name, state_path = prepare_state_path();
    const Language lang = language;
    prepare_running = true;
    prepare_started = now;
    ++prepare_runs;
    // A child given up on (older than kPrepareGiveUp) may still end later: its worker no longer speaks for the flag.
    const uint32_t generation = ++prepare_generation;
    try {
        std::thread([command, log_path, state_path, folder, lang, generation] {
            // Whatever happens below, the log handle is closed and, for the current child, the flag goes down.
            struct Guard {
                HANDLE log = INVALID_HANDLE_VALUE;
                uint32_t generation = 0;
                ~Guard() {
                    if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
                    if (prepare_generation == generation) prepare_running = false;
                }
            } guard;
            guard.generation = generation;
            try {
                SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
                guard.log = CreateFileW(log_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, &inheritable, CREATE_NEW,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
                hub::PrepareRun child;
                // No time limit: a qualify takes minutes, and the launcher has its own limits.
                const auto outcome = run(command, INFINITE, false, guard.log == INVALID_HANDLE_VALUE ? nullptr : guard.log,
                                         [&child](HANDLE process, DWORD pid) {
                                             child.pid = pid;
                                             child.created = creation_time(process);
                                         });
                child.started = outcome.started;
                child.finished = outcome.finished;
                child.code = outcome.code;
                if (prepare_generation == generation)
                    prepare_last_exit = !outcome.started ? -2 : outcome.finished ? static_cast<int64_t>(outcome.code) : -1;
                if (guard.log != INVALID_HANDLE_VALUE) {
                    CloseHandle(guard.log);
                    guard.log = INVALID_HANDLE_VALUE;
                }
                const auto text = read_small_file(state_path, true);
                const auto state = text && !text->empty() ? hub::parse_prepare_state(*text) : std::nullopt;
                if (hub::keep_prepare_log(state, child)) prune_prepare_logs(folder);
                else DeleteFileW(log_path.c_str());
                if (hub::report_prepare_failure(state, child)) {
                    const std::wstring why = !outcome.started ? std::wstring(ui::pick(lang, L"시작하지 못함", L"could not start"))
                                           : !outcome.finished ? std::wstring(ui::pick(lang, L"끝을 확인하지 못함", L"its end was not seen"))
                                                               : ui::pick(lang, L"종료 코드 ", L"exit code ") + std::to_wstring(outcome.code);
                    finish(Action::prepare, {}, false,
                           ui::pick(lang, L"Windows 업데이트 반영 확인(prepare)이 실패했습니다(", L"The Windows update check (prepare) failed (") + why +
                               L"). " + ui::pick(lang, L"기록: ", L"Log: ") + log_path);
                }
            } catch (...) {
                if (prepare_generation == generation) prepare_last_exit = -3;
            }
        }).detach();
    } catch (...) {
        prepare_running = false;
    }
}
// Whether the process a prepare state names still runs (the same pid, created within a second of the recorded time).
bool prepare_process_runs(uint32_t pid, uint64_t created) {
    if (!pid) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!process) return false;
    const bool runs = hub::same_creation(created, creation_time(process)) && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    CloseHandle(process);
    return runs;
}
// Every second: what a running prepare does goes to the status line; a finished one's message is shown once, for a
// minute, in its own slot (hub::PrepareNotices decides which: never the one found when this overview opened).
void read_prepare_state() {
    const auto text = read_small_file(prepare_state_path(), true);
    const auto state = text && !text->empty() ? hub::parse_prepare_state(*text) : std::nullopt;
    // Read whole: missing (empty) or parsed. A half-written file decides nothing yet.
    if (const auto message = prepare_notices.next(text && (text->empty() || state), state, GetTickCount64())) {
        prepare_notice = wide(*message);
        prepare_notice_until = GetTickCount64() + 60000;
    }
    // A half-written file keeps the line as it was rather than blinking it away.
    if (text && !text->empty() && !state) return;
    prepare_line.clear();
    if (state && hub::prepare_working(*state) && prepare_process_runs(state->pid, state->created))
        prepare_line = state->phase == "qualifying"
                           ? T(L"Windows 업데이트 반영 중: 이 PC를 다시 검증하고 새 레이어를 준비합니다(보통 5~15분, 새 VM은 끝난 뒤 켜짐)",
                               L"Applying a Windows update: checking this PC again and preparing the new layer (usually 5-15 min; a new VM starts after it)")
                           : T(L"옛 레이어를 지우는 중입니다(자동 정리)", L"Deleting old layers (automatic cleanup)");
}
void update_buttons() {
    const Vm* vm = selected_vm();
    const bool enabled[kButtons] = {shared.starting == 0 && other_start == 0, can_open(vm), can_stop(vm), true};
    for (int i = 0; i < kButtons; ++i)
        if (buttons[i] && (IsWindowEnabled(buttons[i]) != FALSE) != enabled[i]) EnableWindow(buttons[i], enabled[i]);
}

// ---------------------------------------------------------------- language and theme

std::wstring settings_path() { return root + L".launcher\\settings.json"; }
bool windows_korean() { return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_KOREAN; }
std::string environment(const wchar_t* name) {
    wchar_t value[16]{};
    const DWORD length = GetEnvironmentVariableW(name, value, 16);
    if (!length || length >= 16) return {};
    std::string ascii;
    for (DWORD i = 0; i < length; ++i) ascii += value[i] < 0x80 ? static_cast<char>(value[i]) : '?';
    return ascii;
}
std::optional<Language> environment_language() { return ui::parse_language(std::string_view(environment(L"WINTAINER_LANG"))); }
// A small text file (64 KiB at most) without a leading BOM. A file that is not there is "" when `missing_is_empty`;
// any other failure (no access, too large, a read error) is nullopt, so a caller about to rewrite the file stops
// rather than lose what it could not read.
std::optional<std::string> read_small_file(const std::wstring& path, bool missing_is_empty) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (missing_is_empty && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)) return std::string();
        return std::nullopt;
    }
    std::optional<std::string> text;
    LARGE_INTEGER size{};
    if (GetFileSizeEx(file, &size) && size.QuadPart >= 0 && size.QuadPart <= 65536) {
        std::string read(static_cast<size_t>(size.QuadPart), '\0');
        DWORD got = 0;
        if (read.empty() || (ReadFile(file, read.data(), static_cast<DWORD>(read.size()), &got, nullptr) && got == read.size())) text = std::move(read);
    }
    CloseHandle(file);
    if (text && text->size() >= 3 && text->compare(0, 3, "\xEF\xBB\xBF") == 0) text->erase(0, 3);  // a BOM (PowerShell may write one)
    return text;
}
// The programs this window starts (dbictl -> DbiView, the launcher) speak and look the same. The theme is passed on
// only when it was chosen (here or by whoever started this window): with "auto" each window follows Windows itself.
std::optional<bool> theme_override;  // WINTAINER_THEME at start; cleared by a choice in the menu
void share_settings() {
    SetEnvironmentVariableW(L"WINTAINER_LANG", language == Language::en ? L"en" : L"ko");
    if (theme_override || ui::parse_dark(theme_setting)) SetEnvironmentVariableW(L"WINTAINER_THEME", colors.dark ? L"dark" : L"light");
    else SetEnvironmentVariableW(L"WINTAINER_THEME", nullptr);
}
// Reads both settings once at start. The environment chosen by whoever started the overview wins over the file.
void load_settings() {
    const auto text = read_small_file(settings_path(), true).value_or(std::string());
    language_setting = ui::language_setting(text);
    theme_setting = ui::theme_setting(text);
    language = ui::resolve_language(environment_language(), language_setting, windows_korean());
    theme_override = ui::parse_dark(environment(L"WINTAINER_THEME"));
}
// Saves one choice in settings.json (`change` turns the old text into the new), keeping its other fields. false
// when it could not.
bool save_setting(const std::function<std::string(const std::string&)>& change) {
    const auto path = settings_path();
    const auto old = read_small_file(path, true);
    if (!old) return false;  // there but unreadable: leave it as it is
    const auto text = change(*old);
    if (text.empty()) return false;  // not a JSON object: left alone
    CreateDirectoryW((root + L".launcher").c_str(), nullptr);
    const auto temporary = path + L".tmp";
    HANDLE out = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(out, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) && written == text.size();
    CloseHandle(out);
    if (!ok || !MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(temporary.c_str());
        return false;
    }
    return true;
}

void destroy_fonts() {
    for (HFONT* font : {&fonts.text, &fonts.strong, &fonts.note, &fonts.title, &fonts.heading, &fonts.icon, &fonts.icon_large}) {
        if (*font) DeleteObject(*font);
        *font = nullptr;
    }
}
void make_fonts(HWND window) {
    const UINT dpi = GetDpiForWindow(window);
    const wchar_t* face = ui::text_face(language == Language::ko);
    Fonts made{ui::make_font(face, 10, FW_NORMAL, dpi),        ui::make_font(face, 10, FW_SEMIBOLD, dpi),
               ui::make_font(face, 9, FW_NORMAL, dpi),         ui::make_font(L"Segoe UI", 14, FW_SEMIBOLD, dpi),
               ui::make_font(face, 13, FW_SEMIBOLD, dpi),      ui::make_font(ui::icon_face(), 11, FW_NORMAL, dpi),
               ui::make_font(ui::icon_face(), 26, FW_NORMAL, dpi)};
    for (HWND button : buttons) if (button) SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(made.text), FALSE);
    if (tooltip) SendMessageW(tooltip, WM_SETFONT, reinterpret_cast<WPARAM>(made.note), FALSE);
    destroy_fonts();
    fonts = made;
}
void apply_theme(HWND window) {
    colors = ui::palette(ui::resolve_dark(theme_override, theme_setting, ui::system_dark()));
    ui::title_bar(window, colors.dark);
    ui::menu_theme(colors.dark);
    share_settings();
}
void apply_icons(HWND window) {
    const auto old = window_icons;
    window_icons = ui::set_mark_icons(window);
    if (old.big) DestroyIcon(old.big);
    if (old.little) DestroyIcon(old.little);
}

// ---------------------------------------------------------------- actions

void poll() {
    if (shared.polling.exchange(true)) return;
    const auto command = quote(dbictl) + L" workspace list --root " + quote(root);
    try {
        std::thread([command] {
            Json json;
            try { json = parse(run(command, 15000, true).output); } catch (...) {}
            try {
                std::lock_guard guard(shared.lock);
                shared.list = std::move(json);
                shared.list_ready = true;
            } catch (...) {}
            shared.polling = false;
            post(kListMessage);
        }).detach();
    } catch (...) { shared.polling = false; }
}
void open_vm(std::string id) {
    auto found = vms.find(id);
    if (found == vms.end()) return;
    Vm& vm = found->second;
    if (!can_open(&vm)) return;
    // Give the stream up first; DbiView's bind also asks the stream thread to go if it still holds on.
    vm.opening = true;
    retire(vm.stream);
    // The window comes from a grandchild (overview -> dbictl -> DbiView); the person just asked for it here, so
    // it may come to the front (an already open one is brought forward).
    AllowSetForegroundWindow(ASFW_ANY);
    const auto command = quote(dbictl) + L" workspace window --root " + quote(root) + L" --id " + wide(id);
    const auto label = wide(vm.row.label);
    const Language lang = language;
    if (!spawn(Action::open, id, [command, id, label, lang] {
            const auto outcome = run(command, 45000, true);
            const auto json = parse(outcome.output);
            const bool ok = outcome.finished && outcome.code == 0 && hub::ok_flag(json);
            const bool already = json.is_object() && json.contains("already_open") && json["already_open"].is_boolean() && json["already_open"].get<bool>();
            finish(Action::open, id, ok,
                   ok ? (already ? label + ui::pick(lang, L" 창을 앞으로 가져왔습니다.", L": brought its window to the front.")
                                 : label + ui::pick(lang, L" 창을 열었습니다.", L": opened its window."))
                      : label + ui::pick(lang, L" 창을 열지 못했습니다: ", L": could not open its window: ") + reason(json, outcome, lang));
        })) {
        vm.opening = false;
        say(T(L"창을 여는 작업을 시작하지 못했습니다.", L"Could not start opening the window."));
    }
}
void stop_vm(HWND window, std::string id) {
    // `id` is a copy: the confirmation below runs a message loop that may replace `selected` and the VM map.
    std::wstring label;
    if (auto found = vms.find(id); found != vms.end()) label = wide(found->second.row.label);
    else return;
    const std::wstring question = language == Language::ko
        ? L"VM '" + label + L"'을(를) 끕니다.\n\nVM 안에서 하던 작업과 파일은 사라집니다. 계속할까요?"
        : L"Stop the VM '" + label + L"'?\n\nWhat was done and saved inside the VM is gone afterwards.";
    if (MessageBoxW(window, question.c_str(), T(L"Wintainer - VM 끄기", L"Wintainer - Stop VM"), MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES)
        return;
    auto found = vms.find(id);
    if (found == vms.end() || !can_stop(&found->second)) return;
    Vm& vm = found->second;
    vm.stop_requested = true;
    vm.stop_requested_at = GetTickCount64();
    const auto command = quote(dbictl) + L" workspace stop --root " + quote(root) + L" --id " + wide(id) + L" --confirm-stop";
    const Language lang = language;
    if (!spawn(Action::stop, id, [command, id, label, lang] {
            const auto outcome = run(command, 120000, true);
            const auto json = parse(outcome.output);
            const bool ok = outcome.finished && outcome.code == 0 && hub::ok_flag(json);
            finish(Action::stop, id, ok,
                   ok ? label + ui::pick(lang, L" VM을 끄는 중입니다.", L": stopping.")
                      : label + ui::pick(lang, L" VM을 끄지 못했습니다: ", L": could not stop it: ") + reason(json, outcome, lang));
        })) {
        vm.stop_requested = false;
        say(T(L"끄는 작업을 시작하지 못했습니다.", L"Could not start stopping the VM."));
    }
}
bool copy_text(HWND window, const std::wstring& text) {
    if (!OpenClipboard(window)) return false;
    bool ok = false;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void* target = GlobalLock(memory)) {
            std::memcpy(target, text.c_str(), bytes);
            GlobalUnlock(memory);
            ok = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
        }
        if (!ok) GlobalFree(memory);
    }
    CloseClipboard();
    return ok;
}
// The system folder or file picker (several at once). Folders get a "VM에서 고칠 수 있게" check box; files are
// always put in as read-only copies (the launcher copies them). false when the person cancelled.
bool pick_paths(HWND owner, bool folders, Mounts& mounts) {
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))) || !dialog) return false;
    struct Release { IUnknown* p; ~Release() { if (p) p->Release(); } } release_dialog{dialog};
    FILEOPENDIALOGOPTIONS options = 0;
    dialog->GetOptions(&options);
    options |= FOS_ALLOWMULTISELECT | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR;
    if (folders) options |= FOS_PICKFOLDERS;
    dialog->SetOptions(options);
    dialog->SetTitle(folders ? T(L"새 VM에 붙일 폴더 (여러 개 고를 수 있습니다)", L"Folders for the new VM (you can pick several)")
                             : T(L"새 VM에 붙일 파일 (읽기 전용 복사본)", L"Files for the new VM (read-only copies)"));
    IFileDialogCustomize* customize = nullptr;
    constexpr DWORD kWritable = 1;
    if (folders && SUCCEEDED(dialog->QueryInterface(IID_PPV_ARGS(&customize))) && customize)
        customize->AddCheckButton(kWritable, T(L"VM에서 고칠 수 있게 (쓰기 허용)", L"Let the VM change them (writable)"), FALSE);
    struct ReleaseCustomize { IFileDialogCustomize*& p; ~ReleaseCustomize() { if (p) p->Release(); } } release_customize{customize};
    if (FAILED(dialog->Show(owner))) return false;
    BOOL writable = FALSE;
    if (customize) customize->GetCheckButtonState(kWritable, &writable);
    IShellItemArray* items = nullptr;
    if (FAILED(dialog->GetResults(&items)) || !items) return false;
    struct ReleaseItems { IUnknown* p; ~ReleaseItems() { if (p) p->Release(); } } release_items{items};
    DWORD count = 0;
    items->GetCount(&count);
    if (count > 32)
        MessageBoxW(owner, T(L"한 번에 32개까지 붙입니다. 처음 32개만 붙입니다.", L"Up to 32 at a time: only the first 32 are put in."), L"Wintainer",
                    MB_OK | MB_ICONINFORMATION);
    for (DWORD i = 0; i < count && i < 32; ++i) {
        IShellItem* item = nullptr;
        if (FAILED(items->GetItemAt(i, &item)) || !item) continue;
        PWSTR path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
            const std::wstring text = path;
            if (text.find_first_of(L"|\"") == std::wstring::npos)
                (folders && writable ? mounts.writable : mounts.read_only).push_back(text);
            CoTaskMemFree(path);
        }
        item->Release();
    }
    return !mounts.empty();
}
// One program file of this PC for 새 VM (the system file picker). false when the person cancelled.
bool pick_program(HWND owner, std::wstring& path) {
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))) || !dialog) return false;
    struct Release { IUnknown* p; ~Release() { if (p) p->Release(); } } release_dialog{dialog};
    FILEOPENDIALOGOPTIONS options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR);
    const COMDLG_FILTERSPEC types[] = {{T(L"프로그램 (*.exe)", L"Programs (*.exe)"), L"*.exe"}, {T(L"모든 파일", L"All files"), L"*.*"}};
    dialog->SetFileTypes(2, types);
    dialog->SetTitle(T(L"새 VM에서 띄울 프로그램 (그 폴더가 읽기 전용으로 붙습니다)", L"Program for the new VM (its folder is put in read-only)"));
    const HRESULT shown = dialog->Show(owner);
    if (FAILED(shown)) {
        if (shown != HRESULT_FROM_WIN32(ERROR_CANCELLED))
            MessageBoxW(owner, T(L"파일 고르기 창을 열지 못했습니다. 경로를 직접 적어 주세요.", L"The file picker did not open. Type the path instead."),
                        L"Wintainer", MB_OK | MB_ICONWARNING);
        return false;
    }
    IShellItem* item = nullptr;
    if (FAILED(dialog->GetResult(&item)) || !item) return false;
    struct ReleaseItem { IUnknown* p; ~ReleaseItem() { if (p) p->Release(); } } release_item{item};
    PWSTR chosen = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &chosen)) || !chosen) return false;
    struct FreeChosen { PWSTR p; ~FreeChosen() { CoTaskMemFree(p); } } free_chosen{chosen};
    path = chosen;
    return true;
}
// 새 VM: a small modal dialog built in memory (no resource file). The name (empty = automatic, the id's first
// characters) and what the VM shows (D-20261105-06): the logged-on desktop, or one program's window (-Program).
// false when the person cancelled.
struct NewVmChoice {
    std::wstring name, program;  // program empty: the desktop
    std::wstring resolution;      // WxH, or empty: the VM's own 640x480 console (D-20261110-02)
    bool program_allowed = true;  // the launcher runs it; dbictl alone cannot
};
constexpr int kNameEdit = 301, kModeDesktop = 302, kModeProgram = 303, kProgramEdit = 304, kProgramBrowse = 305, kResolutionList = 306;
void show_program_mode(HWND dialog, bool program) {
    EnableWindow(GetDlgItem(dialog, kProgramEdit), program);
    EnableWindow(GetDlgItem(dialog, kProgramBrowse), program && com_ready);
}
std::wstring dialog_text(HWND dialog, int id) {
    const int length = GetWindowTextLengthW(GetDlgItem(dialog, id));
    std::wstring text(static_cast<size_t>(length > 0 ? length : 0) + 1, L'\0');
    const int got = GetDlgItemTextW(dialog, id, text.data(), static_cast<int>(text.size()));
    text.resize(static_cast<size_t>(got > 0 ? got : 0));
    return text;
}
INT_PTR CALLBACK new_vm_dialog(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* choice = reinterpret_cast<NewVmChoice*>(GetWindowLongPtrW(dialog, DWLP_USER));
    switch (message) {
    case WM_INITDIALOG:
        SetWindowLongPtrW(dialog, DWLP_USER, lparam);
        choice = reinterpret_cast<NewVmChoice*>(lparam);
        SendDlgItemMessageW(dialog, kNameEdit, EM_LIMITTEXT, 64, 0);
        SendDlgItemMessageW(dialog, kProgramEdit, EM_LIMITTEXT, 1100, 0);
        SendDlgItemMessageW(dialog, kNameEdit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(T(L"비워 두면 자동", L"Automatic when empty")));
        SendDlgItemMessageW(dialog, kProgramEdit, EM_SETCUEBANNER, TRUE,
                            reinterpret_cast<LPARAM>(T(L"예: C:\\Tools\\app.exe 또는 cmd.exe", L"e.g. C:\\Tools\\app.exe or cmd.exe")));
        CheckRadioButton(dialog, kModeDesktop, kModeProgram, kModeDesktop);
        for (const auto* size : kResolutions) SendDlgItemMessageW(dialog, kResolutionList, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(size));
        SendDlgItemMessageW(dialog, kResolutionList, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(T(L"바꾸지 않음 (640x480)", L"Unchanged (640x480)")));
        SendDlgItemMessageW(dialog, kResolutionList, CB_SETCURSEL, kDefaultResolution, 0);
        if (!choice || !choice->program_allowed) EnableWindow(GetDlgItem(dialog, kModeProgram), FALSE);
        // The screen size is set by the launcher once the VM runs; without it the
        // VM keeps its 640x480 console.
        if (!choice || launcher.empty()) {
            SendDlgItemMessageW(dialog, kResolutionList, CB_SETCURSEL, std::size(kResolutions), 0);
            EnableWindow(GetDlgItem(dialog, kResolutionList), FALSE);
        }
        show_program_mode(dialog, false);
        SetFocus(GetDlgItem(dialog, kNameEdit));
        return FALSE;
    case WM_COMMAND:
        switch (LOWORD(wparam)) {
        case kModeDesktop:
        case kModeProgram:
            if (HIWORD(wparam) == BN_CLICKED) {
                const bool program = IsDlgButtonChecked(dialog, kModeProgram) == BST_CHECKED;
                show_program_mode(dialog, program);
                if (program) SetFocus(GetDlgItem(dialog, kProgramEdit));
            }
            return TRUE;
        case kProgramBrowse: {
            std::wstring path;
            if (pick_program(dialog, path)) SetDlgItemTextW(dialog, kProgramEdit, path.c_str());
            return TRUE;
        }
        case IDOK: {
            if (!choice) { EndDialog(dialog, IDCANCEL); return TRUE; }
            std::wstring program;
            if (IsDlgButtonChecked(dialog, kModeProgram) == BST_CHECKED) {
                program = hub::trim_program(dialog_text(dialog, kProgramEdit));
                if (const wchar_t* problem = hub::program_problem(program, language)) {
                    MessageBoxW(dialog, problem, L"Wintainer", MB_OK | MB_ICONINFORMATION);
                    SetFocus(GetDlgItem(dialog, kProgramEdit));
                    return TRUE;
                }
            }
            choice->name = dialog_text(dialog, kNameEdit);
            choice->program = program;
            const auto picked = SendDlgItemMessageW(dialog, kResolutionList, CB_GETCURSEL, 0, 0);
            choice->resolution = picked >= 0 && static_cast<size_t>(picked) < std::size(kResolutions) ? kResolutions[picked] : L"";
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        case IDCANCEL: EndDialog(dialog, IDCANCEL); return TRUE;
        }
        break;
    }
    return FALSE;
}
bool ask_new_vm(HWND owner, NewVmChoice& choice) {
    // DLGTEMPLATE + one DLGITEMTEMPLATE per item(), each DWORD aligned (WORD units here).
    std::vector<WORD> t;
    auto dword = [&](DWORD v) { t.push_back(LOWORD(v)); t.push_back(HIWORD(v)); };
    auto text = [&](const wchar_t* s) { while (*s) t.push_back(static_cast<WORD>(*s++)); t.push_back(0); };
    auto align = [&] { if (t.size() % 2) t.push_back(0); };
    dword(DS_MODALFRAME | DS_SETFONT | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU); dword(0);
    const size_t count_at = t.size();
    t.push_back(0);  // items: counted by item() below
    for (short v : {short(0), short(0), short(300), short(178)}) t.push_back(static_cast<WORD>(v));
    t.push_back(0); t.push_back(0);  // no menu, default class
    text(T(L"새 VM", L"New VM"));
    t.push_back(9); text(ui::text_face(language == Language::ko));
    auto item = [&](DWORD style, short x, short y, short cx, short cy, WORD id, WORD atom, const wchar_t* title) {
        align();
        dword(style | WS_CHILD | WS_VISIBLE); dword(0);
        for (short v : {x, y, cx, cy}) t.push_back(static_cast<WORD>(v));
        t.push_back(id); t.push_back(0xFFFF); t.push_back(atom);
        text(title);
        t.push_back(0);  // no creation data
        ++t[count_at];   // DLGTEMPLATE.cdit
    };
    item(SS_LEFT, 10, 9, 280, 10, static_cast<WORD>(-1), 0x0082, T(L"이름 (64자까지)", L"Name (up to 64 characters)"));
    item(ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 10, 21, 280, 13, kNameEdit, 0x0081, L"");
    item(BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, 10, 44, 280, 11, kModeDesktop, 0x0080,
         T(L"바탕화면: 시작 메뉴·탐색기를 직접 씁니다 (PC에 1대)", L"Desktop: use the Start menu and File Explorer (one per PC)"));
    item(BS_AUTORADIOBUTTON, 10, 58, 280, 11, kModeProgram, 0x0080,
         T(L"프로그램 창: 고른 프로그램 하나만 띄웁니다", L"Program window: show just one program"));
    item(ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP | WS_GROUP, 22, 73, 206, 13, kProgramEdit, 0x0081, L"");
    item(BS_PUSHBUTTON | WS_TABSTOP, 232, 73, 58, 13, kProgramBrowse, 0x0080, T(L"찾아보기...", L"Browse..."));
    item(SS_LEFT, 22, 90, 268, 36, static_cast<WORD>(-1), 0x0082,
         T(L"이 PC의 프로그램은 그 폴더를 읽기 전용으로 붙여 VM에서 실행합니다(경로 뒤에 인수를 붙여도 됩니다). cmd.exe 처럼 VM 안 프로그램은 그대로 적습니다.",
                        L"A program of this PC runs in the VM from its own folder, put in read-only (arguments may follow the path). Write a program inside the VM, such as cmd.exe, as it is."));
    // The screen size (D-20261110-02): the VM's own virtual monitor, set once it runs; a running VM's card menu changes it.
    item(SS_LEFT, 10, 133, 70, 10, static_cast<WORD>(-1), 0x0082, T(L"화면 크기", L"Screen size"));
    item(CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP | WS_GROUP, 82, 131, 120, 90, kResolutionList, 0x0085, L"");
    item(BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP, 182, 156, 52, 15, IDOK, 0x0080, T(L"만들기", L"Create"));
    item(BS_PUSHBUTTON | WS_TABSTOP, 238, 156, 52, 15, IDCANCEL, 0x0080, T(L"취소", L"Cancel"));
    const INT_PTR answer = DialogBoxIndirectParamW(nullptr, reinterpret_cast<LPCDLGTEMPLATEW>(t.data()), owner, new_vm_dialog,
                                                   reinterpret_cast<LPARAM>(&choice));
    if (answer == -1)
        say(T(L"새 VM 창을 열지 못했습니다(Windows 오류 ", L"The New VM dialog did not open (Windows error ") + std::to_wstring(GetLastError()) + L").");
    if (answer != IDOK) return false;
    // One line of readable text: control characters become spaces; the launcher trims and limits it again.
    for (auto& c : choice.name) {
        if (c < 0x20) c = L' ';
        if (c == L'"') c = L'\'';
    }
    return true;
}
// One start at a time: concurrent starts race for the logged-on desktop (I-99). Says why when blocked.
bool start_blocked() {
    if (shared.starting > 0) return true;
    if ((other_start = recorded_start()) == 0) return false;
    say((language == Language::ko ? L"앞서 시작한 새 VM이 아직 준비 중입니다(PowerShell pid " : L"A new VM started earlier is still being prepared (PowerShell pid ") +
        std::to_wstring(other_start) + T(L"). 끝난 뒤 다시 누르세요.", L"). Try again once it is done."));
    return true;
}
std::wstring joined(const std::vector<std::wstring>& paths) {
    std::wstring text;
    for (const auto& path : paths) text += (text.empty() ? L"" : L"|") + path;
    return text;
}
void new_vm(const Mounts& mounts = {}, const std::wstring& name = {}, const std::wstring& program = {}, const std::wstring& resolution = {}) {
    if (start_blocked()) return;
    std::wstring command, log_path;
    if (!launcher.empty()) {
        // The launcher's start also waits for the agent and prepares the logged-on desktop (D-20261029-03).
        wchar_t system[MAX_PATH]{};
        GetSystemDirectoryW(system, MAX_PATH);
        command = quote(std::wstring(system) + L"\\WindowsPowerShell\\v1.0\\powershell.exe") +
                  L" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + quote(launcher) + L" start -NoViewer -Root " + quote(root);
        if (trial) command += L" -Trial";
        if (!mounts.read_only.empty()) command += L" -Share " + quote(joined(mounts.read_only));
        if (!mounts.writable.empty()) command += L" -ShareWritable " + quote(joined(mounts.writable));
        if (!name.empty()) command += L" -Name:" + quote(name);
        // The program's window is the view: the launcher prepares no logged-on desktop for it.
        if (!program.empty()) command += L" -Program:" + quote(program);
        if (!resolution.empty()) command += L" -Resolution " + resolution;  // one of kResolutions: digits and x only
        const auto folder = root + L".launcher";
        CreateDirectoryW(folder.c_str(), nullptr);
        SYSTEMTIME now{};
        GetLocalTime(&now);
        wchar_t log_name[96]{};
        swprintf_s(log_name, L"\\hub-start-%04u%02u%02u-%02u%02u%02u-%lu-%u.log", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute,
                   now.wSecond, GetCurrentProcessId(), ++start_sequence);
        log_path = folder + log_name;
    } else {
        command = quote(dbictl) + L" workspace start --root " + quote(root) + L" --memory-mb 4096 --viewer --confirm-start";
        if (!name.empty()) command += L" --label " + quote(name);
        if (trial) command += L" --trial-unverified-build";
    }
    start_tick = GetTickCount64();
    ++shared.starting;
    const Language lang = language;
    const std::wstring record_path = start_record_path();  // the worker's own copy: it may outlive the window
    if (!spawn(Action::start, {}, [command, log_path, lang, record_path] {
            // The count goes down before the result is posted, so the UI that handles it sees 새 VM free again.
            struct Done {
                bool counted = true;
                void now() { if (counted) { counted = false; --shared.starting; } }
                ~Done() { now(); }
            } done;
            if (log_path.empty()) {
                const auto outcome = run(command, 120000, true);
                const auto json = parse(outcome.output);
                const bool ok = outcome.finished && outcome.code == 0 && hub::ok_flag(json);
                done.now();
                finish(Action::start, {}, ok,
                       ok ? ui::pick(lang, L"새 VM을 요청했습니다. 처음이면 이미지 준비에 수 분 걸립니다.",
                                     L"New VM requested. The first one takes a few minutes to prepare the image.")
                          : ui::pick(lang, L"새 VM을 시작하지 못했습니다: ", L"Could not start the new VM: ") + reason(json, outcome, lang));
                return;
            }
            SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
            HANDLE log = CreateFileW(log_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inheritable, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            // No time limit of our own: the launcher has one (-TimeoutMinutes), and a start reported as failed while
            // it still runs would free 새 VM for a second, racing one. The record outlives this overview.
            DWORD child = 0;
            const auto outcome = run(command, INFINITE, false, log == INVALID_HANDLE_VALUE ? nullptr : log,
                                     [&child, &record_path](HANDLE process, DWORD pid) {
                                         child = pid;
                                         write_start_record(record_path, process, pid);
                                     });
            if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
            if (child) remove_start_record(record_path, child);
            const bool ok = outcome.finished && (outcome.code == 0 || outcome.code == 3);
            const std::wstring record = ui::pick(lang, L" 기록: ", L" Log: ") + log_path;
            done.now();
            finish(Action::start, {}, ok,
                   !ok ? ui::pick(lang, L"새 VM을 시작하지 못했습니다(", L"Could not start the new VM (") + reason(Json(), outcome, lang) + L")." + record
                       : outcome.code == 3
                           ? ui::pick(lang, L"새 VM은 켜졌지만 붙이지 못한 폴더·파일, 띄우지 못한 프로그램(또는 네트워크, 화면 크기, 진짜 바탕화면)이 있습니다.",
                                      L"The new VM runs, but a folder, file, program, the network, the screen size or the logged-on desktop did not make it in.") + record
                           : std::wstring(ui::pick(lang, L"새 VM이 준비됐습니다.", L"The new VM is ready.")));
        })) {
        --shared.starting;
        say(T(L"새 VM 작업을 시작하지 못했습니다.", L"Could not start the new VM."));
        return;
    }
    say(!program.empty() ? T(L"새 VM을 요청했습니다. 켜지면 고른 프로그램 창이 뜹니다(처음이면 수 분).",
                             L"New VM requested. Its program window opens once it runs (a few minutes the first time).")
        : mounts.empty() ? T(L"호환성 검증이 필요하면 검증용 VM이 먼저 나타났다가 자동으로 닫힙니다.",
                             L"If Windows needs a compatibility check, a temporary VM appears first and closes automatically.")
                         : T(L"새 VM을 요청했습니다. 고른 폴더·파일은 VM이 켜진 뒤 VM 바탕화면에 붙습니다(처음이면 수 분).",
                             L"New VM requested. The chosen folders and files appear on its desktop once it runs (a few minutes the first time)."));
}
// 새 VM: a menu under the button. Folders and files need the launcher (it shares them once the VM runs).
void new_vm_menu(HWND window) {
    if (start_blocked()) return;
    HMENU menu = CreatePopupMenu();
    if (!menu) { new_vm(); return; }
    const UINT needs_launcher = (launcher.empty() || !com_ready) ? MF_GRAYED : 0u;
    AppendMenuW(menu, MF_STRING, kMenuPlain, T(L"새 VM...", L"New VM..."));
    AppendMenuW(menu, MF_STRING | needs_launcher, kMenuFolders, T(L"폴더를 붙인 새 VM...", L"New VM with folders..."));
    AppendMenuW(menu, MF_STRING | needs_launcher, kMenuFiles, T(L"파일을 붙인 새 VM...", L"New VM with files..."));
    RECT button{};
    GetWindowRect(buttons[0], &button);
    const int choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, button.left, button.bottom + 2, 0, window, nullptr);
    DestroyMenu(menu);
    if (choice != kMenuPlain && choice != kMenuFolders && choice != kMenuFiles) return;
    Mounts mounts;
    if (choice != kMenuPlain && !pick_paths(window, choice == kMenuFolders, mounts)) return;
    NewVmChoice vm;
    vm.program_allowed = !launcher.empty();
    if (!ask_new_vm(window, vm)) return;
    new_vm(mounts, vm.name, vm.program, vm.resolution);
}
// A running VM's screen size (D-20261110-02): the launcher's `resolution` sets the VM's virtual monitor and answers
// 0 once the VM's screen is at that size.
void resize_vm(const std::string& id, const std::wstring& size) {
    auto found = vms.find(id);
    if (found == vms.end() || launcher.empty() || found->second.resizing) return;
    const auto label = wide(found->second.row.label);
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    const auto command = quote(std::wstring(system) + L"\\WindowsPowerShell\\v1.0\\powershell.exe") +
                         L" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + quote(launcher) + L" resolution -Root " + quote(root) +
                         L" -Id " + wide(id) + L" -Resolution " + size;
    const Language lang = language;
    if (!spawn(Action::resize, id, [command, id, label, size, lang] {
            const auto outcome = run(command, hub::kResizeWaitMs, true);
            const bool ok = outcome.finished && outcome.code == 0;
            finish(Action::resize, id, ok,
                   label + L" · " + hub::resize_message(size, outcome.started, outcome.finished, outcome.code, lang));
        })) {
        say(T(L"화면 크기 작업을 시작하지 못했습니다.", L"Could not start the screen size change."));
        return;
    }
    found->second.resizing = true;
    say(label + T(L": 화면 크기를 바꾸는 중입니다(처음이면 약 10초)...", L": changing the screen size (about 10 s the first time)..."));
}

// ---------------------------------------------------------------- list, layout, painting

void apply_list() {
    Json json;
    {
        std::lock_guard guard(shared.lock);
        if (!shared.list_ready) return;
        json = std::move(shared.list);
        shared.list_ready = false;
    }
    list = hub::list_state(json);
    if (list == hub::ListState::failed) {
        // A busy broker pipe or a timeout says nothing about the workspaces: keep the cards.
        const auto code = hub::error_code(json);
        list_problem = (language == Language::ko ? L"VM 목록을 잠시 읽지 못했습니다(" : L"Could not read the VM list just now (") +
                       (code.empty() ? std::wstring(T(L"응답 없음", L"no answer")) : wide(code)) + T(L"). 다시 시도합니다.", L"). Trying again.");
        return;
    }
    list_seen = true;
    list_problem.clear();
    const auto rows = hub::rows_from_list(json);
    std::map<std::string, bool> seen;
    order.clear();
    for (const auto& row : rows) {
        auto& vm = vms[row.id];
        if (row.container != vm.row.container) {
            retire(vm.stream);
            vm.has_vmid = !row.container.empty() &&
                          CLSIDFromString((L"{" + wide(row.container) + L"}").c_str(), &vm.vmid) == NOERROR &&
                          !IsEqualGUID(vm.vmid, GUID{});
        }
        vm.row = row;
        seen[row.id] = true;
        order.push_back(row.id);
    }
    for (auto it = vms.begin(); it != vms.end();) {
        if (seen.count(it->first)) { ++it; continue; }
        retire(it->second.stream);
        it = vms.erase(it);
    }
    if (!vms.count(selected)) selected.clear();
    sync_streams();
}

// Buttons: owner-drawn, labelled with an icon and a word (the 설정 button with the icon alone).
struct ButtonLook { wchar_t glyph; const wchar_t* ko; const wchar_t* en; bool primary; bool icon_only; };
ButtonLook button_look(int index) {
    switch (index) {
    case 0: return {ui::glyph::add, L"새 VM", L"New VM", true, false};
    case 1: return {ui::glyph::open, L"열기", L"Open", false, false};
    case 2: return {ui::glyph::power, L"끄기", L"Stop", false, false};
    default: return {ui::glyph::settings, L"설정", L"Settings", false, true};
    }
}
int text_width(HDC dc, HFONT font, const std::wstring& text) {
    HGDIOBJ old = SelectObject(dc, font);
    SIZE size{};
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
    SelectObject(dc, old);
    return size.cx;
}
void relayout(HWND window) {
    RECT client{};
    GetClientRect(window, &client);
    const int header = scaled(window, kHeader), footer = scaled(window, kFooter), margin = scaled(window, kMargin);
    const int height = scaled(window, kButtonHeight), gap = scaled(window, 8);
    // Right to left: 설정 (square), then 끄기, 열기, 새 VM sized to their words.
    HDC dc = GetDC(window);
    int right = client.right - margin;
    for (int i = kButtons - 1; i >= 0; --i) {
        const auto look = button_look(i);
        const int width = look.icon_only ? height
            : scaled(window, 16 + 8 + 14 * 2) + text_width(dc, fonts.text, ui::pick(language, look.ko, look.en));
        SetWindowPos(buttons[i], nullptr, right - width, (header - height) / 2, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        right -= width + (i == kButtons - 1 ? gap * 2 : gap);
    }
    ReleaseDC(window, dc);
    const int pad = scaled(window, kCardPad);
    cells = hub::layout(0, header, client.right, client.bottom - header - footer, order.size(), scaled(window, kGap), scaled(window, kCaption));
    hub::center(cells, 0, client.right);
    cards.clear();
    for (const auto& cell : cells) cards.push_back({cell.left - pad, cell.top - pad, cell.right + pad, cell.bottom + pad / 2});
}
void draw_text(HDC dc, const std::wstring& text, RECT rect, HFONT with, COLORREF color, UINT format) {
    HGDIOBJ old = SelectObject(dc, with);
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rect, format | DT_NOPREFIX);
    SelectObject(dc, old);
}
void fill(HDC dc, const RECT& rect, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
}
COLORREF tone_color(hub::Tone tone) {
    switch (tone) {
    case hub::Tone::good: return colors.good;
    case hub::Tone::busy: return colors.busy;
    case hub::Tone::info: return colors.accent;
    case hub::Tone::bad: return colors.bad;
    default: return colors.idle;
    }
}
// One button at `rect` in `dc` (client coordinates of `dc`): background, label and focus ring.
void paint_button(HWND window, HDC dc, RECT rect, int index, bool pressed, bool focused) {
    const auto look = button_look(index);
    const bool enabled = buttons[index] && IsWindowEnabled(buttons[index]);
    const bool hot = button_hot[index] && enabled;
    fill(dc, rect, colors.header);
    SetBkMode(dc, TRANSPARENT);
    const float radius = static_cast<float>(scaled(window, 5));
    COLORREF ink = enabled ? colors.text : colors.disabled_text;
    if (look.primary && enabled) {
        ui::round_rect(dc, rect, radius, pressed ? colors.accent_pressed : hot ? colors.accent_hover : colors.accent);
        ink = colors.accent_text;
    } else if (look.icon_only) {
        if (hot || pressed) ui::round_rect(dc, rect, radius, pressed ? colors.button_pressed : colors.button_hover);
    } else {
        ui::round_rect(dc, rect, radius, pressed ? colors.button_pressed : hot ? colors.button_hover : colors.button, colors.button_border, 1.0f);
    }
    const std::wstring icon(1, look.glyph), word = look.icon_only ? std::wstring() : ui::pick(language, look.ko, look.en);
    const int icon_width = text_width(dc, fonts.icon, icon), word_width = word.empty() ? 0 : text_width(dc, fonts.text, word);
    const int spacing = word.empty() ? 0 : scaled(window, 8);
    const int left = rect.left + ((rect.right - rect.left) - (icon_width + spacing + word_width)) / 2;
    draw_text(dc, icon, {left, rect.top, left + icon_width, rect.bottom}, fonts.icon, ink, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    if (!word.empty())
        draw_text(dc, word, {left + icon_width + spacing, rect.top, rect.right, rect.bottom}, fonts.text, ink, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    if (focused) {
        RECT ring = rect;
        InflateRect(&ring, -1, -1);
        Gdiplus::Graphics graphics(dc);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::GraphicsPath path;
        ui::rounded_path(path, Gdiplus::RectF(static_cast<float>(ring.left), static_cast<float>(ring.top),
                                              static_cast<float>(ring.right - ring.left - 1), static_cast<float>(ring.bottom - ring.top - 1)), radius);
        Gdiplus::Pen pen(ui::color(colors.text), 2.0f);
        graphics.DrawPath(&pen, &path);
    }
}
// The card of VM `i`.
void paint_card(HWND window, HDC dc, size_t i) {
    const Vm& vm = vms.at(order[i]);
    const auto& cell = cells[i];
    const auto& card = cards[i];
    const bool is_selected = order[i] == selected;
    const RECT card_rect{card.left, card.top, card.right, card.bottom};
    const float radius = static_cast<float>(scaled(window, 8));
    if (is_selected) ui::round_rect(dc, card_rect, radius, colors.card, colors.accent, static_cast<float>(scaled(window, 2)));
    else ui::round_rect(dc, card_rect, radius, colors.card, static_cast<int>(i) == hovered ? colors.card_hover : colors.card_border, 1.0f);
    const int caption = scaled(window, kCaption);
    RECT picture{cell.left, cell.top, cell.right, cell.bottom - caption};
    ui::round_rect(dc, picture, static_cast<float>(scaled(window, 4)), colors.picture);
    hub::Picture kind = hub::Picture::none;
    hub::Size frame{};
    bool connected = false;
    bool drawn = false;
    if (vm.stream) {
        Stream& stream = *vm.stream;
        AcquireSRWLockShared(&stream.lock);
        connected = stream.connected;
        if (stream.width && stream.height && stream.pixels.size() == static_cast<size_t>(stream.width) * stream.height * 4) {
            frame = stream.frame;
            kind = stream.mode == static_cast<uint32_t>(wire::Mode::screen) ? hub::Picture::screen : hub::Picture::windows;
            const auto place = wire::place(picture.right - picture.left, picture.bottom - picture.top, stream.width, stream.height, 4.0);
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            info.bmiHeader.biWidth = static_cast<LONG>(stream.width);
            info.bmiHeader.biHeight = -static_cast<LONG>(stream.height);
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = BI_RGB;
            SetStretchBltMode(dc, HALFTONE);
            SetBrushOrgEx(dc, 0, 0, nullptr);
            StretchDIBits(dc, picture.left + place.left, picture.top + place.top, place.width, place.height, 0, 0,
                          static_cast<int>(stream.width), static_cast<int>(stream.height), stream.pixels.data(), &info, DIB_RGB_COLORS, SRCCOPY);
            drawn = true;
        }
        ReleaseSRWLockShared(&stream.lock);
    }
    const bool stopping = vm.stop_requested && vm.row.state == "Running";
    const auto text = stopping ? std::wstring(T(L"끄는 중", L"Stopping"))
                               : hub::state_text(vm.row.state, vm.window_open, vm.opening, connected, kind, language, frame);
    const auto tone = stopping ? hub::Tone::idle : hub::state_tone(vm.row.state, vm.window_open, vm.opening, connected, kind);
    if (!drawn) {
        const bool taken = vm.row.state == "Running" && !vm.window_open && !vm.opening && vm.busy;
        const auto note = taken ? std::wstring(T(L"다른 창이 이 VM 화면을 쓰고 있습니다", L"Another window is using this VM's screen")) : text;
        const wchar_t symbol = stopping || vm.row.state == "Stopping" ? ui::glyph::power
            : vm.window_open || vm.opening ? ui::glyph::open
            : vm.row.state == "Running" ? ui::glyph::monitor : ui::glyph::sync;
        const int middle = (picture.top + picture.bottom) / 2;
        draw_text(dc, std::wstring(1, symbol), {picture.left, picture.top, picture.right, middle + scaled(window, 6)}, fonts.icon_large,
                  colors.picture_text, DT_SINGLELINE | DT_CENTER | DT_BOTTOM);
        draw_text(dc, note, {picture.left + scaled(window, 8), middle + scaled(window, 12), picture.right - scaled(window, 8), picture.bottom},
                  fonts.note, colors.picture_text, DT_SINGLELINE | DT_CENTER | DT_TOP | DT_END_ELLIPSIS);
    }
    const int top = cell.bottom - caption + scaled(window, 6);
    const int line = scaled(window, 21);
    draw_text(dc, wide(vm.row.label), {cell.left + scaled(window, 2), top, cell.right, top + line}, fonts.strong, colors.text,
              DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    const int dot = scaled(window, 4);
    ui::dot(dc, cell.left + scaled(window, 2) + dot, top + line + line / 2, dot, tone_color(tone));
    draw_text(dc, text, {cell.left + scaled(window, 2) + dot * 2 + scaled(window, 7), top + line, cell.right, top + line * 2}, fonts.note, colors.muted,
              DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
}
// Draws the whole client area (not the buttons, which are child windows) into `dc`.
void render(HWND window, HDC dc, const RECT& client) {
    SetBkMode(dc, TRANSPARENT);
    const int header = scaled(window, kHeader), footer = scaled(window, kFooter), margin = scaled(window, kMargin);
    fill(dc, client, colors.window);
    // Header: the mark, the name and how many VMs.
    fill(dc, {0, 0, client.right, header}, colors.header);
    fill(dc, {0, header - 1, client.right, header}, colors.divider);
    const int mark = scaled(window, 22);
    ui::mark(dc, margin, (header - mark) / 2, mark, colors.accent, colors.idle);
    const int name_left = margin + mark + scaled(window, 10);
    const std::wstring name = L"Wintainer";
    const int name_width = text_width(dc, fonts.title, name);
    draw_text(dc, name, {name_left, 0, name_left + name_width, header}, fonts.title, colors.text, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    RECT first_button{};
    GetWindowRect(buttons[0], &first_button);
    MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&first_button), 2);
    if (list_seen) {
        const std::wstring count = language == Language::ko ? L"VM " + std::to_wstring(order.size()) + L"대"
            : std::to_wstring(order.size()) + (order.size() == 1 ? L" VM" : L" VMs");
        const int count_left = name_left + name_width + scaled(window, 12);
        draw_text(dc, count, {count_left, 0, first_button.left - scaled(window, 8), header}, fonts.text, colors.muted,
                  DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    }
    // Footer: the status line, and the keys on the right.
    const RECT foot{0, client.bottom - footer, client.right, client.bottom};
    fill(dc, foot, colors.header);
    fill(dc, {0, foot.top, client.right, foot.top + 1}, colors.divider);
    const std::wstring keys = order.empty() ? std::wstring(T(L"Ctrl+N 새 VM · F5 새로 고침", L"Ctrl+N new VM · F5 refresh"))
                                            : std::wstring(T(L"Enter 열기 · Del 끄기 · F5 새로 고침", L"Enter open · Del stop · F5 refresh"));
    const int keys_width = text_width(dc, fonts.note, keys);
    const bool keys_fit = client.right > keys_width * 3;
    if (keys_fit)
        draw_text(dc, keys, {client.right - margin - keys_width, foot.top, client.right - margin, foot.bottom}, fonts.note, colors.muted,
                  DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
    const int status_right = keys_fit ? client.right - margin - keys_width - scaled(window, 16) : client.right - margin;
    if (shared.starting > 0) ui::dot(dc, margin + scaled(window, 4), (foot.top + foot.bottom) / 2, scaled(window, 4), colors.busy);
    const int status_left = margin + (shared.starting > 0 ? scaled(window, 16) : 0);
    draw_text(dc, status_line(), {status_left, foot.top, status_right, foot.bottom}, fonts.note, colors.text,
              DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    // Body.
    if (order.empty()) {
        const RECT body{0, header, client.right, client.bottom - footer};
        const int middle = (body.top + body.bottom) / 2;
        const bool waiting = list == hub::ListState::failed && !list_seen;
        draw_text(dc, std::wstring(1, waiting ? ui::glyph::sync : ui::glyph::monitor), {0, body.top, client.right, middle - scaled(window, 18)},
                  fonts.icon_large, colors.muted, DT_SINGLELINE | DT_CENTER | DT_BOTTOM);
        draw_text(dc, waiting ? T(L"VM 목록을 읽는 중...", L"Reading the VM list...") : T(L"켜진 VM이 없습니다", L"No VM is running"),
                  {0, middle - scaled(window, 12), client.right, middle + scaled(window, 14)}, fonts.heading, colors.text,
                  DT_SINGLELINE | DT_CENTER | DT_VCENTER);
        if (!waiting)
            draw_text(dc, T(L"위의 '새 VM'으로 켭니다. 처음 한 번은 이미지 준비로 몇 분 걸립니다.",
                            L"Start one with New VM above. The very first one takes a few minutes to prepare the image."),
                      {margin, middle + scaled(window, 18), client.right - margin, middle + scaled(window, 42)}, fonts.text, colors.muted,
                      DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS);
        return;
    }
    HRGN clip = CreateRectRgn(0, header, client.right, client.bottom - footer);
    SelectClipRgn(dc, clip);
    for (size_t i = 0; i < order.size() && i < cells.size() && i < cards.size(); ++i) paint_card(window, dc, i);
    SelectClipRgn(dc, nullptr);
    DeleteObject(clip);
}
void paint(HWND window) {
    PAINTSTRUCT ps{};
    HDC target = BeginPaint(window, &ps);
    RECT client{};
    GetClientRect(window, &client);
    HDC dc = CreateCompatibleDC(target);
    HBITMAP canvas = CreateCompatibleBitmap(target, (std::max)(1L, client.right), (std::max)(1L, client.bottom));
    HGDIOBJ old_bitmap = SelectObject(dc, canvas);
    render(window, dc, client);
    BitBlt(target, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old_bitmap);
    DeleteObject(canvas);
    DeleteDC(dc);
    EndPaint(window, &ps);
}
void draw_item(HWND window, const DRAWITEMSTRUCT& item) {
    const int index = static_cast<int>(item.CtlID) - kNewButton;
    if (index < 0 || index >= kButtons) return;
    const RECT rect{0, 0, item.rcItem.right - item.rcItem.left, item.rcItem.bottom - item.rcItem.top};
    HDC dc = CreateCompatibleDC(item.hDC);
    HBITMAP canvas = CreateCompatibleBitmap(item.hDC, (std::max)(1L, rect.right), (std::max)(1L, rect.bottom));
    HGDIOBJ old_bitmap = SelectObject(dc, canvas);
    paint_button(window, dc, rect, index, (item.itemState & ODS_SELECTED) != 0,
                 (item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT));
    BitBlt(item.hDC, item.rcItem.left, item.rcItem.top, rect.right, rect.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old_bitmap);
    DeleteObject(canvas);
    DeleteDC(dc);
}
// Hover for the owner-drawn buttons (they get no hot state of their own).
LRESULT CALLBACK button_procedure(HWND button, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR index, DWORD_PTR) {
    if (index < static_cast<UINT_PTR>(kButtons)) {
        if (message == WM_MOUSEMOVE && !button_hot[index]) {
            button_hot[index] = true;
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, button, 0};
            TrackMouseEvent(&track);
            InvalidateRect(button, nullptr, FALSE);
        } else if (message == WM_MOUSELEAVE) {
            button_hot[index] = false;
            InvalidateRect(button, nullptr, FALSE);
        } else if (message == WM_NCDESTROY) {
            RemoveWindowSubclass(button, button_procedure, index);
        }
    }
    return DefSubclassProc(button, message, wparam, lparam);
}
// Replaces `path` with `bytes` through a temporary file. Only the overview's own files reach here: both
// paths were checked not to exist at start.
void replace_file(const std::wstring& path, const void* first, DWORD first_size, const void* second, DWORD second_size,
                  const void* third, DWORD third_size) {
    const auto temporary = path + L".tmp";
    HANDLE out = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    bool ok = WriteFile(out, first, first_size, &written, nullptr) && written == first_size;
    if (ok && second_size) ok = WriteFile(out, second, second_size, &written, nullptr) && written == second_size;
    if (ok && third_size) ok = WriteFile(out, third, third_size, &written, nullptr) && written == third_size;
    CloseHandle(out);
    if (ok) MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}
// --snapshot: the same drawing as a 32-bit BMP, buttons included, so the overview can be checked where no
// screen can be captured (a disconnected session) and attached to a report.
void write_snapshot(HWND window) {
    if (snapshot_path.empty()) return;
    RECT client{};
    GetClientRect(window, &client);
    if (client.right <= 0 || client.bottom <= 0) return;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = client.right;
    info.bmiHeader.biHeight = -client.bottom;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP canvas = dc ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (!canvas || !bits) {
        if (canvas) DeleteObject(canvas);
        if (dc) DeleteDC(dc);
        return;
    }
    HGDIOBJ old_bitmap = SelectObject(dc, canvas);
    render(window, dc, client);
    for (int i = 0; i < kButtons; ++i) {
        RECT rect{};
        GetWindowRect(buttons[i], &rect);
        MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&rect), 2);
        paint_button(window, dc, rect, i, false, false);
    }
    GdiFlush();
    const DWORD image = static_cast<DWORD>(client.right) * static_cast<DWORD>(client.bottom) * 4;
    BITMAPFILEHEADER file{};
    file.bfType = 0x4D42;  // "BM"
    file.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    file.bfSize = file.bfOffBits + image;
    replace_file(snapshot_path, &file, sizeof(file), &info.bmiHeader, sizeof(info.bmiHeader), bits, image);
    SelectObject(dc, old_bitmap);
    DeleteObject(canvas);
    DeleteDC(dc);
}
// --report: cards with their screen rectangles, states and stream counters.
void write_report(HWND window) {
    if (report_path.empty()) return;
    Json tiles = Json::array();
    for (size_t i = 0; i < order.size() && i < cells.size(); ++i) {
        const Vm& vm = vms.at(order[i]);
        POINT corners[2] = {{cells[i].left, cells[i].top}, {cells[i].right, cells[i].bottom}};
        MapWindowPoints(window, nullptr, corners, 2);
        Json tile{{"id", vm.row.id}, {"label", vm.row.label}, {"state", vm.row.state}, {"container_id", vm.row.container},
                  {"screen_rect", {corners[0].x, corners[0].y, corners[1].x, corners[1].y}}, {"window_open", vm.window_open},
                  {"opening", vm.opening}, {"stop_requested", vm.stop_requested}, {"streaming", static_cast<bool>(vm.stream)},
                  {"busy", vm.busy}, {"bind_failures", vm.failures}};
        if (vm.stream) {
            tile["bound"] = vm.stream->bound.load();
            tile["connected"] = vm.stream->connected.load();
            tile["frames"] = vm.stream->frames.load();
            tile["connections"] = vm.stream->connections.load();
            const char* error = vm.stream->error.load();
            tile["last_error"] = error ? error : "";
            AcquireSRWLockShared(&vm.stream->lock);
            tile["thumbnail"] = {vm.stream->width, vm.stream->height};
            tile["mode"] = vm.stream->mode == static_cast<uint32_t>(wire::Mode::screen) ? "screen" : vm.stream->mode ? "windows" : "none";
            ReleaseSRWLockShared(&vm.stream->lock);
        }
        tiles.push_back(std::move(tile));
    }
    const Json report{{"kind", "wintainer.overview"}, {"pid", GetCurrentProcessId()},
                      {"list", list == hub::ListState::ok ? "ok" : list == hub::ListState::no_broker ? "no_broker" : "failed"},
                      {"selected", selected}, {"status", narrow(status_line())}, {"starting", shared.starting.load()},
                      {"language", ui::language_code(language)}, {"language_setting", language_setting}, {"theme", colors.dark ? "dark" : "light"}, {"theme_setting", theme_setting},
                      {"retiring", retiring.size()}, {"tiles", tiles},
                      {"prepare", {{"running", prepare_running.load()}, {"working", !prepare_line.empty()}, {"scheduled", next_prepare != 0},
                                   {"runs", prepare_runs.load()}, {"last_exit", prepare_last_exit.load()},
                                   {"elapsed_ms", prepare_running ? GetTickCount64() - prepare_started.load() : 0ull}}}};
    const auto text = report.dump(2, ' ', false, Json::error_handler_t::replace) + "\n";
    replace_file(report_path, text.data(), static_cast<DWORD>(text.size()), nullptr, 0, nullptr, 0);
}
// Repaints only the cards whose stream changed.
void invalidate_dirty(HWND window) {
    for (size_t i = 0; i < order.size() && i < cards.size(); ++i) {
        const Vm& vm = vms.at(order[i]);
        if (!vm.stream || !vm.stream->dirty.exchange(false)) continue;
        const RECT card{cards[i].left, cards[i].top, cards[i].right, cards[i].bottom};
        InvalidateRect(window, &card, FALSE);
    }
}
void invalidate_all(HWND window) {
    InvalidateRect(window, nullptr, FALSE);
    for (HWND button : buttons) if (button) InvalidateRect(button, nullptr, FALSE);
}
// A choice made here is this window's from now on (also over WINTAINER_LANG / WINTAINER_THEME from its start) and is
// saved for the next start.
void set_language(HWND window, const std::string& setting) {
    if (!save_setting([&setting](const std::string& old) { return ui::with_language(old, setting); }))
        say(T(L"설정을 저장하지 못했습니다(이번 창에만 적용).", L"Could not save the setting (this window only)."));
    language_setting = ui::parse_language(setting) ? setting : "auto";
    language = ui::resolve_language(std::nullopt, language_setting, windows_korean());
    share_settings();
    make_fonts(window);
    for (int i = 0; i < kButtons; ++i) {
        const auto look = button_look(i);
        SetWindowTextW(buttons[i], ui::pick(language, look.ko, look.en));
    }
    SetWindowTextW(window, T(L"Wintainer - 모아 보기", L"Wintainer - Overview"));
    relayout(window);
    invalidate_all(window);
}
void set_theme(HWND window, const std::string& setting) {
    if (!save_setting([&setting](const std::string& old) { return ui::with_theme(old, setting); }))
        say(T(L"설정을 저장하지 못했습니다(이번 창에만 적용).", L"Could not save the setting (this window only)."));
    theme_setting = ui::parse_dark(setting) ? setting : "auto";
    theme_override.reset();
    apply_theme(window);
    invalidate_all(window);
}
void settings_menu(HWND window) {
    HMENU menu = CreatePopupMenu(), languages = CreatePopupMenu(), themes = CreatePopupMenu();
    if (!menu || !languages || !themes) {
        for (HMENU made : {menu, languages, themes}) if (made) DestroyMenu(made);
        return;
    }
    AppendMenuW(languages, MF_STRING, kMenuLanguageAuto, T(L"자동 (Windows 표시 언어)", L"Automatic (Windows display language)"));
    AppendMenuW(languages, MF_STRING, kMenuLanguageKo, L"한국어");
    AppendMenuW(languages, MF_STRING, kMenuLanguageEn, L"English");
    CheckMenuRadioItem(languages, kMenuLanguageAuto, kMenuLanguageEn,
                       language_setting == "ko" ? kMenuLanguageKo : language_setting == "en" ? kMenuLanguageEn : kMenuLanguageAuto, MF_BYCOMMAND);
    AppendMenuW(themes, MF_STRING, kMenuThemeAuto, T(L"자동 (Windows 앱 모드)", L"Automatic (Windows app mode)"));
    AppendMenuW(themes, MF_STRING, kMenuThemeLight, T(L"밝게", L"Light"));
    AppendMenuW(themes, MF_STRING, kMenuThemeDark, T(L"어둡게", L"Dark"));
    CheckMenuRadioItem(themes, kMenuThemeAuto, kMenuThemeDark,
                       theme_setting == "light" ? kMenuThemeLight : theme_setting == "dark" ? kMenuThemeDark : kMenuThemeAuto, MF_BYCOMMAND);
    // The language item names itself in both, so it can be found in a language one cannot read.
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(languages), T(L"언어 (Language)", L"Language (언어)"));
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(themes), T(L"테마", L"Theme"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuRefresh, T(L"새로 고침\tF5", L"Refresh\tF5"));
    RECT button{};
    GetWindowRect(buttons[3], &button);
    const int choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_TOPALIGN, button.right, button.bottom + 2, 0, window, nullptr);
    DestroyMenu(menu);  // destroys the submenus too
    switch (choice) {
    case kMenuLanguageAuto: set_language(window, "auto"); break;
    case kMenuLanguageKo: set_language(window, "ko"); break;
    case kMenuLanguageEn: set_language(window, "en"); break;
    case kMenuThemeAuto: set_theme(window, "auto"); break;
    case kMenuThemeLight: set_theme(window, "light"); break;
    case kMenuThemeDark: set_theme(window, "dark"); break;
    case kMenuRefresh: poll(); break;
    default: break;
    }
}
// A card's menu: at the mouse, or under the selected card from the keyboard (Shift+F10, the menu key).
void card_menu(HWND window, POINT screen, bool from_keyboard) {
    const Vm* vm = selected_vm();
    if (!vm) return;
    if (from_keyboard) {
        const auto found = std::find(order.begin(), order.end(), selected);
        const size_t index = static_cast<size_t>(found - order.begin());
        if (index >= cards.size()) return;
        screen = {cards[index].left + scaled(window, 24), cards[index].top + scaled(window, 24)};
        ClientToScreen(window, &screen);
    }
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING | (can_open(vm) ? 0u : MF_GRAYED), kMenuOpen, T(L"창 열기\tEnter", L"Open window\tEnter"));
    AppendMenuW(menu, MF_STRING | (can_stop(vm) ? 0u : MF_GRAYED), kMenuStop, T(L"끄기...\tDel", L"Stop...\tDel"));
    // 화면 크기 (D-20261110-02): any running VM, desktop or not; needs the launcher.
    if (HMENU sizes = CreatePopupMenu()) {
        const UINT usable = (!launcher.empty() && vm->row.state == "Running" && !vm->resizing) ? 0u : MF_GRAYED;
        for (size_t i = 0; i < std::size(kResolutions); ++i)
            AppendMenuW(sizes, MF_STRING | usable, static_cast<UINT_PTR>(kMenuResolution + static_cast<int>(i)), kResolutions[i]);
        // Attached, the submenu goes with the menu; otherwise it is ours to free.
        if (!AppendMenuW(menu, MF_POPUP | usable, reinterpret_cast<UINT_PTR>(sizes), T(L"화면 크기", L"Screen size"))) DestroyMenu(sizes);
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuCopyId, T(L"ID 복사", L"Copy ID"));
    const std::string id = selected;  // the menu's message loop may replace the selection
    const int choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, screen.x, screen.y, 0, window, nullptr);
    DestroyMenu(menu);  // destroys the submenu too
    if (choice >= kMenuResolution && choice < kMenuResolution + static_cast<int>(std::size(kResolutions))) {
        resize_vm(id, kResolutions[choice - kMenuResolution]);
        return;
    }
    switch (choice) {
    case kMenuOpen: open_vm(id); break;
    case kMenuStop: stop_vm(window, id); break;
    case kMenuCopyId:
        if (copy_text(window, wide(id))) say((language == Language::ko ? L"ID를 복사했습니다: " : L"Copied the ID: ") + wide(id));
        break;
    default: break;
    }
}
void select_index(HWND window, int index) {
    const std::string next = index >= 0 && static_cast<size_t>(index) < order.size() ? order[static_cast<size_t>(index)] : std::string();
    if (next == selected) return;
    selected = next;
    update_buttons();
    InvalidateRect(window, nullptr, FALSE);
}
int selected_index() {
    const auto found = std::find(order.begin(), order.end(), selected);
    return found == order.end() ? -1 : static_cast<int>(found - order.begin());
}
void add_tooltips(HWND window) {
    tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
                              CW_USEDEFAULT, CW_USEDEFAULT, window, nullptr, nullptr, nullptr);
    if (!tooltip) return;
    for (HWND button : buttons) {
        TOOLINFOW tool{};
        tool.cbSize = sizeof(tool);
        tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        tool.hwnd = window;
        tool.uId = reinterpret_cast<UINT_PTR>(button);
        tool.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(tooltip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
    }
}
const wchar_t* tooltip_text(HWND button) {
    if (button == buttons[0]) return T(L"새 VM 켜기 (Ctrl+N)", L"Start a new VM (Ctrl+N)");
    if (button == buttons[1]) return T(L"고른 VM의 창 열기 (Enter)", L"Open the selected VM's window (Enter)");
    if (button == buttons[2]) return T(L"고른 VM 끄기 (Delete)", L"Stop the selected VM (Delete)");
    if (button == buttons[3]) return T(L"설정: 언어, 테마", L"Settings: language, theme");
    return L"";
}

LRESULT handle(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_CREATE: {
        apply_theme(window);
        apply_icons(window);
        for (int i = 0; i < kButtons; ++i) {
            const auto look = button_look(i);
            buttons[i] = CreateWindowExW(0, L"BUTTON", ui::pick(language, look.ko, look.en), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 10, 10,
                                         window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kNewButton + i)), nullptr, nullptr);
            if (buttons[i]) SetWindowSubclass(buttons[i], button_procedure, static_cast<UINT_PTR>(i), 0);
        }
        add_tooltips(window);
        make_fonts(window);
        update_buttons();
        return 0;
    }
    case WM_SIZE: relayout(window); InvalidateRect(window, nullptr, FALSE); return 0;
    case WM_DRAWITEM:
        if (lparam) draw_item(window, *reinterpret_cast<const DRAWITEMSTRUCT*>(lparam));
        return TRUE;
    case WM_NOTIFY: {
        auto* header = reinterpret_cast<NMHDR*>(lparam);
        if (header && header->code == TTN_GETDISPINFOW) {
            auto* info = reinterpret_cast<NMTTDISPINFOW*>(lparam);
            info->lpszText = const_cast<wchar_t*>(tooltip_text(reinterpret_cast<HWND>(header->idFrom)));
            return 0;
        }
        break;
    }
    case WM_COMMAND:
        // Owner-drawn buttons also send BN_DOUBLECLICKED: a quick double press is one click.
        if (lparam && HIWORD(wparam) != BN_CLICKED) return 0;
        switch (LOWORD(wparam)) {
        case kNewButton: new_vm_menu(window); break;
        case kOpenButton: if (!selected.empty()) open_vm(selected); break;
        case kStopButton: if (!selected.empty()) stop_vm(window, selected); break;
        case kSettingsButton: settings_menu(window); break;
        default: return DefWindowProcW(window, message, wparam, lparam);
        }
        update_buttons();
        invalidate_all(window);
        SetFocus(window);
        return 0;
    case kListMessage:
        apply_list();
        relayout(window);
        update_buttons();
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case kStreamMessage:
        shared.repaint_posted = false;
        invalidate_dirty(window);
        return 0;
    case kActionMessage: {
        std::vector<Finished> done;
        {
            std::lock_guard guard(shared.lock);
            done.swap(shared.finished);
        }
        for (auto& item : done) {
            if (auto found = vms.find(item.id); found != vms.end()) {
                if (item.action == Action::open) found->second.opening = false;
                if (item.action == Action::resize) found->second.resizing = false;
                if (item.action == Action::stop && !item.ok) found->second.stop_requested = false;
            }
            // After a stop, prepare looks again once no VM is left (one still Stopping would defer the layer policy's delete).
            if (item.action == Action::stop && item.ok && next_prepare) prepare_after_stop = true;
            say(std::move(item.text));
        }
        sync_streams();
        poll();
        update_buttons();
        invalidate_all(window);
        return 0;
    }
    case WM_TIMER:
        if (wparam == kTimer) {
            static unsigned ticks = 0;
            ++ticks;
            // Every 2 s; every 10 s while minimized or when no broker runs (nothing to show changes fast).
            const unsigned every = IsIconic(window) || list == hub::ListState::no_broker ? 10 : 2;
            if (ticks % every == 0) poll();
            other_start = shared.starting > 0 ? 0 : recorded_start();
            // No VM left: an empty list, or no broker at all (it ends with the last VM).
            if (prepare_after_stop && (list == hub::ListState::ok || list == hub::ListState::no_broker) && vms.empty()) {
                prepare_after_stop = false;
                next_prepare = (std::min)(next_prepare, GetTickCount64() + 5000);
            }
            if (next_prepare && GetTickCount64() >= next_prepare) {
                next_prepare = GetTickCount64() + kPrepareEvery;
                start_prepare();  // sets it a minute ahead instead when it cannot start one now
            }
            read_prepare_state();
            // A stop that was accepted but left the VM Running: offer 끄기 again after 3 minutes.
            for (auto& [id, vm] : vms) {
                (void)id;
                if (vm.stop_requested && vm.row.state == "Running" && GetTickCount64() - vm.stop_requested_at > 180000) vm.stop_requested = false;
            }
            if (sync_streams()) InvalidateRect(window, nullptr, FALSE);
            update_buttons();
            write_report(window);
            if (ticks % 2 == 0) write_snapshot(window);
            RECT client{};
            GetClientRect(window, &client);
            // The header (VM count) and the footer (status) may change with time.
            RECT bar{0, 0, client.right, scaled(window, kHeader)};
            InvalidateRect(window, &bar, FALSE);
            bar = {0, client.bottom - scaled(window, kFooter), client.right, client.bottom};
            InvalidateRect(window, &bar, FALSE);
            invalidate_dirty(window);
        }
        return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN: {
        SetFocus(window);
        const int index = hub::hit(cards, GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
        if (message == WM_RBUTTONDOWN && index < 0) return 0;
        select_index(window, index);
        if (message == WM_LBUTTONDBLCLK && !selected.empty()) open_vm(selected);
        update_buttons();
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    }
    case WM_CONTEXTMENU: {
        // Shift+F10 or the menu key: both coordinates -1 (lParam may come without sign extension on x64).
        const bool from_keyboard = GET_X_LPARAM(lparam) == -1 && GET_Y_LPARAM(lparam) == -1;
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        if (!from_keyboard) {
            POINT client = point;
            ScreenToClient(window, &client);
            if (hub::hit(cards, client.x, client.y) < 0) return 0;
        }
        card_menu(window, point, from_keyboard);
        update_buttons();
        invalidate_all(window);
        return 0;
    }
    case WM_MOUSEMOVE: {
        const int index = hub::hit(cards, GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
        if (index != hovered) {
            hovered = index;
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
            TrackMouseEvent(&track);
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        if (hovered != -1) { hovered = -1; InvalidateRect(window, nullptr, FALSE); }
        return 0;
    case WM_KEYDOWN: {
        const bool control = GetKeyState(VK_CONTROL) < 0;
        switch (wparam) {
        case VK_RETURN: if (!selected.empty()) open_vm(selected); break;
        case VK_DELETE: if (!selected.empty()) stop_vm(window, selected); break;
        case VK_F5: poll(); say(T(L"목록을 다시 읽습니다.", L"Reading the list again.")); break;
        case VK_ESCAPE: select_index(window, -1); break;
        case 'N': if (control && IsWindowEnabled(buttons[0])) new_vm_menu(window); break;
        case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_HOME: case VK_END: {
            const int count = static_cast<int>((std::min)(order.size(), cards.size()));
            const int current = selected_index();
            int next = current;
            if (wparam == VK_HOME) next = count ? 0 : -1;
            else if (wparam == VK_END) next = count - 1;
            else next = hub::neighbor(current, count, hub::columns_of(cells), wparam == VK_LEFT ? -1 : wparam == VK_RIGHT ? 1 : 0,
                                      wparam == VK_UP ? -1 : wparam == VK_DOWN ? 1 : 0);
            select_index(window, next);
            break;
        }
        default: return DefWindowProcW(window, message, wparam, lparam);
        }
        update_buttons();
        invalidate_all(window);
        return 0;
    }
    case WM_PAINT: paint(window); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
        info->ptMinTrackSize = {scaled(window, 600), scaled(window, 420)};
        return 0;
    }
    case WM_SETTINGCHANGE:
        // Settings > Personalization > Colors (light or dark app mode).
        if (lparam && std::wstring_view(reinterpret_cast<const wchar_t*>(lparam)) == L"ImmersiveColorSet") {
            apply_theme(window);
            invalidate_all(window);
        }
        return DefWindowProcW(window, message, wparam, lparam);
    case WM_DPICHANGED: {
        make_fonts(window);
        apply_icons(window);
        const auto* suggested = reinterpret_cast<const RECT*>(lparam);
        SetWindowPos(window, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        relayout(window);
        invalidate_all(window);
        return 0;
    }
    case WM_DESTROY:
        KillTimer(window, kTimer);
        shared.window = nullptr;
        PostQuitMessage(0);
        return 0;
    default: break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
// No exception may cross back into user32.
LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    try { return handle(window, message, wparam, lparam); }
    catch (...) {
        try { say(T(L"내부 오류가 있었습니다. 창을 다시 열어 주세요.", L"Something went wrong inside. Please reopen the window.")); } catch (...) {}
        return DefWindowProcW(window, message, wparam, lparam);
    }
}
std::wstring module_directory() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) return {};
        if (length < path.size()) { path.resize(length); break; }
        path.resize(path.size() * 2);
    }
    return path.substr(0, path.find_last_of(L'\\'));
}
bool exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }
}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    // The folder/file pickers of 새 VM are COM objects on this (UI) thread.
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    com_ready = SUCCEEDED(com) || com == RPC_E_CHANGED_MODE;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 2;
    bool valid = true;
    for (int i = 1; i < argc; ++i) {
        const std::wstring option = argv[i];
        if (option == L"--trial") { trial = true; continue; }
        if (i + 1 >= argc) { valid = false; break; }
        const std::wstring value = argv[++i];
        if (option == L"--root") root = value;
        else if (option == L"--launcher") launcher = value;
        else if (option == L"--report") report_path = value;
        else if (option == L"--snapshot") snapshot_path = value;
        else valid = false;
    }
    LocalFree(argv);
    while (!root.empty() && root.back() == L'\\') root.pop_back();
    // Before the root is known only the environment and Windows choose the language.
    language = ui::resolve_language(environment_language(), "auto", windows_korean());
    // A full path below a drive root: the launcher folder goes next to it (<root>.launcher).
    if (!valid || root.size() < 4 || root[1] != L':' || root[2] != L'\\') {
        MessageBoxW(nullptr,
                    T(L"사용법: Wintainer.exe --root DIR [--launcher FILE.ps1] [--trial] [--report FILE] [--snapshot FILE.bmp]\n\nDIR은 드라이브 루트가 아닌 전체 경로입니다.",
                      L"Usage: Wintainer.exe --root DIR [--launcher FILE.ps1] [--trial] [--report FILE] [--snapshot FILE.bmp]\n\nDIR is a full path, not a drive root."),
                    L"Wintainer", MB_ICONERROR);
        return 2;
    }
    load_settings();  // the theme is applied, and both are passed on, when the window is made (WM_CREATE)
    for (const auto* path : {&report_path, &snapshot_path})
        if (!path->empty() && (exists(*path) || exists(*path + L".tmp"))) {
            MessageBoxW(nullptr, (T(L"이미 있는 파일은 덮어쓰지 않습니다: ", L"An existing file is not overwritten: ") + *path).c_str(), L"Wintainer",
                        MB_ICONERROR);
            return 2;
        }
    dbictl = module_directory() + L"\\dbictl.exe";
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // One overview per user session: a second launch brings the first one forward.
    HANDLE single = CreateMutexW(nullptr, FALSE, L"Local\\WintainerOverview");
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(single);
        HWND other = nullptr;
        for (int attempt = 0; attempt < 20 && !(other = FindWindowW(kClass, nullptr)); ++attempt) Sleep(100);
        if (!other) return 5;
        if (IsIconic(other)) ShowWindow(other, SW_RESTORE);
        SetForegroundWindow(other);
        return 0;
    }
    struct Single { HANDLE h; ~Single() { if (h) CloseHandle(h); } } single_guard{single};
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 1;
    struct Winsock { ~Winsock() { WSACleanup(); } } winsock;
    ui::GdiplusSession gdiplus;
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    WNDCLASSEXW window_class{sizeof(window_class)};
    window_class.style = CS_DBLCLKS;
    window_class.lpfnWndProc = procedure;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    window_class.lpszClassName = kClass;
    RegisterClassExW(&window_class);
    HWND window = CreateWindowExW(0, kClass,
                                  T(L"Wintainer - 모아 보기", L"Wintainer - Overview"),
                                  WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 1040, 720, nullptr, nullptr, instance, nullptr);
    if (!window) return 1;
    shared.window = window;
    const double factor = scale(window);
    SetWindowPos(window, nullptr, 0, 0, static_cast<int>(1040 * factor), static_cast<int>(720 * factor), SWP_NOMOVE | SWP_NOZORDER);
    ShowWindow(window, show == SW_HIDE ? SW_SHOWNORMAL : show);
    UpdateWindow(window);
    SetTimer(window, kTimer, 1000, nullptr);
    // The first prepare a few seconds after opening.
    if (!launcher.empty()) next_prepare = GetTickCount64() + 5000;
    poll();
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    for (auto& [id, vm] : vms) { (void)id; retire(vm.stream); }
    join_retired(true);
    destroy_fonts();
    if (window_icons.big) DestroyIcon(window_icons.big);
    if (window_icons.little) DestroyIcon(window_icons.little);
    return 0;
}
