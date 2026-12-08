// SessionAgent: guest-side agent that runs inside the logged-in user session (gate P2-GUI-02).
// First command: capture. It duplicates one output with D3D11/DXGI Desktop Duplication and writes one
// record per attempt, so a run shows whether new frames kept arriving while no viewer was attached and
// tells "nothing changed" (timeout) apart from session and access problems. WIN32 subsystem: it creates
// no window, so it neither covers the capture target nor takes focus. Standalone like GuiProbe (no
// dbi_core); nlohmann/json is header-only.
//
//   SessionAgent.exe capture --out DIR [--seconds N] [--frames N] [--interval-ms N] [--timeout-ms N]
//       [--output N | --window-class CLASS [--window-title TITLE] [--counter-code]]
//       [--png none|changed|all] [--max-png N] [--label TEXT]
//   SessionAgent.exe input --out DIR --window-class CLASS [--window-title TITLE]
//       [--repeat N] [--click FX,FY] [--text TEXT] [--text-file PATH] [--key VK] ...
//       [--send] [--activate] [--delay-ms N] [--settle-ms N] [--timeout-seconds N] [--label TEXT]
//
// The input command plans clicks and keys for the window named by --window-class and, **only with
// --send**, puts them into the input queue with SendInput (gate P2-GUI-03). Without --send nothing is
// sent, so running it on a desktop that must not be touched is safe. Click positions are client
// fractions (0,0 = top-left, 1,1 = bottom-right pixel); --repeat applies to the actions after it.
// SendInput returning the full count does not mean the target got the input: UIPI drops input for a
// higher-integrity window without an error, so a click counts as delivered only when the point was over
// the target and the target then had the foreground, and keys are skipped unless the target has the
// focus. Secrets belong in --text-file (a command line is readable by other processes); the text itself
// is never recorded, only its length. Files in DIR: input-<run>.start.json, .jsonl, .summary.json.
//
// With --window-class only the screen area under that window's client rectangle is read back from the
// GPU (whatever is visible there, including windows on top of it), hashed, decoded (--counter-code,
// GuiProbe's cell code) and optionally saved; without it the whole output is used. The first
// acquisition after each DuplicateOutput is the current desktop, not a new present, and is recorded but
// not counted as a new frame. Files in DIR, all UTF-8 and created new (existing files are never
// overwritten):
//   agent-<run>.start.json     session, OS build, DPI awareness, options
//   agent-<run>.frames.jsonl   one record per duplicate/acquire attempt, readable while running
//   agent-<run>.summary.json   counts, counter decoding, outcome
//   agent-<run>-f<frame>.png   captured area of one frame (--png changed|all, default none)
// Usage errors go to session-agent-error.txt next to the executable. Exit codes (capture_kind.hpp):
// 0 new frames read at the target, 1 fatal, 2 usage, 3 no new frame and a session, access or
// duplication problem (also a missing --output or failed adapter enumeration), 4 no new frame and only
// timeouts, 5 new frames but the window never existed, 6 new frames but the window was never readable
// (minimized, other output, off-screen, rotated), 7 every read-back failed.
#include <Windows.h>
#include <objbase.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <shellapi.h>
#include <share.h>
#include <wincodec.h>
#include <werapi.h>
#include <wrl/client.h>
#include <wtsapi32.h>

#include <crtdbg.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <exception>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

#include "capture_kind.hpp"
#include "input_plan.hpp"
#include "common/counter_code.hpp"

namespace {

using Json = nlohmann::ordered_json;
using Microsoft::WRL::ComPtr;
namespace agent = dbi::guest::agent;
namespace code = dbi::guest::counter_code;

constexpr char kToolVersion[] = "0.2.0";
constexpr unsigned kMaxSeconds = 86400;
constexpr unsigned kMaxMilliseconds = 60000;
constexpr unsigned kRecreateDelayMs = 100;

enum class PngMode { none, changed, all };

struct Options {
    std::wstring out;
    unsigned seconds = 10;
    unsigned frames = 0;
    unsigned interval_ms = 100;
    unsigned timeout_ms = 500;
    std::optional<unsigned> output;
    std::wstring window_class;
    std::optional<std::wstring> window_title;
    bool counter_code = false;
    PngMode png = PngMode::none;
    unsigned max_png = 100;
    std::wstring label;
};

std::string utf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring widen(const std::string& value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), out.data(), size);
    return out;
}

std::string timestamp() {
    SYSTEMTIME now{};
    GetSystemTime(&now);
    char buffer[40];
    sprintf_s(buffer, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute,
              now.wSecond, now.wMilliseconds);
    return buffer;
}

std::string hex32(unsigned long value) {
    char buffer[16];
    sprintf_s(buffer, "0x%08lX", value);
    return buffer;
}

std::string hex_handle(const void* value) {
    char buffer[24];
    sprintf_s(buffer, "0x%llX", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(value)));
    return buffer;
}

std::string hr_text(HRESULT hr) { return hex32(static_cast<unsigned long>(hr)); }

std::wstring new_run_id() {
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) return L"norun";
    wchar_t text[40];
    StringFromGUID2(guid, text, 40);
    std::wstring value(text);
    return value.substr(1, value.size() - 2);
}

std::wstring executable_directory() {
    wchar_t buffer[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    std::wstring path(buffer, length);
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : path.substr(0, slash);
}

std::wstring absolute_path(const std::wstring& path) {
    wchar_t buffer[MAX_PATH * 4];
    const DWORD length = GetFullPathNameW(path.c_str(), static_cast<DWORD>(std::size(buffer)), buffer, nullptr);
    if (length == 0 || length >= std::size(buffer)) return path;
    std::wstring out(buffer, length);
    while (!out.empty() && (out.back() == L'\\' || out.back() == L'/')) out.pop_back();
    return out;
}

// Creates a new file; an existing file is never overwritten. Readers may open it while it is written.
HANDLE create_new(const std::wstring& path) {
    return CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
}

bool write_all(HANDLE file, const void* data, size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    while (size > 0) {
        const DWORD chunk = size > 0x40000000u ? 0x40000000u : static_cast<DWORD>(size);
        DWORD written = 0;
        if (!WriteFile(file, bytes, chunk, &written, nullptr) || written == 0) return false;
        bytes += written;
        size -= written;
    }
    return true;
}

// Writes a whole new file; a partly written file is deleted. Returns the first Win32 error, or
// ERROR_SUCCESS; the error is taken before cleanup can overwrite it.
DWORD write_new_file(const std::wstring& path, const void* data, size_t size) {
    HANDLE file = create_new(path);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        return error ? error : ERROR_WRITE_FAULT;
    }
    DWORD error = ERROR_SUCCESS;
    if (!write_all(file, data, size)) error = GetLastError() ? GetLastError() : ERROR_WRITE_FAULT;
    if (!CloseHandle(file) && error == ERROR_SUCCESS) error = GetLastError() ? GetLastError() : ERROR_WRITE_FAULT;
    if (error != ERROR_SUCCESS) DeleteFileW(path.c_str());
    return error;
}

std::string dump(const Json& value, int indent = -1) {
    return value.dump(indent, ' ', false, Json::error_handler_t::replace);
}

// No console and no message box: an unattended guest must never block on an error dialog.
int report_error(const std::wstring& message, int exit_code) {
    OutputDebugStringW((L"SessionAgent: " + message + L"\n").c_str());
    if (FILE* file = _wfsopen((executable_directory() + L"\\session-agent-error.txt").c_str(), L"ab", _SH_DENYNO)) {
        const std::string line = timestamp() + "|" + utf8(message) + "\n";
        fwrite(line.data(), 1, line.size(), file);
        fclose(file);
    }
    return exit_code;
}

bool parse_unsigned(const std::wstring& value, unsigned maximum, unsigned& out) {
    if (value.empty() || !iswdigit(value[0])) return false;
    wchar_t* end = nullptr;
    const unsigned long parsed = wcstoul(value.c_str(), &end, 10);
    if (!end || *end != 0 || parsed > maximum) return false;
    out = static_cast<unsigned>(parsed);
    return true;
}

