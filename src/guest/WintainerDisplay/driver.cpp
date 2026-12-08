// Wintainer Display (WintainerDisplay.dll): an indirect display (IddCx 1.2, UMDF 2) driver that gives a Wintainer VM's
// console one virtual monitor, so each VM can have its own screen size without a remote session (D-20261110-02,
// I-168). The VM's setup tool (WintainerDisplay.exe) installs it on the root device Root\WintainerDisplay and writes the
// wanted size to HKLM\SOFTWARE\Wintainer\Display (Width, Height); the monitor offers that size as its preferred mode,
// then the common sizes (display_modes.hpp).
//
// Adapted from the Microsoft Windows-driver-samples IndirectDisplay sample (IddSampleDriver), Copyright (c) Microsoft
// Corporation, under the Microsoft Public License (MS-PL); see LICENSE-MSPL.txt next to this file. Changes: one
// monitor without an EDID, modes from the registry, no tracing, no frame processing beyond releasing the buffers
// (the VM's agent captures the composed desktop itself).
#define NOMINMAX
#include <windows.h>
#include <wudfwdm.h>
#include <wdf.h>
#include <iddcx.h>

#include <avrt.h>
#include <d3d11_2.h>
#include <dxgi1_5.h>
#include <wrl.h>

#include <memory>
#include <new>
#include <optional>
#include <vector>

#include "display_modes.hpp"

using Microsoft::WRL::ComPtr;

namespace {
// A stable container id: the same monitor every time this VM plugs it, so Windows keeps its settings.
constexpr GUID kMonitorContainer = {0x6d1b0f52, 0x3c6e, 0x4f63, {0x9a, 0x1e, 0x5b, 0x2d, 0x7c, 0x41, 0x80, 0x11}};

std::optional<dbi::display::Size> requested_size() {
    DWORD width = 0, height = 0, bytes = sizeof(DWORD);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Wintainer\Display)", L"Width", RRF_RT_REG_DWORD, nullptr, &width, &bytes) != ERROR_SUCCESS)
        return std::nullopt;
    bytes = sizeof(DWORD);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Wintainer\Display)", L"Height", RRF_RT_REG_DWORD, nullptr, &height, &bytes) != ERROR_SUCCESS)
        return std::nullopt;
    return dbi::display::Size{width, height};
}

void fill_signal(DISPLAYCONFIG_VIDEO_SIGNAL_INFO& mode, dbi::display::Size size, bool monitor_mode) {
    const UINT32 hz = dbi::display::kRefreshHz;
    mode.totalSize.cx = mode.activeSize.cx = size.width;
    mode.totalSize.cy = mode.activeSize.cy = size.height;
    mode.AdditionalSignalInfo.vSyncFreqDivider = monitor_mode ? 0 : 1;
    mode.AdditionalSignalInfo.videoStandard = 255;
    mode.vSyncFreq.Numerator = hz;
    mode.vSyncFreq.Denominator = 1;
    mode.hSyncFreq.Numerator = hz * size.height;
    mode.hSyncFreq.Denominator = 1;
    mode.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
    mode.pixelRate = static_cast<UINT64>(hz) * size.width * size.height;
}

IDDCX_MONITOR_MODE monitor_mode(dbi::display::Size size, IDDCX_MONITOR_MODE_ORIGIN origin) {
    IDDCX_MONITOR_MODE mode{};
    mode.Size = sizeof(mode);
    mode.Origin = origin;
    fill_signal(mode.MonitorVideoSignalInfo, size, true);
    return mode;
}

IDDCX_TARGET_MODE target_mode(dbi::display::Size size) {
    IDDCX_TARGET_MODE mode{};
    mode.Size = sizeof(mode);
    fill_signal(mode.TargetVideoSignalInfo.targetVideoSignalInfo, size, false);
    return mode;
}

// The D3D device on the render adapter IddCx names for a swap chain.
struct RenderDevice {
    LUID luid{};
    ComPtr<IDXGIFactory5> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;

