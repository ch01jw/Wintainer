// HeadlessRpc: ncalrpc + PKT_PRIVACY client for termsrv RpcCreateHeadlessFullSession (opnum 11 of interface
// {1f260487-...}). Run as SYSTEM in the guest. Creates a viewer-less logged-on session with an explicit credential
// (valid now that DbiLogon's PolicyPrimaryDomainInformation 1355 fix is in). Binds ncalrpc:[TermSrvApi] with the nil
// object UUID at RPC_C_AUTHN_LEVEL_PKT_PRIVACY, which the server's security callback requires (the public winsta
// export failed with ACCESS_DENIED because it bound a path the callback rejects).
//
// Everything is self-computed (no credential on the command line - that was getting mangled through the
// PowerShell->hcsdiag->cmd->schtasks layers). The account password is freshly set internally and never logged.
// A local LogonUserW sanity check runs first so one result tells us: bad credential (lok=0) vs. RPC-logon path.
//
//   HeadlessRpc.exe [initialProgram] [logonTimeoutMs] [isolation=1/2/3] [parentSession=-2] [authnSvc]
#define SECURITY_WIN32
#include <windows.h>
#include <rpc.h>
#include <sspi.h>
#include <bcrypt.h>
#include <ntsecapi.h>
#include <sddl.h>
#include <userenv.h>
#include <aclapi.h>
#include <wtsapi32.h>
#include <cstdio>
#include <cstdlib>
#include <cstdarg>
#include <string>
#include <vector>
#include "headless_h.h"

#pragma comment(lib, "rpcrt4.lib")
#pragma comment(lib, "secur32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "userenv.lib")
#pragma comment(lib, "wtsapi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

