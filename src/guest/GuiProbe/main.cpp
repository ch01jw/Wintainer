// GuiProbe: minimal Win32 probe for viewer-less GUI automation experiments (gate P2-GUI-01).
// The window shows an instance id, a per-run id and a counter that changes at a fixed rate,
// so a captured frame proves the desktop is alive. The counter is also drawn as a cell code
// (common/counter_code.hpp) that SessionAgent decodes from captured frames. Clicks and key input
// are shown on screen and appended to a log; Enter saves the typed text to a file.
// Standalone: no dbi_core, no .NET.
//
//   GuiProbe.exe [--instance ID] [--dir DIR] [--hz N] [--seconds N] [--size WxH] [--topmost]
//
// --topmost shows the window above normal windows without activating it, so a capture of its area on
// a shared desktop rarely contains other windows (the taskbar, notifications and other topmost windows
// can still cover it) and the foreground window is left alone.
//
// Files in DIR (default: the executable's directory), all UTF-8, readable while the probe runs:
//   guiprobe-<instance>-<run>.json       start record (pid, hwnd, paths)
//   guiprobe-<instance>-<run>.log        one event per line: time|counter|event|details
//   guiprobe-<instance>-<run>.input.txt  one line per Enter: time|counter|text
// With --seconds (automatic mode) errors go to guiprobe-error.txt next to the executable
// instead of a message box, and the process exits with a non-zero code.
#include <Windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <share.h>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <string>

#include "common/counter_code.hpp"