    HRESULT init() {
        HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
        if (FAILED(hr)) return hr;
        hr = factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter));
        if (FAILED(hr)) return hr;
        return D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                 D3D11_SDK_VERSION, &device, nullptr, &context);
    }
};

// Takes the composed frames and hands them back: the monitor has no wire to send them on.
class SwapChainWorker {
public:
    SwapChainWorker(IDDCX_SWAPCHAIN chain, std::shared_ptr<RenderDevice> device, HANDLE available)
        : chain_(chain), device_(std::move(device)), available_(available) {
        stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (stop_) thread_ = CreateThread(nullptr, 0, &SwapChainWorker::entry, this, 0, nullptr);
        if (!thread_) WdfObjectDelete(chain_);  // nothing will process it: let the OS make a new one
    }
    ~SwapChainWorker() {
        if (stop_) SetEvent(stop_);
        if (thread_) {
            WaitForSingleObject(thread_, INFINITE);
            CloseHandle(thread_);
        }
        if (stop_) CloseHandle(stop_);
    }
    SwapChainWorker(const SwapChainWorker&) = delete;
    SwapChainWorker& operator=(const SwapChainWorker&) = delete;

private:
    static DWORD CALLBACK entry(LPVOID self) {
        static_cast<SwapChainWorker*>(self)->run();
        return 0;
    }
    void run() {
        DWORD task = 0;
        HANDLE av = AvSetMmThreadCharacteristicsW(L"Distribution", &task);
        loop();
        // Deleting the swap chain when the loop ends makes the OS provide a new one if it still needs it.
        WdfObjectDelete(chain_);
        if (av) AvRevertMmThreadCharacteristics(av);
    }
    void loop() {
        ComPtr<IDXGIDevice> dxgi;
        if (FAILED(device_->device.As(&dxgi))) return;
        IDARG_IN_SWAPCHAINSETDEVICE set{};
        set.pDevice = dxgi.Get();
        if (FAILED(IddCxSwapChainSetDevice(chain_, &set))) return;
        for (;;) {
            IDARG_OUT_RELEASEANDACQUIREBUFFER buffer{};
            const HRESULT hr = IddCxSwapChainReleaseAndAcquireBuffer(chain_, &buffer);
            if (hr == E_PENDING) {
                const HANDLE waits[] = {available_, stop_};
                const DWORD wait = WaitForMultipleObjects(2, waits, FALSE, 16);
                if (wait == WAIT_OBJECT_0 || wait == WAIT_TIMEOUT) continue;
                break;  // stop asked, or the wait failed
            }
            if (FAILED(hr)) break;  // the swap chain was abandoned
            ComPtr<IDXGIResource> surface;
            surface.Attach(buffer.MetaData.pSurface);
            surface.Reset();
            if (FAILED(IddCxSwapChainFinishedProcessingFrame(chain_))) break;
        }
    }

    IDDCX_SWAPCHAIN chain_;
    std::shared_ptr<RenderDevice> device_;
    HANDLE available_;
    HANDLE stop_ = nullptr;
    HANDLE thread_ = nullptr;
};

struct MonitorContext {
    // The modes this monitor offers, fixed when it arrives (a later registry change comes with the next arrival), so
    // the count and the copy calls of one query - and the monitor and target lists - always agree.
    std::vector<dbi::display::Size> modes;
    std::unique_ptr<SwapChainWorker> worker;
};
struct DeviceContext {
    WDFDEVICE device = nullptr;
    IDDCX_ADAPTER adapter = nullptr;
};
struct MonitorContextWrapper {
    MonitorContext* context;
};
struct DeviceContextWrapper {
    DeviceContext* context;
};
}  // namespace

WDF_DECLARE_CONTEXT_TYPE(DeviceContextWrapper);
WDF_DECLARE_CONTEXT_TYPE(MonitorContextWrapper);