namespace {
// Run a command line via cmd /c, hidden, and wait. Best-effort.
void run_cmd(const std::wstring& cmd) {
    STARTUPINFOW si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring full = L"C:\\Windows\\System32\\cmd.exe /c " + cmd;
    if (CreateProcessW(nullptr, &full[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 15000); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
}

// Create-or-update the account with a fresh throwaway password, activate it, and add it to Administrators, then
// return the password - so the credential is never passed as a command-line arg (which got truncated through the
// PowerShell->hcsdiag->cmd->schtasks layers). Never printed/logged. "/add" is harmless (fails) if it exists.
std::wstring set_self_password(const wchar_t* account) {
    unsigned char rnd[18] = {};
    BCryptGenRandom(nullptr, rnd, sizeof(rnd), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    static const wchar_t* set = L"ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnpqrstuvwxyz23456789";
    std::wstring pw = L"Db1Q";  // complexity classes; no shell-special chars
    for (unsigned char c : rnd) pw += set[c % 55];
    const std::wstring a = account;
    run_cmd(L"net user " + a + L" " + pw + L" /add");         // create (no-op if exists)
    run_cmd(L"net user " + a + L" " + pw + L" /active:yes");  // set pw + activate (works whether new or existing)
    run_cmd(L"net localgroup Administrators " + a + L" /add"); // best-effort
    return pw;
}

// Ensure the account can perform the logon types the headless session might use, and is not in any Deny list.
// LogonUser(INTERACTIVE) works for us but the server may do a remote-interactive/RDS logon; grant those rights
// (we run as SYSTEM, which holds the privilege). Writes which rights were added into `report` (JSON fragment).
void grant_logon_rights(const wchar_t* account, char* report, size_t n) {
    BYTE sid[SECURITY_MAX_SID_SIZE]; DWORD cbSid = sizeof(sid);
    wchar_t dom[256]; DWORD cbDom = 256; SID_NAME_USE use{};
    if (!LookupAccountNameW(nullptr, account, sid, &cbSid, dom, &cbDom, &use)) {
        std::snprintf(report, n, "\"lookupErr\":%lu", GetLastError()); return;
    }
    LSA_OBJECT_ATTRIBUTES oa{}; LSA_HANDLE pol = nullptr;
    NTSTATUS st = LsaOpenPolicy(nullptr, &oa, POLICY_ALL_ACCESS, &pol);
    if (st != 0) { std::snprintf(report, n, "\"lsaOpen\":%lu", LsaNtStatusToWinError(st)); return; }
    const wchar_t* add[] = { L"SeInteractiveLogonRight", L"SeRemoteInteractiveLogonRight",
                             L"SeNetworkLogonRight", L"SeBatchLogonRight" };
    const wchar_t* rm[]  = { L"SeDenyInteractiveLogonRight", L"SeDenyRemoteInteractiveLogonRight",
                             L"SeDenyNetworkLogonRight", L"SeDenyBatchLogonRight" };
    int granted = 0;
    for (const wchar_t* r : add) {
        LSA_UNICODE_STRING us{}; us.Buffer = const_cast<wchar_t*>(r);
        us.Length = static_cast<USHORT>(wcslen(r) * sizeof(wchar_t)); us.MaximumLength = us.Length + sizeof(wchar_t);
        if (LsaAddAccountRights(pol, sid, &us, 1) == 0) granted++;
    }
    for (const wchar_t* r : rm) {
        LSA_UNICODE_STRING us{}; us.Buffer = const_cast<wchar_t*>(r);
        us.Length = static_cast<USHORT>(wcslen(r) * sizeof(wchar_t)); us.MaximumLength = us.Length + sizeof(wchar_t);
        LsaRemoveAccountRights(pol, sid, FALSE, &us, 1);  // best-effort: clear deny
    }
    LsaClose(pol);
    std::snprintf(report, n, "\"rightsGranted\":%d", granted);
}

// Append an allow-ACE for `sid` to a user object's (window station or desktop) DACL so a process under that SID can
// attach to it. NO_INHERITANCE = apply to the object itself. (Ported from GuestBridge's proven grant_user_object.)
bool grant_user_object(HANDLE obj, PSID sid, DWORD access) {
    SECURITY_INFORMATION siType = DACL_SECURITY_INFORMATION;
    DWORD len = 0; GetUserObjectSecurity(obj, &siType, nullptr, 0, &len);
    if (len == 0) return false;
    std::vector<BYTE> buf(len);
    if (!GetUserObjectSecurity(obj, &siType, buf.data(), len, &len)) return false;
    BOOL present = FALSE, defaulted = FALSE; PACL oldDacl = nullptr;
    GetSecurityDescriptorDacl(reinterpret_cast<PSECURITY_DESCRIPTOR>(buf.data()), &present, &oldDacl, &defaulted);
    EXPLICIT_ACCESSW ea{};
    ea.grfAccessPermissions = access; ea.grfAccessMode = GRANT_ACCESS; ea.grfInheritance = NO_INHERITANCE;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID; ea.Trustee.TrusteeType = TRUSTEE_IS_USER;
    ea.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);
    PACL newDacl = nullptr;
    if (SetEntriesInAclW(1, &ea, oldDacl, &newDacl) != ERROR_SUCCESS) return false;
    SECURITY_DESCRIPTOR nsd; InitializeSecurityDescriptor(&nsd, SECURITY_DESCRIPTOR_REVISION);
    SetSecurityDescriptorDacl(&nsd, TRUE, newDacl, FALSE);
    const BOOL ok = SetUserObjectSecurity(obj, &siType, &nsd);
    LocalFree(newDacl);
    return ok != FALSE;
}

// Find the MAIN top-level window owned by `pid`: owner==NULL, visible, has a caption. Prefers a window with a
// NON-EMPTY title and the largest such - some apps (nomacs/Qt) also create a larger but blank-titled utility
// window (Qt...ScreenChangeObserverWindow) that must not win the capture; falls back to the largest captioned
// visible window only when none is titled. (Skips owned popups: auto-suggest dropdowns, tooltips, IME windows.)
struct FindCtx { DWORD pid; HWND best; long bestArea; HWND bestTitled; long bestTitledArea; };
BOOL CALLBACK find_pid_window(HWND h, LPARAM lp) {
    FindCtx* c = reinterpret_cast<FindCtx*>(lp);
    DWORD wpid = 0; GetWindowThreadProcessId(h, &wpid);
    if (wpid != c->pid) return TRUE;
    if (GetWindow(h, GW_OWNER) != nullptr) return TRUE;             // skip owned popups
    const LONG style = GetWindowLongW(h, GWL_STYLE);
    if (!(style & WS_CAPTION)) return TRUE;                          // main window has a title bar
    if (!IsWindowVisible(h)) return TRUE;                            // and is on-screen (skips blank utility windows)
    RECT r{}; GetWindowRect(h, &r);
    const long a = static_cast<long>(r.right - r.left) * (r.bottom - r.top);
    if (a <= 0) return TRUE;
    if (a > c->bestArea) { c->bestArea = a; c->best = h; }
    if (GetWindowTextLengthW(h) > 0 && a > c->bestTitledArea) { c->bestTitledArea = a; c->bestTitled = h; }
    return TRUE;
}
// Prefer a titled window; fall back to the largest captioned visible one.
HWND chosen_window(const FindCtx& c) { return c.bestTitled ? c.bestTitled : c.best; }
// --- capture helpers ---
void save_bmp32(const char* path, int w, int ht, const std::vector<BYTE>& px, DWORD* obytes) {
    BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{};
    ih.biSize = sizeof(ih); ih.biWidth = w; ih.biHeight = -ht; ih.biPlanes = 1; ih.biBitCount = 32; ih.biCompression = BI_RGB;
    DWORD imgSize = static_cast<DWORD>(px.size());
    fh.bfType = 0x4D42; fh.bfOffBits = sizeof(fh) + sizeof(ih); fh.bfSize = fh.bfOffBits + imgSize;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") == 0 && f) { fwrite(&fh, sizeof(fh), 1, f); fwrite(&ih, sizeof(ih), 1, f); fwrite(px.data(), 1, imgSize, f); fclose(f); if (obytes) *obytes = fh.bfSize; }
}
double content_ratio(const std::vector<BYTE>& px) {
    size_t content = 0, nn = px.size() / 4;
    for (size_t i = 0; i < px.size(); i += 4) {
        const bool nb = px[i] < 12 && px[i + 1] < 12 && px[i + 2] < 12;
        const bool nw = px[i] > 243 && px[i + 1] > 243 && px[i + 2] > 243;
        if (!nb && !nw) content++;
    }
    return nn ? static_cast<double>(content) / nn : 0.0;
}
double grab_window_dib(HDC wdc, HWND h, int w, int ht, int method, std::vector<BYTE>& out) {
    BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -ht;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    HDC mem = CreateCompatibleDC(wdc); HBITMAP bmp = CreateCompatibleBitmap(wdc, w, ht); HGDIOBJ oldb = SelectObject(mem, bmp);
    switch (method) {
        case 0: PrintWindow(h, mem, PW_RENDERFULLCONTENT); break;
        case 1: PrintWindow(h, mem, 0); break;
        case 2: SendMessageW(h, WM_PRINT, reinterpret_cast<WPARAM>(mem), PRF_CLIENT | PRF_NONCLIENT | PRF_CHILDREN | PRF_ERASEBKGND | PRF_OWNED); break;
        case 3: BitBlt(mem, 0, 0, w, ht, wdc, 0, 0, SRCCOPY | CAPTUREBLT); break;
    }
    out.assign(static_cast<size_t>(w) * ht * 4, 0); GetDIBits(mem, bmp, 0, ht, out.data(), &bi, DIB_RGB_COLORS);
    SelectObject(mem, oldb); DeleteObject(bmp); DeleteDC(mem);
    return content_ratio(out);
}
// Append a line per top-level window on the thread's desktop (class|title|WxH|vis|pid).
struct WinDump { char* buf; size_t cap; int off; };
BOOL CALLBACK dump_win(HWND h, LPARAM lp) {
    WinDump* d = reinterpret_cast<WinDump*>(lp);
    wchar_t cls[64] = {}, tit[80] = {}; GetClassNameW(h, cls, 63); GetWindowTextW(h, tit, 79);
    RECT r{}; GetWindowRect(h, &r); DWORD wpid = 0; GetWindowThreadProcessId(h, &wpid);
    if (d->off < static_cast<int>(d->cap))
        d->off += std::snprintf(d->buf + d->off, d->cap - d->off, "[%ls|%ls|%ldx%ld|v%d|p%lu] ",
            cls, tit, r.right - r.left, r.bottom - r.top, IsWindowVisible(h) ? 1 : 0, wpid);
    return TRUE;
}
// Diagnostic capture: find pid's window, log all desktop windows + each method's content ratio to hrpc_capdiag.txt,
// save the best window grab to `path`, and also grab the FULL SCREEN (does the session's display present anything?).
double capture_pid_bmp(DWORD pid, const char* path, int* ow, int* oh, DWORD* obytes) {
    *ow = *oh = 0; *obytes = 0;
    char diag[1400] = {}; int do_ = 0;
    HDESK dk = OpenDesktopW(L"Default", 0, FALSE, GENERIC_ALL);
    if (dk) SetThreadDesktop(dk);
    FindCtx c{ pid, nullptr, 0, nullptr, 0 };
    for (int t = 0; t < 25 && !chosen_window(c); ++t) { Sleep(400); c.best = nullptr; c.bestArea = 0; c.bestTitled = nullptr; c.bestTitledArea = 0; if (dk) EnumDesktopWindows(dk, find_pid_window, reinterpret_cast<LPARAM>(&c)); }
    // full-screen grab (whole Default desktop): does the display present anything at all (e.g. LogonUI)?
    int sx = GetSystemMetrics(SM_CXSCREEN), sy = GetSystemMetrics(SM_CYSCREEN);
    do_ += std::snprintf(diag + do_, sizeof(diag) - do_, "screen=%dx%d\n", sx, sy);
    if (sx > 0 && sy > 0) {
        HDC sdc = GetDC(nullptr);
        std::vector<BYTE> fs; double fc = grab_window_dib(sdc, nullptr, sx, sy, 3, fs);  // BitBlt whole screen
        DWORD fb = 0; save_bmp32("C:\\Windows\\Temp\\s2full.bmp", sx, sy, fs, &fb);
        do_ += std::snprintf(diag + do_, sizeof(diag) - do_, "fullscreen bitblt content=%.4f bytes=%lu\n", fc, fb);
        ReleaseDC(nullptr, sdc);
    }
    // enumerate all desktop windows
    { WinDump wd{ diag + do_, sizeof(diag) - do_, 0 }; if (dk) EnumDesktopWindows(dk, dump_win, reinterpret_cast<LPARAM>(&wd)); do_ += wd.off; }
    if (!chosen_window(c)) {
        FILE* df = nullptr; if (fopen_s(&df, "C:\\Windows\\Temp\\hrpc_capdiag.txt", "w") == 0 && df) { std::fputs(diag, df); std::fclose(df); }
        if (dk) CloseDesktop(dk); return -1.0;
    }
    HWND h = chosen_window(c);
    wchar_t cls[64] = {}, tit[80] = {}; GetClassNameW(h, cls, 63); GetWindowTextW(h, tit, 79);
    ShowWindow(h, SW_SHOWNORMAL);
    SetWindowPos(h, HWND_TOP, 0, 0, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);  // move on-screen, keep natural size
    if (dk) SwitchDesktop(dk);
    SetForegroundWindow(h); BringWindowToTop(h);
    for (int k = 0; k < 4; ++k) { RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW); Sleep(800); }
    RECT r{}; GetWindowRect(h, &r);
    int w = r.right - r.left, ht = r.bottom - r.top;
    do_ += std::snprintf(diag + do_, sizeof(diag) - do_, "\ntarget=[%ls|%ls|%dx%d]\n", cls, tit, w, ht);
    if (w <= 0 || ht <= 0) {
        FILE* df = nullptr; if (fopen_s(&df, "C:\\Windows\\Temp\\hrpc_capdiag.txt", "w") == 0 && df) { std::fputs(diag, df); std::fclose(df); }
        if (dk) CloseDesktop(dk); return -1.0;
    }
    HDC wdc = GetDC(h);
    double best = -1.0; std::vector<BYTE> px;
    const char* mname[] = { "pwfull", "pw0", "wmprint", "bitblt" };
    for (int m = 0; m < 4; ++m) {
        std::vector<BYTE> cur; double cr = grab_window_dib(wdc, h, w, ht, m, cur);
        do_ += std::snprintf(diag + do_, sizeof(diag) - do_, "%s=%.4f ", mname[m], cr);
        if (cr > best) { best = cr; px = std::move(cur); }
    }
    save_bmp32(path, w, ht, px, obytes);
    *ow = w; *oh = ht;
    ReleaseDC(h, wdc); if (dk) CloseDesktop(dk);
    FILE* df = nullptr; if (fopen_s(&df, "C:\\Windows\\Temp\\hrpc_capdiag.txt", "w") == 0 && df) { std::fputs(diag, df); std::fclose(df); }
    return best;
}

// --- input (ported from GuestBridge): focus-/foreground-independent window-message input, works headless ---
HWND focused_control(HWND top) {
    GUITHREADINFO gti{}; gti.cbSize = sizeof(gti);
    const DWORD tid = GetWindowThreadProcessId(top, nullptr);
    if (GetGUIThreadInfo(tid, &gti) && gti.hwndFocus) return gti.hwndFocus;
    if (gti.hwndActive) return gti.hwndActive;
    return top;
}
void post_key_to_window(HWND top, WORD vk, bool down) {
    HWND h = focused_control(top);
    const UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    LPARAM lp = (static_cast<LPARAM>(sc) << 16) | 1;
    if (down) PostMessageW(h, WM_KEYDOWN, vk, lp);
    else PostMessageW(h, WM_KEYUP, vk, lp | (1LL << 30) | (1LL << 31));
}
// Mouse double-click at window-image coords (x,y relative to the top window's top-left). Routes to the deepest child
// at that point (so it lands on e.g. regedit's tree node), converting to that child's client coords. (From GuestBridge.)
void post_dblclick(HWND top, const RECT& wr, int x, int y) {
    POINT scr{ wr.left + x, wr.top + y };
    HWND h = top; POINT cl = scr; ScreenToClient(h, &cl);
    HWND child = ChildWindowFromPointEx(h, cl, CWP_SKIPINVISIBLE | CWP_SKIPTRANSPARENT);
    if (child && child != h) h = child;
    POINT c = scr; ScreenToClient(h, &c);
    const LPARAM lp = MAKELPARAM(c.x, c.y);
    PostMessageW(h, WM_LBUTTONDOWN, MK_LBUTTON, lp);
    PostMessageW(h, WM_LBUTTONUP, 0, lp);
    PostMessageW(h, WM_LBUTTONDBLCLK, MK_LBUTTON, lp);
    PostMessageW(h, WM_LBUTTONUP, 0, lp);
}
// Drive the injected app's focused control (e.g. regedit's tree) with a few keys, so a before/after capture shows the
// UI responding to AI input in the headless session. Reports the focused control class.
void drive_tree(DWORD pid, char* rep, size_t n) {
    HDESK dk = OpenDesktopW(L"Default", 0, FALSE, GENERIC_ALL); if (dk) SetThreadDesktop(dk);
    FindCtx c{ pid, nullptr, 0, nullptr, 0 }; if (dk) EnumDesktopWindows(dk, find_pid_window, reinterpret_cast<LPARAM>(&c));
    if (!chosen_window(c)) { std::snprintf(rep, n, "\"drive\":\"nowin\""); if (dk) CloseDesktop(dk); return; }
    HWND h = chosen_window(c);
    if (dk) SwitchDesktop(dk); SetForegroundWindow(h); BringWindowToTop(h);
    wchar_t fc[64] = {}; GetClassNameW(focused_control(h), fc, 63);
    // MOUSE: double-click the HKEY_CURRENT_USER tree node (window-image ~115,118) to expand it. Isolates the mouse
    // path (a prior run proved keyboard). post_dblclick routes to the SysTreeView32 child automatically.
    RECT wr{}; GetWindowRect(h, &wr);
    post_dblclick(h, wr, 115, 118); Sleep(1200);   // double-click HKEY_CURRENT_USER row -> expand (one toggle)
    std::snprintf(rep, n, "\"drive\":\"mouse-dblclick@115,118\",\"drive_focus\":\"%ls\"", fc);
    if (dk) CloseDesktop(dk);
}

// STAGE 2: runs as SYSTEM already INSIDE the target session (launched by launch_stage2). The server's own logon only
// gets the session to "Conn" (full-session logon never completes -> 1460 TIMEOUT), so we complete it ourselves: grant
// THIS session's winsta0\default to the user (must be done from within the session - you can't open another session's
// winstation from session 1), log the user on, and start initProg on that desktop. Writes hrpc_stage2.json.
int stage2(DWORD sid, const wchar_t* initProg) {
    auto w2 = [&](const char* fmt, ...) {
        char b[320]; va_list ap; va_start(ap, fmt); std::vsnprintf(b, sizeof(b), fmt, ap); va_end(ap);
        FILE* f = nullptr; if (fopen_s(&f, "C:\\Windows\\Temp\\hrpc_stage2.json", "w") == 0 && f) { std::fputs(b, f); std::fclose(f); }
        std::printf("%s\n", b);
    };
    static wchar_t user[64] = L"WDAGUtilityAccount"; GetEnvironmentVariableW(L"HRPC_USER", user, 64);
    wchar_t pw[160] = {}; GetEnvironmentVariableW(L"HRPC_PW", pw, 160);
    wchar_t comp[MAX_COMPUTERNAME_LENGTH + 1] = {}; DWORD cl = MAX_COMPUTERNAME_LENGTH + 1; GetComputerNameW(comp, &cl);
    HANDLE hTok = nullptr;
    if (!LogonUserW(user, comp, pw, LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, &hTok) &&
        !LogonUserW(user, L".", pw, LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, &hTok)) {
        w2("{\"s2_sid\":%lu,\"s2_logon\":%lu}", sid, GetLastError()); return 1;
    }
    PSID usid = nullptr, logonSid = nullptr;
    DWORD tl = 0; GetTokenInformation(hTok, TokenUser, nullptr, 0, &tl); std::vector<BYTE> tb(tl ? tl : 1);
    if (GetTokenInformation(hTok, TokenUser, tb.data(), tl, &tl)) usid = reinterpret_cast<TOKEN_USER*>(tb.data())->User.Sid;
    DWORD gl = 0; GetTokenInformation(hTok, TokenGroups, nullptr, 0, &gl); std::vector<BYTE> gb(gl ? gl : 1);
    if (gl && GetTokenInformation(hTok, TokenGroups, gb.data(), gl, &gl)) {
        TOKEN_GROUPS* tg = reinterpret_cast<TOKEN_GROUPS*>(gb.data());
        for (DWORD i = 0; i < tg->GroupCount; ++i)
            if (tg->Groups[i].Attributes & SE_GROUP_LOGON_ID) { logonSid = tg->Groups[i].Sid; break; }
    }
    HWINSTA ws = GetProcessWindowStation();
    HDESK dk = OpenDesktopW(L"Default", 0, FALSE, READ_CONTROL | WRITE_DAC);
    int gw = 0, gd = 0;
    if (ws && logonSid) grant_user_object(ws, logonSid, GENERIC_ALL);
    if (dk && logonSid) grant_user_object(dk, logonSid, GENERIC_ALL);
    if (ws && usid) gw = grant_user_object(ws, usid, GENERIC_ALL);
    if (dk && usid) gd = grant_user_object(dk, usid, GENERIC_ALL);
    HANDLE hPri = nullptr; DuplicateTokenEx(hTok, MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenPrimary, &hPri);
    SetTokenInformation(hPri, TokenSessionId, &sid, sizeof(sid));
    PROFILEINFOW prof{}; prof.dwSize = sizeof(prof); prof.lpUserName = user; LoadUserProfileW(hPri, &prof);
    void* env = nullptr; CreateEnvironmentBlock(&env, hPri, FALSE);
    STARTUPINFOW si{}; si.cb = sizeof(si); si.lpDesktop = const_cast<LPWSTR>(L"WinSta0\\Default");
    PROCESS_INFORMATION pi{};
    // GUI isolated-run passes the FULL target command line (exe + quoted args) via HRPC_INITCMD so an untrusted
    // editor can be told which staged file to open. It reaches here through the inherited environment (set before
    // launch_stage2, like HRPC_PW). CreateProcessAsUser parses it (appName NULL); falls back to the bare initProg.
    // Keep it a DIRECT "exe" "args" line (no cmd /c wrapper) so pi.dwProcessId is the app itself and the capture
    // targets it rather than a wrapper.
    wchar_t initCmd[2048] = {};
    std::wstring cmd = (GetEnvironmentVariableW(L"HRPC_INITCMD", initCmd, 2048) > 0 && initCmd[0])
                           ? std::wstring(initCmd) : std::wstring(initProg);
    BOOL ok = CreateProcessAsUserW(hPri, nullptr, &cmd[0], nullptr, nullptr, FALSE,
                                   CREATE_UNICODE_ENVIRONMENT, env, nullptr, &si, &pi);
    DWORD gle = ok ? 0 : GetLastError();
    int cw = 0, ch = 0; DWORD cb = 0; double content = -2.0, content2 = -2.0;
    char drep[96] = "\"drive\":0";
    if (ok) {
        content = capture_pid_bmp(pi.dwProcessId, "C:\\Windows\\Temp\\s2cap.bmp", &cw, &ch, &cb);  // render proof (before)
        drive_tree(pi.dwProcessId, drep, sizeof(drep));                                            // AI keyboard input
        int cw2 = 0, ch2 = 0; DWORD cb2 = 0;
        content2 = capture_pid_bmp(pi.dwProcessId, "C:\\Windows\\Temp\\s2cap_after.bmp", &cw2, &ch2, &cb2);  // after
    }
    w2("{\"s2_sid\":%lu,\"s2_gw\":%d,\"s2_gd\":%d,\"s2_ok\":%d,\"s2_pid\":%lu,\"s2_gle\":%lu,"
       "\"cap_w\":%d,\"cap_h\":%d,\"cap_bytes\":%lu,\"cap_content\":%.4f,\"cap_content2\":%.4f,%s}",
       sid, gw, gd, ok, ok ? pi.dwProcessId : 0, gle, cw, ch, cb, content, content2, drep);
    if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    if (env) DestroyEnvironmentBlock(env);
    if (hPri) CloseHandle(hPri); CloseHandle(hTok);
    return ok ? 0 : 2;
}

// Launch our own exe as SYSTEM INTO session `sid` in --stage2 mode. SYSTEM has SeTcbPrivilege and is in the default
// DACL of a freshly created session's winsta0\default, so the stage2 process can start there. The password is passed
// via the child's inherited environment (in-memory, never a file/log).
void launch_stage2(DWORD sid, const wchar_t* initProg, const wchar_t* pw, char* report, size_t n) {
    HANDLE hProc = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
            TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID, &hProc)) {
        std::snprintf(report, n, "\"s2l_opentok\":%lu", GetLastError()); return;
    }
    HANDLE hPri = nullptr;
    if (!DuplicateTokenEx(hProc, MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenPrimary, &hPri)) {
        std::snprintf(report, n, "\"s2l_dup\":%lu", GetLastError()); CloseHandle(hProc); return;
    }
    CloseHandle(hProc);
    if (!SetTokenInformation(hPri, TokenSessionId, &sid, sizeof(sid))) {
        std::snprintf(report, n, "\"s2l_setsess\":%lu", GetLastError()); CloseHandle(hPri); return;
    }
    SetEnvironmentVariableW(L"HRPC_PW", pw);  // child inherits our env (env=NULL below)
    wchar_t self[MAX_PATH] = {}; GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring cmd = std::wstring(L"\"") + self + L"\" --stage2 " + std::to_wstring(sid) + L" \"" + initProg + L"\"";
    STARTUPINFOW si{}; si.cb = sizeof(si); si.lpDesktop = const_cast<LPWSTR>(L"WinSta0\\Default");
    PROCESS_INFORMATION pi{}; std::wstring m = cmd;
    BOOL ok = CreateProcessAsUserW(hPri, nullptr, &m[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    DWORD gle = ok ? 0 : GetLastError();
    if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    CloseHandle(hPri);
    std::snprintf(report, n, "\"s2l_ok\":%d,\"s2l_pid\":%lu,\"s2l_gle\":%lu", ok, ok ? pi.dwProcessId : 0, gle);
}

// Find the headless session the holder RPC created: the smallest WTS session id > 1 and < 65536 (the 65536/65537
// ids are special container sessions, not ours). Also appends the enumerated id list to `list`.
DWORD find_headless_session(char* list, size_t n) {
    DWORD pick = 0; PWTS_SESSION_INFOW info = nullptr; DWORD count = 0; int off = 0;
    off += std::snprintf(list + off, (off < (int)n) ? n - off : 0, "[");
    if (WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &info, &count)) {
        for (DWORD i = 0; i < count; ++i) {
            DWORD id = info[i].SessionId;
            off += std::snprintf(list + off, (off < (int)n) ? n - off : 0, "%lu/%d,", id, (int)info[i].State);
            if (id > 1 && id < 65536 && (pick == 0 || id < pick)) pick = id;
        }
        WTSFreeMemory(info);
    }
    std::snprintf(list + off, (off < (int)n) ? n - off : 0, "]");
    return pick;
}

// Summarize processes running in session `sid` (self-contained, so the inner script needs no extra hcsdiag exec):
// total count, whether explorer.exe is among them, and the first few names. This is the evidence that the inject
// produced a live user desktop in the headless session.
void session_proc_summary(DWORD sid, char* out, size_t n) {
    PWTS_PROCESS_INFOW pi = nullptr; DWORD count = 0; int inSid = 0, hasExplorer = 0, off = 0;
    char names[200] = {}; int no = 0;
    if (WTSEnumerateProcessesW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &pi, &count)) {
        for (DWORD i = 0; i < count; ++i) {
            if (pi[i].SessionId != sid) continue;
            inSid++;
            if (pi[i].pProcessName && _wcsicmp(pi[i].pProcessName, L"explorer.exe") == 0) hasExplorer = 1;
            if (no < 160 && pi[i].pProcessName)
                no += std::snprintf(names + no, sizeof(names) - no, "%ls;",
                                    (wchar_t*)pi[i].pProcessName);  // ascii-ish names only
        }
        WTSFreeMemory(pi);
    }
    std::snprintf(out, n, "\"s2_procs\":%d,\"s2_explorer\":%d,\"s2_names\":\"%s\"", inSid, hasExplorer, names);
}

