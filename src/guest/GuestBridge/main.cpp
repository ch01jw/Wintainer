// GuestBridge: the AI-access agent inside a windowless DBI VM. It is what lets an AI drive the VM
// "natively" - take a screenshot, move/click the mouse, type text - without a human viewer attached.
//
// It opens one Hyper-V-socket (AF_HYPERV) connection out to the host (the guest initiates, which the
// container VM permits), then serves a simple request/response loop on that connection: the host sends one
// JSON command per line, GuestBridge executes it in the guest's interactive session and replies with a
// length-prefixed payload (a PNG for a capture, a small JSON ack for input). Capture uses D3D11/DXGI
// Desktop Duplication (no window, nothing covered, no focus stolen); input uses SendInput. It must run in
// the session that owns the desktop (an auto-logon console session, or the enhanced-session RDP login).
//
//   GuestBridge.exe [--service GUID] [--reconnect-ms N]
//
// Protocol (host <-> guest, on the guest-initiated connection):
//   host -> guest : one UTF-8 JSON object per line, '\n' terminated:
//       {"cmd":"capture"}                        -> reply: PNG bytes of the primary output
//       {"cmd":"capturefast"}                    -> reply: PNG bytes, re-grabbing the established window with no
//                                                   per-frame show/paint wait (for --stream; see capture_fast)
//       {"cmd":"click","x":X,"y":Y,"button":"left|right"}   -> reply: {"ok":true}
//       {"cmd":"move","x":X,"y":Y}               -> reply: {"ok":true}
//       {"cmd":"type","text":"..."}              -> reply: {"ok":true}
//       {"cmd":"key","vk":N,"down":true|false}   -> reply: {"ok":true}
//       {"cmd":"info"}                           -> reply: {"width":W,"height":H,"user":"...","ok":true}
//   guest -> host : u32 little-endian length, then that many payload bytes.
// Standalone (no dbi_core). Links Winsock, D3D11/DXGI, WIC, user32, wtsapi32.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <hvsocket.h>
#include <Windows.h>
#include <objbase.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wincodec.h>
#include <wtsapi32.h>
#include <userenv.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <wrl/client.h>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdint>
#include "shared/hvbeacon_service.hpp"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "wtsapi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "userenv.lib")
#pragma comment(lib, "bcrypt.lib")

using Microsoft::WRL::ComPtr;