namespace {
NTSTATUS init_adapter(DeviceContext& context) {
    IDDCX_ADAPTER_CAPS caps{};
    caps.Size = sizeof(caps);
    caps.MaxMonitorsSupported = 1;
    caps.EndPointDiagnostics.Size = sizeof(caps.EndPointDiagnostics);
    caps.EndPointDiagnostics.GammaSupport = IDDCX_FEATURE_IMPLEMENTATION_NONE;
    caps.EndPointDiagnostics.TransmissionType = IDDCX_TRANSMISSION_TYPE_OTHER;
    caps.EndPointDiagnostics.pEndPointFriendlyName = L"Wintainer Display";
    caps.EndPointDiagnostics.pEndPointManufacturerName = L"Wintainer";
    caps.EndPointDiagnostics.pEndPointModelName = L"Wintainer Display";
    IDDCX_ENDPOINT_VERSION version{};
    version.Size = sizeof(version);
    version.MajorVer = 1;
    caps.EndPointDiagnostics.pFirmwareVersion = &version;
    caps.EndPointDiagnostics.pHardwareVersion = &version;

    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, DeviceContextWrapper);
    IDARG_IN_ADAPTER_INIT in{};
    in.WdfDevice = context.device;
    in.pCaps = &caps;
    in.ObjectAttributes = &attributes;
    IDARG_OUT_ADAPTER_INIT out{};
    const NTSTATUS status = IddCxAdapterInitAsync(&in, &out);
    if (NT_SUCCESS(status)) {
        context.adapter = out.AdapterObject;
        WdfObjectGet_DeviceContextWrapper(out.AdapterObject)->context = &context;
    }
    return status;
}

void plug_monitor(DeviceContext& context) {
    auto* monitor = new (std::nothrow) MonitorContext();
    if (!monitor) return;
    try {
        monitor->modes = dbi::display::offered(requested_size());
    } catch (...) {
        delete monitor;
        return;
    }
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, MonitorContextWrapper);
    // The monitor object owns its context: freed when IddCx deletes the monitor (departure, device restart).
    attributes.EvtCleanupCallback = [](WDFOBJECT object) {
        if (auto* wrapper = WdfObjectGet_MonitorContextWrapper(object)) {
            delete wrapper->context;
            wrapper->context = nullptr;
        }
    };
    IDDCX_MONITOR_INFO info{};
    info.Size = sizeof(info);
    info.MonitorType = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI;
    info.ConnectorIndex = 0;
    info.MonitorDescription.Size = sizeof(info.MonitorDescription);
    info.MonitorDescription.Type = IDDCX_MONITOR_DESCRIPTION_TYPE_EDID;
    info.MonitorDescription.DataSize = 0;  // no EDID: the modes come from EvtIddCxMonitorGetDefaultDescriptionModes
    info.MonitorDescription.pData = nullptr;
    info.MonitorContainerId = kMonitorContainer;
    IDARG_IN_MONITORCREATE create{};
    create.ObjectAttributes = &attributes;
    create.pMonitorInfo = &info;
    IDARG_OUT_MONITORCREATE created{};
    if (!NT_SUCCESS(IddCxMonitorCreate(context.adapter, &create, &created))) {
        delete monitor;
        return;
    }
    WdfObjectGet_MonitorContextWrapper(created.MonitorObject)->context = monitor;
    IDARG_OUT_MONITORARRIVAL arrival{};
    IddCxMonitorArrival(created.MonitorObject, &arrival);
}

// Answers an IddCx mode query from `modes`: the count only, too small, or the copied list (display_modes.hpp).
template <class Mode, class Make>
NTSTATUS answer_modes(const std::vector<dbi::display::Size>& modes, Mode* buffer, UINT capacity, UINT& count, Make make) {
    count = static_cast<UINT>(modes.size());
    switch (dbi::display::fill_rule(buffer ? capacity : 0, modes.size())) {
    case dbi::display::Fill::count_only: return STATUS_SUCCESS;
    case dbi::display::Fill::too_small: return STATUS_BUFFER_TOO_SMALL;
    case dbi::display::Fill::copy:
        for (size_t i = 0; i < modes.size(); ++i) buffer[i] = make(modes[i]);
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_PARAMETER;
}

const std::vector<dbi::display::Size>* monitor_modes(IDDCX_MONITOR monitor) {
    const auto* context = WdfObjectGet_MonitorContextWrapper(monitor)->context;
    return context ? &context->modes : nullptr;
}
}  // namespace