bool parse_options(Options& options, std::wstring& error) {
    int count = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!argv) { error = L"CommandLineToArgvW failed"; return false; }
    bool ok = true;
    for (int i = 2; i < count && ok; ++i) {
        const std::wstring option = argv[i];
        if (option == L"--counter-code") { options.counter_code = true; continue; }
        if (i + 1 >= count) { error = L"Missing value for " + option; ok = false; break; }
        const std::wstring value = argv[++i];
        auto number = [&](unsigned maximum, unsigned& target) {
            if (!parse_unsigned(value, maximum, target)) { error = option + L" must be 0.." + std::to_wstring(maximum); ok = false; }
        };
        if (option == L"--out") options.out = value;
        else if (option == L"--seconds") { number(kMaxSeconds, options.seconds); if (ok && options.seconds == 0) { error = L"--seconds must be at least 1"; ok = false; } }
        else if (option == L"--frames") number(1000000, options.frames);
        else if (option == L"--interval-ms") number(kMaxMilliseconds, options.interval_ms);
        else if (option == L"--timeout-ms") number(kMaxMilliseconds, options.timeout_ms);
        else if (option == L"--output") { unsigned index = 0; number(63, index); options.output = index; }
        else if (option == L"--window-class") options.window_class = value;
        else if (option == L"--window-title") options.window_title = value;
        else if (option == L"--max-png") number(10000, options.max_png);
        else if (option == L"--label") options.label = value;
        else if (option == L"--png") {
            if (value == L"none") options.png = PngMode::none;
            else if (value == L"changed") options.png = PngMode::changed;
            else if (value == L"all") options.png = PngMode::all;
            else { error = L"--png must be none, changed or all"; ok = false; }
        } else { error = L"Unknown option: " + option; ok = false; }
    }
    LocalFree(argv);
    if (!ok) return false;
    if (options.out.empty()) { error = L"--out is required"; return false; }
    if (options.output && !options.window_class.empty()) { error = L"--output and --window-class are exclusive"; return false; }
    if (options.window_title && options.window_class.empty()) { error = L"--window-title needs --window-class"; return false; }
    if (options.counter_code && options.window_class.empty()) { error = L"--counter-code needs --window-class"; return false; }
    return true;
}

const char* png_name(PngMode mode) {
    return mode == PngMode::all ? "all" : mode == PngMode::changed ? "changed" : "none";
}

Json options_json(const Options& options) {
    Json out{{"seconds", options.seconds}, {"frames", options.frames}, {"interval_ms", options.interval_ms},
             {"timeout_ms", options.timeout_ms}};
    out["output"] = options.output ? Json(*options.output) : Json(nullptr);
    out["window_class"] = options.window_class.empty() ? Json(nullptr) : Json(utf8(options.window_class));
    out["window_title"] = options.window_title ? Json(utf8(*options.window_title)) : Json(nullptr);
    out["counter_code"] = options.counter_code;
    out["png"] = png_name(options.png);
    out["max_png"] = options.max_png;
    return out;
}

// ---- session -------------------------------------------------------------------------------

const char* connect_state_name(int state) {
    switch (state) {
    case WTSActive: return "active";
    case WTSConnected: return "connected";
    case WTSConnectQuery: return "connect_query";
    case WTSShadow: return "shadow";
    case WTSDisconnected: return "disconnected";
    case WTSIdle: return "idle";
    case WTSListen: return "listen";
    case WTSReset: return "reset";
    case WTSDown: return "down";
    case WTSInit: return "init";
    default: return "unknown";
    }
}

std::string connect_state() {
    LPWSTR buffer = nullptr;
    DWORD bytes = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSConnectState, &buffer, &bytes)) {
        const DWORD error = GetLastError();
        return "query_failed:" + std::to_string(error);
    }
    const std::string name = bytes >= sizeof(int) ? connect_state_name(*reinterpret_cast<int*>(buffer)) : "unknown";
    WTSFreeMemory(buffer);
    return name;
}

Json desktop_name(HDESK desktop) {
    wchar_t name[256]{};
    DWORD needed = 0;
    if (!GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &needed)) {
        const DWORD error = GetLastError();
        return {{"status", "error"}, {"error", error}};
    }
    return {{"status", "ok"}, {"name", utf8(name)}};
}

// The user name is deliberately not recorded.
Json session_snapshot() {
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    Json out{{"process_session", session}, {"active_console_session", WTSGetActiveConsoleSessionId()},
             {"remote_session_metric", GetSystemMetrics(SM_REMOTESESSION) != 0}, {"connect_state", connect_state()}};
    LPWSTR buffer = nullptr;
    DWORD bytes = 0;
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSClientProtocolType, &buffer, &bytes)) {
        const unsigned protocol = bytes >= sizeof(USHORT) ? *reinterpret_cast<USHORT*>(buffer) : 0xFFFFu;
        WTSFreeMemory(buffer);
        out["client_protocol"] = protocol;
        out["client_protocol_name"] = protocol == 0 ? "console" : protocol == 1 ? "ica" : protocol == 2 ? "rdp" : "unknown";
    } else {
        const DWORD error = GetLastError();
        out["client_protocol"] = nullptr;
        out["client_protocol_error"] = error;
    }
    out["thread_desktop"] = desktop_name(GetThreadDesktop(GetCurrentThreadId()));
    // Fails with access denied while the secure desktop (UAC, lock screen) has the input.
    if (HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS)) {
        out["input_desktop"] = desktop_name(input);
        CloseDesktop(input);
    } else {
        const DWORD error = GetLastError();
        out["input_desktop"] = {{"status", "error"}, {"error", error}};
    }
    return out;
}

Json os_build() {
    wchar_t build[32]{};
    DWORD size = sizeof(build);
    DWORD ubr = 0;
    DWORD ubr_size = sizeof(ubr);
    const wchar_t key[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    Json out = Json::object();
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"CurrentBuild", RRF_RT_REG_SZ, nullptr, build, &size) == ERROR_SUCCESS) out["build"] = utf8(build);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"UBR", RRF_RT_REG_DWORD, nullptr, &ubr, &ubr_size) == ERROR_SUCCESS) out["ubr"] = ubr;
    return out;
}

// ---- duplication ---------------------------------------------------------------------------

struct Duplication {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplication;
    DXGI_OUTPUT_DESC output{};
    DXGI_OUTDUPL_DESC desc{};
    ComPtr<ID3D11Texture2D> staging;
    UINT staging_width = 0;
    UINT staging_height = 0;
    bool first_acquisition = true;

    void reset() {
        staging.Reset();
        staging_width = staging_height = 0;
        duplication.Reset();
        context.Reset();
        device.Reset();
    }
};

struct CreateResult {
    HRESULT hr = S_OK;
    const char* step = "";
    Json info = Json::object();
};

