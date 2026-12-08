#pragma once
// The look shared by Wintainer's windows (Wintainer.exe, DbiView.exe): light and dark colors that follow the Windows
// app theme, a dark title bar, anti-aliased rounded shapes (GDI+), the Wintainer mark as the window icon, and the
// fonts. Drawing only: no VM, socket or file access.
#include <Windows.h>
#include <objidl.h>
#include <dwmapi.h>
#include <algorithm>
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <gdiplus.h>
#include <string>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "gdiplus.lib")

namespace dbi::ui {

struct Palette {
    bool dark;
    COLORREF window, header, divider, card, card_border, card_hover, text, muted, picture, picture_text, accent,
        accent_text, accent_hover, accent_pressed, button, button_hover, button_pressed, button_border, disabled_text,
        good, busy, bad, idle;
};
inline Palette palette(bool dark) {
    if (dark)
        return {true,
                RGB(32, 32, 32), RGB(39, 39, 39), RGB(56, 56, 56), RGB(45, 45, 45), RGB(60, 60, 60), RGB(84, 84, 84),
                RGB(242, 242, 242), RGB(170, 170, 170), RGB(20, 20, 20), RGB(190, 190, 190), RGB(76, 194, 255),
                RGB(0, 0, 0), RGB(98, 204, 255), RGB(62, 160, 212), RGB(55, 55, 55), RGB(65, 65, 65), RGB(48, 48, 48),
                RGB(80, 80, 80), RGB(120, 120, 120), RGB(108, 203, 95), RGB(252, 200, 60), RGB(255, 153, 164),
                RGB(150, 150, 150)};
    return {false,
            RGB(243, 243, 243), RGB(250, 250, 250), RGB(229, 229, 229), RGB(255, 255, 255), RGB(224, 224, 224),
            RGB(196, 196, 196), RGB(26, 26, 26), RGB(96, 96, 96), RGB(32, 32, 32), RGB(200, 200, 200), RGB(0, 103, 192),
            RGB(255, 255, 255), RGB(25, 117, 197), RGB(0, 84, 158), RGB(251, 251, 251), RGB(244, 244, 244),
            RGB(235, 235, 235), RGB(208, 208, 208), RGB(160, 160, 160), RGB(15, 123, 15), RGB(157, 93, 0),
            RGB(196, 43, 28), RGB(138, 138, 138)};
}

// The Windows app theme (Settings > Personalization > Colors > app mode). Light when it cannot be read.
inline bool system_dark() {
    DWORD light = 1, size = sizeof(light);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
                     RRF_RT_REG_DWORD, nullptr, &light, &size) != ERROR_SUCCESS)
        return false;
    return light == 0;
}
// A dark or light title bar (DWMWA_USE_IMMERSIVE_DARK_MODE, Windows 10 20H1 and later).
inline void title_bar(HWND window, bool dark) {
    const BOOL value = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(window, 20, &value, sizeof(value));
}
// Popup menus in the same theme as the window. uxtheme's SetPreferredAppMode and FlushMenuThemes (ordinals 135
// and 136 since Windows 10 1903) have no header; on a build without them the menus keep the system look.
inline void menu_theme(bool dark) {
    using NtVersion = void(WINAPI*)(DWORD*, DWORD*, DWORD*);
    DWORD major = 0, minor = 0, build = 0;
    if (const auto version = reinterpret_cast<NtVersion>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetNtVersionNumbers")))
        version(&major, &minor, &build);
    if (major < 10 || (build & 0x0FFFFFFF) < 18362) return;
    // Loaded once for the life of the process (common controls v6 has it loaded anyway); not once per theme change.
    static const HMODULE uxtheme = [] {
        HMODULE loaded = GetModuleHandleW(L"uxtheme.dll");
        return loaded ? loaded : LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    }();
    if (!uxtheme) return;
    using SetMode = int(WINAPI*)(int);
    using Flush = void(WINAPI*)();
    const auto set_mode = reinterpret_cast<SetMode>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(135)));
    const auto flush = reinterpret_cast<Flush>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(136)));
    if (set_mode) set_mode(dark ? 2 : 3);  // ForceDark : ForceLight
    if (flush) flush();
}

// GDI+ for the process: started before the first window, shut down after the last.
class GdiplusSession {
public:
    GdiplusSession() {
        Gdiplus::GdiplusStartupInput input;
        ok_ = Gdiplus::GdiplusStartup(&token_, &input, nullptr) == Gdiplus::Ok;
    }
    ~GdiplusSession() { if (ok_) Gdiplus::GdiplusShutdown(token_); }
    GdiplusSession(const GdiplusSession&) = delete;
    GdiplusSession& operator=(const GdiplusSession&) = delete;
    bool ok() const { return ok_; }
private:
    ULONG_PTR token_{};
    bool ok_ = false;
};