extern "C" DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD DisplayDeviceAdd;
EVT_WDF_DEVICE_D0_ENTRY DisplayD0Entry;
EVT_IDD_CX_ADAPTER_INIT_FINISHED DisplayAdapterInitFinished;
EVT_IDD_CX_ADAPTER_COMMIT_MODES DisplayCommitModes;
EVT_IDD_CX_PARSE_MONITOR_DESCRIPTION DisplayParseDescription;
EVT_IDD_CX_MONITOR_GET_DEFAULT_DESCRIPTION_MODES DisplayDefaultModes;
EVT_IDD_CX_MONITOR_QUERY_TARGET_MODES DisplayTargetModes;
EVT_IDD_CX_MONITOR_ASSIGN_SWAPCHAIN DisplayAssignSwapChain;
EVT_IDD_CX_MONITOR_UNASSIGN_SWAPCHAIN DisplayUnassignSwapChain;

extern "C" BOOL WINAPI DllMain(HINSTANCE, UINT, LPVOID) { return TRUE; }

_Use_decl_annotations_ extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry) {
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, DisplayDeviceAdd);
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    return WdfDriverCreate(driver, registry, &attributes, &config, WDF_NO_HANDLE);
}

_Use_decl_annotations_ NTSTATUS DisplayDeviceAdd(WDFDRIVER, PWDFDEVICE_INIT init) {
    WDF_PNPPOWER_EVENT_CALLBACKS power;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&power);
    power.EvtDeviceD0Entry = DisplayD0Entry;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &power);

    IDD_CX_CLIENT_CONFIG config;
    IDD_CX_CLIENT_CONFIG_INIT(&config);
    config.EvtIddCxAdapterInitFinished = DisplayAdapterInitFinished;
    config.EvtIddCxParseMonitorDescription = DisplayParseDescription;
    config.EvtIddCxMonitorGetDefaultDescriptionModes = DisplayDefaultModes;
    config.EvtIddCxMonitorQueryTargetModes = DisplayTargetModes;
    config.EvtIddCxAdapterCommitModes = DisplayCommitModes;
    config.EvtIddCxMonitorAssignSwapChain = DisplayAssignSwapChain;
    config.EvtIddCxMonitorUnassignSwapChain = DisplayUnassignSwapChain;
    NTSTATUS status = IddCxDeviceInitConfig(init, &config);
    if (!NT_SUCCESS(status)) return status;

    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, DeviceContextWrapper);
    attributes.EvtCleanupCallback = [](WDFOBJECT object) {
        if (auto* wrapper = WdfObjectGet_DeviceContextWrapper(object)) {
            delete wrapper->context;
            wrapper->context = nullptr;
        }
    };
    WDFDEVICE device = nullptr;
    status = WdfDeviceCreate(&init, &attributes, &device);
    if (!NT_SUCCESS(status)) return status;
    status = IddCxDeviceInitialize(device);
    if (!NT_SUCCESS(status)) return status;
    auto* context = new (std::nothrow) DeviceContext();
    if (!context) return STATUS_NO_MEMORY;
    context->device = device;
    WdfObjectGet_DeviceContextWrapper(device)->context = context;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS DisplayD0Entry(WDFDEVICE device, WDF_POWER_DEVICE_STATE) {
    // A failed adapter start fails the power-up, so the device shows the problem instead of running without a monitor.
    auto* context = WdfObjectGet_DeviceContextWrapper(device)->context;
    return context ? init_adapter(*context) : STATUS_INVALID_DEVICE_STATE;
}