// Picks the output showing `monitor`, or the output with enumeration index `index` over all adapters.
CreateResult create_duplication(Duplication& state, std::optional<HMONITOR> monitor, unsigned index) {
    CreateResult result;
    ComPtr<IDXGIFactory1> factory;
    result.hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(result.hr)) { result.step = "factory"; return result; }
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput1> output;
    unsigned position = 0;
    for (UINT a = 0; !output; ++a) {
        HRESULT hr = factory->EnumAdapters1(a, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(hr)) { result.hr = hr; result.step = "enum_adapters"; return result; }
        ComPtr<IDXGIOutput> candidate;
        for (UINT o = 0;; ++o, ++position) {
            hr = adapter->EnumOutputs(o, &candidate);
            if (hr == DXGI_ERROR_NOT_FOUND) break;
            if (FAILED(hr)) { result.hr = hr; result.step = "enum_outputs"; return result; }
            DXGI_OUTPUT_DESC desc{};
            candidate->GetDesc(&desc);
            if (monitor ? desc.Monitor == *monitor : position == index) {
                result.hr = candidate.As(&output);
                if (FAILED(result.hr)) { result.step = "output1"; return result; }
                break;
            }
        }
    }
    if (!output) { result.hr = DXGI_ERROR_NOT_FOUND; result.step = "find_output"; return result; }
    DXGI_ADAPTER_DESC1 adapter_desc{};
    adapter->GetDesc1(&adapter_desc);
    output->GetDesc(&state.output);
    result.info = {{"output_index", position}, {"adapter", utf8(adapter_desc.Description)}, {"output", utf8(state.output.DeviceName)},
                   {"desktop", {state.output.DesktopCoordinates.left, state.output.DesktopCoordinates.top,
                                state.output.DesktopCoordinates.right, state.output.DesktopCoordinates.bottom}},
                   {"attached", state.output.AttachedToDesktop != FALSE}};
    D3D_FEATURE_LEVEL level{};
    result.hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                  &state.device, &level, &state.context);
    if (FAILED(result.hr)) { result.step = "device"; state.reset(); return result; }
    result.hr = output->DuplicateOutput(state.device.Get(), &state.duplication);
    if (FAILED(result.hr)) {
        const HRESULT reason = state.device->GetDeviceRemovedReason();
        if (FAILED(reason)) result.info["device_removed_reason"] = hr_text(reason);
        result.step = "duplicate";
        state.reset();
        return result;
    }
    state.duplication->GetDesc(&state.desc);
    state.first_acquisition = true;
    result.step = "ok";
    result.info["feature_level"] = hex32(static_cast<unsigned long>(level));
    result.info["mode"] = {{"width", state.desc.ModeDesc.Width}, {"height", state.desc.ModeDesc.Height},
                           {"format", static_cast<unsigned>(state.desc.ModeDesc.Format)}};
    result.info["rotation"] = static_cast<unsigned>(state.desc.Rotation);
    result.info["image_in_system_memory"] = state.desc.DesktopImageInSystemMemory != FALSE;
    return result;
}

// ---- target and pixels ---------------------------------------------------------------------

struct Target {
    std::string status = "none";  // none (whole output), ok, not_found, minimized, other_output, empty, rotated
    HWND hwnd = nullptr;
    RECT captured{};        // output-relative pixels that are read back
    POINT client_offset{};  // client coordinates of captured.left/top
    int client_width = 0;
    bool client_scaled = false;  // client size differs from its screen size (a DPI-virtualized window)
    UINT dpi = 96;

    bool usable() const { return status == "ok" || status == "none"; }
};

bool rotated(const Duplication& state) {
    return state.desc.Rotation != DXGI_MODE_ROTATION_IDENTITY && state.desc.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED;
}

HWND find_target(const Options& options) {
    return FindWindowW(options.window_class.c_str(), options.window_title ? options.window_title->c_str() : nullptr);
}

Target resolve_target(const Options& options, const Duplication& state) {
    Target target;
    const RECT desktop = state.output.DesktopCoordinates;
    if (rotated(state)) { target.status = "rotated"; return target; }
    if (options.window_class.empty()) {
        target.captured = {0, 0, desktop.right - desktop.left, desktop.bottom - desktop.top};
        return target;
    }
    target.hwnd = find_target(options);
    if (!target.hwnd) { target.status = "not_found"; return target; }
    if (IsIconic(target.hwnd)) { target.status = "minimized"; return target; }
    if (MonitorFromWindow(target.hwnd, MONITOR_DEFAULTTONEAREST) != state.output.Monitor) { target.status = "other_output"; return target; }
    RECT client{};
    GetClientRect(target.hwnd, &client);
    POINT corners[2] = {{0, 0}, {client.right, client.bottom}};
    ClientToScreen(target.hwnd, &corners[0]);
    ClientToScreen(target.hwnd, &corners[1]);
    const RECT screen{corners[0].x, corners[0].y, corners[1].x, corners[1].y};
    RECT visible{};
    if (!IntersectRect(&visible, &screen, &desktop)) { target.status = "empty"; return target; }
    target.status = "ok";
    target.captured = {visible.left - desktop.left, visible.top - desktop.top, visible.right - desktop.left, visible.bottom - desktop.top};
    target.client_offset = {visible.left - screen.left, visible.top - screen.top};
    target.client_width = client.right;
    target.client_scaled = screen.right - screen.left != client.right || screen.bottom - screen.top != client.bottom;
    target.dpi = GetDpiForWindow(target.hwnd);
    return target;
}

struct Pixels {
    UINT width = 0;
    UINT height = 0;
    std::vector<uint8_t> bgra;  // rows packed without padding
};

struct ReadResult {
    HRESULT hr = S_OK;
    const char* step = "";
};

// Copies the area into CPU memory while the frame is held; everything else happens after ReleaseFrame.
ReadResult read_pixels(Duplication& state, IDXGIResource* resource, const RECT& area, Pixels& out) {
    ComPtr<ID3D11Texture2D> texture;
    HRESULT hr = resource->QueryInterface(IID_PPV_ARGS(&texture));
    if (FAILED(hr)) return {hr, "texture"};
    D3D11_TEXTURE2D_DESC source{};
    texture->GetDesc(&source);
    if (source.Format != DXGI_FORMAT_B8G8R8A8_UNORM) return {DXGI_ERROR_UNSUPPORTED, "format"};
    out.width = static_cast<UINT>(area.right - area.left);
    out.height = static_cast<UINT>(area.bottom - area.top);
    if (!state.staging || state.staging_width != out.width || state.staging_height != out.height) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = out.width;
        desc.Height = out.height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = source.Format;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        state.staging.Reset();
        hr = state.device->CreateTexture2D(&desc, nullptr, &state.staging);
        if (FAILED(hr)) { state.staging_width = state.staging_height = 0; return {hr, "staging"}; }
        state.staging_width = out.width;
        state.staging_height = out.height;
    }
    // Only the target area leaves the GPU.
    const D3D11_BOX box{static_cast<UINT>(area.left), static_cast<UINT>(area.top), 0, static_cast<UINT>(area.right), static_cast<UINT>(area.bottom), 1};
    state.context->CopySubresourceRegion(state.staging.Get(), 0, 0, 0, 0, texture.Get(), 0, &box);
    // Allocate before mapping, so a throwing allocation cannot leave the staging texture mapped.
    const size_t row = static_cast<size_t>(out.width) * 4;
    out.bgra.resize(row * out.height);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = state.context->Map(state.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) return {hr, "map"};
    for (UINT y = 0; y < out.height; ++y) {
        memcpy(out.bgra.data() + row * y, static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(mapped.RowPitch) * y, row);
    }
    state.context->Unmap(state.staging.Get(), 0);
    return {S_OK, "ok"};
}

uint64_t fnv1a(const std::vector<uint8_t>& bytes) {
    uint64_t hash = 14695981039346656037ull;
    for (uint8_t byte : bytes) { hash ^= byte; hash *= 1099511628211ull; }
    return hash;
}

std::string hex64(uint64_t value) {
    char buffer[24];
    sprintf_s(buffer, "%016llx", static_cast<unsigned long long>(value));
    return buffer;
}

code::Decoded decode_counter(const Target& target, const Pixels& pixels) {
    const code::Layout where = code::layout(target.client_width, target.dpi);
    return code::decode(where, [&](int x, int y) {
        const int px = x - target.client_offset.x;
        const int py = y - target.client_offset.y;
        if (px < 0 || py < 0 || px >= static_cast<int>(pixels.width) || py >= static_cast<int>(pixels.height)) return -1;
        const uint8_t* p = pixels.bgra.data() + (static_cast<size_t>(py) * pixels.width + static_cast<size_t>(px)) * 4;
        return (p[0] + p[1] + p[2]) / 3 < 128 ? 1 : 0;
    });
}