inline Gdiplus::Color color(COLORREF value, BYTE alpha = 255) {
    return Gdiplus::Color(alpha, GetRValue(value), GetGValue(value), GetBValue(value));
}
inline void rounded_path(Gdiplus::GraphicsPath& path, Gdiplus::RectF box, float radius) {
    radius = (std::min)(radius, (std::min)(box.Width, box.Height) / 2);
    if (radius <= 0.5f) { path.AddRectangle(box); return; }
    const float d = radius * 2;
    path.AddArc(box.X, box.Y, d, d, 180, 90);
    path.AddArc(box.X + box.Width - d, box.Y, d, d, 270, 90);
    path.AddArc(box.X + box.Width - d, box.Y + box.Height - d, d, d, 0, 90);
    path.AddArc(box.X, box.Y + box.Height - d, d, d, 90, 90);
    path.CloseFigure();
}
// A filled rounded rectangle with an optional border inside `rect` (border_width 0: none).
inline void round_rect(HDC dc, const RECT& rect, float radius, COLORREF fill, COLORREF border = 0, float border_width = 0) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    const float inset = border_width / 2;
    Gdiplus::RectF box(rect.left + inset, rect.top + inset, (rect.right - rect.left) - border_width, (rect.bottom - rect.top) - border_width);
    if (box.Width <= 0 || box.Height <= 0) return;
    Gdiplus::GraphicsPath path;
    rounded_path(path, box, radius);
    Gdiplus::SolidBrush brush(color(fill));
    graphics.FillPath(&brush, &path);
    if (border_width > 0) {
        Gdiplus::Pen pen(color(border), border_width);
        graphics.DrawPath(&pen, &path);
    }
}
inline void dot(HDC dc, int center_x, int center_y, int radius, COLORREF fill) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    Gdiplus::SolidBrush brush(color(fill));
    graphics.FillEllipse(&brush, static_cast<float>(center_x - radius), static_cast<float>(center_y - radius),
                         static_cast<float>(radius * 2), static_cast<float>(radius * 2));
}
// The Wintainer mark: four small boxes, one of them lit, in a `size` x `size` square.
inline void mark(HDC dc, int left, int top, int size, COLORREF accent, COLORREF other) {
    const float gap = (std::max)(1.0f, size / 10.0f), cell = (size - gap) / 2, radius = (std::max)(1.0f, cell / 4);
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    for (int i = 0; i < 4; ++i) {
        Gdiplus::GraphicsPath path;
        rounded_path(path, Gdiplus::RectF(left + (i % 2) * (cell + gap), top + (i / 2) * (cell + gap), cell, cell), radius);
        Gdiplus::SolidBrush brush(color(i == 0 ? accent : other));
        graphics.FillPath(&brush, &path);
    }
}
// The mark as an icon (alpha, anti-aliased); null when GDI+ is not running.
inline HICON mark_icon(int size, COLORREF accent, COLORREF other) {
    Gdiplus::Bitmap bitmap(size, size, PixelFormat32bppARGB);
    if (bitmap.GetLastStatus() != Gdiplus::Ok) return nullptr;
    {
        Gdiplus::Graphics graphics(&bitmap);
        graphics.Clear(Gdiplus::Color(0, 0, 0, 0));
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        const float gap = (std::max)(1.0f, size / 10.0f), cell = (size - gap) / 2, radius = (std::max)(1.0f, cell / 4);
        for (int i = 0; i < 4; ++i) {
            Gdiplus::GraphicsPath path;
            rounded_path(path, Gdiplus::RectF((i % 2) * (cell + gap), (i / 2) * (cell + gap), cell, cell), radius);
            Gdiplus::SolidBrush brush(color(i == 0 ? accent : other));
            graphics.FillPath(&brush, &path);
        }
    }
    HICON icon = nullptr;
    return bitmap.GetHICON(&icon) == Gdiplus::Ok ? icon : nullptr;
}
// Sets the window's big and small icons to the mark at its DPI; returns them for the caller to destroy later.
struct Icons { HICON big = nullptr, little = nullptr; };
inline Icons set_mark_icons(HWND window) {
    const UINT dpi = GetDpiForWindow(window) ? GetDpiForWindow(window) : 96;
    Icons icons{mark_icon(GetSystemMetricsForDpi(SM_CXICON, dpi), RGB(0, 120, 212), RGB(96, 96, 96)),
                mark_icon(GetSystemMetricsForDpi(SM_CXSMICON, dpi), RGB(0, 120, 212), RGB(96, 96, 96))};
    if (icons.big) SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icons.big));
    if (icons.little) SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icons.little));
    return icons;
}

inline bool font_installed(const wchar_t* face) {
    LOGFONTW query{};
    query.lfCharSet = DEFAULT_CHARSET;
    wcsncpy_s(query.lfFaceName, face, _TRUNCATE);
    bool found = false;
    HDC dc = GetDC(nullptr);
    EnumFontFamiliesExW(dc, &query, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM found_flag) -> int {
        *reinterpret_cast<bool*>(found_flag) = true;
        return 0;
    }, reinterpret_cast<LPARAM>(&found), 0);
    ReleaseDC(nullptr, dc);
    return found;
}
// The icon font: Segoe Fluent Icons (Windows 11), else Segoe MDL2 Assets (Windows 10). Both have the glyphs used here.
inline const wchar_t* icon_face() {
    static const wchar_t* face = font_installed(L"Segoe Fluent Icons") ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    return face;
}
// A font of `points` at `dpi`.
inline HFONT make_font(const wchar_t* face, int points, int weight, UINT dpi) {
    return CreateFontW(-MulDiv(points, static_cast<int>(dpi ? dpi : 96), 72), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}
// Text for one language: Korean reads best in Malgun Gothic, English in Segoe UI.
inline const wchar_t* text_face(bool korean) { return korean ? L"Malgun Gothic" : L"Segoe UI"; }

namespace glyph {
constexpr wchar_t add = 0xE710, settings = 0xE713, refresh = 0xE72C, open = 0xE8A7, power = 0xE7E8, monitor = 0xE7F4,
                  sync = 0xE895, copy = 0xE8C8, folder = 0xE8B7, document = 0xE8A5, app = 0xECAA, warning = 0xE7BA;
}
}  // namespace dbi::ui