_Use_decl_annotations_ NTSTATUS DisplayAdapterInitFinished(IDDCX_ADAPTER adapter, const IDARG_IN_ADAPTER_INIT_FINISHED* in) {
    auto* context = WdfObjectGet_DeviceContextWrapper(adapter)->context;
    if (context && NT_SUCCESS(in->AdapterInitStatus)) plug_monitor(*context);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS DisplayCommitModes(IDDCX_ADAPTER, const IDARG_IN_COMMITMODES*) { return STATUS_SUCCESS; }

_Use_decl_annotations_ NTSTATUS DisplayParseDescription(const IDARG_IN_PARSEMONITORDESCRIPTION* in, IDARG_OUT_PARSEMONITORDESCRIPTION* out) {
    // The monitor has no EDID, so this is not expected; answer the requested size's list in case the OS asks anyway.
    try {
        UINT count = 0;
        const auto status = answer_modes(dbi::display::offered(requested_size()), in->pMonitorModes, in->MonitorModeBufferInputCount, count,
                                         [](dbi::display::Size size) { return monitor_mode(size, IDDCX_MONITOR_MODE_ORIGIN_DRIVER); });
        out->MonitorModeBufferOutputCount = count;
        out->PreferredMonitorModeIdx = 0;
        return status;
    } catch (...) {
        return STATUS_NO_MEMORY;
    }
}

_Use_decl_annotations_ NTSTATUS DisplayDefaultModes(IDDCX_MONITOR monitor, const IDARG_IN_GETDEFAULTDESCRIPTIONMODES* in,
                                                    IDARG_OUT_GETDEFAULTDESCRIPTIONMODES* out) {
    const auto* modes = monitor_modes(monitor);
    if (!modes) return STATUS_INVALID_DEVICE_STATE;
    UINT count = 0;
    const auto status = answer_modes(*modes, in->pDefaultMonitorModes, in->DefaultMonitorModeBufferInputCount, count,
                                     [](dbi::display::Size size) { return monitor_mode(size, IDDCX_MONITOR_MODE_ORIGIN_DRIVER); });
    out->DefaultMonitorModeBufferOutputCount = count;
    out->PreferredMonitorModeIdx = 0;
    return status;
}

_Use_decl_annotations_ NTSTATUS DisplayTargetModes(IDDCX_MONITOR monitor, const IDARG_IN_QUERYTARGETMODES* in, IDARG_OUT_QUERYTARGETMODES* out) {
    const auto* modes = monitor_modes(monitor);
    if (!modes) return STATUS_INVALID_DEVICE_STATE;
    UINT count = 0;
    const auto status = answer_modes(*modes, in->pTargetModes, in->TargetModeBufferInputCount, count,
                                     [](dbi::display::Size size) { return target_mode(size); });
    out->TargetModeBufferOutputCount = count;
    return status;
}

_Use_decl_annotations_ NTSTATUS DisplayAssignSwapChain(IDDCX_MONITOR monitor, const IDARG_IN_SETSWAPCHAIN* in) {
    auto* context = WdfObjectGet_MonitorContextWrapper(monitor)->context;
    if (!context) {
        WdfObjectDelete(in->hSwapChain);
        return STATUS_INVALID_DEVICE_STATE;
    }
    context->worker.reset();
    try {
        auto device = std::make_shared<RenderDevice>();
        device->luid = in->RenderAdapterLuid;
        if (FAILED(device->init())) {
            // Deleting the swap chain tells the OS to make a new one and try again.
            WdfObjectDelete(in->hSwapChain);
            return STATUS_SUCCESS;
        }
        context->worker.reset(new (std::nothrow) SwapChainWorker(in->hSwapChain, device, in->hNextSurfaceAvailable));
    } catch (...) {
        context->worker.reset();
    }
    if (!context->worker) {
        WdfObjectDelete(in->hSwapChain);
        return STATUS_NO_MEMORY;
    }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS DisplayUnassignSwapChain(IDDCX_MONITOR monitor) {
    if (auto* context = WdfObjectGet_MonitorContextWrapper(monitor)->context) context->worker.reset();
    return STATUS_SUCCESS;
}