// Encodes in memory, then creates the file new, so a failure never leaves a partial or replaced file.
HRESULT write_png(IWICImagingFactory* factory, const std::wstring& path, const Pixels& pixels) {
    // 24-bit BGR: duplicated desktop alpha is not meaningful and must not make the image transparent.
    std::vector<uint8_t> bgr(static_cast<size_t>(pixels.width) * pixels.height * 3);
    for (size_t i = 0, j = 0; i < bgr.size(); i += 3, j += 4) {
        bgr[i] = pixels.bgra[j];
        bgr[i + 1] = pixels.bgra[j + 1];
        bgr[i + 2] = pixels.bgra[j + 2];
    }
    ComPtr<IStream> memory;
    HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, &memory);
    ComPtr<IWICBitmapEncoder> encoder;
    if (SUCCEEDED(hr)) hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (SUCCEEDED(hr)) hr = encoder->Initialize(memory.Get(), WICBitmapEncoderNoCache);
    ComPtr<IWICBitmapFrameEncode> frame;
    if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(&frame, nullptr);
    if (SUCCEEDED(hr)) hr = frame->Initialize(nullptr);
    if (SUCCEEDED(hr)) hr = frame->SetSize(pixels.width, pixels.height);
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&format);
    if (SUCCEEDED(hr) && format != GUID_WICPixelFormat24bppBGR) hr = WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT;
    if (SUCCEEDED(hr)) hr = frame->WritePixels(pixels.height, pixels.width * 3, static_cast<UINT>(bgr.size()), bgr.data());
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = encoder->Commit();
    HGLOBAL global = nullptr;
    if (SUCCEEDED(hr)) hr = GetHGlobalFromStream(memory.Get(), &global);
    STATSTG stat{};
    if (SUCCEEDED(hr)) hr = memory->Stat(&stat, STATFLAG_NONAME);
    if (FAILED(hr)) return hr;
    const void* bytes = GlobalLock(global);
    if (!bytes) {
        const DWORD error = GetLastError();
        return error ? HRESULT_FROM_WIN32(error) : E_FAIL;
    }
    const DWORD error = write_new_file(path, bytes, static_cast<size_t>(stat.cbSize.QuadPart));
    GlobalUnlock(global);
    return error == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(error);
}

// ---- run -----------------------------------------------------------------------------------

// A chain is a run of decoded new frames whose values keep increasing. A frame showing the same value
// (another part of the desktop changed) neither extends nor breaks it; a failed decode breaks it.
struct CounterStats {
    unsigned decoded = 0;
    std::map<std::string, unsigned> failures;
    std::optional<uint32_t> first, last;
    unsigned changes = 0;
    unsigned decreases = 0;
    unsigned chain = 0;
    unsigned longest_chain = 0;

    void add(const code::Decoded& result) {
        if (result.status != code::Status::ok) {
            ++failures[code::status_name(result.status)];
            chain = 0;
            return;
        }
        ++decoded;
        if (last && result.value != *last) ++changes;
        if (last && result.value < *last) ++decreases;
        if (!last || chain == 0 || result.value < *last) chain = 1;
        else if (result.value > *last) ++chain;
        if (!first) first = result.value;
        last = result.value;
        if (chain > longest_chain) longest_chain = chain;
    }

    Json json() const {
        return {{"decoded", decoded}, {"failures", failures}, {"first", first ? Json(*first) : Json(nullptr)},
                {"last", last ? Json(*last) : Json(nullptr)}, {"changes", changes}, {"decreases", decreases},
                {"longest_increasing_chain", longest_chain}};
    }
};

// One JSON object per line, written straight to the file so readers see each line at once.
class Recorder {
public:
    Recorder() = default;
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;
    ~Recorder() { if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_); }
    bool open(const std::wstring& path) {
        file_ = create_new(path);
        return file_ != INVALID_HANDLE_VALUE;
    }
    void write(const Json& record) {
        const std::string line = dump(record) + "\n";
        if (!write_all(file_, line.data(), line.size())) ++failures_;
    }
    unsigned failures() const { return failures_; }
private:
    HANDLE file_ = INVALID_HANDLE_VALUE;
    unsigned failures_ = 0;
};