namespace {

using dbi::kDbiBeaconService;

std::string narrow(const wchar_t* w) {
    if (!w) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

// A dedicated desktop for headless automation. In session 0 the service window station's "Default" desktop is
// non-interactive and GUI apps launched there exit immediately. A desktop we create ourselves is a valid target
// an app stays running on; apps are launched on it (lpDesktop) and enumerated/captured via EnumDesktopWindows +
// PrintWindow (works with no display). Created in wmain.
HDESK g_autodesk = nullptr;
const wchar_t* kAutoDesktop = L"DbiAuto";
// The desktop apps are launched on (lpDesktop) and enumerated/captured from. Session 0 has no display, so a
// custom "DbiAuto" desktop there can host apps but never renders (all capture is black). Session 1 (the console
// session) HAS a live DWM compositor + a simulated 640x480 display even with no user logged in (it sits at the
// logon screen). So when we run in session 1 we target the standard interactive desktop and switch to it, so
// DWM composites our apps and PrintWindow/GDI capture real pixels. Set in wmain by session.
std::wstring g_desktop_name = L"DbiAuto";

// --- user-context desktop: launch an app AS the WDAGUtilityAccount on session 1's interactive desktop ------------
// GuestBridge is SYSTEM in session 1, which is the only place that can (a) grant the account access to the window
// station + Default desktop (a user-token process otherwise cannot attach and exits immediately - the desktop
// grants SYSTEM only), and (b) LogonUser + CreateProcessAsUser there. Logon is valid because DbiLogon's
// ensure_primary_domain fixes the container's empty PolicyPrimaryDomainInformation (the 1355 root cause). Result:
// a WDAGUtilityAccount-owned window that GuestBridge captures/drives = a real user-context desktop, OS-independent.
const wchar_t* kUserAccount = L"WDAGUtilityAccount";

std::wstring gen_pw() {
    unsigned char b[18] = {};
    BCryptGenRandom(nullptr, b, sizeof(b), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    static const wchar_t* set = L"ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnpqrstuvwxyz23456789";
    std::wstring p = L"Db1!";
    for (unsigned char c : b) p += set[c % 55];
    return p;  // throwaway, set on the account and used immediately; never persisted or logged
}

void run_wait(const std::wstring& cmd) {
    STARTUPINFOW si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{}; std::wstring c = cmd;
    if (CreateProcessW(nullptr, c.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 15000); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
}

// Append an allow-ACE for `sid` to a user object's (window station or desktop) DACL so a process under that SID
// can attach to it. We grant the window station AND the desktop directly (each its own call), so the ACE must
// apply to the object ITSELF - NO_INHERITANCE. (An INHERIT_ONLY ACE would apply only to inherited children, not
// the object, leaving the process's access check on the object itself failing with ACCESS_DENIED 0xC0000022.)
bool grant_user_object(HANDLE obj, PSID sid, DWORD access, bool /*winsta*/) {
    SECURITY_INFORMATION siType = DACL_SECURITY_INFORMATION;
    DWORD len = 0; GetUserObjectSecurity(obj, &siType, nullptr, 0, &len);
    if (len == 0) return false;
    std::vector<BYTE> buf(len);
    if (!GetUserObjectSecurity(obj, &siType, buf.data(), len, &len)) return false;
    BOOL present = FALSE, defaulted = FALSE; PACL oldDacl = nullptr;
    GetSecurityDescriptorDacl(reinterpret_cast<PSECURITY_DESCRIPTOR>(buf.data()), &present, &oldDacl, &defaulted);
    EXPLICIT_ACCESSW ea{};
    ea.grfAccessPermissions = access;
    ea.grfAccessMode = GRANT_ACCESS;
    ea.grfInheritance = NO_INHERITANCE;  // apply to the object itself (winsta/desktop both granted directly)
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_USER;
    ea.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);
    PACL newDacl = nullptr;
    if (SetEntriesInAclW(1, &ea, oldDacl, &newDacl) != ERROR_SUCCESS) return false;
    SECURITY_DESCRIPTOR nsd;
    InitializeSecurityDescriptor(&nsd, SECURITY_DESCRIPTOR_REVISION);
    SetSecurityDescriptorDacl(&nsd, TRUE, newDacl, FALSE);
    const BOOL ok = SetUserObjectSecurity(obj, &siType, &nsd);
    LocalFree(newDacl);
    return ok != FALSE;
}

// Launch `exe` as the WDAGUtilityAccount on winsta0\default. Returns a small JSON ack. Best-effort.
std::string run_as_user(const std::wstring& exe) {
    const std::wstring pw = gen_pw();
    run_wait(std::wstring(L"net user ") + kUserAccount + L" \"" + pw + L"\" /active:yes");  // known pw for this logon
    wchar_t comp[MAX_COMPUTERNAME_LENGTH + 1] = {}; DWORD cc = MAX_COMPUTERNAME_LENGTH + 1; GetComputerNameW(comp, &cc);
    HANDLE tok = nullptr;
    if (!LogonUserW(kUserAccount, comp, pw.c_str(), LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, &tok) &&
        !LogonUserW(kUserAccount, L".", pw.c_str(), LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, &tok)) {
        return std::string("{\"ok\":false,\"error\":\"logon ") + std::to_string(static_cast<int>(GetLastError())) + "\"}";
    }
    // Retarget the token to GuestBridge's own session (session 1) so CreateProcessAsUser lands there and not in
    // the token's default session (a user process in session 0 has no display and exits). GuestBridge has
    // SeTcbPrivilege (SYSTEM), required to move a token across sessions.
    DWORD mysid = 0; ProcessIdToSessionId(GetCurrentProcessId(), &mysid);
    SetTokenInformation(tok, TokenSessionId, &mysid, sizeof(mysid));
    // user SID for the desktop/winsta ACL grant
    DWORD tlen = 0; GetTokenInformation(tok, TokenUser, nullptr, 0, &tlen);
    std::vector<BYTE> tbuf(tlen ? tlen : 1); PSID usid = nullptr;
    if (GetTokenInformation(tok, TokenUser, tbuf.data(), tlen, &tlen))
        usid = reinterpret_cast<TOKEN_USER*>(tbuf.data())->User.Sid;
    // The MSDN-documented grantee for interactive window-station/desktop access is the token's LOGON SID (the
    // session-specific logon identifier), which GUI apps' desktop access check keys on - granting only the user
    // SID left GUI apps ACCESS_DENIED (0xC0000022). Grant both the logon SID and the user SID.
    PSID logonSid = nullptr;
    DWORD glen = 0; GetTokenInformation(tok, TokenGroups, nullptr, 0, &glen);
    std::vector<BYTE> gbuf(glen ? glen : 1);
    if (glen && GetTokenInformation(tok, TokenGroups, gbuf.data(), glen, &glen)) {
        TOKEN_GROUPS* tg = reinterpret_cast<TOKEN_GROUPS*>(gbuf.data());
        for (DWORD gi = 0; gi < tg->GroupCount; ++gi)
            if (tg->Groups[gi].Attributes & SE_GROUP_LOGON_ID) { logonSid = tg->Groups[gi].Sid; break; }
    }
    bool gw = false, gd = false;
    HWINSTA ws = GetProcessWindowStation();
    if (ws && logonSid) { grant_user_object(ws, logonSid, GENERIC_ALL, true); }
    if (g_autodesk && logonSid) { grant_user_object(g_autodesk, logonSid, GENERIC_ALL, false); }
    if (ws && usid) gw = grant_user_object(ws, usid, GENERIC_ALL, true);
    if (g_autodesk && usid) gd = grant_user_object(g_autodesk, usid, GENERIC_ALL, false);
    // Load the user profile so HKCU/%USERPROFILE% exist - apps (and especially a shell) can fail/exit without it.
    PROFILEINFOW prof{}; prof.dwSize = sizeof(prof); prof.lpUserName = const_cast<LPWSTR>(kUserAccount);
    const BOOL profLoaded = LoadUserProfileW(tok, &prof);  // stays loaded for the launched process's lifetime
    // Inherit GuestBridge's (SYSTEM) environment, which has a valid PATH/SystemRoot so the loader finds system
    // DLLs: a freshly-created WDAGUtilityAccount profile's own env block can be incomplete (observed: the process
    // exits 0xC0000135 STATUS_DLL_NOT_FOUND when launched with it).
    STARTUPINFOW si{}; si.cb = sizeof(si); si.lpDesktop = const_cast<LPWSTR>(L"winsta0\\default");
    PROCESS_INFORMATION pi{}; std::wstring cmd = exe;
    const BOOL ok = CreateProcessAsUserW(tok, nullptr, cmd.data(), nullptr, nullptr, FALSE,
                                         CREATE_NEW_CONSOLE, nullptr, nullptr, &si, &pi);
    const int err = ok ? 0 : static_cast<int>(GetLastError());
    // Diagnostic: does the process survive, or exit immediately (and with what code)? A user process placed in a
    // non-Active (ConnQ) console session typically fails win32k session binding and exits ~instantly; its exit
    // code tells apart that case (e.g. 0xC0000142 STATUS_DLL_INIT_FAILED) from a successful persistent launch.
    long exitc = -3;  // -3: not launched
    if (ok) {
        const DWORD w = WaitForSingleObject(pi.hProcess, 3000);
        if (w == WAIT_OBJECT_0) { DWORD ec = 0; GetExitCodeProcess(pi.hProcess, &ec); exitc = static_cast<long>(ec); }
        else exitc = -2;  // still running after 3s = persisted (good)
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
    if (!ok && profLoaded) UnloadUserProfile(tok, prof.hProfile);  // only on failure; success keeps HKCU for the app
    CloseHandle(tok);
    char tail[96]; std::snprintf(tail, sizeof(tail), "\"exit\":%ld,\"exithex\":\"%08lX\"}", exitc, static_cast<unsigned long>(exitc));
    return std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"grant_ws\":" + (gw ? "1" : "0") +
           ",\"grant_desk\":" + (gd ? "1" : "0") + ",\"sess\":" + std::to_string(mysid) +
           ",\"prof\":" + (profLoaded ? "1" : "0") + ",\"err\":" + std::to_string(err) + "," + tail;
}

// --- a captured frame: BGRA pixels ---
struct Frame {
    unsigned width = 0, height = 0;
    std::vector<unsigned char> bgra;  // width*height*4
};

// --- D3D11 / DXGI Desktop Duplication: set up once, grab a frame on demand ---
class ScreenCapture {
public:
    bool init() {
        D3D_FEATURE_LEVEL got{};
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                     D3D11_SDK_VERSION, &device_, &got, &context_))) {
            if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                         D3D11_SDK_VERSION, &device_, &got, &context_)))
                return false;
        }
        return reacquire();
    }
    // (re)acquire the duplication for the primary output; desktop switches (logon) invalidate it.
    bool reacquire() {
        dup_.Reset();
        ComPtr<IDXGIDevice> dxgi;
        if (FAILED(device_.As(&dxgi))) return false;
        ComPtr<IDXGIAdapter> adapter;
        if (FAILED(dxgi->GetAdapter(&adapter))) return false;
        ComPtr<IDXGIOutput> output;
        if (FAILED(adapter->EnumOutputs(0, &output))) return false;
        ComPtr<IDXGIOutput1> output1;
        if (FAILED(output.As(&output1))) return false;
        DXGI_OUTPUT_DESC od{};
        output->GetDesc(&od);
        width_ = od.DesktopCoordinates.right - od.DesktopCoordinates.left;
        height_ = od.DesktopCoordinates.bottom - od.DesktopCoordinates.top;
        return SUCCEEDED(output1->DuplicateOutput(device_.Get(), &dup_));
    }
    unsigned width() const { return width_; }
    unsigned height() const { return height_; }

    // Grab one frame into out. Returns true on success; on a desktop switch it reacquires and retries.
    bool grab(Frame& out, int timeout_ms = 500) {
        if (!dup_) { if (!reacquire()) return false; }
        for (int attempt = 0; attempt < 2; ++attempt) {
            DXGI_OUTDUPL_FRAME_INFO info{};
            ComPtr<IDXGIResource> resource;
            HRESULT hr = dup_->AcquireNextFrame(timeout_ms, &info, &resource);
            if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
                // no new frame - re-serve the last desktop image by acquiring with a tiny wait again
                dup_->ReleaseFrame();
                hr = dup_->AcquireNextFrame(timeout_ms, &info, &resource);
            }
            if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) { if (reacquire()) continue; return false; }
            if (FAILED(hr)) return false;
            ComPtr<ID3D11Texture2D> tex;
            if (FAILED(resource.As(&tex))) { dup_->ReleaseFrame(); return false; }
            D3D11_TEXTURE2D_DESC desc{};
            tex->GetDesc(&desc);
            D3D11_TEXTURE2D_DESC sd = desc;
            sd.Usage = D3D11_USAGE_STAGING;
            sd.BindFlags = 0;
            sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            sd.MiscFlags = 0;
            ComPtr<ID3D11Texture2D> staging;
            if (FAILED(device_->CreateTexture2D(&sd, nullptr, &staging))) { dup_->ReleaseFrame(); return false; }
            context_->CopyResource(staging.Get(), tex.Get());
            D3D11_MAPPED_SUBRESOURCE map{};
            if (FAILED(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) { dup_->ReleaseFrame(); return false; }
            out.width = desc.Width;
            out.height = desc.Height;
            out.bgra.resize(static_cast<size_t>(desc.Width) * desc.Height * 4);
            const unsigned char* src = static_cast<const unsigned char*>(map.pData);
            for (unsigned y = 0; y < desc.Height; ++y)
                memcpy(out.bgra.data() + static_cast<size_t>(y) * desc.Width * 4, src + static_cast<size_t>(y) * map.RowPitch,
                       static_cast<size_t>(desc.Width) * 4);
            context_->Unmap(staging.Get(), 0);
            dup_->ReleaseFrame();
            return true;
        }
        return false;
    }

    // GDI BitBlt fallback. DXGI Desktop Duplication needs a WDDM/DX adapter; a DBI container boots on the
    // Microsoft Basic Display Adapter (observed 640x480, no DX), where DuplicateOutput fails. BitBlt of the
    // screen DC works there, so when DXGI capture is unavailable we grab the desktop via GDI instead. Must
    // run in the interactive session that owns the desktop (where GuestBridge is launched).
    bool grab_gdi(Frame& out) {
        const int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
        if (w <= 0 || h <= 0) return false;
        HDC screen = GetDC(nullptr);
        if (!screen) return false;
        HDC mem = CreateCompatibleDC(screen);
        HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
        HGDIOBJ old = SelectObject(mem, bmp);
        const BOOL blt = BitBlt(mem, 0, 0, w, h, screen, 0, 0, SRCCOPY | CAPTUREBLT);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;  // top-down
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        out.width = static_cast<unsigned>(w); out.height = static_cast<unsigned>(h);
        out.bgra.resize(static_cast<size_t>(w) * h * 4);
        const int got = GetDIBits(mem, bmp, 0, h, out.bgra.data(), &bi, DIB_RGB_COLORS);
        for (size_t i = 3; i < out.bgra.size(); i += 4) out.bgra[i] = 0xFF;  // force opaque alpha (DIB alpha is undefined)
        SelectObject(mem, old);
        DeleteObject(bmp); DeleteDC(mem); ReleaseDC(nullptr, screen);
        if (blt && got == h) { width_ = out.width; height_ = out.height; return true; }
        return false;
    }

    // Capture a top-level window via PrintWindow. Works in SESSION 0 with NO display (headless automation):
    // there is no monitor so the desktop DC is 0x0 and BitBlt fails, but PrintWindow renders a window's own
    // content to a DC regardless of whether it is on a display. Picks the largest visible top-level window
    // (skip our own / zero-size). Records the chosen window + rect so input can target it with window messages.
    static BOOL CALLBACK enum_pick(HWND h, LPARAM lp) {
        auto* best = reinterpret_cast<std::pair<HWND, long long>*>(lp);
        // NOTE: do NOT require IsWindowVisible, and do NOT skip small/zero windows - on a non-interactive
        // (session 0) desktop with no monitor an app's window can come up 0x0, yet PrintWindow still renders
        // it once we resize it (grab_window does that). So we must still PICK it here. Pick the largest real
        // top-level app window; best.second starts at -1 so a 0-area window is still chosen.
        wchar_t cls[64]{}; GetClassNameW(h, cls, 63);
        if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW")) return TRUE;  // skip the desktop shell window
        // require a real app window: has a caption or a title (filters out borderless system/message windows)
        const LONG style = GetWindowLongW(h, GWL_STYLE);
        if (!(style & WS_CAPTION) && GetWindowTextLengthW(h) == 0) return TRUE;
        RECT r{}; GetWindowRect(h, &r);
        const long long a = static_cast<long long>(r.right - r.left) * (r.bottom - r.top);
        if (a > best->second) { best->second = a; best->first = h; }
        return TRUE;
    }
    // Debug: list the automation desktop's top-level windows (class, rect, visible, title).
    static BOOL CALLBACK enum_dump(HWND h, LPARAM lp) {
        auto* out = reinterpret_cast<std::string*>(lp);
        RECT r{}; GetWindowRect(h, &r);
        wchar_t cls[64]{}; GetClassNameW(h, cls, 63);
        wchar_t title[96]{}; GetWindowTextW(h, title, 95);
        // Narrow to UTF-8 explicitly: %ls into a char snprintf uses the CRT "C" locale and fails on any
        // non-ASCII (e.g. Korean window titles), truncating and risking a non-NUL-terminated buffer.
        char num[96];
        std::snprintf(num, sizeof(num), "[%p %ldx%ld vis=%d ", (void*)h, r.right - r.left, r.bottom - r.top,
                      IsWindowVisible(h) ? 1 : 0);
        *out += num;
        *out += narrow(cls);
        *out += " '";
        *out += narrow(title);
        *out += "'] ";
        return TRUE;
    }
    std::string dump_windows() {
        std::string s;
        if (g_autodesk) EnumDesktopWindows(g_autodesk, &ScreenCapture::enum_dump, reinterpret_cast<LPARAM>(&s));
        if (s.empty()) EnumWindows(&ScreenCapture::enum_dump, reinterpret_cast<LPARAM>(&s));
        return s.empty() ? std::string("(no windows)") : s;
    }
    // Fraction of pixels that are (near-)black. A fully unpainted/headless window captures as ~1.0.
    static double black_ratio(const std::vector<unsigned char>& bgra) {
        if (bgra.empty()) return 1.0;
        size_t black = 0, n = bgra.size() / 4;
        for (size_t i = 0; i + 3 < bgra.size(); i += 4)
            if (bgra[i] < 12 && bgra[i + 1] < 12 && bgra[i + 2] < 12) ++black;
        return n ? static_cast<double>(black) / n : 1.0;
    }
    // Read the mem DC's selected bitmap (w x ht) into a top-down BGRA frame.
    static bool read_dib(HDC mem, HBITMAP bmp, int w, int ht, Frame& f) {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -ht;  // top-down
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        f.width = static_cast<unsigned>(w); f.height = static_cast<unsigned>(ht);
        f.bgra.assign(static_cast<size_t>(w) * ht * 4, 0);
        const int got = GetDIBits(mem, bmp, 0, ht, f.bgra.data(), &bi, DIB_RGB_COLORS);
        for (size_t i = 3; i < f.bgra.size(); i += 4) f.bgra[i] = 0xFF;  // force opaque alpha
        return got == ht;
    }
    // Render window h into mem by one capture method. kind: 0 PW_RENDERFULLCONTENT, 1 PW0, 2 WM_PRINT, 3 BitBlt.
    static BOOL run_method(int kind, HWND h, HDC mem, HDC wdc, int w, int ht) {
        switch (kind) {
            case 0: return PrintWindow(h, mem, PW_RENDERFULLCONTENT);
            case 1: return PrintWindow(h, mem, 0);
            case 2: return static_cast<BOOL>(SendMessageW(h, WM_PRINT, reinterpret_cast<WPARAM>(mem),
                            PRF_CLIENT | PRF_NONCLIENT | PRF_CHILDREN | PRF_ERASEBKGND | PRF_OWNED) == 0);
            case 3: return BitBlt(mem, 0, 0, w, ht, wdc, 0, 0, SRCCOPY | CAPTUREBLT);
        }
        return FALSE;
    }
    // Capture the chosen window into `out` using whichever method yields the most content (least black), after
    // forcing it to render. Headless session 0 has no display/compositor, so we try several paths and keep the
    // best. If `diag` is non-null, append per-method black ratios for diagnosis. Returns true if `out` has content.
    bool capture_best(HWND h, Frame& out, std::string* diag) {
        RECT r{}; GetWindowRect(h, &r);
        const bool vis_before = IsWindowVisible(h);
        // Force the window to show and paint. On a no-display desktop a never-shown window captures all-black.
        ShowWindow(h, SW_SHOWNORMAL);
        if ((r.right - r.left) < 200 || (r.bottom - r.top) < 200) {
            SetWindowPos(h, HWND_TOP, 0, 0, 1200, 800, SWP_SHOWWINDOW | SWP_FRAMECHANGED);
            MoveWindow(h, 0, 0, 1200, 800, TRUE);
        }
        RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
        InvalidateRect(h, nullptr, TRUE);
        Sleep(700);  // let the owning app's message loop service WM_PAINT (cross-process repaint is async)
        RedrawWindow(h, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
        GetWindowRect(h, &r);
        const int w = r.right - r.left, ht = r.bottom - r.top;
        if (w <= 0 || ht <= 0) { if (diag) *diag += "rect<=0 "; return false; }
        HDC wdc = GetDC(h);
        if (!wdc) { if (diag) *diag += "no wdc "; return false; }

        struct Method { const char* name; int kind; };  // kind: 0 PW_FULL, 1 PW0, 2 WM_PRINT, 3 BitBlt
        const Method methods[] = {{"pwfull", 0}, {"pw0", 1}, {"wmprint", 2}, {"bitblt", 3}};
        double best = 2.0; int best_kind = 0;
        for (const Method& m : methods) {
            HDC mem = CreateCompatibleDC(wdc);
            HBITMAP bmp = CreateCompatibleBitmap(wdc, w, ht);
            HGDIOBJ old = SelectObject(mem, bmp);
            const BOOL ok = run_method(m.kind, h, mem, wdc, w, ht);
            Frame f;
            const bool read = read_dib(mem, bmp, w, ht, f);
            const double br = read ? black_ratio(f.bgra) : 1.0;
            if (diag) { char b[64]; std::snprintf(b, sizeof(b), "%s=%.3f%s ", m.name, br, ok ? "" : "(fail)"); *diag += b; }
            if (read && br < best) { best = br; best_kind = m.kind; out = std::move(f); }
            SelectObject(mem, old);
            DeleteObject(bmp); DeleteDC(mem);
        }
        ReleaseDC(h, wdc);
        if (diag) {
            char b[160];
            std::snprintf(b, sizeof(b), "| %dx%d vis_before=%d vis_after=%d best=%.3f", w, ht, vis_before ? 1 : 0,
                          IsWindowVisible(h) ? 1 : 0, best);
            *diag += b;
        }
        if (out.bgra.empty()) return false;
        width_ = out.width; height_ = out.height; target_ = h; target_rect_ = r; best_kind_ = best_kind;
        return best < 0.985;  // has some non-black content
    }
    // Fast capture for live streaming: an earlier capture_best already force-showed the target and learned which
    // method renders it, so skip the show/resize and the full 700ms paint wait. A GDI app only paints on WM_PAINT,
    // so a bare PrintWindow comes back black; nudge one repaint and wait `settle_ms` (far less than 700) for the
    // cross-process paint, then grab with the one method that worked. Falls back to the full (slow) capture_best
    // when there is no established target (first frame), the window vanished, or the quick grab is still blank.
    bool capture_fast(Frame& out, int settle_ms) {
        HWND h = target_;
        if (!h || !IsWindow(h)) return grab_window(out);
        RECT r{}; GetWindowRect(h, &r);
        const int w = r.right - r.left, ht = r.bottom - r.top;
        if (w <= 0 || ht <= 0) return grab_window(out);
        RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
        if (settle_ms > 0) Sleep(static_cast<DWORD>(settle_ms));
        HDC wdc = GetDC(h);
        if (!wdc) return grab_window(out);
        HDC mem = CreateCompatibleDC(wdc);
        HBITMAP bmp = CreateCompatibleBitmap(wdc, w, ht);
        HGDIOBJ old = SelectObject(mem, bmp);
        const BOOL ok = run_method(best_kind_, h, mem, wdc, w, ht);
        Frame f;
        const bool read = read_dib(mem, bmp, w, ht, f);
        SelectObject(mem, old);
        DeleteObject(bmp); DeleteDC(mem); ReleaseDC(h, wdc);
        if (ok && read && !f.bgra.empty() && black_ratio(f.bgra) < 0.985) {
            out = std::move(f); width_ = out.width; height_ = out.height; target_rect_ = r;
            return true;
        }
        return grab_window(out);  // quick grab was blank: establish again via the full path
    }
    HWND pick_window() {
        std::pair<HWND, long long> best{nullptr, -1};  // -1 so a 0-area (headless) window is still chosen
        if (!g_autodesk || !EnumDesktopWindows(g_autodesk, &ScreenCapture::enum_pick, reinterpret_cast<LPARAM>(&best)) || !best.first)
            EnumWindows(&ScreenCapture::enum_pick, reinterpret_cast<LPARAM>(&best));
        return best.first;
    }
    bool grab_window(Frame& out) {
        HWND h = pick_window();
        if (!h) return false;
        return capture_best(h, out, nullptr);
    }
    // Diagnostic: pick the window and report each capture method's black ratio + visibility, no PNG.
    std::string capture_diag() {
        HWND h = pick_window();
        if (!h) return std::string("no window picked");
        wchar_t cls[64]{}; GetClassNameW(h, cls, 63);
        std::string d = "pick=" + narrow(cls) + " ";
        Frame f;
        capture_best(h, f, &d);
        return d;
    }
    HWND target() const { return target_; }
    RECT target_rect() const { return target_rect_; }

private:
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGIOutputDuplication> dup_;
    unsigned width_ = 0, height_ = 0;
    HWND target_ = nullptr;
    RECT target_rect_{};
    int best_kind_ = 0;  // capture method capture_best chose for target_ (reused by capture_fast)
};

