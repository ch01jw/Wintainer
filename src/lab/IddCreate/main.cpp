// IddCreate - create a software device with hardware id "RdpIdd_IndirectDisplay" so the Rdp Indirect
// Display Driver stack (RdpIdd.dll UMDF + IddCx class extension + IndirectKmd.sys kernel upper filter)
// instantiates a "Microsoft Remote Display Adapter" (Class=Display) inside a minimal DBI container.
//
// Why this exists (RE, 2026-10-11): rdpcorets!CGraphicsFactory::StartGraphicsServices and the
// enhanced-session WDDM path open an EXISTING indirect-display device and send it IOCTLs; no user-mode
// RDP module creates that device (rdpcorets' only SwDeviceCreate is the TS_INPT input bus). In a real
// Windows Sandbox the sandbox manager creates the display device node. Our container never does, so
// `pnputil /enum-devices /class Display` is empty and the IDD child is never enumerated (idd=[]),
// which keeps the console stuck at ConnQ. This tool supplies that missing device node.
//
// The driver package (rdpidd.inf) must already be staged in the container DriverStore
// (pnputil /add-driver rdpidd.inf /install) so PnP can bind it to this hardware id. SwDeviceCreate
// auto-removes the device when the handle closes, so this process holds it alive (matching sandbox
// lifetime) until it is killed. Lab/experiment tool; runs inside the DBI container.
#include <windows.h>
#include <swdevice.h>
#include <devpropdef.h>
#include <dxgi.h>
#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <cstring>

// Device properties the RdpIdd driver's CRdpIdAdapter ctor reads at init (RE 2026-10-11). If missing,
// the ctor throws FILE_NOT_FOUND (0x80070002) and AddDevice fails with Problem 31. The sandbox manager
// normally sets these; we supply them so the driver initializes standalone. The {C50A3F10...} set is
// an RDP-private property set (correlation GUID at PID 4, LUIDs at PID 2/3).
static const DEVPROPKEY kKeyCorrId   = { { 0xC50A3F10, 0xAA5C, 0x4247,
    { 0xB8, 0x30, 0xD6, 0xA6, 0xF8, 0xEA, 0xA3, 0x10 } }, 4 };
static const DEVPROPKEY kKeyTermLuid = { { 0xC50A3F10, 0xAA5C, 0x4247,
    { 0xB8, 0x30, 0xD6, 0xA6, 0xF8, 0xEA, 0xA3, 0x10 } }, 2 };
static const DEVPROPKEY kKeyAdapLuid = { { 0xC50A3F10, 0xAA5C, 0x4247,
    { 0xB8, 0x30, 0xD6, 0xA6, 0xF8, 0xEA, 0xA3, 0x10 } }, 3 };
static const DEVPROPKEY kKeySessionId = { { 0x83DA6326, 0x97A6, 0x4088,
    { 0x94, 0x53, 0xA1, 0x92, 0x3F, 0x57, 0x3B, 0x29 } }, 6 };

// SwDeviceCreate lives in cfgmgr32.dll but is absent from some SDK import libs (link LNK2019), so we
// resolve it dynamically.
using PFN_SwDeviceCreate = HRESULT(WINAPI*)(PCWSTR, PCWSTR, const SW_DEVICE_CREATE_INFO*, ULONG,
                                            const DEVPROPERTY*, SW_DEVICE_CREATE_CALLBACK, PVOID,
                                            PHSWDEVICE);

static HANDLE g_ready = nullptr;
static HRESULT g_result = E_PENDING;

// Fetch a real graphics-adapter LUID so RdpIdd's AdapterLuid property points at an actual adapter
// (a placeholder LUID gets init past FILE_NOT_FOUND but fails later with 0xD000000D when used).
static bool GetRenderAdapterLuid(UINT64* outLuid) {
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))
        || factory == nullptr) {
        return false;
    }
    bool ok = false;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        if (adapter != nullptr && SUCCEEDED(adapter->GetDesc1(&desc))) {
            memcpy(outLuid, &desc.AdapterLuid, sizeof(LUID));
            ok = true;
        }
        if (adapter != nullptr) { adapter->Release(); adapter = nullptr; }
        if (ok) { break; }
    }
    factory->Release();
    return ok;
}

// Log to both stdout and a fixed file, since capturing a backgrounded console child's stdout through
// hcsdiag exec is unreliable.
static void LogLine(const wchar_t* fmt, ...) {
    wchar_t buf[512];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, 512, _TRUNCATE, fmt, ap);
    va_end(ap);
    wprintf(L"%s\n", buf);
    fflush(stdout);
    FILE* f = nullptr;
    if (_wfopen_s(&f, L"C:\\Windows\\Temp\\iddcreate-self.log", L"a, ccs=UTF-8") == 0 && f != nullptr) {
        fwprintf(f, L"%s\n", buf);
        fclose(f);
    }
}

static VOID WINAPI CreationCallback(HSWDEVICE /*hSwDevice*/, HRESULT hrCreateResult,
                                    PVOID /*pContext*/, PCWSTR pszDeviceInstanceId) {
    g_result = hrCreateResult;
    if (pszDeviceInstanceId != nullptr) {
        LogLine(L"callback: device instance id: %s", pszDeviceInstanceId);
    }
    LogLine(L"callback: hrCreateResult=0x%08X", static_cast<unsigned>(hrCreateResult));
    if (g_ready != nullptr) {
        SetEvent(g_ready);
    }
}