int run_capture(const Options& options, const Json& dpi_awareness) {
    const std::wstring run_id = new_run_id();
    const std::wstring directory = absolute_path(options.out);
    if (!CreateDirectoryW(directory.c_str(), nullptr)) {
        const DWORD error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS) return report_error(L"Cannot create directory: " + directory + L" (error " + std::to_wstring(error) + L")", 1);
    }
    const std::wstring stem = directory + L"\\agent-" + run_id;
    Recorder records;
    if (!records.open(stem + L".frames.jsonl")) return report_error(L"Cannot create " + stem + L".frames.jsonl", 1);

    ComPtr<IWICImagingFactory> wic;
    if (options.png != PngMode::none) {
        const HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
        if (FAILED(hr)) return report_error(L"WIC factory failed: " + widen(hr_text(hr)), 1);
    }

    LARGE_INTEGER frequency{}, started{};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&started);
    auto now_qpc = [] { LARGE_INTEGER value{}; QueryPerformanceCounter(&value); return value.QuadPart; };
    auto elapsed_ms = [&](LONGLONG qpc) { return static_cast<double>(qpc - started.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart); };
    const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(options.seconds) * 1000;
    // Waits never run past --seconds, so the summary is written on time.
    auto remaining_ms = [&]() -> DWORD { const ULONGLONG now = GetTickCount64(); return now >= deadline ? 0 : static_cast<DWORD>(deadline - now); };
    auto pause = [&](unsigned ms) { const DWORD left = remaining_ms(); Sleep(ms < left ? ms : left); };

    Json start{{"kind", "session-agent.capture.start"}, {"schema_version", 1}, {"tool_version", kToolVersion},
               {"run_id", utf8(run_id)}, {"pid", GetCurrentProcessId()}, {"started_at", timestamp()},
               {"label", utf8(options.label)}, {"options", options_json(options)}, {"counter_code_version", code::kVersion}, {"os", os_build()},
               {"dpi_awareness", dpi_awareness}, {"session", session_snapshot()},
               {"frames_file", utf8(stem + L".frames.jsonl")}, {"summary_file", utf8(stem + L".summary.json")}};
    const std::string start_text = dump(start, 2) + "\n";
    if (const DWORD error = write_new_file(stem + L".start.json", start_text.data(), start_text.size()); error != ERROR_SUCCESS) {
        return report_error(L"Cannot write start record (error " + std::to_wstring(error) + L")", 1);
    }

    Duplication state;
    agent::Tally tally;
    unsigned display_epoch = 0;
    unsigned seq = 0, frame_id = 0, image_frames = 0, png_written = 0, png_errors = 0;
    std::map<std::string, unsigned> counts, target_counts, timeout_states, read_failures;
    std::unordered_set<uint64_t> hashes;
    std::optional<uint64_t> previous_hash, saved_hash;
    CounterStats counter;
    std::string previous_result;
    std::string fatal;
    const char* stop_reason = "deadline";

    auto base = [&](const char* op, const char* result, HRESULT hr) {
        Json record{{"seq", ++seq}, {"op", op}, {"t_ms", elapsed_ms(now_qpc())}, {"at", timestamp()}, {"result", result},
                    {"hr", hr_text(hr)}, {"display_epoch", display_epoch}, {"connect_state", connect_state()}};
        ++counts[std::string(op) + "." + result];
        return record;
    };
    // Asks the still-alive device why it was removed, whatever call noticed the problem first.
    auto drop = [&](Json& record) {
        if (state.device) {
            const HRESULT reason = state.device->GetDeviceRemovedReason();
            if (FAILED(reason)) record["device_removed_reason"] = hr_text(reason);
        }
        state.reset();
    };

    try {
        while (remaining_ms() > 0) {
            if (options.frames && tally.target_frames >= options.frames) { stop_reason = "frames"; break; }
            if (!state.duplication) {
                std::optional<HMONITOR> monitor;
                if (!options.window_class.empty()) {
                    if (HWND hwnd = find_target(options)) monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                }
                CreateResult created = create_duplication(state, monitor, options.output.value_or(0));
                if (FAILED(created.hr)) {
                    const agent::Kind kind = agent::classify(agent::Stage::duplicate, created.hr);
                    ++tally.problems;
                    Json record = base("duplicate", agent::kind_name(kind), created.hr);
                    record["step"] = created.step;
                    record["output"] = created.info;
                    record["session"] = session_snapshot();
                    records.write(record);
                    previous_result = agent::kind_name(kind);
                    pause(options.interval_ms > kRecreateDelayMs ? options.interval_ms : kRecreateDelayMs);
                    continue;
                }
                ++display_epoch;
                Json record = base("duplicate", "ok", created.hr);
                record["output"] = created.info;
                record["session"] = session_snapshot();
                records.write(record);
                previous_result = "ok";
            }

            DXGI_OUTDUPL_FRAME_INFO info{};
            ComPtr<IDXGIResource> resource;
            const DWORD left = remaining_ms();
            const HRESULT hr = state.duplication->AcquireNextFrame(options.timeout_ms < left ? options.timeout_ms : left, &info, &resource);
            const LONGLONG acquired_qpc = now_qpc();
            const agent::Kind kind = agent::classify(agent::Stage::acquire, hr, info.LastPresentTime.QuadPart);
            Json record = base("acquire", agent::kind_name(kind), hr);
            bool recreate = agent::needs_recreate(kind);
            if (agent::needs_recreate(kind)) ++tally.problems;
            if (SUCCEEDED(hr)) {
                const bool first = state.first_acquisition;
                state.first_acquisition = false;
                record["accumulated_frames"] = info.AccumulatedFrames;
                record["pointer_updated"] = info.LastMouseUpdateTime.QuadPart != 0;
                if (first) record["first_after_duplicate"] = true;
                if (info.ProtectedContentMaskedOut) record["protected_content_masked"] = true;
                Target target;
                Pixels pixels;
                ReadResult read{S_FALSE, "skipped"};
                if (kind == agent::Kind::frame) {
                    ++image_frames;
                    if (!first) ++tally.new_frames;
                    record["frame_id"] = ++frame_id;
                    record["present_age_ms"] = static_cast<double>(acquired_qpc - info.LastPresentTime.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart);
                    target = resolve_target(options, state);
                    if (target.usable()) read = read_pixels(state, resource.Get(), target.captured, pixels);
                }
                resource.Reset();
                const HRESULT released = state.duplication->ReleaseFrame();
                if (FAILED(released)) {
                    record["release_hr"] = hr_text(released);
                    ++tally.problems;
                    recreate = true;
                }
                if (kind == agent::Kind::frame) {
                    ++target_counts[target.status];
                    Json target_json{{"status", target.status}};
                    if (target.hwnd) target_json["hwnd"] = hex_handle(target.hwnd);
                    if (target.usable()) {
                        target_json["captured"] = {target.captured.left, target.captured.top, target.captured.right - target.captured.left,
                                                   target.captured.bottom - target.captured.top};
                    }
                    if (target.status == "ok") {
                        target_json["dpi"] = target.dpi;
                        if (target.client_scaled) target_json["client_scaled"] = true;
                    }
                    record["target"] = target_json;
                    if (!first) {
                        if (target.status == "not_found") ++tally.target_not_found;
                        else if (!target.usable()) ++tally.target_unusable;
                    }
                    if (target.status == "other_output") recreate = true;  // duplicate the output the window moved to
                    if (target.usable() && FAILED(read.hr)) {
                        record["read_error"] = {{"step", read.step}, {"hr", hr_text(read.hr)}};
                        ++read_failures[read.step];
                        // Counted even on the first acquisition: a read that keeps failing right after each
                        // recreation must not look like "only timeouts".
                        if (first) ++tally.first_read_errors;
                        else ++tally.read_errors;
                        // A wrong format stays wrong after recreating; a lost device or failed copy does not.
                        if (std::string_view(read.step) != "format") recreate = true;
                    } else if (target.usable()) {
                        if (!first) ++tally.target_frames;
                        const uint64_t hash = fnv1a(pixels.bgra);
                        hashes.insert(hash);
                        record["hash"] = hex64(hash);
                        record["changed"] = !previous_hash || *previous_hash != hash;
                        previous_hash = hash;
                        if (options.counter_code) {
                            const code::Decoded decoded = decode_counter(target, pixels);
                            if (!first) counter.add(decoded);
                            record["counter"] = decoded.status == code::Status::ok
                                ? Json{{"status", "ok"}, {"value", decoded.value}} : Json{{"status", code::status_name(decoded.status)}};
                        }
                        const bool wanted = options.png == PngMode::all || (options.png == PngMode::changed && (!saved_hash || *saved_hash != hash));
                        if (wanted && png_written >= options.max_png) {
                            record["png"] = "limit";
                        } else if (wanted) {
                            const std::wstring name = L"agent-" + run_id + L"-f" + std::to_wstring(frame_id) + L".png";
                            const HRESULT written = write_png(wic.Get(), directory + L"\\" + name, pixels);
                            if (SUCCEEDED(written)) { ++png_written; saved_hash = hash; record["png"] = utf8(name); }
                            else { ++png_errors; record["png_error"] = hr_text(written); }
                        }
                    }
                }
            } else if (kind == agent::Kind::timeout) {
                ++timeout_states[record["connect_state"].get<std::string>()];
            }
            // Full session state whenever a problem appears or the kind of result changes (e.g. frames -> timeouts).
            const bool acquired = kind == agent::Kind::frame || kind == agent::Kind::pointer_only;
            if (!acquired && (agent::needs_recreate(kind) || previous_result != agent::kind_name(kind))) record["session"] = session_snapshot();
            if (recreate) drop(record);
            records.write(record);
            previous_result = agent::kind_name(kind);
            if (options.interval_ms) pause(options.interval_ms);
        }
        if (options.frames && tally.target_frames >= options.frames) stop_reason = "frames";
    } catch (const std::exception& error) {
        fatal = error.what();
    } catch (...) {
        fatal = "unknown exception";
    }
    state.reset();

    const agent::Outcome outcome = fatal.empty() ? agent::decide(tally) : agent::Outcome::fatal;
    const int exit_code = agent::exit_code(outcome);
    Json summary{{"kind", "session-agent.capture.summary"}, {"schema_version", 1}, {"run_id", utf8(run_id)},
                 {"finished_at", timestamp()}, {"elapsed_ms", elapsed_ms(now_qpc())}, {"records", seq}, {"counts", counts},
                 {"image_frames", image_frames}, {"new_frames", tally.new_frames}, {"target_frames", tally.target_frames},
                 {"display_epochs", display_epoch}, {"distinct_hashes", hashes.size()}, {"targets", target_counts},
                 {"target_not_found", tally.target_not_found}, {"target_unusable", tally.target_unusable},
                 {"read_errors", tally.read_errors}, {"first_read_errors", tally.first_read_errors},
                 {"read_failures_by_step", read_failures}, {"problems", tally.problems},
                 {"timeouts_by_connect_state", timeout_states},
                 {"counter", options.counter_code ? counter.json() : Json(nullptr)},
                 {"png_written", png_written}, {"png_errors", png_errors}, {"record_write_failures", records.failures()},
                 {"session_at_end", session_snapshot()}, {"stop_reason", fatal.empty() ? stop_reason : "fatal"},
                 {"fatal_error", fatal.empty() ? Json(nullptr) : Json(fatal)},
                 {"outcome", agent::outcome_name(outcome)}, {"exit_code", exit_code}};
    const std::string summary_text = dump(summary, 2) + "\n";
    if (const DWORD error = write_new_file(stem + L".summary.json", summary_text.data(), summary_text.size()); error != ERROR_SUCCESS) {
        return report_error(L"Cannot write summary (error " + std::to_wstring(error) + L")", 1);
    }
    if (!fatal.empty()) report_error(L"Capture stopped: " + widen(fatal), 1);
    return exit_code;
}

// ---- input ---------------------------------------------------------------------------------

// One requested action. Click positions are fractions of the client area, so they stay correct when the
// window moves or the guest changes resolution between planning and sending.
struct Action {
    std::wstring kind;  // click, text, key
    double fx = 0.5;
    double fy = 0.5;
    std::wstring text;
    unsigned vk = 0;
    unsigned repeat = 1;
};

struct InputOptions {
    std::wstring out;
    std::wstring window_class;
    std::optional<std::wstring> window_title;
    std::vector<Action> actions;
    unsigned delay_ms = 150;
    unsigned settle_ms = 400;
    unsigned timeout_seconds = 120;
    bool activate = false;
    bool send = false;  // without --send nothing is sent: the default must not touch a desktop
    std::wstring label;
};