// SEH-isolated RPC call (no C++ objects needing unwind, so RpcTryExcept is legal here). Returns the proc's return
// value; *result = the [out] session id; *ex = RPC exception code (0 = none).
long call_headless(RPC_BINDING_HANDLE binding, unsigned long credLen, byte* cred, wchar_t* initProg,
                   long timeout, unsigned long iso, unsigned long parent, long* result, unsigned long* ex) {
    long rc = -1; *ex = 0;
    RpcTryExcept {
        rc = CreateHeadlessFullSession(binding, credLen, cred, initProg, timeout, iso, parent, result);
    } RpcExcept(1) {
        *ex = RpcExceptionCode();
    } RpcEndExcept
    return rc;
}

// Holder thread: makes the RPC with a long timeout to keep the created headless session alive (in "Conn") while the
// main thread enumerates it and injects a user desktop. The server tears the session down once this call returns, so
// it must still be blocked here during the inject + queries.
struct HolderArgs {
    RPC_BINDING_HANDLE binding; unsigned long credLen; byte* cred; wchar_t* initProg;
    long timeout; unsigned long iso; unsigned long parent; long result; unsigned long ex; long rc;
};
DWORD WINAPI holder_thread(LPVOID p) {
    HolderArgs* h = reinterpret_cast<HolderArgs*>(p);
    h->rc = call_headless(h->binding, h->credLen, h->cred, h->initProg, h->timeout, h->iso, h->parent, &h->result, &h->ex);
    return 0;
}
}  // namespace