// Encode a BGRA frame to PNG bytes in memory (WIC).
bool encode_png(const Frame& f, std::vector<unsigned char>& out) {
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
        return false;
    ComPtr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return false;
    ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))) return false;
    if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    if (FAILED(encoder->CreateNewFrame(&frame, &props))) return false;
    if (FAILED(frame->Initialize(props.Get()))) return false;
    frame->SetSize(f.width, f.height);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    frame->SetPixelFormat(&fmt);
    if (FAILED(frame->WritePixels(f.height, f.width * 4, static_cast<UINT>(f.bgra.size()),
                                  const_cast<BYTE*>(f.bgra.data()))))
        return false;
    if (FAILED(frame->Commit())) return false;
    if (FAILED(encoder->Commit())) return false;
    // read the stream back
    HGLOBAL hg = nullptr;
    if (FAILED(GetHGlobalFromStream(stream.Get(), &hg))) return false;
    const SIZE_T n = GlobalSize(hg);
    void* p = GlobalLock(hg);
    if (!p) return false;
    out.assign(static_cast<unsigned char*>(p), static_cast<unsigned char*>(p) + n);
    GlobalUnlock(hg);
    return true;
}

// --- input via SendInput (absolute mouse uses 0..65535 normalized to the virtual screen) ---
void send_move(int x, int y, unsigned w, unsigned h) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
    in.mi.dx = static_cast<LONG>((static_cast<long long>(x) * 65535) / (w ? w : 1));
    in.mi.dy = static_cast<LONG>((static_cast<long long>(y) * 65535) / (h ? h : 1));
    SendInput(1, &in, sizeof(INPUT));
}
void send_click(int x, int y, unsigned w, unsigned h, bool right) {
    send_move(x, y, w, h);
    INPUT in[2]{};
    in[0].type = in[1].type = INPUT_MOUSE;
    in[0].mi.dwFlags = right ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN;
    in[1].mi.dwFlags = right ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP;
    SendInput(2, in, sizeof(INPUT));
}
void send_text(const std::wstring& text) {
    for (wchar_t c : text) {
        INPUT in[2]{};
        in[0].type = in[1].type = INPUT_KEYBOARD;
        in[0].ki.wScan = c; in[0].ki.dwFlags = KEYEVENTF_UNICODE;
        in[1].ki.wScan = c; in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof(INPUT));
    }
}
void send_key(int vk, bool down) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = static_cast<WORD>(vk);
    in.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(INPUT));
}
// Make `h` the foreground/focused window on our desktop so SendInput reaches it. SwitchDesktop re-asserts our
// desktop as the INPUT desktop (winlogon can switch the console back to the secure/logon desktop, which silently
// drops SendInput while PrintWindow capture still works). The AttachThreadInput dance is the reliable
// cross-thread SetForegroundWindow. Harmless in session 0 (no display) - it just won't have an effect.
void focus_window(HWND h) {
    if (!h) return;
    if (g_autodesk) SwitchDesktop(g_autodesk);
    const DWORD me = GetCurrentThreadId();
    const DWORD tgt = GetWindowThreadProcessId(h, nullptr);
    if (tgt && tgt != me) AttachThreadInput(me, tgt, TRUE);
    BringWindowToTop(h);
    SetForegroundWindow(h);
    SetActiveWindow(h);
    SetFocus(h);
    if (tgt && tgt != me) AttachThreadInput(me, tgt, FALSE);
}

