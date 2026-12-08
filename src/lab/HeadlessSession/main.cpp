// HeadlessSession: a lab tool that asks termsrv/LSM to create a VIEWER-LESS logged-on session via the public
// winsta export WinStationCreateHeadlessSession (ordinal 37), discovered by RE (tmp/analysis/2026-10-13-connq-wait).
// The DBI container's console stays ConnQ (never Active) and an enhanced-session reconnect matches by user SID so it
// never activates the empty console - but a NEW headless FULL session can be created with an explicit credential
// (now valid thanks to DbiLogon's PolicyPrimaryDomainInformation 1355 fix). Run as SYSTEM in the guest.
//
//   HeadlessSession.exe <user> <domain> <password> <initialProgram> [isolation=1] [parentSession=-2]
//
// Reports the result + GetLastError as JSON. Gates (must hold, else early failure): WIL features
// Feature_HeadlessTerminal(0x3A84D34)+Feature_UtilitySessionLsmIntegration(0x3C6F8B1) enabled; initial program under
// the allow-list (default %SystemRoot%\System32) or HeadlessDisableInitialProgramPathCheck=1; ncalrpc + SYSTEM.
#define SECURITY_WIN32
#include <windows.h>
#include <sspi.h>
#include <cstdio>
#include <string>

#pragma comment(lib, "secur32.lib")

namespace {
// Layout from RE (winsta!WinStationCreateHeadlessSession reads these offsets; cbSize must be >= 0x2C).
struct HeadlessParams {
    DWORD  cbSize;             // +0   = 0x2C
    DWORD  Type;              // +4   1 = FULL (logon) session
    DWORD  RenderingIsolation; // +8   1/2/3 = Small/Medium/Large (required; 0 and 4 rejected)
    DWORD  LogonTimeoutMs;    // +12  0 = default (capped)
    DWORD  CredentialLength;  // +16  marshaled auth-identity length
    DWORD  reserved;          // +20
    BYTE*  CredentialBlob;    // +24  marshaled SEC_WINNT_AUTH_IDENTITY
    WCHAR* InitialProgram;    // +32  initial program path
    DWORD  ParentSessionId;   // +40  -1 = current PEB session, -2 = active console
};
static_assert(sizeof(void*) == 8, "x64");

std::string err_json(const char* stage, long code) {
    char b[160];
    std::snprintf(b, sizeof(b), "{\"ok\":false,\"stage\":\"%s\",\"code\":%ld,\"hex\":\"%08lX\"}", stage, code,
                  static_cast<unsigned long>(code));
    return b;
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
    const wchar_t* user     = (argc > 1) ? argv[1] : L"WDAGUtilityAccount";
    const wchar_t* domain   = (argc > 2) ? argv[2] : L".";
    const wchar_t* password = (argc > 3) ? argv[3] : L"";
    const wchar_t* initProg = (argc > 4) ? argv[4] : L"C:\\Windows\\System32\\cmd.exe";
    const DWORD isolation   = (argc > 5) ? static_cast<DWORD>(_wtoi(argv[5])) : 1u;
    const DWORD parent      = (argc > 6) ? static_cast<DWORD>(_wtol(argv[6])) : static_cast<DWORD>(-2);

    // Marshal the credential: SspiEncodeStringsAsAuthIdentity -> SspiMarshalAuthIdentity (the form the server
    // unmarshals via SspiUnmarshalAuthIdentity). Password is never printed.
    PSEC_WINNT_AUTH_IDENTITY_OPAQUE authId = nullptr;
    SECURITY_STATUS ss = SspiEncodeStringsAsAuthIdentity(user, domain, password, &authId);
    if (ss != SEC_E_OK) { std::printf("%s\n", err_json("encode", ss).c_str()); return 1; }
    unsigned long credLen = 0; char* credBlob = nullptr;
    ss = SspiMarshalAuthIdentity(authId, &credLen, &credBlob);
    SspiFreeAuthIdentity(authId);
    if (ss != SEC_E_OK) { std::printf("%s\n", err_json("marshal", ss).c_str()); return 1; }

    HMODULE w = LoadLibraryW(L"winsta.dll");
    if (!w) { std::printf("%s\n", err_json("loadwinsta", static_cast<long>(GetLastError())).c_str()); return 1; }
    using PFN = BOOL (WINAPI*)(void*, PULONG);
    PFN fn = reinterpret_cast<PFN>(GetProcAddress(w, "WinStationCreateHeadlessSession"));
    if (!fn) fn = reinterpret_cast<PFN>(GetProcAddress(w, MAKEINTRESOURCEA(37)));  // ordinal 37 fallback
    if (!fn) { std::printf("%s\n", err_json("getproc", static_cast<long>(GetLastError())).c_str()); SspiLocalFree(credBlob); return 1; }

    HeadlessParams p{};
    p.cbSize = 0x2C;
    p.Type = 1;                       // FULL logged-on session
    p.RenderingIsolation = isolation; // 1 = Small
    p.LogonTimeoutMs = 0;
    p.CredentialLength = credLen;
    p.CredentialBlob = reinterpret_cast<BYTE*>(credBlob);
    p.InitialProgram = const_cast<WCHAR*>(initProg);
    p.ParentSessionId = parent;

    ULONG outSid = 0xFFFFFFFF;
    SetLastError(0);
    const BOOL ok = fn(&p, &outSid);
    const long gle = static_cast<long>(GetLastError());
    std::printf("{\"ok\":%s,\"sessionId\":%lu,\"gle\":%ld,\"glehex\":\"%08lX\",\"credLen\":%lu,\"parent\":%ld,\"iso\":%lu}\n",
                ok ? "true" : "false", static_cast<unsigned long>(outSid), gle, static_cast<unsigned long>(gle),
                credLen, static_cast<long>(parent), isolation);
    SspiLocalFree(credBlob);
    return ok ? 0 : 2;
}