extern "C" void* __RPC_USER MIDL_user_allocate(size_t n) { return HeapAlloc(GetProcessHeap(), 0, n); }
extern "C" void  __RPC_USER MIDL_user_free(void* p) { if (p) HeapFree(GetProcessHeap(), 0, p); }

int wmain(int argc, wchar_t** argv) {
    // STAGE 2 re-exec: we were launched as SYSTEM inside the headless session to complete the logon ourselves.
    if (argc >= 4 && std::wstring(argv[1]) == L"--stage2") {
        return stage2(static_cast<DWORD>(_wtoi(argv[2])), argv[3]);
    }
    // Everything self-computed to avoid arg mangling through PowerShell->hcsdiag->cmd->schtasks. Optional overrides:
    //   argv[1]=initialProgram  argv[2]=logonTimeoutMs  argv[3]=isolation(1/2/3)  argv[4]=parent  argv[5]=authnSvc
    const wchar_t* protseq  = L"ncalrpc";
    const wchar_t* endpoint = L"TermSrvApi";
    // Account the headless session logs on as. Default WDAGUtilityAccount; HRPC_USER overrides so we can test whether
    // a normal local account does the NETWORK logon the server requires where WDAGUtilityAccount may not.
    static wchar_t userBuf[64] = L"WDAGUtilityAccount";
    GetEnvironmentVariableW(L"HRPC_USER", userBuf, 64);
    const wchar_t* user     = userBuf;
    wchar_t compBuf[MAX_COMPUTERNAME_LENGTH + 1] = {};
    DWORD compLen = MAX_COMPUTERNAME_LENGTH + 1; GetComputerNameW(compBuf, &compLen);
    const wchar_t* domain   = compBuf;
    char rightsRep[64] = "\"rightsGranted\":-1";
    grant_logon_rights(user, rightsRep, sizeof(rightsRep));       // enable interactive/remote-interactive logon
    const std::wstring selfPw = set_self_password(user);          // generate + set + use (no credential on cmdline)
    const wchar_t* password = selfPw.c_str();

    // Local sanity check: does this exact (user, domain, password) triple actually log on here? If lok=0 the
    // credential/account is the problem (not the RPC path). Try the computer-name domain first, then "." as a
    // fallback so we can tell which form the account accepts.
    HANDLE hTok = nullptr;
    BOOL lok = LogonUserW(user, domain, password, LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, &hTok);
    DWORD lerr = lok ? 0 : GetLastError();
    if (hTok) { CloseHandle(hTok); hTok = nullptr; }
    BOOL lokDot = FALSE; DWORD lerrDot = 0;
    if (!lok) {
        lokDot = LogonUserW(user, L".", password, LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, &hTok);
        lerrDot = lokDot ? 0 : GetLastError();
        if (hTok) { CloseHandle(hTok); hTok = nullptr; }
    }
    // RE: the server (lsm!ValidateUtilitySessionCredential @0x180065AFF) validates with LOGON32_LOGON_NETWORK (type 3),
    // NOT interactive. This is the exact discriminator: if NETWORK logon fails here with 1326 it is the account/policy
    // (that's the server's 0x8007052E); if it succeeds, the credential is fine and the failure is downstream/marshal.
    BOOL loknet = LogonUserW(user, domain, password, LOGON32_LOGON_NETWORK, LOGON32_PROVIDER_DEFAULT, &hTok);
    DWORD lerrnet = loknet ? 0 : GetLastError();
    if (hTok) { CloseHandle(hTok); hTok = nullptr; }
    BOOL loknetDot = LogonUserW(user, L".", password, LOGON32_LOGON_NETWORK, LOGON32_PROVIDER_DEFAULT, &hTok);
    DWORD lerrnetDot = loknetDot ? 0 : GetLastError();
    if (hTok) { CloseHandle(hTok); hTok = nullptr; }
    wchar_t* initProg = const_cast<wchar_t*>((argc > 1) ? argv[1] : L"C:\\Windows\\explorer.exe");
    // Only default when the arg is ABSENT; an explicit "0" must stay 0 (Plan B needs timeout=0 so the server
    // returns the session id without the blocking - and failing - logon, leaving the session alive to inject into).
    const unsigned long timeout = (argc > 2) ? static_cast<unsigned long>(_wtoi(argv[2])) : 30000u;
    const unsigned long iso  = (argc > 3) ? static_cast<unsigned long>(_wtoi(argv[3])) : 1u;          // 1/2/3 = Small/Medium/Large
    const unsigned long parent = (argc > 4) ? static_cast<unsigned long>(_wtol(argv[4])) : static_cast<unsigned long>(-2);
    const unsigned long authnSvc = (argc > 5) ? static_cast<unsigned long>(_wtoi(argv[5])) : static_cast<unsigned long>(RPC_C_AUTHN_WINNT);

    // Marshal the credential the way the server unmarshals it (SspiUnmarshalAuthIdentity).
    PSEC_WINNT_AUTH_IDENTITY_OPAQUE authId = nullptr;
    SECURITY_STATUS ss = SspiEncodeStringsAsAuthIdentity(user, domain, password, &authId);
    if (ss != SEC_E_OK) { std::printf("{\"stage\":\"encode\",\"ss\":%ld}\n", ss); return 1; }
    unsigned long credLen = 0; char* credBlob = nullptr;
    ss = SspiMarshalAuthIdentity(authId, &credLen, &credBlob);
    SspiFreeAuthIdentity(authId);
    if (ss != SEC_E_OK) { std::printf("{\"stage\":\"marshal\",\"ss\":%ld}\n", ss); return 1; }

    // ncalrpc binding to LSM, object UUID 484809d6-..., endpoint "LSMApi".
    // Nil object UUID for the local ncalrpc:[TermSrvApi] path (the 484809d6 object UUID is for the remote/np
    // binding only; the local RCM path uses no object UUID - RE OpenLocalRCM @0x18000846C).
    RPC_WSTR sb = nullptr;
    RPC_STATUS st = RpcStringBindingComposeW(
        nullptr,
        reinterpret_cast<RPC_WSTR>(const_cast<wchar_t*>(protseq)),
        nullptr,
        endpoint ? reinterpret_cast<RPC_WSTR>(const_cast<wchar_t*>(endpoint)) : nullptr,
        nullptr, &sb);
    if (st != RPC_S_OK) { std::printf("{\"stage\":\"compose\",\"st\":%ld}\n", st); SspiLocalFree(credBlob); return 1; }
    RPC_BINDING_HANDLE binding = nullptr;
    st = RpcBindingFromStringBindingW(sb, &binding);
    RpcStringFreeW(&sb);
    if (st != RPC_S_OK) { std::printf("{\"stage\":\"frombinding\",\"st\":%ld}\n", st); SspiLocalFree(credBlob); return 1; }
    // Resolve the server's principal name so NTLM/Negotiate/Kerberos can target the local server (NULL principal
    // over ncalrpc often fails to authenticate -> level stays below PKT_PRIVACY -> callback ACCESS_DENIED).
    RPC_WSTR spn = nullptr;
    const RPC_STATUS spnSt = RpcMgmtInqServerPrincNameW(binding, authnSvc, &spn);
    // PKT_PRIVACY (level 6) + dynamic impersonation QOS, with the process's own (SYSTEM) credentials. The server
    // callback requires level 6 AND does RpcImpersonateClient -> IsCallerSystem, so the client must allow
    // impersonation (ImpersonationType=Impersonate) and be running as LocalSystem. (RE OpenLocalRCM.)
    RPC_SECURITY_QOS qos{};
    qos.Version = RPC_C_SECURITY_QOS_VERSION;
    qos.Capabilities = RPC_C_QOS_CAPABILITIES_DEFAULT;
    qos.IdentityTracking = RPC_C_QOS_IDENTITY_DYNAMIC;
    qos.ImpersonationType = RPC_C_IMP_LEVEL_IMPERSONATE;
    st = RpcBindingSetAuthInfoExW(binding, spn, RPC_C_AUTHN_LEVEL_PKT_PRIVACY, authnSvc, nullptr, 0, &qos);
    const RPC_STATUS authSt = st;  // non-fatal to report; try the call regardless

    long result = -1; unsigned long ex = 0; long rc = -1;

    // Emit current state to stdout + hrpc_last.json (no console under a SYSTEM task, so the file is how we read back).
    auto emit = [&](const char* inj) {
        char out[1200];
        std::snprintf(out, sizeof(out),
                "{%s,%s,\"lok\":%d,\"lerr\":%lu,\"loknet\":%d,\"lerrnet\":%lu,\"loknetDot\":%d,\"lerrnetDot\":%lu,\"authnSvc\":%lu,\"spnSt\":%ld,\"authSet\":%ld,\"rc\":%ld,\"result\":%ld,\"exception\":%lu,\"credLen\":%lu,\"timeout\":%lu,\"iso\":%lu,\"parent\":%ld}\n",
                rightsRep, inj, lok, lerr, loknet, lerrnet, loknetDot, lerrnetDot, authnSvc, spnSt, authSt, rc, result, ex, credLen, timeout, iso, static_cast<long>(parent));
        std::printf("%s", out); std::fflush(stdout);
        FILE* f = nullptr;
        if (fopen_s(&f, "C:\\Windows\\Temp\\hrpc_last.json", "w") == 0 && f) { std::fputs(out, f); std::fclose(f); }
    };

    wchar_t injEnv[8] = {}; GetEnvironmentVariableW(L"HRPC_INJECT", injEnv, 8);
    char injRep[640] = "\"inj\":0";
    if (injEnv[0] == L'1') {
        // Hold-inject: the server's full-session logon never completes (1460 TIMEOUT), and no session id is returned,
        // so run the RPC on a thread with a long timeout to keep the session alive in "Conn", enumerate it, and
        // complete the logon ourselves by injecting a user desktop (stage2 as SYSTEM inside that session).
        HolderArgs ha{ binding, credLen, reinterpret_cast<byte*>(credBlob), initProg, 55000, iso, parent, -1, 0, -1 };
        HANDLE th = CreateThread(nullptr, 0, holder_thread, &ha, 0, nullptr);
        Sleep(6000);                                        // let the server create the session
        char sessList[256] = {};
        DWORD sid = find_headless_session(sessList, sizeof(sessList));
        char s2rep[160] = "\"s2l_nosession\":1";
        if (sid) { SetEnvironmentVariableW(L"HRPC_PW", password); launch_stage2(sid, initProg, password, s2rep, sizeof(s2rep)); }
        Sleep(8000);                                        // let stage2 grant the desktop + start explorer
        char procSum[256] = "\"s2_procs\":-1";
        if (sid) session_proc_summary(sid, procSum, sizeof(procSum));  // self-contained evidence (no extra exec)
        std::snprintf(injRep, sizeof(injRep), "\"sessions\":\"%s\",\"pickSid\":%lu,%s,%s", sessList, sid, s2rep, procSum);
        result = ha.result; rc = ha.rc; ex = ha.ex;
        emit(injRep);                                       // write results; container stays up so inner script reads it
        if (th) { WaitForSingleObject(th, 20000); CloseHandle(th); }  // let the holder RPC return, then exit
    } else {
        rc = call_headless(binding, credLen, reinterpret_cast<byte*>(credBlob), initProg,
                           static_cast<long>(timeout), iso, parent, &result, &ex);
        emit(injRep);
    }
    if (spn) RpcStringFreeW(&spn);
    RpcBindingFree(&binding);
    SspiLocalFree(credBlob);
    return 0;
}