// Launch a program (headless, session 0). The capture/input then target its window. No shell/logon needed.
bool run_app(const std::wstring& cmdline) {
    if (cmdline.empty()) return false;
    STARTUPINFOW si{}; si.cb = sizeof(si);
    si.lpDesktop = const_cast<LPWSTR>(g_desktop_name.c_str());  // the session's capture desktop (set in wmain)
    si.dwFlags = STARTF_USESHOWWINDOW;                // ask the app to show its main window on startup
    si.wShowWindow = SW_SHOWNORMAL;                   // (default SW_SHOWDEFAULT can leave it hidden headless)
    PROCESS_INFORMATION pi{};
    std::wstring mut = cmdline;
    const BOOL ok = CreateProcessW(nullptr, mut.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
    if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    return ok != FALSE;
}

// Window-message input to a target window - works with NO display/input-desktop (session 0 headless), unlike
// SendInput. x,y are in captured-image (window) coordinates; convert to the target's client coords. Posts to
// the deepest child at that point so clicks land on the actual control (e.g. notepad's edit).
void post_click(HWND top, const RECT& wr, int x, int y, bool right) {
    POINT scr{ wr.left + x, wr.top + y };
    HWND h = top;
    POINT cl = scr; ScreenToClient(h, &cl);
    HWND child = ChildWindowFromPointEx(h, cl, CWP_SKIPINVISIBLE | CWP_SKIPTRANSPARENT);
    if (child && child != h) { h = child; }
    POINT c = scr; ScreenToClient(h, &c);
    const LPARAM lp = MAKELPARAM(c.x, c.y);
    PostMessageW(h, WM_ACTIVATE, WA_CLICKACTIVE, 0);
    PostMessageW(h, right ? WM_RBUTTONDOWN : WM_LBUTTONDOWN, right ? MK_RBUTTON : MK_LBUTTON, lp);
    PostMessageW(h, right ? WM_RBUTTONUP : WM_LBUTTONUP, 0, lp);
}
// The control that actually has keyboard focus inside the target window's GUI thread (e.g. regedit's tree view).
// Works cross-process and does NOT need our window to be foreground - unlike GetFocus() which is thread-local.
HWND focused_control(HWND top) {
    GUITHREADINFO gti{}; gti.cbSize = sizeof(gti);
    const DWORD tid = GetWindowThreadProcessId(top, nullptr);
    if (GetGUIThreadInfo(tid, &gti) && gti.hwndFocus) return gti.hwndFocus;
    if (gti.hwndActive) return gti.hwndActive;
    return top;
}
// Post a virtual-key down+up straight to the focused control. Focus-/foreground-independent: a TreeView/Edit
// processes WM_KEYDOWN from its message queue whether or not the window is active, so this drives apps reliably
// even when SendInput is dropped (wrong input desktop) - which is the session-1 headless case.
void post_key_to_window(HWND top, WORD vk, bool down) {
    HWND h = focused_control(top);
    const UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    LPARAM lp = (static_cast<LPARAM>(sc) << 16) | 1;
    if (down) PostMessageW(h, WM_KEYDOWN, vk, lp);
    else PostMessageW(h, WM_KEYUP, vk, lp | (1LL << 30) | (1LL << 31));
}
void post_text(HWND top, const std::wstring& text) {
    HWND h = focused_control(top);  // the real focused child in the target's thread (cross-process)
    for (wchar_t c : text) PostMessageW(h, WM_CHAR, static_cast<WPARAM>(c), 1);
}

std::string active_user() {
    std::string u;
    PWTS_SESSION_INFOW info = nullptr; DWORD count = 0;
    if (WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &info, &count)) {
        for (DWORD i = 0; i < count; ++i) {
            if (info[i].State == WTSActive) {
                LPWSTR name = nullptr; DWORD bytes = 0;
                if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, info[i].SessionId, WTSUserName, &name, &bytes) && name) {
                    u = narrow(name); WTSFreeMemory(name);
                }
                if (!u.empty()) break;
            }
        }
        WTSFreeMemory(info);
    }
    return u;
}