// Frees what CommandLineToArgvW returned even when a later allocation throws.
struct ArgvGuard {
    wchar_t** argv = nullptr;
    int count = 0;
    explicit ArgvGuard(const wchar_t* line) { argv = CommandLineToArgvW(line, &count); }
    ~ArgvGuard() { if (argv) LocalFree(argv); }
    ArgvGuard(const ArgvGuard&) = delete;
    ArgvGuard& operator=(const ArgvGuard&) = delete;
};

// Reads the text to type from a file (UTF-8, first line without its line break), so a secret never
// appears in the process command line.
bool read_text_file(const std::wstring& path, std::wstring& out, std::wstring& error) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) { error = L"Cannot open --text-file (error " + std::to_wstring(GetLastError()) + L")"; return false; }
    std::string bytes;
    char buffer[4096];
    DWORD read = 0;
    while (ReadFile(file, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
        bytes.append(buffer, read);
        if (bytes.size() > 64 * 1024) break;
    }
    CloseHandle(file);
    const size_t line_end = bytes.find_first_of("\r\n");
    if (line_end != std::string::npos) bytes.resize(line_end);
    if (bytes.empty()) { error = L"--text-file is empty"; return false; }
    const int size = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    if (size <= 0) { error = L"--text-file is not UTF-8"; return false; }
    out.assign(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), out.data(), size);
    return true;
}

bool parse_input_options(InputOptions& options, std::wstring& error) {
    ArgvGuard arguments(GetCommandLineW());
    if (!arguments.argv) { error = L"CommandLineToArgvW failed"; return false; }
    bool ok = true;
    unsigned repeat = 1;
    for (int i = 2; i < arguments.count && ok; ++i) {
        const std::wstring option = arguments.argv[i];
        if (option == L"--dry-run") { continue; }  // the default; kept so existing commands stay valid
        if (option == L"--send") { options.send = true; continue; }
        if (option == L"--activate") { options.activate = true; continue; }
        if (i + 1 >= arguments.count) { error = L"Missing value for " + option; ok = false; break; }
        const std::wstring value = arguments.argv[++i];
        auto number = [&](unsigned maximum, unsigned& target) {
            if (!parse_unsigned(value, maximum, target)) { error = option + L" must be 0.." + std::to_wstring(maximum); ok = false; }
        };
        auto add_text_action = [&](const std::wstring& text) {
            Action action;
            action.kind = L"text";
            action.text = text;
            action.repeat = repeat;
            options.actions.push_back(action);
        };
        if (option == L"--out") options.out = value;
        else if (option == L"--window-class") options.window_class = value;
        else if (option == L"--window-title") options.window_title = value;
        else if (option == L"--delay-ms") number(kMaxMilliseconds, options.delay_ms);
        else if (option == L"--settle-ms") number(kMaxMilliseconds, options.settle_ms);
        else if (option == L"--timeout-seconds") { number(kMaxSeconds, options.timeout_seconds); if (ok && options.timeout_seconds == 0) { error = L"--timeout-seconds must be at least 1"; ok = false; } }
        else if (option == L"--label") options.label = value;
        else if (option == L"--repeat") { number(1000, repeat); if (ok && repeat == 0) { error = L"--repeat must be at least 1"; ok = false; } }
        else if (option == L"--click") {
            Action action;
            action.kind = L"click";
            action.repeat = repeat;
            if (!agent::parse_fraction_pair(value, action.fx, action.fy)) { error = L"--click must be FX,FY with both in 0..1"; ok = false; break; }
            options.actions.push_back(action);
        } else if (option == L"--text") {
            if (value.empty()) { error = L"--text must not be empty"; ok = false; break; }
            add_text_action(value);
        } else if (option == L"--text-file") {
            std::wstring text;
            if (!read_text_file(value, text, error)) { ok = false; break; }
            add_text_action(text);
        } else if (option == L"--key") {
            Action action;
            action.kind = L"key";
            action.repeat = repeat;
            unsigned vk = 0;
            if (!parse_unsigned(value, 254, vk) || vk == 0) { error = L"--key must be a virtual-key code 1..254"; ok = false; break; }
            action.vk = vk;
            options.actions.push_back(action);
        } else { error = L"Unknown option"; ok = false; }  // the token itself may be a mistyped secret
    }
    if (!ok) return false;
    if (options.out.empty()) { error = L"--out is required"; return false; }
    if (options.window_class.empty()) { error = L"--window-class is required"; return false; }
    if (options.actions.empty()) { error = L"At least one of --click, --text, --text-file or --key is required"; return false; }
    return true;
}

Json input_options_json(const InputOptions& options) {
    Json actions = Json::array();
    for (const Action& action : options.actions) {
        Json item{{"action", utf8(action.kind)}, {"repeat", action.repeat}};
        if (action.kind == L"click") { item["fraction_x"] = action.fx; item["fraction_y"] = action.fy; }
        if (action.kind == L"text") item["text_length"] = action.text.size();  // the text itself is never recorded
        if (action.kind == L"key") item["vk"] = action.vk;
        actions.push_back(item);
    }
    Json out{{"window_class", utf8(options.window_class)}};
    out["window_title"] = options.window_title ? Json(utf8(*options.window_title)) : Json(nullptr);
    out["delay_ms"] = options.delay_ms;
    out["settle_ms"] = options.settle_ms;
    out["timeout_seconds"] = options.timeout_seconds;
    out["activate"] = options.activate;
    out["send"] = options.send;
    out["actions"] = actions;
    return out;
}

Json rect_json(const RECT& rect) { return Json{rect.left, rect.top, rect.right, rect.bottom}; }
Json rect_json(const agent::Rect& rect) { return Json{rect.left, rect.top, rect.right, rect.bottom}; }

std::wstring window_class_of(HWND hwnd) {
    wchar_t name[256]{};
    if (!hwnd || GetClassNameW(hwnd, name, 256) == 0) return L"";
    return name;
}

Json hwnd_json(HWND hwnd) { return hwnd ? Json(hex_handle(hwnd)) : Json(nullptr); }

// Foreground window and cursor, so the record shows whether sending input moved either. Only the class,
// handle and rectangle are recorded: another window's title can hold user data.
Json desktop_state() {
    Json out;
    const HWND foreground = GetForegroundWindow();
    RECT rect{};
    if (foreground) GetWindowRect(foreground, &rect);
    out["foreground_hwnd"] = hwnd_json(foreground);
    out["foreground_class"] = utf8(window_class_of(foreground));
    out["foreground_rect"] = foreground ? rect_json(rect) : Json(nullptr);
    POINT cursor{};
    out["cursor"] = GetCursorPos(&cursor) ? Json{cursor.x, cursor.y} : Json(nullptr);
    return out;
}

// One call per metric would let the desktop change between them, so all four are read together.
agent::Rect virtual_desktop() {
    const long left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const long top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const long width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const long height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    return {left, top, left + width, top + height};
}

// Client rectangle in screen pixels; false when the window is gone or has no client area.
bool client_rect_on_screen(HWND hwnd, agent::Rect& out) {
    RECT client{};
    if (!GetClientRect(hwnd, &client)) return false;
    POINT corners[2] = {{0, 0}, {client.right, client.bottom}};
    if (!ClientToScreen(hwnd, &corners[0]) || !ClientToScreen(hwnd, &corners[1])) return false;
    out = {corners[0].x, corners[0].y, corners[1].x, corners[1].y};
    return !out.empty();
}

// Integrity level RID of a process token (0 when it cannot be read). SECURITY_MANDATORY_MEDIUM_RID is
// 0x2000, HIGH 0x3000, SYSTEM 0x4000.
unsigned long integrity_level(HANDLE process) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return 0;
    DWORD size = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &size);
    std::vector<uint8_t> buffer(size ? size : 1);
    unsigned long rid = 0;
    if (size && GetTokenInformation(token, TokenIntegrityLevel, buffer.data(), size, &size)) {
        auto* label = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buffer.data());
        const UCHAR* count = GetSidSubAuthorityCount(label->Label.Sid);
        if (count && *count > 0) rid = *GetSidSubAuthority(label->Label.Sid, static_cast<DWORD>(*count - 1));
    }
    CloseHandle(token);
    return rid;
}