int wmain(int argc, wchar_t** argv) {
    // Optional arg: hold seconds (default 3600). A small value lets us run synchronously via
    // `hcsdiag exec` to capture output, at the cost of the device auto-removing when we exit.
    unsigned holdSeconds = 3600;
    if (argc >= 2 && argv[1] != nullptr) {
        const long v = wcstol(argv[1], nullptr, 10);
        if (v > 0) { holdSeconds = static_cast<unsigned>(v); }
    }
    LogLine(L"==== IddCreate start (pid=%lu, hold=%us) ====", GetCurrentProcessId(), holdSeconds);
    g_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_ready == nullptr) {
        LogLine(L"CreateEvent failed, err=%lu", GetLastError());
        return 2;
    }

    // Double-null terminated multi-sz holding the single hardware id the rdpidd.inf matches.
    static const wchar_t kHardwareIds[] = L"RdpIdd_IndirectDisplay\0";

    SW_DEVICE_CREATE_INFO info{};
    info.cbSize = sizeof(info);
    info.pszInstanceId = L"RdpIddIndirectDisplay";
    info.pszzHardwareIds = kHardwareIds;
    info.pszzCompatibleIds = kHardwareIds;
    info.pContainerId = nullptr;
    info.CapabilityFlags = SWDeviceCapabilitiesRemovable
                         | SWDeviceCapabilitiesSilentInstall
                         | SWDeviceCapabilitiesDriverRequired;
    info.pszDeviceDescription = L"Microsoft Remote Display Adapter";

    const HMODULE cfgmgr = LoadLibraryW(L"cfgmgr32.dll");
    if (cfgmgr == nullptr) {
        LogLine(L"LoadLibrary cfgmgr32 failed, err=%lu", GetLastError());
        return 6;
    }
    const auto pSwDeviceCreate =
        reinterpret_cast<PFN_SwDeviceCreate>(GetProcAddress(cfgmgr, "SwDeviceCreate"));
    if (pSwDeviceCreate == nullptr) {
        LogLine(L"GetProcAddress SwDeviceCreate failed, err=%lu", GetLastError());
        return 7;
    }

    // Values for the properties RdpIdd reads at init. Exact LUID/GUID values only need to EXIST to get
    // past the FILE_NOT_FOUND check; session id must be a real (non -1) session.
    GUID corrId = { 0x11111111, 0x2222, 0x3333,
        { 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB } };  // any non-null correlation id
    UINT32 sessionId = 1;          // console session
    UINT64 termLuid = 1;           // terminal LUID (not a graphics adapter; existence suffices)
    UINT64 adapLuid = 1;
    if (GetRenderAdapterLuid(&adapLuid)) {
        LogLine(L"render adapter LUID acquired (0x%016llX)", adapLuid);
    } else {
        LogLine(L"WARNING: no DXGI adapter LUID; using placeholder");
    }

    // RdpIdd's property readers (RE) require DEVPROP_TYPE_BINARY (= DEVPROP_TYPE_BYTE | ARRAY = 0x1003)
    // for the correlation GUID (16 bytes) and the LUIDs (8 bytes each); session id is UINT32.
    const DEVPROPTYPE kBinary = DEVPROP_TYPE_BYTE | DEVPROP_TYPEMOD_ARRAY;  // 0x00001003
    DEVPROPERTY props[4]{};
    props[0].CompKey.Key = kKeyCorrId;   props[0].CompKey.Store = DEVPROP_STORE_SYSTEM;
    props[0].Type = kBinary;             props[0].BufferSize = sizeof(corrId);    props[0].Buffer = &corrId;
    props[1].CompKey.Key = kKeySessionId; props[1].CompKey.Store = DEVPROP_STORE_SYSTEM;
    props[1].Type = DEVPROP_TYPE_UINT32; props[1].BufferSize = sizeof(sessionId); props[1].Buffer = &sessionId;
    props[2].CompKey.Key = kKeyTermLuid; props[2].CompKey.Store = DEVPROP_STORE_SYSTEM;
    props[2].Type = kBinary;             props[2].BufferSize = sizeof(termLuid);  props[2].Buffer = &termLuid;
    props[3].CompKey.Key = kKeyAdapLuid; props[3].CompKey.Store = DEVPROP_STORE_SYSTEM;
    props[3].Type = kBinary;             props[3].BufferSize = sizeof(adapLuid);  props[3].Buffer = &adapLuid;

    HSWDEVICE hSwDevice = nullptr;
    const HRESULT hr = pSwDeviceCreate(
        L"RdpIdd",            // enumerator -> instance id becomes SWD\RdpIdd\...
        L"HTREE\\ROOT\\0",    // root-enumerated parent
        &info,
        4, props,
        CreationCallback, nullptr,
        &hSwDevice);
    LogLine(L"SwDeviceCreate call returned hr=0x%08X", static_cast<unsigned>(hr));
    if (FAILED(hr)) {
        return 3;
    }

    // Wait for the asynchronous creation callback (PnP driver bind can take a few seconds).
    const DWORD waited = WaitForSingleObject(g_ready, 30000);
    if (waited != WAIT_OBJECT_0) {
        LogLine(L"creation callback timeout (wait=%lu)", waited);
        return 5;
    }
    LogLine(L"creation result hr=0x%08X", static_cast<unsigned>(g_result));
    if (FAILED(g_result)) {
        LogLine(L"creation FAILED");
        return 4;
    }

    LogLine(L"device created and bound; holding %us (pid=%lu).", holdSeconds, GetCurrentProcessId());

    // Keep the device alive: it auto-removes when hSwDevice is released / this process exits.
    Sleep(holdSeconds * 1000u);
    LogLine(L"hold elapsed; exiting (device will be removed).");
    (void)hSwDevice;
    return 0;
}