// --- tiny JSON helpers (we control both ends; no dependency) ---
long long json_int(const std::string& s, const char* key, long long def) {
    std::string pat = std::string("\"") + key + "\"";
    size_t p = s.find(pat);
    if (p == std::string::npos) return def;
    p = s.find(':', p);
    if (p == std::string::npos) return def;
    return std::strtoll(s.c_str() + p + 1, nullptr, 10);
}
std::string json_escape(const std::string& s) {
    std::string o;
    for (char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default: if (static_cast<unsigned char>(c) < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); o += b; } else o += c;
        }
    }
    return o;
}
// 32-bit FNV-1a over the frame bytes - a cheap "did the pixels change?" fingerprint for input self-tests.
unsigned frame_hash(const Frame& f) {
    unsigned h = 2166136261u;
    for (unsigned char b : f.bgra) { h ^= b; h *= 16777619u; }
    return h;
}
std::string json_str(const std::string& s, const char* key) {
    std::string pat = std::string("\"") + key + "\"";
    size_t p = s.find(pat);
    if (p == std::string::npos) return {};
    p = s.find(':', p); if (p == std::string::npos) return {};
    p = s.find('"', p); if (p == std::string::npos) return {};
    size_t q = p + 1; std::string out;
    while (q < s.size() && s[q] != '"') {
        if (s[q] == '\\' && q + 1 < s.size()) {
            ++q;
            switch (s[q]) { case 'n': out += '\n'; break; case 't': out += '\t'; break;
                            case 'r': out += '\r'; break; default: out += s[q]; }
        } else out += s[q];
        ++q;
    }
    return out;
}
std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n ? n - 1 : 0, L'\0');
    if (n) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