unsigned long own_integrity_level() {
    return integrity_level(GetCurrentProcess());
}

// The window's process, opened with the least access that still allows a token query.
unsigned long window_integrity_level(HWND hwnd) {
    if (!hwnd) return 0;
    DWORD process_id = 0;
    GetWindowThreadProcessId(hwnd, &process_id);
    if (!process_id) return 0;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
    if (!process) return 0;
    const unsigned long rid = integrity_level(process);
    CloseHandle(process);
    return rid;
}

struct SendReport {
    unsigned requested = 0;
    unsigned sent = 0;
    DWORD last_error = 0;
    agent::SendOutcome outcome = agent::SendOutcome::failed;
};

SendReport send_events(std::vector<INPUT>& events) {
    SendReport report;
    report.requested = static_cast<unsigned>(events.size());
    SetLastError(ERROR_SUCCESS);
    report.sent = SendInput(report.requested, events.data(), sizeof(INPUT));
    report.last_error = GetLastError();
    report.outcome = agent::classify_send(report.requested, report.sent, report.last_error);
    return report;
}

void add_click(std::vector<INPUT>& events, const agent::Point& absolute) {
    INPUT move{};
    move.type = INPUT_MOUSE;
    move.mi.dx = absolute.x;
    move.mi.dy = absolute.y;
    move.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    INPUT down = move;
    down.mi.dwFlags = MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    INPUT up = down;
    up.mi.dwFlags = MOUSEEVENTF_LEFTUP | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    events.push_back(move);
    events.push_back(down);
    events.push_back(up);
}

void add_unicode(std::vector<INPUT>& events, wchar_t unit) {
    INPUT down{};
    down.type = INPUT_KEYBOARD;
    down.ki.wScan = unit;
    down.ki.dwFlags = KEYEVENTF_UNICODE;
    INPUT up = down;
    up.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    events.push_back(down);
    events.push_back(up);
}

void add_key(std::vector<INPUT>& events, unsigned vk) {
    INPUT down{};
    down.type = INPUT_KEYBOARD;
    down.ki.wVk = static_cast<WORD>(vk);
    down.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    INPUT up = down;
    up.ki.dwFlags = KEYEVENTF_KEYUP;
    events.push_back(down);
    events.push_back(up);
}

// The window that owns the point, raised to its top-level window so a child control counts as the target.
HWND top_level_at(const agent::Point& point) {
    const HWND under = WindowFromPoint(POINT{point.x, point.y});
    return under ? GetAncestor(under, GA_ROOT) : nullptr;
}

bool session_has_input_desktop(const Json& session) {
    return session.value("input_desktop", Json::object()).value("status", std::string()) == "ok";
}

int run_input(const InputOptions& options, const Json& dpi_awareness) {
    const std::wstring run_id = new_run_id();
    const std::wstring directory = absolute_path(options.out);
    if (!CreateDirectoryW(directory.c_str(), nullptr)) {
        const DWORD error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS) return report_error(L"Cannot create directory: " + directory + L" (error " + std::to_wstring(error) + L")", 1);
    }
    // A stem of its own: capture runs in the same directory glob on agent-<run>.*
    const std::wstring stem = directory + L"\\input-" + run_id;
    Recorder records;
    if (!records.open(stem + L".jsonl")) return report_error(L"Cannot create " + stem + L".jsonl", 1);

    const Json before = desktop_state();
    const Json session_at_start = session_snapshot();
    agent::InputTally tally;
    tally.dry_run = !options.send;
    // A session with no input desktop cannot take SendInput at all; saying "blocked" there would hide it.
    tally.session_problem = !session_has_input_desktop(session_at_start);

    HWND hwnd = FindWindowW(options.window_class.c_str(), options.window_title ? options.window_title->c_str() : nullptr);
    agent::Rect client{};
    bool iconic = false;
    if (!hwnd) {
        tally.window_found = false;
    } else {
        iconic = IsIconic(hwnd) != FALSE;
        if (iconic || !client_rect_on_screen(hwnd, client)) tally.window_usable = false;
    }

    const unsigned long own_level = own_integrity_level();
    const unsigned long target_level = window_integrity_level(hwnd);
    const bool out_of_reach = agent::target_out_of_reach(own_level, target_level);

    Json target{{"found", hwnd != nullptr}, {"minimized", iconic}};
    target["hwnd"] = hwnd_json(hwnd);
    target["class"] = utf8(window_class_of(hwnd));
    target["client_on_screen"] = hwnd && !client.empty() ? rect_json(client) : Json(nullptr);
    target["dpi"] = hwnd ? Json(GetDpiForWindow(hwnd)) : Json(nullptr);
    target["integrity_level"] = target_level ? Json(hex32(target_level)) : Json(nullptr);
    target["agent_integrity_level"] = own_level ? Json(hex32(own_level)) : Json(nullptr);
    target["out_of_reach"] = out_of_reach;

    Json start{{"kind", "session-agent.input.start"}, {"schema_version", 1}, {"tool_version", kToolVersion},
               {"run_id", utf8(run_id)}, {"pid", GetCurrentProcessId()}, {"started_at", timestamp()},
               {"label", utf8(options.label)}, {"options", input_options_json(options)}, {"os", os_build()},
               {"dpi_awareness", dpi_awareness}, {"session", session_at_start},
               {"rectangles", "left, top, right, bottom in screen pixels; right and bottom are exclusive"},
               {"virtual_desktop", rect_json(virtual_desktop())},
               {"target", target}, {"desktop_before", before},
               {"records_file", utf8(stem + L".jsonl")}, {"summary_file", utf8(stem + L".summary.json")}};
    const std::string start_text = dump(start, 2) + "\n";
    if (const DWORD error = write_new_file(stem + L".start.json", start_text.data(), start_text.size()); error != ERROR_SUCCESS) {
        return report_error(L"Cannot write start record (error " + std::to_wstring(error) + L")", 1);
    }

    bool activated = false;
    if (options.activate && hwnd && tally.window_usable && !tally.session_problem && options.send) {
        SetForegroundWindow(hwnd);  // no reliable last error; the check below is what counts
        Sleep(options.delay_ms < 150 ? 150 : options.delay_ms);
        activated = GetForegroundWindow() == hwnd;
    }

    std::map<std::string, unsigned> outcomes;
    unsigned seq = 0;
    const bool can_act = hwnd && tally.window_usable && !tally.session_problem;
    const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(options.timeout_seconds) * 1000;
    bool out_of_time = false;
    for (const Action& action : options.actions) {
        for (unsigned round = 0; round < action.repeat && can_act && !out_of_time; ++round) {
            if (GetTickCount64() >= deadline) { out_of_time = true; break; }
            // Every record carries the same keys, so a reader never has to guess which ones exist.
            Json record{{"seq", ++seq}, {"at", timestamp()}, {"op", utf8(action.kind)}, {"round", round + 1},
                        {"requested", nullptr}, {"sent", nullptr}, {"last_error", nullptr},
                        {"result", nullptr}, {"delivery", nullptr}, {"target_is_foreground_before", GetForegroundWindow() == hwnd},
                        {"target_is_foreground_after", nullptr}};
            std::vector<INPUT> events;
            bool off_screen = false;
            if (action.kind == L"click") {
                agent::Rect current{};
                const agent::Rect desktop = virtual_desktop();  // re-read: the desktop may have changed
                record["virtual_desktop"] = rect_json(desktop);
                if (!client_rect_on_screen(hwnd, current)) {
                    record["result"] = "window_gone";
                    record["desktop_after"] = desktop_state();
                    records.write(record);
                    ++tally.actions;
                    ++tally.failed;
                    outcomes["window_gone"]++;
                    continue;
                }
                const agent::Point point = agent::point_in_rect(current, action.fx, action.fy);
                const agent::Point absolute = agent::absolute_from_screen(desktop, point);
                off_screen = !agent::contains(desktop, point);
                const HWND under = top_level_at(point);
                record["client_on_screen"] = rect_json(current);
                record["screen_point"] = Json{point.x, point.y};
                record["absolute_point"] = Json{absolute.x, absolute.y};
                record["off_screen"] = off_screen;
                record["window_from_point"] = utf8(window_class_of(under));
                record["window_from_point_hwnd"] = hwnd_json(under);
                record["point_hits_target"] = under == hwnd;
                add_click(events, absolute);
            } else if (action.kind == L"text") {
                for (wchar_t unit : action.text) add_unicode(events, unit);
                record["text_length"] = action.text.size();
            } else {
                add_key(events, action.vk);
                record["vk"] = action.vk;
            }

            // UIPI is decided by the integrity levels, and neither SendInput nor the foreground window
            // reports it, so the agent does not send at all when the target is higher.
            if (options.send && out_of_reach) {
                record["result"] = "higher_integrity_target";
                record["delivery"] = "higher_integrity_target";
                record["requested"] = events.size();
                record["desktop_after"] = desktop_state();
                records.write(record);
                ++tally.actions;
                ++tally.refused;
                outcomes["higher_integrity_target"]++;
                continue;
            }
            if (!options.send) {
                record["result"] = "planned";
                record["requested"] = events.size();
                record["desktop_after"] = desktop_state();
                records.write(record);
                ++tally.actions;
                ++tally.planned;
                outcomes["planned"]++;
                continue;
            }
            // Keys follow the focus, so typing while another window has it would send the text somewhere
            // else. The agent refuses instead of typing into an unknown window.
            if (action.kind != L"click" && GetForegroundWindow() != hwnd) {
                record["result"] = "skipped_no_focus";
                record["desktop_after"] = desktop_state();
                records.write(record);
                ++tally.actions;
                ++tally.skipped;
                outcomes["skipped_no_focus"]++;
                continue;
            }
            const SendReport report = send_events(events);
            record["requested"] = report.requested;
            record["sent"] = report.sent;
            record["last_error"] = report.last_error;
            std::string result = agent::send_outcome_name(report.outcome);
            // Give the target a moment to take the foreground before judging a click.
            if (action.kind == L"click") Sleep(options.delay_ms < 150 ? 150 : options.delay_ms);
            const bool target_foreground = GetForegroundWindow() == hwnd;
            record["target_is_foreground_after"] = target_foreground;
            bool reached = report.outcome == agent::SendOutcome::ok;
            if (action.kind == L"click" && report.outcome == agent::SendOutcome::ok) {
                const agent::Delivery delivery =
                    agent::classify_click_delivery(record.value("point_hits_target", false), target_foreground, off_screen);
                record["delivery"] = agent::delivery_name(delivery);
                if (delivery != agent::Delivery::reached_target) { result = agent::delivery_name(delivery); reached = false; }
            }
            record["result"] = result;
            record["desktop_after"] = desktop_state();
            records.write(record);
            ++tally.actions;
            outcomes[result]++;
            if (reached) {
                ++tally.reached;
            } else if (result == "foreground_elsewhere" || result == "missed_target" || result == "off_screen") {
                ++tally.not_delivered;
            } else {
                switch (report.outcome) {
                    case agent::SendOutcome::ok: ++tally.reached; break;
                    case agent::SendOutcome::blocked_by_other_thread: ++tally.blocked; break;
                    case agent::SendOutcome::partial: ++tally.partial; break;
                    case agent::SendOutcome::failed: ++tally.failed; break;
                }
            }
            if (options.delay_ms) Sleep(options.delay_ms);
        }
    }
    if (options.settle_ms) Sleep(options.settle_ms);

    // The session can be locked or switched to the secure desktop while the run is going on.
    const Json session_at_end = session_snapshot();
    if (!session_has_input_desktop(session_at_end)) tally.session_problem = true;
    const Json after = desktop_state();
    const int exit_code = agent::input_exit_code(tally);
    Json summary{{"kind", "session-agent.input.summary"}, {"schema_version", 1}, {"run_id", utf8(run_id)},
                 {"finished_at", timestamp()}, {"actions", tally.actions}, {"reached_target", tally.reached},
                 {"planned", tally.planned}, {"blocked", tally.blocked}, {"partial", tally.partial},
                 {"failed", tally.failed}, {"not_delivered", tally.not_delivered}, {"skipped", tally.skipped},
                 {"refused_higher_integrity", tally.refused}, {"target_out_of_reach", out_of_reach},
                 {"results", outcomes}, {"window_found", tally.window_found}, {"window_usable", tally.window_usable},
                 {"session_problem", tally.session_problem}, {"timed_out", out_of_time},
                 {"activate_requested", options.activate}, {"activated", activated},
                 {"desktop_before", before}, {"desktop_after", after},
                 {"foreground_unchanged", before.value("foreground_hwnd", Json()) == after.value("foreground_hwnd", Json())},
                 {"target_is_foreground_at_end", hwnd != nullptr && GetForegroundWindow() == hwnd},
                 {"record_write_failures", records.failures()}, {"session_at_end", session_at_end},
                 {"sent_input", options.send}, {"outcome", agent::input_outcome_name(tally)}, {"exit_code", exit_code}};
    const std::string summary_text = dump(summary, 2) + "\n";
    if (const DWORD error = write_new_file(stem + L".summary.json", summary_text.data(), summary_text.size()); error != ERROR_SUCCESS) {
        return report_error(L"Cannot write summary (error " + std::to_wstring(error) + L")", 1);
    }
    return exit_code;
}