namespace {

constexpr wchar_t kClassName[] = L"DbiGuiProbeWindow";
constexpr unsigned kMaxSeconds = 86400;
constexpr unsigned kMaxHz = 200;

struct Options {
    std::wstring instance = L"default";
    std::wstring directory;
    unsigned hz = 20;
    unsigned seconds = 0;
    int width = 800;
    int height = 480;
    bool topmost = false;
};

struct State {
    Options options;
    std::wstring run_id;
    std::wstring log_path;
    std::wstring input_path;
    FILE* log = nullptr;
    unsigned long long counter = 0;
    ULONGLONG started_ms = 0;
    std::wstring text;
    wchar_t pending_high = 0;  // first half of a UTF-16 surrogate pair from WM_CHAR
    std::wstring last_click = L"-";
    std::wstring last_key = L"-";
    unsigned saves = 0;
    UINT dpi = 96;
    HFONT big_font = nullptr;
    HFONT small_font = nullptr;
};

State* g_state = nullptr;

std::string utf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring timestamp() {
    SYSTEMTIME now{};
    GetSystemTime(&now);
    wchar_t buffer[40];
    swprintf_s(buffer, L"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", now.wYear, now.wMonth, now.wDay,
               now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
    return buffer;
}

std::wstring new_run_id() {
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) return L"norun";
    wchar_t text[40];
    StringFromGUID2(guid, text, 40);
    std::wstring value(text);
    return value.substr(1, value.size() - 2);  // strip braces
}

std::wstring filename_safe(const std::wstring& value) {
    std::wstring out;
    for (wchar_t ch : value) out += iswalnum(ch) || ch == L'-' || ch == L'.' ? ch : L'_';
    return out.empty() ? L"default" : out;
}

std::wstring strip_controls(const std::wstring& value) {
    std::wstring out;
    for (wchar_t ch : value) out += ch < 0x20 ? L'_' : ch;
    return out;
}

std::wstring json_escape(const std::wstring& value) {
    std::wstring out;
    for (wchar_t ch : value) {
        if (ch == L'\\' || ch == L'"') { out += L'\\'; out += ch; }
        else if (ch < 0x20) { wchar_t code[8]; swprintf_s(code, L"\\u%04X", static_cast<unsigned>(ch)); out += code; }
        else out += ch;
    }
    return out;
}

void log_line(State& state, const wchar_t* event, const std::wstring& details) {
    if (!state.log) return;
    const std::string line = utf8(timestamp() + L"|" + std::to_wstring(state.counter) + L"|" + event + L"|" + details + L"\n");
    fwrite(line.data(), 1, line.size(), state.log);
    fflush(state.log);
}

// Appends one UTF-8 chunk; other processes may read the file at the same time.
bool append_utf8(const std::wstring& path, const std::wstring& text) {
    FILE* file = _wfsopen(path.c_str(), L"ab", _SH_DENYNO);
    if (!file) return false;
    const std::string bytes = utf8(text);
    const bool written = fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    return (fclose(file) == 0) && written;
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
    for (int i = 1; i < count && ok; ++i) {
        const std::wstring option = argv[i];
        if (option == L"--topmost") { options.topmost = true; continue; }
        if (i + 1 >= count) { error = L"Missing value for " + option; ok = false; break; }
        const std::wstring value = argv[++i];
        if (option == L"--instance") options.instance = strip_controls(value);
        else if (option == L"--dir") options.directory = value;
        else if (option == L"--hz") { if (!parse_unsigned(value, kMaxHz, options.hz) || options.hz == 0) { error = L"--hz must be 1.." + std::to_wstring(kMaxHz); ok = false; } }
        else if (option == L"--seconds") { if (!parse_unsigned(value, kMaxSeconds, options.seconds)) { error = L"--seconds must be 0.." + std::to_wstring(kMaxSeconds); ok = false; } }
        else if (option == L"--size") {
            if (swscanf_s(value.c_str(), L"%dx%d", &options.width, &options.height) != 2 || options.width < 200 || options.height < 150) {
                error = L"--size expects WxH, at least 200x150"; ok = false;
            }
        } else { error = L"Unknown option: " + option; ok = false; }
    }
    LocalFree(argv);
    if (ok && options.instance.empty()) options.instance = L"default";
    return ok;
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

bool automatic_mode() {
    return wcsstr(GetCommandLineW(), L"--seconds") != nullptr;
}

// In automatic mode a modal box would hang an unattended guest, so the error is written to a file.
int report_error(const std::wstring& message, int code) {
    OutputDebugStringW((L"GuiProbe: " + message + L"\n").c_str());
    if (automatic_mode()) {
        append_utf8(executable_directory() + L"\\guiprobe-error.txt", timestamp() + L"|" + message + L"\n");
    } else {
        MessageBoxW(nullptr, (message + L"\n\nGuiProbe.exe [--instance ID] [--dir DIR] [--hz N] [--seconds N] [--size WxH] [--topmost]").c_str(),
                    L"GuiProbe", MB_OK | MB_ICONERROR);
    }
    return code;
}

int scale(const State& state, int value) {
    return MulDiv(value, static_cast<int>(state.dpi), 96);
}

void create_fonts(State& state) {
    if (state.big_font) DeleteObject(state.big_font);
    if (state.small_font) DeleteObject(state.small_font);
    state.big_font = CreateFontW(-scale(state, 96), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    state.small_font = CreateFontW(-scale(state, 16), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Consolas");
}

std::wstring focus_text(HWND hwnd) {
    std::wstring out = GetFocus() == hwnd ? L"focus=yes" : L"focus=no";
    out += GetForegroundWindow() == hwnd ? L" foreground=yes" : L" foreground=no";
    return out;
}

void save_text(State& state, HWND hwnd) {
    const std::wstring line = timestamp() + L"|" + std::to_wstring(state.counter) + L"|" + state.text + L"\n";
    const bool ok = append_utf8(state.input_path, line);
    if (ok) ++state.saves;
    log_line(state, L"save", (ok ? L"ok;" : L"failed;") + std::wstring(L"chars=") + std::to_wstring(state.text.size()) + L";text=" + state.text);
    state.text.clear();
    InvalidateRect(hwnd, nullptr, FALSE);
}

void handle_click(State& state, HWND hwnd, const wchar_t* button, LPARAM lparam) {
    POINT client{static_cast<short>(LOWORD(lparam)), static_cast<short>(HIWORD(lparam))};
    POINT screen = client;
    ClientToScreen(hwnd, &screen);
    const std::wstring where = L"client=" + std::to_wstring(client.x) + L"," + std::to_wstring(client.y)
        + L";screen=" + std::to_wstring(screen.x) + L"," + std::to_wstring(screen.y);
    state.last_click = std::wstring(button) + L" " + where;
    log_line(state, L"click", std::wstring(L"button=") + button + L";" + where + L";" + focus_text(hwnd));
    InvalidateRect(hwnd, nullptr, FALSE);
}

void erase_last_character(std::wstring& text) {
    if (text.empty()) return;
    const size_t size = text.size();
    if (size >= 2 && IS_LOW_SURROGATE(text[size - 1]) && IS_HIGH_SURROGATE(text[size - 2])) text.erase(size - 2);
    else text.pop_back();
}

void handle_char(State& state, HWND hwnd, wchar_t ch) {
    if (IS_HIGH_SURROGATE(ch)) { state.pending_high = ch; return; }
    wchar_t code[16];
    if (IS_LOW_SURROGATE(ch) && state.pending_high) {
        const unsigned point = 0x10000u + ((static_cast<unsigned>(state.pending_high) - 0xD800u) << 10) + (static_cast<unsigned>(ch) - 0xDC00u);
        const std::wstring pair{state.pending_high, ch};
        state.pending_high = 0;
        state.text += pair;
        swprintf_s(code, L"U+%05X", point);
        state.last_key = code;
        log_line(state, L"char", std::wstring(code) + L";text=" + pair);
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }
    state.pending_high = 0;
    swprintf_s(code, L"U+%04X", static_cast<unsigned>(ch));
    state.last_key = code;
    if (ch == L'\r') { log_line(state, L"char", std::wstring(code) + L";enter"); save_text(state, hwnd); return; }
    if (ch == L'\b') { erase_last_character(state.text); log_line(state, L"char", std::wstring(code) + L";backspace"); }
    else if (ch == 0x1B) { state.text.clear(); log_line(state, L"char", std::wstring(code) + L";escape;cleared"); }
    else if (ch >= 0x20) { state.text += ch; log_line(state, L"char", std::wstring(code) + L";text=" + std::wstring(1, ch)); }
    else log_line(state, L"char", std::wstring(code) + L";control");
    InvalidateRect(hwnd, nullptr, FALSE);
}

void paint(State& state, HWND hwnd) {
    PAINTSTRUCT ps{};
    HDC target = BeginPaint(hwnd, &ps);
    RECT rect{};
    GetClientRect(hwnd, &rect);
    HDC memory = CreateCompatibleDC(target);
    HBITMAP bitmap = CreateCompatibleBitmap(target, rect.right, rect.bottom);
    HGDIOBJ old_bitmap = SelectObject(memory, bitmap);
    FillRect(memory, &rect, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    SetBkMode(memory, TRANSPARENT);

    const ULONGLONG elapsed = GetTickCount64() - state.started_ms;
    const double rate = elapsed > 0 ? static_cast<double>(state.counter) * 1000.0 / static_cast<double>(elapsed) : 0.0;
    wchar_t rate_text[64];
    swprintf_s(rate_text, L"elapsed=%.1fs rate=%.1f/s", static_cast<double>(elapsed) / 1000.0, rate);

    const int margin = scale(state, 8);
    const int big_height = scale(state, 130);
    const int row_height = scale(state, 28);
    int y = margin;
    HGDIOBJ old_font = SelectObject(memory, state.big_font);
    SetTextColor(memory, RGB(0, 0, 0));
    const std::wstring counter = std::to_wstring(state.counter);
    RECT line{margin, y, rect.right - margin, y + big_height};
    DrawTextW(memory, counter.c_str(), -1, &line, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
    y += big_height;
    SelectObject(memory, state.small_font);
    const std::wstring lines[] = {
        L"instance: " + state.options.instance,
        L"run: " + state.run_id,
        rate_text,
        L"last click: " + state.last_click,
        L"last key: " + state.last_key + L"   saves: " + std::to_wstring(state.saves),
        L"text: " + state.text + L"_",
        focus_text(hwnd) + L" dpi=" + std::to_wstring(state.dpi),
        L"log: " + state.log_path,
    };
    for (const auto& text : lines) {
        RECT row{margin, y, rect.right - margin, y + row_height};
        DrawTextW(memory, text.c_str(), -1, &row, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        y += row_height;
    }
    // Moving marker: a filled square whose position depends on the counter, so even a
    // cropped or downscaled frame shows change between captures.
    const int marker_size = scale(state, 24);
    const int step = (rect.right - marker_size - 2 * margin) / 40;
    const int marker = margin + static_cast<int>(state.counter % 40) * (step > 0 ? step : 0);
    RECT box{marker, rect.bottom - marker_size - margin, marker + marker_size, rect.bottom - margin};
    FillRect(memory, &box, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    // Counter code last, so the big counter text can never cover it.
    namespace code = dbi::guest::counter_code;
    const code::Layout cells = code::layout(rect.right, state.dpi);
    const uint32_t coded = static_cast<uint32_t>(state.counter & 0xFFFFFFFFu);
    for (int row = 0; row < code::kRows; ++row) {
        for (int column = 0; column < code::kCellsPerRow; ++column) {
            RECT cell{cells.left + column * cells.cell, cells.top + row * cells.cell, 0, 0};
            cell.right = cell.left + cells.cell;
            cell.bottom = cell.top + cells.cell;
            FillRect(memory, &cell, static_cast<HBRUSH>(GetStockObject(code::cell_dark(coded, row, column) ? BLACK_BRUSH : WHITE_BRUSH)));
        }
    }
    SelectObject(memory, old_font);

    BitBlt(target, 0, 0, rect.right, rect.bottom, memory, 0, 0, SRCCOPY);
    SelectObject(memory, old_bitmap);
    DeleteObject(bitmap);
    DeleteDC(memory);
    EndPaint(hwnd, &ps);
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    State& state = *g_state;
    switch (message) {
    case WM_CREATE:
        state.dpi = GetDpiForWindow(hwnd);
        create_fonts(state);
        state.started_ms = GetTickCount64();
        SetTimer(hwnd, 1, 1000 / state.options.hz, nullptr);
        if (state.options.seconds) SetTimer(hwnd, 2, state.options.seconds * 1000, nullptr);
        return 0;
    case WM_DPICHANGED: {
        state.dpi = HIWORD(wparam);
        create_fonts(state);
        const RECT* suggested = reinterpret_cast<const RECT*>(lparam);
        SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        log_line(state, L"dpi", L"dpi=" + std::to_wstring(state.dpi));
        return 0;
    }
    case WM_TIMER:
        if (wparam == 1) { ++state.counter; InvalidateRect(hwnd, nullptr, FALSE); }
        else if (wparam == 2) { log_line(state, L"auto_exit", L"seconds=" + std::to_wstring(state.options.seconds)); DestroyWindow(hwnd); }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paint(state, hwnd);
        return 0;
    case WM_SIZE:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN: handle_click(state, hwnd, L"L", lparam); return 0;
    case WM_RBUTTONDOWN: handle_click(state, hwnd, L"R", lparam); return 0;
    case WM_MBUTTONDOWN: handle_click(state, hwnd, L"M", lparam); return 0;
    case WM_CHAR:
        handle_char(state, hwnd, static_cast<wchar_t>(wparam));
        return 0;
    case WM_KEYDOWN: {
        wchar_t code[24];
        swprintf_s(code, L"vk=0x%02X", static_cast<unsigned>(wparam));
        log_line(state, L"keydown", code);
        return 0;
    }
    case WM_SETFOCUS: log_line(state, L"focus", L"gained"); InvalidateRect(hwnd, nullptr, FALSE); return 0;
    case WM_KILLFOCUS: log_line(state, L"focus", L"lost"); InvalidateRect(hwnd, nullptr, FALSE); return 0;
    case WM_ACTIVATE:
        // Log only; DefWindowProc must still run so activation assigns keyboard focus.
        log_line(state, L"activate", LOWORD(wparam) == WA_INACTIVE ? L"inactive" : L"active");
        break;
    case WM_CLOSE:
        log_line(state, L"close", L"user");
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY: {
        KillTimer(hwnd, 1);
        KillTimer(hwnd, 2);
        const ULONGLONG elapsed = GetTickCount64() - state.started_ms;
        log_line(state, L"stop", L"counter=" + std::to_wstring(state.counter) + L";elapsed_ms=" + std::to_wstring(elapsed)
            + L";saves=" + std::to_wstring(state.saves));
        if (state.big_font) DeleteObject(state.big_font);
        if (state.small_font) DeleteObject(state.small_font);
        state.big_font = state.small_font = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    State state;
    g_state = &state;
    std::wstring error;
    if (!parse_options(state.options, error)) return report_error(error, 2);
    state.run_id = new_run_id();
    const std::wstring directory = absolute_path(state.options.directory.empty() ? executable_directory() : state.options.directory);
    if (!CreateDirectoryW(directory.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        return report_error(L"Cannot create directory: " + directory + L" (error " + std::to_wstring(GetLastError()) + L")", 1);
    }
    const std::wstring stem = directory + L"\\guiprobe-" + filename_safe(state.options.instance) + L"-" + state.run_id;
    state.log_path = stem + L".log";
    state.input_path = stem + L".input.txt";
    state.log = _wfsopen(state.log_path.c_str(), L"wb", _SH_DENYWR);  // readers may tail the log while it is written
    if (!state.log) return report_error(L"Cannot open log: " + state.log_path, 1);

    WNDCLASSW window_class{};
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.lpszClassName = kClassName;
    if (!RegisterClassW(&window_class)) { fclose(state.log); return report_error(L"RegisterClassW failed", 1); }
    const std::wstring title = L"GuiProbe [" + state.options.instance + L"]";
    HWND hwnd = CreateWindowExW(state.options.topmost ? WS_EX_TOPMOST : 0, kClassName, title.c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                state.options.width, state.options.height, nullptr, nullptr, instance, nullptr);
    if (!hwnd) { fclose(state.log); return report_error(L"CreateWindowExW failed", 1); }

    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    wchar_t hwnd_text[32];
    swprintf_s(hwnd_text, L"0x%llX", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(hwnd)));
    log_line(state, L"start", L"instance=" + state.options.instance + L";run=" + state.run_id + L";pid=" + std::to_wstring(GetCurrentProcessId())
        + L";hwnd=" + hwnd_text + L";hz=" + std::to_wstring(state.options.hz) + L";session=" + std::to_wstring(session)
        + L";topmost=" + (state.options.topmost ? L"1" : L"0") + L";counter_code=" + std::to_wstring(dbi::guest::counter_code::kVersion));
    const bool record_ok = append_utf8(stem + L".json",
        L"{\"kind\":\"guiprobe.start\",\"instance\":\"" + json_escape(state.options.instance) + L"\",\"run_id\":\"" + state.run_id
        + L"\",\"pid\":" + std::to_wstring(GetCurrentProcessId()) + L",\"hwnd\":\"" + hwnd_text + L"\",\"hz\":" + std::to_wstring(state.options.hz)
        + L",\"session\":" + std::to_wstring(session) + L",\"topmost\":" + (state.options.topmost ? L"true" : L"false")
        + L",\"counter_code_version\":" + std::to_wstring(dbi::guest::counter_code::kVersion) + L",\"log\":\"" + json_escape(state.log_path) + L"\",\"input\":\"" + json_escape(state.input_path)
        + L"\",\"started_at\":\"" + timestamp() + L"\"}\n");
    if (!record_ok) log_line(state, L"start_record", L"failed");

    ShowWindow(hwnd, state.options.topmost ? SW_SHOWNOACTIVATE : show);
    UpdateWindow(hwnd);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (state.log) fclose(state.log);
    return static_cast<int>(message.wParam);
}