bool send_all(SOCKET s, const void* data, size_t n) {
    const char* p = static_cast<const char*>(data);
    while (n > 0) { int k = send(s, p, static_cast<int>(n), 0); if (k <= 0) return false; p += k; n -= k; }
    return true;
}
bool send_payload(SOCKET s, const void* data, size_t n) {
    uint32_t len = static_cast<uint32_t>(n);
    return send_all(s, &len, 4) && send_all(s, data, n);
}

// One session on an established connection: read JSON commands (newline-delimited), serve each.
void serve_connection(SOCKET s, ScreenCapture& cap) {
    std::string buf;
    char rx[4096];
    for (;;) {
        size_t nl = buf.find('\n');
        if (nl == std::string::npos) {
            int k = recv(s, rx, sizeof(rx), 0);
            if (k <= 0) return;
            buf.append(rx, static_cast<size_t>(k));
            continue;
        }
        std::string line = buf.substr(0, nl);
        buf.erase(0, nl + 1);
        const std::string cmd = json_str(line, "cmd");
        if (cmd == "capture") {
            Frame f;
            std::vector<unsigned char> png;
            // DXGI Desktop Duplication -> GDI desktop BitBlt -> PrintWindow of a window. The last works in
            // session 0 with NO display (headless automation), where the desktop is 0x0.
            if ((cap.grab(f) || cap.grab_gdi(f) || cap.grab_window(f)) && encode_png(f, png)) { if (!send_payload(s, png.data(), png.size())) return; }
            else { const char* err = "{\"ok\":false,\"error\":\"capture failed\"}"; if (!send_payload(s, err, strlen(err))) return; }
        } else if (cmd == "capturefast") {
            // Streaming path: re-grab the established window with no show/resize/700ms paint wait (capture_fast
            // falls back to the full capture on the first frame or if the quick grab is blank). DXGI/GDI-desktop
            // paths are skipped: on the Basic Display Adapter they fail anyway, and a window re-grab is what is fast.
            Frame f;
            std::vector<unsigned char> png;
            const int settle = static_cast<int>(json_int(line, "settle", 80));
            if (cap.capture_fast(f, settle) && encode_png(f, png)) { if (!send_payload(s, png.data(), png.size())) return; }
            else { const char* err = "{\"ok\":false,\"error\":\"capture failed\"}"; if (!send_payload(s, err, strlen(err))) return; }
        } else if (cmd == "run") {
            const bool ok = run_app(widen(json_str(line, "exe")));
            const std::string r = std::string("{\"ok\":") + (ok ? "true" : "false") + "}";
            if (!send_payload(s, r.data(), r.size())) return;
        } else if (cmd == "runuser") {
            // Launch the app AS the WDAGUtilityAccount on session 1's desktop (user-context), not as SYSTEM.
            const std::string r = run_as_user(widen(json_str(line, "exe")));
            if (!send_payload(s, r.data(), r.size())) return;
        } else if (cmd == "click") {
            // If we have a PrintWindow target (headless, no input desktop), post window messages; else SendInput.
            HWND tw = cap.target(); if (!tw) tw = cap.pick_window();
            focus_window(tw);  // make the app foreground on our input desktop so SendInput lands
            if (tw) { RECT wr; GetWindowRect(tw, &wr); post_click(tw, wr, static_cast<int>(json_int(line, "x", 0)), static_cast<int>(json_int(line, "y", 0)), json_str(line, "button") == "right"); }
            else send_click(static_cast<int>(json_int(line, "x", 0)), static_cast<int>(json_int(line, "y", 0)), cap.width(), cap.height(), json_str(line, "button") == "right");
            const char* ok = "{\"ok\":true}"; if (!send_payload(s, ok, strlen(ok))) return;
        } else if (cmd == "move") {
            send_move(static_cast<int>(json_int(line, "x", 0)), static_cast<int>(json_int(line, "y", 0)), cap.width(), cap.height());
            const char* ok = "{\"ok\":true}"; if (!send_payload(s, ok, strlen(ok))) return;
        } else if (cmd == "type") {
            HWND tw = cap.target(); if (!tw) tw = cap.pick_window();
            focus_window(tw);
            const std::wstring text = widen(json_str(line, "text"));
            post_text(tw, text);   // WM_CHAR to the focused child (focus-independent)
            send_text(text);       // and SendInput (works when our desktop is the input desktop)
            const char* ok = "{\"ok\":true}"; if (!send_payload(s, ok, strlen(ok))) return;
        } else if (cmd == "key") {
            HWND tw = cap.target(); if (!tw) tw = cap.pick_window();
            focus_window(tw);  // best-effort foreground (helps apps that gate on active state)
            const int vk = static_cast<int>(json_int(line, "vk", 0));
            const bool down = json_int(line, "down", 1) != 0;
            post_key_to_window(tw, static_cast<WORD>(vk), down);  // focus-independent: post straight to focused child
            send_key(vk, down);                                   // also try SendInput (works when desktop is right)
            wchar_t fgc[64]{}, fcc[64]{}; HWND fg = GetForegroundWindow(); HWND fc = tw ? focused_control(tw) : nullptr;
            if (fg) GetClassNameW(fg, fgc, 63); if (fc) GetClassNameW(fc, fcc, 63);
            std::string r = "{\"ok\":true,\"fg\":\"" + json_escape(narrow(fgc)) + "\",\"focus\":\"" + json_escape(narrow(fcc)) + "\"}";
            if (!send_payload(s, r.data(), r.size())) return;
        } else if (cmd == "info") {
            std::string r = "{\"ok\":true,\"width\":" + std::to_string(cap.width()) +
                            ",\"height\":" + std::to_string(cap.height()) +
                            ",\"user\":\"" + active_user() + "\"}";
            if (!send_payload(s, r.data(), r.size())) return;
        } else if (cmd == "display") {
            // Diagnostic: enumerate the session's available display modes + the current one (why capture is 640x480).
            std::string modes;  // "|WxH|" dedup, no extra include
            DEVMODEW dm{}; dm.dmSize = sizeof(dm);
            for (DWORD i = 0; EnumDisplaySettingsExW(nullptr, i, &dm, 0); ++i) {
                std::string tok = std::to_string(dm.dmPelsWidth) + "x" + std::to_string(dm.dmPelsHeight);
                if (modes.find("|" + tok + "|") == std::string::npos) modes += "|" + tok + "|";
                dm = DEVMODEW{}; dm.dmSize = sizeof(dm);
            }
            DEVMODEW cur{}; cur.dmSize = sizeof(cur);
            EnumDisplaySettingsExW(nullptr, ENUM_CURRENT_SETTINGS, &cur, 0);
            std::string r = "{\"ok\":true,\"current\":\"" + std::to_string(cur.dmPelsWidth) + "x" +
                            std::to_string(cur.dmPelsHeight) + "\",\"bpp\":" + std::to_string(cur.dmBitsPerPel) +
                            ",\"modes\":\"" + json_escape(modes) + "\"}";
            if (!send_payload(s, r.data(), r.size())) return;
        } else if (cmd == "setres") {
            // Try to raise the session's resolution at runtime. If the simulated display accepts a mode change this
            // is a trivial win over the 640x480 default; if not (CDS_TEST != SUCCESSFUL) we fall back to a layer knob.
            const DWORD w = static_cast<DWORD>(json_int(line, "w", 0));
            const DWORD h = static_cast<DWORD>(json_int(line, "h", 0));
            DEVMODEW dm{}; dm.dmSize = sizeof(dm);
            EnumDisplaySettingsExW(nullptr, ENUM_CURRENT_SETTINGS, &dm, 0);
            dm.dmPelsWidth = w; dm.dmPelsHeight = h;
            dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
            LONG test = ChangeDisplaySettingsExW(nullptr, &dm, nullptr, CDS_TEST, nullptr);
            LONG apply = (test == DISP_CHANGE_SUCCESSFUL)
                             ? ChangeDisplaySettingsExW(nullptr, &dm, nullptr, CDS_UPDATEREGISTRY, nullptr)
                             : test;
            Sleep(400);
            DEVMODEW now{}; now.dmSize = sizeof(now);
            EnumDisplaySettingsExW(nullptr, ENUM_CURRENT_SETTINGS, &now, 0);
            cap.reacquire();  // the capture surface size changed
            std::string r = std::string("{\"ok\":") + (apply == DISP_CHANGE_SUCCESSFUL ? "true" : "false") +
                            ",\"req\":\"" + std::to_string(w) + "x" + std::to_string(h) + "\",\"test_rc\":" +
                            std::to_string(test) + ",\"apply_rc\":" + std::to_string(apply) + ",\"now\":\"" +
                            std::to_string(now.dmPelsWidth) + "x" + std::to_string(now.dmPelsHeight) + "\"}";
            if (!send_payload(s, r.data(), r.size())) return;
        } else if (cmd == "win") {
            // Diagnostic: list the automation desktop's top-level windows (class/rect/visible/title).
            std::string r = "{\"ok\":true,\"windows\":\"" + json_escape(cap.dump_windows()) + "\"}";
            if (!send_payload(s, r.data(), r.size())) return;
        } else if (cmd == "diag") {
            // Diagnostic: per-method black ratios for the chosen window (why capture is blank, which method works).
            std::string r = "{\"ok\":true,\"diag\":\"" + json_escape(cap.capture_diag()) + "\"}";
            if (!send_payload(s, r.data(), r.size())) return;
        } else if (cmd == "inputtest") {
            // Self-test which input method actually changes the on-screen pixels of the picked window. Reports a
            // frame hash after each method so we can see post-key vs send-key vs mouse-click working (or not).
            HWND tw = cap.pick_window();
            auto cap_hash = [&]() -> unsigned { Frame f; cap.capture_best(tw, f, nullptr); return frame_hash(f); };
            std::string d;
            if (!tw) { d = "no window"; }
            else {
                focus_window(tw);
                const unsigned h0 = cap_hash();
                // 1) PostMessage WM_KEYDOWN/UP to focused child: Down, Down, Right
                for (int vk : {VK_DOWN, VK_DOWN, VK_RIGHT}) { post_key_to_window(tw, static_cast<WORD>(vk), true); Sleep(60); post_key_to_window(tw, static_cast<WORD>(vk), false); Sleep(120); }
                Sleep(500); const unsigned h1 = cap_hash();
                // 2) SendMessage WM_KEYDOWN/UP (synchronous) to focused child
                HWND fc = focused_control(tw);
                for (int vk : {VK_DOWN, VK_DOWN, VK_RIGHT}) {
                    UINT sc = MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
                    SendMessageW(fc, WM_KEYDOWN, vk, (static_cast<LPARAM>(sc) << 16) | 1);
                    SendMessageW(fc, WM_KEYUP, vk, (static_cast<LPARAM>(sc) << 16) | 1 | (1LL << 30) | (1LL << 31));
                    Sleep(120);
                }
                Sleep(500); const unsigned h2 = cap_hash();
                // 3) mouse click (post) on the tree area, then double-click to expand
                RECT wr; GetWindowRect(tw, &wr);
                post_click(tw, wr, 60, 90, false); Sleep(200);
                post_click(tw, wr, 60, 90, false); Sleep(200);  // second = double-click-ish to expand
                Sleep(500); const unsigned h3 = cap_hash();
                wchar_t fcc[64]{}; if (fc) GetClassNameW(fc, fcc, 63);
                char b[256];
                std::snprintf(b, sizeof(b), " base=%08x postkey=%08x%s sendkey=%08x%s click=%08x%s",
                              h0, h1, (h1 != h0 ? "(CHANGED)" : ""), h2, (h2 != h1 ? "(CHANGED)" : ""),
                              h3, (h3 != h2 ? "(CHANGED)" : ""));
                d = "fc=" + narrow(fcc) + b;
            }
            std::string r = "{\"ok\":true,\"inputtest\":\"" + json_escape(d) + "\"}";
            if (!send_payload(s, r.data(), r.size())) return;
        } else {
            const char* err = "{\"ok\":false,\"error\":\"unknown cmd\"}"; if (!send_payload(s, err, strlen(err))) return;
        }
    }
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    GUID service = kDbiBeaconService;
    GUID target = HV_GUID_PARENT;  // the host; --loopback aims at this same partition for a protocol test
    int reconnect_ms = 3000;
    bool once = false;             // serve a single connection then exit (for tests)
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        auto next = [&]() -> std::wstring { return (i + 1 < argc) ? argv[++i] : L""; };
        if (a == L"--service") { GUID g{}; if (CLSIDFromString((L"{" + next() + L"}").c_str(), &g) == NOERROR) service = g; }
        else if (a == L"--loopback") target = HV_GUID_LOOPBACK;
        else if (a == L"--once") once = true;
        else if (a == L"--reconnect-ms") reconnect_ms = _wtoi(next().c_str());
    }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // Choose the desktop by session. Session 0 has no display/compositor, so capture there is always black; use a
    // custom desktop only as a last resort. Session 1 (console) has a live DWM + simulated display even at the
    // logon screen (no user), so target its standard interactive desktop and SwitchDesktop to it, making DWM
    // composite the apps we launch there -> real pixels via PrintWindow/GDI.
    DWORD mysid = 0; ProcessIdToSessionId(GetCurrentProcessId(), &mysid);
    if (mysid != 0) {
        g_desktop_name = L"winsta0\\default";
        g_autodesk = OpenDesktopW(L"Default", 0, FALSE, GENERIC_ALL);
        if (g_autodesk) {
            SetThreadDesktop(g_autodesk);
            SwitchDesktop(g_autodesk);  // make Default the rendered input desktop (replaces the logon screen)
        }
    } else {
        g_desktop_name = kAutoDesktop;
        g_autodesk = CreateDesktopW(kAutoDesktop, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
        if (!g_autodesk) g_autodesk = OpenDesktopW(kAutoDesktop, 0, FALSE, GENERIC_ALL);
        if (g_autodesk) SetThreadDesktop(g_autodesk);
    }
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;

    ScreenCapture cap;
    cap.init();  // may fail before a desktop exists; grab() retries/reacquires later

    // Reconnect loop: the host-side control may come and go; keep offering the connection.
    for (;;) {
        SOCKET s = socket(AF_HYPERV, SOCK_STREAM, HV_PROTOCOL_RAW);
        if (s != INVALID_SOCKET) {
            SOCKADDR_HV addr{};
            addr.Family = AF_HYPERV;
            addr.VmId = target;
            addr.ServiceId = service;
            const bool connected = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
            if (connected) {
                if (cap.width() == 0) cap.reacquire();  // a desktop may have appeared since startup
                serve_connection(s, cap);
            }
            closesocket(s);
            if (connected && once) break;  // --once exits only after actually serving one connection
        }
        Sleep(static_cast<DWORD>(reconnect_ms > 0 ? reconnect_ms : 3000));
    }
    WSACleanup();
    return 0;
}