// The default handler goes straight to Windows Error Reporting, past every catch block.
void invalid_parameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {
    static bool reporting = false;
    if (!reporting) {
        reporting = true;
        report_error(L"Fatal: invalid CRT parameter", 1);
    }
    ExitProcess(1);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // An unattended guest must never block on a dialog: no critical-error, fault or WER boxes, no abort
    // or debug-CRT report windows, no invalid-parameter crash report.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    WerSetFlags(WER_FAULT_REPORTING_NO_UI);
    _set_invalid_parameter_handler(invalid_parameter);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_DEBUG);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_DEBUG);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_DEBUG);
#endif
    // Physical pixels everywhere: window rectangles must match the duplicated desktop image.
    const BOOL dpi_set = SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const DWORD dpi_error = dpi_set ? ERROR_SUCCESS : GetLastError();
    const Json dpi_awareness{{"requested", "per_monitor_v2"}, {"set", dpi_set != FALSE}, {"error", dpi_error},
                             {"effective", static_cast<int>(GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext()))}};
    const std::wstring usage =
        L"\nSessionAgent.exe capture --out DIR [--seconds N] [--frames N] [--interval-ms N] [--timeout-ms N]"
        L" [--output N | --window-class CLASS [--window-title TITLE] [--counter-code]]"
        L" [--png none|changed|all] [--max-png N] [--label TEXT]"
        L"\nSessionAgent.exe input --out DIR --window-class CLASS [--window-title TITLE]"
        L" [--repeat N] [--click FX,FY] [--text TEXT] [--text-file PATH] [--key VK]"
        L" [--send] [--activate] [--delay-ms N] [--settle-ms N] [--timeout-seconds N] [--label TEXT]"
        L"\nWithout --send the input command only plans and records; nothing is sent.";
    int argument_count = 0;
    wchar_t** argument_values = CommandLineToArgvW(GetCommandLineW(), &argument_count);
    const std::wstring command = argument_values && argument_count > 1 ? argument_values[1] : L"";
    if (argument_values) LocalFree(argument_values);
    if (command != L"capture" && command != L"input") return report_error(L"Expected command: capture or input" + usage, 2);

    Options options;
    InputOptions input_options;
    std::wstring error;
    const bool parsed = command == L"capture" ? parse_options(options, error) : parse_input_options(input_options, error);
    if (!parsed) return report_error(error + usage, 2);
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com)) return report_error(L"CoInitializeEx failed", 1);
    int exit_code = 1;
    try {
        exit_code = command == L"capture" ? run_capture(options, dpi_awareness) : run_input(input_options, dpi_awareness);
    } catch (const std::exception& failure) {
        exit_code = report_error(L"Fatal: " + widen(failure.what()), 1);
    } catch (...) {
        exit_code = report_error(L"Fatal: unknown exception", 1);
    }
    CoUninitialize();
    return exit_code;
}
