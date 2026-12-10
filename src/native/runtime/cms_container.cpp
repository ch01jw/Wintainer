#include "runtime/cms_container.hpp"
#include "runtime/cms_lifetime.hpp"
#include "runtime/hcs_runtime.hpp"
#include "../../shared/hvbeacon_service.hpp"
#include "../../shared/view_protocol.hpp"
#include "../../shared/egress_policy.hpp"

#include <objbase.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <memory>
#include <cstring>

namespace dbi::runtime {
namespace {

// cmclient.dll exports (H-118/H-124/H-126, recovered with IDA; x64 => WINAPI is the __fastcall shown).
using PfnCreateStorage = HRESULT(WINAPI*)(int client_id, void* props, void** out_storage);
using PfnDeleteStorage = HRESULT(WINAPI*)(void* storage);
using PfnCloseStorage = HRESULT(WINAPI*)(void** storage);
using PfnGetStorageId = HRESULT(WINAPI*)(void* storage, GUID* out);          // id is at storage+8
using PfnOpenStorage = HRESULT(WINAPI*)(const GUID* id, int client_id, void** out);
// 6-arg form recovered from ContainerHelper::CreateContainer (H-154): the 5th arg is a DWORD access mask
// (the platform passes 0xF00FF) and the 6th is HANDLE* out_handle. The handle written there is what
// CmsCreateActivity needs; passing a char 0 for access gave a handle without the 0x20 bit the activity
// server requires, which is the static cause of our 0x8007139f.
using PfnCreateContainer = HRESULT(WINAPI*)(GUID* id, int client_id, void* props,
                                            void* security_descriptor, unsigned int access, void** out_handle);
// CmsMapStorageToContainer(container, storage, path): the decompile reads *(container+8) and *storage,
// so the FIRST handle is the container and the second is the storage (H-118).
using PfnMapStorage = HRESULT(WINAPI*)(void* container, void* storage, const wchar_t* path);
using PfnShutdown = HRESULT(WINAPI*)(void* container, int activity);
using PfnCloseContainer = HRESULT(WINAPI*)(void** container);
// CmsOpenContainer(const GUID* id, int client_id, int access, void** out): cmdiag's
// ContainerHelper::OpenContainer calls CmsOpenContainer(guid, 2, access, &handle). The handle from
// CmsCreateContainer cannot be mapped directly (its inner handle is not where map reads it), so we
// open the container by its id to get a mappable handle.
using PfnOpenContainer = HRESULT(WINAPI*)(const GUID* id, int client_id, int access, void** out);
// CmsTerminateContainer(handle, reason, flags): removes the container (a close alone leaves it
// registered, which makes the next create fail 0x80070522 - ERROR_PRIVILEGE_NOT_HELD).
using PfnTerminate = HRESULT(WINAPI*)(void* container, int reason, int flags);
// The boot path (H-151, recovered from ManagedWindowsVM.exe + cmclient.dll). CmsCreateActivity takes the
// container handle, the _CMS_ACTIVITY_ID (31000 = CmsActivityManagedWindowsVMDefault for a foreground VM,
// confirmed two ways) and returns an activity handle; CmsStartActivityAsync starts it (cb/ctx optional);
// CmsHasContainerStarted polls. The server then drives HcsCreate/StartComputeSystem.
using PfnCreateActivity = HRESULT(WINAPI*)(void* container, int activity_id, void** out_activity);
using PfnStartActivityAsync = HRESULT(WINAPI*)(void* activity, void* notify_cb, void* ctx);
using PfnHasContainerStarted = HRESULT(WINAPI*)(void* container, int* out_started);
using PfnCloseActivity = HRESULT(WINAPI*)(void** activity);
// CmsRegisterForContainerNotifications(container, callback, ctx) sets the container's "notifications
// enabled" byte (ContainerHandle+24) via the service; without it, CmsCreateActivity returns 0x8007139f
// (ContainerHandle::CreateActivity refuses when that byte is 0). MWVM calls this right after create
// (H-156). The callback must be non-null; a no-op is enough to enable the byte.
using PfnRegisterNotifications = HRESULT(WINAPI*)(void* container, void* callback, void* ctx);
constexpr int kCmsActivityManagedWindowsVMDefault = 31000;  // 0x7918 (H-151)
// CmsInternalSetDebugConfiguration(target, configuration or null = off), code only (I-148): cmdiag `debug`
// handler 0x14001D1E0 builds both blocks; cmclient 0x18000D400 sends kind 1 to the storage RPC and kind 2
// to the layer RPC, reading *(handle) as the context (the handle CmsCreateStorage returns); CmService
// ConvertDebugConfiguration 0x180096D90 reads type +0 (1 serial), settings +8, testsigning +0x10 and
// bootdebug +0x14. The service then boots that storage's VMs from a debug copy of the layer BCD
// (<storage>\Debug) and gives each new VM a COM1 named pipe \\.\pipe\<pipe_name>.
using PfnSetDebugConfiguration = HRESULT(WINAPI*)(void* target, void* configuration);
#pragma pack(push, 8)
struct CmsDebugTarget {
    unsigned kind;   // 1 = storage, 2 = layer
    unsigned pad;
    void* handle;
};
struct CmsSerialDebug {
    const wchar_t* pipe_name;               // without \\.\pipe\ (the service prefixes it)
    const wchar_t* secure_kernel_pipe_name; // null: the service refuses it without host hot patching
};
struct CmsDebugConfiguration {
    unsigned type;   // 1 = serial (COM1 named pipe), 2 = network
    unsigned pad;
    void* settings;  // CmsSerialDebug for type 1
    unsigned test_signing;
    unsigned boot_debug;
};
#pragma pack(pop)
static_assert(sizeof(CmsDebugTarget) == 16, "debug target 16B");
static_assert(sizeof(CmsDebugConfiguration) == 24 && offsetof(CmsDebugConfiguration, settings) == 8 &&
              offsetof(CmsDebugConfiguration, test_signing) == 0x10 && offsetof(CmsDebugConfiguration, boot_debug) == 0x14,
              "debug configuration layout");

// No-op container-notification callback. Signature per the service's subscriber:
// void(_CMS_CONTAINER_NOTIFICATION*, void* ctx). We only need a valid non-null address so the register
// call succeeds; the notifications themselves are not consumed here.
void container_notify_stub(void* /*notification*/, void* /*ctx*/) {}

// _CMS_STORAGE_PROPERTIES (H-118): +0 encrypt, +4 LayerId GUID, +24 parent (null here). 32 bytes.
struct CmsStorageProperties {
    int encrypt;
    GUID layer_id;
    const wchar_t* parent_folder;
};
static_assert(sizeof(CmsStorageProperties) == 32, "storage props 32B");

// _CMS_CONTAINER_PROPERTIES, reconstructed from the ground-truth capture of a Sandbox create
// (H-126/H-127, p421/p422/p423). 136 bytes. The two friendlyname pointers held the same buffer; the
// small scalars are copied as the platform set them (their exact meaning is not all known). The owner
// SID (+0x48) and HvSocket list (+0x50) start null - the real HRESULT will say if they are required.
#pragma pack(push, 8)
struct CmsContainerProperties {
    const wchar_t* friendly_name;   // +0x00
    int field_08;                   // +0x08  (captured 9)
    int field_0c;                   // +0x0C  (captured 1)
    const GUID* type_guid;          // +0x10  (captured &GUID_5b052d84...)
    void* field_18;                 // +0x18  (0)
    unsigned long long memory_mb;   // +0x20  (captured 0x1000)
    unsigned long long field_28;    // +0x28  (0)
    unsigned long long field_30;    // +0x30  (0)
    unsigned long long field_38;    // +0x38  (0)
    const wchar_t* friendly_name2;  // +0x40  (same buffer as +0x00)
    void* owner_sid;                // +0x48  (null first)
    void* hvsocket;                 // +0x50  (null first)
    unsigned long long field_58;    // +0x58  (captured 2)
    unsigned long long field_60;    // +0x60  (0)
    int field_68;                   // +0x68  (captured 2)
    int field_6c;                   // +0x6C  (captured 1)
    // +0x70 is a mode selector read by CmsCreateContainer (H-153): 1 = plain empty container (the old
    // probe path, storage never attaches), 2 = create-with-storage (reads +0x78). 0/other = E_INVALIDARG.
    unsigned long long create_mode; // +0x70
    // +0x78 holds P where *P is the storage context handle; a CmsCreateStorage/CmsOpenStorage out handle
    // (24B object whose +0 is the ctx handle) pointed to here attaches that storage at create time.
    unsigned long long storage_handle; // +0x78
    unsigned long long field_80;    // +0x80  (0)
};
#pragma pack(pop)
static_assert(sizeof(CmsContainerProperties) == 0x88, "container props 136B");
static_assert(offsetof(CmsContainerProperties, type_guid) == 0x10, "type_guid +0x10");
static_assert(offsetof(CmsContainerProperties, memory_mb) == 0x20, "memory +0x20");
static_assert(offsetof(CmsContainerProperties, owner_sid) == 0x48, "sid +0x48");
static_assert(offsetof(CmsContainerProperties, hvsocket) == 0x50, "hvsocket +0x50");
static_assert(offsetof(CmsContainerProperties, create_mode) == 0x70, "mode +0x70");
static_assert(offsetof(CmsContainerProperties, storage_handle) == 0x78, "storage +0x78");

// The HvSocket config structure the real Sandbox passes at props+0x50 (H-127, p423 deep capture). Without
// it CmService does not emit Devices.HvSocket.HvSocketConfig (DefaultConnect/BindSecurityDescriptor +
// ServiceTable), so the enhanced-session viewer cannot connect over the VMBus socket ("cannot initialize
// connection") and no interactive session is created (H-180/H-182). Layout, byte-for-byte from the capture:
//   +0x00 const wchar_t* connect_sd   (SDDL, same string as bind)
//   +0x08 const wchar_t* bind_sd       (same SDDL)
//   +0x10 u64 count                    (= 2)
//   +0x18 HvServiceEntry[0]            (f58797f6, then 0,0, AllowWildcardBinds=1)
//   +0x40 HvServiceEntry[1]            (a715ac94, then 0,0,1)
//   +0x68 u64 trailer                  (capture had an RPC-endpoint value here; we try 0)
#pragma pack(push, 8)
struct HvServiceEntry {
    GUID service_id;
    unsigned long long f0;              // 0 in the capture (per-service connect SD override?)
    unsigned long long f1;              // 0 in the capture (per-service bind SD override?)
    unsigned long long allow_wildcard;  // 1 in the capture (AllowWildcardBinds)
};
static_assert(sizeof(HvServiceEntry) == 0x28, "hv entry 0x28");
struct HvSocketProps {
    const wchar_t* connect_sd;  // +0x00
    const wchar_t* bind_sd;     // +0x08
    unsigned long long count;   // +0x10
    HvServiceEntry entries[2];  // +0x18
    unsigned long long trailer; // +0x68
};
static_assert(offsetof(HvSocketProps, count) == 0x10, "hv count +0x10");
static_assert(offsetof(HvSocketProps, entries) == 0x18, "hv entries +0x18");
static_assert(offsetof(HvSocketProps, trailer) == 0x68, "hv trailer +0x68");
// Four services (control beacon, live view, both enhanced-session RDP ids) for a
// viewer workspace: the same header, more entries, trailer after the last entry. The
// two-entry capture fixes the header and entry stride; where CmService reads the
// trailer for count>2 is not captured (UNVERIFIED ABI). count=3 with the trailer
// after the entries ran on L1 and L0 (I-56, I-93); count=4 is checked by the first
// L1 run of `workspace start --viewer` with the live view (D-20261029-02).
struct HvSocketProps4 {
    const wchar_t* connect_sd;  // +0x00
    const wchar_t* bind_sd;     // +0x08
    unsigned long long count;   // +0x10
    HvServiceEntry entries[4];  // +0x18
    unsigned long long trailer; // +0xB8
};
static_assert(offsetof(HvSocketProps4, entries) == 0x18, "hv4 entries +0x18");
static_assert(offsetof(HvSocketProps4, trailer) == 0xB8, "hv4 trailer +0xB8");
// Five services: the viewer table plus the egress relay of network mode "proxy" (D-20261103-05). Same header
// and stride; count=5 is UNVERIFIED until the first L1 run of a proxy workspace.
struct HvSocketProps5 {
    const wchar_t* connect_sd;  // +0x00
    const wchar_t* bind_sd;     // +0x08
    unsigned long long count;   // +0x10
    HvServiceEntry entries[5];  // +0x18
    unsigned long long trailer; // +0xE0
};
static_assert(offsetof(HvSocketProps5, entries) == 0x18, "hv5 entries +0x18");
static_assert(offsetof(HvSocketProps5, trailer) == 0xE0, "hv5 trailer +0xE0");
#pragma pack(pop)
// The two enhanced-session RDP HvSocket service ids CmService's Sandbox create allows wildcard binds on.
const GUID kRdpService1 = {0xf58797f6, 0xc9f3, 0x4d63, {0x9b, 0xd4, 0xe5, 0x2a, 0xc0, 0x20, 0xe5, 0x86}};
const GUID kRdpService2 = {0xa715ac94, 0xb745, 0x4889, {0x9a, 0x0f, 0x77, 0x2d, 0x85, 0xa3, 0xcf, 0xa4}};

// The container type GUID the platform's Sandbox create passed at +0x10 (H-126,
// ManagedWindowsVM!GUID_5b052d84_ab4b_5ecd_892c_7011c33ee137).
// {5b052d84-ab4b-5ecd-892c-7011c33ee137}
const GUID kContainerTypeGuid = {0x5b052d84, 0xab4b, 0x5ecd, {0x89, 0x2c, 0x70, 0x11, 0xc3, 0x3e, 0xe1, 0x37}};

template <typename T>
HRESULT seh_call(T fn) {
    __try { return fn(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return E_FAIL; }
}

std::string guid_to_utf8(const GUID& g) {
    wchar_t buffer[64] = {};
    return StringFromGUID2(g, buffer, 64) ? utf8(buffer) : std::string();
}

// Read N qwords from an opaque handle under SEH (the layout is unknown, so a read can fault).
bool read_qwords(void* p, unsigned long long* out, int n) {
    __try {
        for (int i = 0; i < n; ++i) out[i] = static_cast<unsigned long long*>(p)[i];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

Json dump_handle(void* p) {
    Json a = Json::array();
    unsigned long long q[6] = {};
    if (p && read_qwords(p, q, 6)) {
        char buf[32];
        for (int i = 0; i < 6; ++i) { std::snprintf(buf, sizeof(buf), "0x%016llx", q[i]); a.push_back(buf); }
    }
    return a;
}

GUID new_guid() {
    GUID g{};
    CoCreateGuid(&g);
    return g;
}
Json managed_container(const std::string& layer_id, int client_id, unsigned long long memory_mb,
                       const std::wstring& name, const CmsLifetime& lifetime,
                       const std::function<void(const Json&)>& events,
                       const std::vector<std::wstring>& rdp_access_sids, bool egress_service,
                       const std::wstring& kernel_debug_pipe, const CmsStorageChoice& storage_choice) {
    const bool reopen_storage = !storage_choice.reopen_id.empty();
    if ((storage_choice.keep || reopen_storage) && !kernel_debug_pipe.empty())
        throw Error("invalid_arguments", "A kept VM cannot be started with kernel debugging");
    GUID reopen{};
    if (reopen_storage && FAILED(CLSIDFromString((L"{" + wide(storage_choice.reopen_id) + L"}").c_str(), &reopen)))
        throw Error("invalid_arguments", "The storage to start on is not a GUID");
    if (egress_service && rdp_access_sids.empty())
        throw Error("invalid_arguments", "The egress relay is listed only in the viewer workspace's service table");
    if (!kernel_debug_pipe.empty() && !valid_kernel_debug_pipe(kernel_debug_pipe))
        throw Error("invalid_arguments", "A kernel debug pipe name is 1..80 letters, digits or '-'");
    // A single module reference remains resident for process lifetime: callback
    // completion can lag close. Handles themselves have a separate RAII owner.
    static const HMODULE module = LoadLibraryExW(L"cmclient.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) throw Error("cmclient_missing", "CmService client is unavailable");
    const auto create_s = reinterpret_cast<PfnCreateStorage>(GetProcAddress(module, "CmsCreateStorage"));
    const auto id_s = reinterpret_cast<PfnGetStorageId>(GetProcAddress(module, "CmsGetStorageId"));
    const auto create_c = reinterpret_cast<PfnCreateContainer>(GetProcAddress(module, "CmsCreateContainer"));
    const auto notifications = reinterpret_cast<PfnRegisterNotifications>(GetProcAddress(module, "CmsRegisterForContainerNotifications"));
    const auto create_a = reinterpret_cast<PfnCreateActivity>(GetProcAddress(module, "CmsCreateActivity"));
    const auto start_a = reinterpret_cast<PfnStartActivityAsync>(GetProcAddress(module, "CmsStartActivityAsync"));
    const auto started_c = reinterpret_cast<PfnHasContainerStarted>(GetProcAddress(module, "CmsHasContainerStarted"));
    const auto term_c = reinterpret_cast<PfnTerminate>(GetProcAddress(module, "CmsTerminateContainer"));
    const auto close_a = reinterpret_cast<PfnCloseActivity>(GetProcAddress(module, "CmsCloseActivity"));
    const auto close_c = reinterpret_cast<PfnCloseContainer>(GetProcAddress(module, "CmsCloseContainer"));
    const auto delete_s = reinterpret_cast<PfnDeleteStorage>(GetProcAddress(module, "CmsDeleteStorage"));
    const auto close_s = reinterpret_cast<PfnCloseStorage>(GetProcAddress(module, "CmsCloseStorage"));
    if (!create_s || !id_s || !create_c || !notifications || !create_a || !start_a || !started_c ||
        !term_c || !close_a || !close_c || !delete_s || !close_s)
        throw Error("lifecycle_exports_missing", "The complete owned lifecycle API is required before creating resources");
    const auto open_s = reopen_storage ? reinterpret_cast<PfnOpenStorage>(GetProcAddress(module, "CmsOpenStorage")) : nullptr;
    if (reopen_storage && !open_s)
        throw Error("lifecycle_exports_missing", "This Windows build cannot open an existing storage");
    const auto set_debug = kernel_debug_pipe.empty() ? nullptr
        : reinterpret_cast<PfnSetDebugConfiguration>(GetProcAddress(module, "CmsInternalSetDebugConfiguration"));
    if (!kernel_debug_pipe.empty() && !set_debug)
        throw Error("kernel_debug_unavailable", "This Windows build has no per-VM kernel debug configuration");
    CmsStorageProperties storage{};
    if (client_id < 1 || client_id > 32 ||
        FAILED(CLSIDFromString((L"{" + wide(layer_id) + L"}").c_str(), &storage.layer_id)))
        throw Error("invalid_arguments", "Invalid Layer or CmService client ID");
    GUID container{};
    if (FAILED(CoCreateGuid(&container))) throw Error("id_failed", "Could not allocate container GUID");
    CmsContainerProperties props{};
    props.friendly_name = props.friendly_name2 = name.c_str();
    props.field_08 = 9; props.field_0c = 1; props.type_guid = &kContainerTypeGuid;
    props.memory_mb = memory_mb; props.field_58 = 2; props.field_68 = 2; props.field_6c = 1;
    props.create_mode = 2;
    // The prior platform-default table permitted wildcard binds but the
    // partition-specific listener was denied on L1 29683.1000 (WSAEACCES).
    // Configure only this newly created VM's endpoint for LocalSystem. Do not
    // fall back to consuming other VMs' connections or alter host registration.
    const wchar_t* control_sddl = L"D:P(A;;FA;;;SY)";
    HvSocketProps control_socket{};
    control_socket.connect_sd = control_socket.bind_sd = control_sddl;
    // Two entries, the captured Sandbox layout exactly: the control beacon and the
    // DbiView live view (guest connects out on both; the host binds this VM's id).
    control_socket.count = 2;
    control_socket.entries[0] = HvServiceEntry{dbi::kDbiBeaconService, 0, 0, 0};
    control_socket.entries[1] = HvServiceEntry{dbi::view::kDbiViewService, 0, 0, 0};
    props.hvsocket = &control_socket;
    // Viewer workspace: the enhanced-session pipe ACL (props+0x48, the lab-proven rdp
    // blob) names the viewer's SID, and the HvSocket table carries the control beacon,
    // the live view and the two RDP services, with the SDDL extended to that SID. All storage below
    // outlives the create (the lifetime run reads props until the container exists).
    std::vector<unsigned long long> rdp_blob;
    std::wstring viewer_sddl;
    HvSocketProps4 viewer_socket{};
    HvSocketProps5 egress_socket{};
    if (!rdp_access_sids.empty()) {
        rdp_blob.push_back(rdp_access_sids.size());
        for (const auto& sid : rdp_access_sids) rdp_blob.push_back(reinterpret_cast<unsigned long long>(sid.c_str()));
        props.owner_sid = rdp_blob.data();
        viewer_sddl = L"D:P(A;;FA;;;SY)(A;;FA;;;SY)(A;;FA;;;" + rdp_access_sids.front() + L")";
        viewer_socket.connect_sd = viewer_socket.bind_sd = viewer_sddl.c_str();
        viewer_socket.count = 4;
        viewer_socket.entries[0] = HvServiceEntry{dbi::kDbiBeaconService, 0, 0, 0};
        viewer_socket.entries[1] = HvServiceEntry{dbi::view::kDbiViewService, 0, 0, 0};
        viewer_socket.entries[2] = HvServiceEntry{kRdpService1, 0, 0, 1};
        viewer_socket.entries[3] = HvServiceEntry{kRdpService2, 0, 0, 1};
        props.hvsocket = &viewer_socket;
        if (egress_service) {
            // The same four, then the egress relay: the guest connects out, the broker binds this VM's id
            // (no wildcard binds), so no other VM's relay can reach this workspace's proxy.
            egress_socket.connect_sd = egress_socket.bind_sd = viewer_sddl.c_str();
            egress_socket.count = 5;
            for (int i = 0; i < 4; ++i) egress_socket.entries[i] = viewer_socket.entries[i];
            egress_socket.entries[4] = HvServiceEntry{dbi::egress::kDbiEgressService, 0, 0, 0};
            props.hvsocket = &egress_socket;
        }
    }
    CmsCalls api;
    // A kept VM's later start opens its storage by id; the lifetime then never deletes it (reopened_storage).
    api.create_storage = [&](void** out) {
        return seh_call([&] { return reopen_storage ? open_s(&reopen, client_id, out) : create_s(client_id, &storage, out); });
    };
    api.keep_storage = storage_choice.keep;
    api.reopened_storage = reopen_storage;
    // Whether the platform still lists this VM (a shutdown from inside the guest, cms_lifetime.hpp). Without
    // the compute API nothing is asked and the lifetime behaves as before.
    std::unique_ptr<Hcs> hcs;
    try { hcs = std::make_unique<Hcs>(); } catch (const std::exception&) {}
    const auto listed_id = [](std::string value) {
        if (value.size() == 38 && value.front() == '{' && value.back() == '}') value = value.substr(1, 36);
        std::transform(value.begin(), value.end(), value.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return value;
    };
    const auto own_listed_id = listed_id(guid_to_utf8(container));
    // An answer that told nothing about the VM: the lifetime counts them (vm_listing_unknown). The code of the
    // last such answer that came with one is kept here and goes into the result next to that count (a query that
    // threw has none, so the code can be an earlier answer's, or missing). E_UNEXPECTED there also stands for a
    // list this could not read (not an array, or an entry without an id), not only for the platform's own answer.
    long listing_unknown = 0;
    const auto unknown = [&](long hr) { listing_unknown = hr; return -1; };
    if (hcs)
        api.vm_listed = [&]() -> int {
            Json systems;
            if (const auto listed = hcs->enumerate(systems, 5000); FAILED(listed) || !systems.is_array())
                return unknown(FAILED(listed) ? listed : E_UNEXPECTED);
            bool present = false;
            for (const auto& system : systems) {
                if (!system.is_object() || !system.contains("Id") || !system["Id"].is_string() ||
                    system["Id"].get_ref<const std::string&>().empty()) return unknown(E_UNEXPECTED);
                if (listed_id(system["Id"].get<std::string>()) == own_listed_id) present = true;
            }
            if (present) return 1;
            // Not in the list: "gone" only when the platform also does not know the VM by its id (the way a
            // reconcile decides it, workspace_reconcile.cpp). Any other answer is "unknown".
            ComputeSystem system;
            Json detail = Json::object();
            const auto opened = hcs->open_existing(own_listed_id, system, detail);
            if (opened >= 0) return 1;
            return opened == kHcsSystemNotFound ? 0 : unknown(opened);
        };
    api.storage_id = [&](void* handle) {
        GUID id{};
        const auto hr = seh_call([&] { return id_s(handle, &id); });
        if (FAILED(hr)) throw Error("storage_id_failed", "Could not record created storage identity");
        return guid_to_utf8(id);
    };
    api.create_container = [&](void* handle, void** out) {
        props.storage_handle = reinterpret_cast<unsigned long long>(handle);
        return seh_call([&] { return create_c(&container, client_id, &props, nullptr, 0xF00FFu, out); });
    };
    api.register_notifications = [&](void* handle) { return seh_call([&] {
        return notifications(handle, reinterpret_cast<void*>(&container_notify_stub), nullptr); }); };
    api.create_activity = [&](void* handle, void** out) {
        return seh_call([&] { return create_a(handle, kCmsActivityManagedWindowsVMDefault, out); }); };
    api.start_activity = [&](void* handle) { return seh_call([&] {
        return start_a(handle, reinterpret_cast<void*>(&container_notify_stub), nullptr); }); };
    api.has_started = [&](void* handle, int* running) { return seh_call([&] { return started_c(handle, running); }); };
    api.terminate = [&](void* handle) { return seh_call([&] { return term_c(handle, 0, 0); }); };
    api.close_activity = [&](void** handle) { return seh_call([&] { return close_a(handle); }); };
    api.close_container = [&](void** handle) { return seh_call([&] { return close_c(handle); }); };
    api.delete_storage = [&](void* handle) { return seh_call([&] { return delete_s(handle); }); };
    api.close_storage = [&](void** handle) { return seh_call([&] { return close_s(handle); }); };
    // Kernel debugging (D-20261104-05): serial on COM1 only; no test signing and no boot debugger, so the
    // guest boots as it otherwise would and simply accepts a kernel debugger on the pipe.
    CmsSerialDebug serial{kernel_debug_pipe.c_str(), nullptr};
    CmsDebugConfiguration debug{1, 0, &serial, 0, 0};
    if (set_debug) {
        api.enable_debug = [&, set_debug](void* handle) {
            CmsDebugTarget target{1, 0, handle};
            return seh_call([&] { return set_debug(&target, &debug); });
        };
        api.disable_debug = [set_debug](void* handle) {
            CmsDebugTarget target{1, 0, handle};
            return seh_call([&] { return set_debug(&target, nullptr); });
        };
    }
    auto result = run_cms_lifetime(api, lifetime, guid_to_utf8(container), layer_id, events);
    if (result.contains("vm_listing_unknown") && listing_unknown)
        result["vm_listing_unknown_hresult"] = hex_code(static_cast<unsigned long>(listing_unknown));
    if (set_debug) result["kernel_debug_pipe"] = "\\\\.\\pipe\\" + utf8(kernel_debug_pipe);
    result["client_id"] = client_id;
    result["activity_id"] = kCmsActivityManagedWindowsVMDefault;
    result["control_bind_scope"] = "new-owned-container/LocalSystem";
    result["control_wildcard_binds"] = false;
    result["rdp_access_sids"] = static_cast<unsigned>(rdp_access_sids.size());
    result["hvsocket_entries"] = rdp_access_sids.empty() ? 2 : egress_service ? 5 : 4;
    result["live_view_service"] = true;
    result["egress_service"] = egress_service;
    return result;
}
}

Json probe_cms_create_container(const std::string& layer_id, int client_id,
                                unsigned long long memory_mb, const std::wstring& friendly_name,
                                bool keep, bool start_activity, unsigned hold_seconds,
                                const std::vector<std::wstring>& rdp_access_sids,
                                bool restore, const std::string& deployment_guid, bool mirror_networks,
                                const std::function<void(const Json&)>& on_status,
                                const CmsLifetime* lifetime, bool egress_service,
                                const std::wstring& kernel_debug_pipe, const CmsStorageChoice& storage_choice) {
    if (lifetime) {
        if (keep || !start_activity || !on_status || restore || mirror_networks)
            throw Error("invalid_arguments", "Managed lifetime uses owned cold start, isolated network and explicit cancellation");
        return managed_container(layer_id, client_id, memory_mb, friendly_name, *lifetime, on_status, rdp_access_sids,
                                 egress_service, kernel_debug_pipe, storage_choice);
    }
    if (storage_choice.keep || !storage_choice.reopen_id.empty())
        throw Error("invalid_arguments", "A kept VM belongs to managed workspaces only");
    if (egress_service) throw Error("invalid_arguments", "The egress relay belongs to managed workspaces only");
    if (!kernel_debug_pipe.empty()) throw Error("invalid_arguments", "Kernel debugging belongs to managed workspaces only");
    const uint64_t hold_iters = (static_cast<uint64_t>(hold_seconds) * 1000u) / 1500u + 1;
    const auto startup_deadline = GetTickCount64() + (lifetime ? lifetime->startup_timeout_ms : 0);
    if (lifetime && (keep || !start_activity || !on_status))
        throw Error("invalid_arguments", "Managed lifetime requires start, cleanup and a durable status observer");
    // The product's stable instance id, generated by us and kept in the record. It is deliberately
    // separate from the compute system's own GUID (container_guid, assigned at create and used by HCS):
    // the product id outlives any one running compute system, which is P4-01's second criterion.
    const std::string product_instance_id = guid_to_utf8(new_guid());
    // Publish only identity/lifecycle facts while the activity reference is still held.
    // A failing observer must never unwind across live CmService handles.
    bool status_stream_failed = false;
    const auto emit_status = [&](const char* phase, const GUID& cid) noexcept {
        if (!on_status) return;
        try {
            on_status(Json{{"kind", "dbi.container-event"}, {"phase", phase},
                           {"instance_id", product_instance_id}, {"container_id", guid_to_utf8(cid)},
                           {"layer_id", layer_id}, {"holder_pid", GetCurrentProcessId()}, {"at", utc_now()}});
        } catch (...) { status_stream_failed = true; }
    };
    Json detail{{"kind", "dbi.cms-container-probe"}, {"client_id", client_id}, {"hold_seconds", hold_seconds},
                {"instance_id", product_instance_id}, {"layer_id", layer_id}, {"memory_mb", memory_mb},
                {"friendly_name", utf8(friendly_name)}, {"start_activity", start_activity},
                {"mirror_networks", mirror_networks}};
    if (client_id < 1 || client_id > 32) throw Error("invalid_arguments", "a CmService client id is 1..32");
    GUID layer_guid{};
    if (FAILED(CLSIDFromString((L"{" + wide(layer_id) + L"}").c_str(), &layer_guid)))
        throw Error("invalid_arguments", "--layer-id is not a GUID: " + layer_id);

    const HMODULE cm = LoadLibraryExW(L"cmclient.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!cm) { detail["cmclient_loaded"] = false; detail["load_error"] = hex_code(GetLastError()); return detail; }
    const auto create_storage = reinterpret_cast<PfnCreateStorage>(GetProcAddress(cm, "CmsCreateStorage"));
    const auto delete_storage = reinterpret_cast<PfnDeleteStorage>(GetProcAddress(cm, "CmsDeleteStorage"));
    const auto close_storage = reinterpret_cast<PfnCloseStorage>(GetProcAddress(cm, "CmsCloseStorage"));
    const auto get_storage_id = reinterpret_cast<PfnGetStorageId>(GetProcAddress(cm, "CmsGetStorageId"));
    const auto open_storage = reinterpret_cast<PfnOpenStorage>(GetProcAddress(cm, "CmsOpenStorage"));
    const auto create_container = reinterpret_cast<PfnCreateContainer>(GetProcAddress(cm, "CmsCreateContainer"));
    const auto map_storage = reinterpret_cast<PfnMapStorage>(GetProcAddress(cm, "CmsMapStorageToContainer"));
    const auto shutdown = reinterpret_cast<PfnShutdown>(GetProcAddress(cm, "CmsInitiateShutdownContainer"));
    const auto close_container = reinterpret_cast<PfnCloseContainer>(GetProcAddress(cm, "CmsCloseContainer"));
    const auto open_container = reinterpret_cast<PfnOpenContainer>(GetProcAddress(cm, "CmsOpenContainer"));
    const auto terminate = reinterpret_cast<PfnTerminate>(GetProcAddress(cm, "CmsTerminateContainer"));
    const auto create_activity = reinterpret_cast<PfnCreateActivity>(GetProcAddress(cm, "CmsCreateActivity"));
    const auto start_activity_async = reinterpret_cast<PfnStartActivityAsync>(GetProcAddress(cm, "CmsStartActivityAsync"));
    const auto has_started = reinterpret_cast<PfnHasContainerStarted>(GetProcAddress(cm, "CmsHasContainerStarted"));
    const auto close_activity = reinterpret_cast<PfnCloseActivity>(GetProcAddress(cm, "CmsCloseActivity"));
    const auto register_notifications = reinterpret_cast<PfnRegisterNotifications>(GetProcAddress(cm, "CmsRegisterForContainerNotifications"));
    detail["exports"] = Json{{"CmsCreateStorage", create_storage != nullptr},
                             {"CmsCreateContainer", create_container != nullptr},
                             {"CmsMapStorageToContainer", map_storage != nullptr},
                             {"CmsCloseContainer", close_container != nullptr},
                             {"CmsCreateActivity", create_activity != nullptr},
                             {"CmsStartActivityAsync", start_activity_async != nullptr},
                             {"CmsHasContainerStarted", has_started != nullptr},
                             {"CmsCloseActivity", close_activity != nullptr}};
    if (!create_storage || !create_container || !map_storage) { FreeLibrary(cm); return detail; }
    if (lifetime && (!delete_storage || !close_storage || !get_storage_id || !close_container ||
                     !terminate || !create_activity || !start_activity_async || !has_started || !close_activity ||
                     !register_notifications)) {
        detail["error"] = {{"code", "lifecycle_exports_missing"}};
        FreeLibrary(cm);
        return detail;
    }
    if (lifetime && lifetime->stop.stop_requested()) {
        detail["cleaned_up"] = true;
        FreeLibrary(cm);
        return detail;
    }

    // 1) storage from our layer (carries the layer; H-120 shows this succeeds)
    CmsStorageProperties sprops{};
    sprops.layer_id = layer_guid;
    void* storage = nullptr;
    const HRESULT sh = seh_call([&] { return create_storage(client_id, &sprops, &storage); });
    detail["create_storage_hresult"] = hex_code(static_cast<unsigned long>(sh));
    if (FAILED(sh) || !storage) { FreeLibrary(cm); return detail; }
    detail["storage_created"] = true;
    if (lifetime) {
        GUID storage_guid{};
        const HRESULT id_hr = seh_call([&] { return get_storage_id(storage, &storage_guid); });
        detail["get_storage_id_hresult"] = hex_code(static_cast<unsigned long>(id_hr));
        if (SUCCEEDED(id_hr)) {
            detail["storage_id"] = guid_to_utf8(storage_guid);
            try { on_status(Json{{"phase", "storage_created"}, {"storage_id", detail["storage_id"]},
                                 {"layer_id", layer_id}, {"at", utc_now()}}); }
            catch (...) { status_stream_failed = true; }
        }
        if (FAILED(id_hr) || status_stream_failed || lifetime->stop.stop_requested()) {
            const HRESULT deleted = seh_call([&] { return delete_storage(storage); });
            const HRESULT closed = seh_call([&] { return close_storage(&storage); });
            detail["delete_storage_hresult"] = hex_code(static_cast<unsigned long>(deleted));
            detail["cleaned_up"] = SUCCEEDED(deleted) && SUCCEEDED(closed);
            detail["error"] = {{"code", "storage_identity_not_committed"}};
            FreeLibrary(cm);
            return detail;
        }
    }

    // 2) empty container with the reconstructed props
    CmsContainerProperties props{};
    props.friendly_name = friendly_name.c_str();
    props.friendly_name2 = friendly_name.c_str();
    props.field_08 = 9;
    props.field_0c = 1;
    props.type_guid = &kContainerTypeGuid;
    props.memory_mb = memory_mb;
    props.field_58 = 2;
    // -mirrornetworks (binary-analyst aea90877): bit0 of field_58. The capture had bit0=0 (2=0b10); setting it
    // makes CmService StartMirroredNetworking at create so the VM gets host-mirrored networking (otherwise the
    // container has only loopback - no NIC). Off by default (the isolated windowless product is unchanged).
    if (mirror_networks) props.field_58 |= 1;  // (echoed in the initial detail{} above, so all return paths record it)
    props.field_68 = 2;
    props.field_6c = 1;
    // Mode 2 (create-with-storage) attaches the layer's storage at create time - the path the platform
    // uses for a VM, and the one that lets CmsCreateActivity leave the INVALID_STATE that mode 1 + a
    // separate (failing) map left the container in (H-152 -> H-153). Mode 1 stays the default so the
    // create+map diagnostic still runs when a boot is not asked for.
    if (restore) {
        // Warm-restore path (H-200): the orchestrator (ContainerOrchestrator::CreateContainer 0x18007695C)
        // reads the 16 bytes at props+0x78 as the DEPLOYMENT GUID, looks up a DeploymentProfile for it, and
        // only then (profile found, no debug cfg, proc-count ok) picks the profile's Zygote handle ->
        // create-type 3 -> RestoreState.TemplateSystemId (warm, logged-in). Mode-2 (which we used) instead
        // writes the storage handle into that same +0x78 slot, so the GUID was garbage and the lookup fell
        // through to a plain Layer (cold, services-only). So for restore we use mode 1 (the profile's Zygote
        // supplies the boot storage via CreateDifferencingStorage) and write the deployment GUID into
        // props+0x78..0x88 (storage_handle + field_80 are contiguous = a 16-byte GUID slot).
        GUID dep_guid = layer_guid;  // default: key the profile by the layer GUID
        if (!deployment_guid.empty())
            CLSIDFromString((L"{" + wide(deployment_guid) + L"}").c_str(), &dep_guid);
        props.create_mode = 1;
        static_assert(offsetof(CmsContainerProperties, storage_handle) == 0x78, "deployment GUID at +0x78");
        std::memcpy(&props.storage_handle, &dep_guid, sizeof(GUID));  // 16B across storage_handle+field_80
        detail["container_create_mode"] = 1;
        detail["restore"] = true;
        detail["deployment_guid"] = guid_to_utf8(dep_guid);
    } else if (start_activity) {
        props.create_mode = 2;
        props.storage_handle = reinterpret_cast<unsigned long long>(storage);
        detail["container_create_mode"] = 2;
    } else {
        props.create_mode = 1;
        detail["container_create_mode"] = 1;
    }
    // props+0x48 (rdp access sids): when provided, build the [u64 count][u64 ptr * count] blob CmService
    // reads into EnhancedModeVideo.ConnectionOptions.AccessSids - the ACL on \\.\pipe\<system id>. Format
    // reverse-engineered from cmdiag's SetupVirtualMachineProperties and confirmed byte-for-byte against a
    // Sandbox create capture (p423: count=1 then a ptr to a null-terminated wide user SID). Each ptr points
    // at a stable wide SID string in rdp_access_sids (a caller-owned const ref); rdp_blob and those strings
    // must outlive create_container, so the blob lives here across the retry loop. hvsocket (+0x50) stays
    // null - the befcbc10 channel does not need the platform's service table.
    std::vector<unsigned long long> rdp_blob;
    std::wstring hv_sddl;       // kept alive across the create loop (props.hvsocket points into it)
    HvSocketProps hv{};
    if (!rdp_access_sids.empty()) {
        rdp_blob.push_back(rdp_access_sids.size());
        for (const auto& sid : rdp_access_sids)
            rdp_blob.push_back(reinterpret_cast<unsigned long long>(sid.c_str()));
        props.owner_sid = rdp_blob.data();
        detail["rdp_access_sids"] = static_cast<unsigned>(rdp_access_sids.size());
        // props+0x50 (hvsocket): the enhanced-session viewer connects over the VMBus socket, which CmService
        // only opens when the create doc carries Devices.HvSocket.HvSocketConfig. That config comes from this
        // structure (H-127, p423): a connect/bind SDDL granting SYSTEM + the rdp SID, and the two enhanced-
        // session RDP service ids with AllowWildcardBinds. Grant the first rdp SID (the viewer's user).
        hv_sddl = L"D:P(A;;FA;;;SY)(A;;FA;;;SY)(A;;FA;;;" + rdp_access_sids.front() + L")";
        hv.connect_sd = hv_sddl.c_str();
        hv.bind_sd = hv_sddl.c_str();
        hv.count = 2;
        hv.entries[0] = HvServiceEntry{kRdpService1, 0, 0, 1};
        hv.entries[1] = HvServiceEntry{kRdpService2, 0, 0, 1};
        hv.trailer = 0;
        props.hvsocket = &hv;
        detail["hvsocket_config"] = true;
    }
    // Retry on 0x80070522 (ERROR_PRIVILEGE_NOT_HELD): that failure is an intermittent, state-dependent
    // block that clears when the container client id cycles (H-133 showed it is per-client_id, though
    // not perfectly). Cycle 1..32 with brief waits until the create takes.
    GUID container_guid{};
    void* out = nullptr;  // the container HANDLE written to the 6th arg (H-154), used for the activity
    HRESULT ch = E_FAIL;
    Json attempt_log = Json::array();
    for (int tc = client_id, n = 0; n < 16; ++tc, ++n) {
        if (lifetime && (lifetime->stop.stop_requested() || GetTickCount64() >= startup_deadline)) break;
        const int cc = ((tc - 1) % 32) + 1;
        container_guid = new_guid();
        out = nullptr;
        ch = seh_call([&] { return create_container(&container_guid, cc, &props, nullptr, 0xF00FFu, &out); });
        attempt_log.push_back(Json{{"client_id", cc}, {"hresult", hex_code(static_cast<unsigned long>(ch))}});
        if (static_cast<unsigned long>(ch) != 0x80070522UL) break;
        Sleep(1500);
    }
    detail["create_attempts"] = attempt_log;
    detail["container_guid"] = guid_to_utf8(container_guid);
    detail["create_container_hresult"] = hex_code(static_cast<unsigned long>(ch));
    detail["container_created"] = SUCCEEDED(ch);
    bool created_reported = false;
    const auto emit_created = [&] {
        if (SUCCEEDED(ch) && !created_reported) { emit_status("created", container_guid); created_reported = true; }
    };

    void* container = out;    // the create handle (closed at the end)
    void* opened = nullptr;   // a mappable container handle opened by id
    bool vm_started = false;  // set true only if start_activity actually booted a VM (for honest cleanup)
    void* storage_open = nullptr;  // a mappable storage handle opened by id
    bool activity_attempted = false;

    // Start the activity IMMEDIATELY after create, before any open/map round-trips (H-154: MWVM does
    // create -> CmsCreateActivity in one critical section). A mode-2 create auto-boots within ~1s, so a
    // later activity call lands after the container has transitioned and returns 0x8007139f (observed
    // p454-p458). Hold the activity handle while polling, so the running reference keeps the VM alive.
    if (start_activity && SUCCEEDED(ch) && container && create_activity && start_activity_async) {
        activity_attempted = true;
        // Enable container notifications first (H-156): CmsCreateActivity returns 0x8007139f until the
        // container's notifications-enabled byte is set, which this call does via the service. MWVM does
        // this right after create.
        if (register_notifications) {
            const HRESULT rh = seh_call([&] { return register_notifications(container, reinterpret_cast<void*>(&container_notify_stub), nullptr); });
            detail["register_notifications_hresult"] = hex_code(static_cast<unsigned long>(rh));
        } else {
            detail["register_notifications_hresult"] = "export_missing";
        }
        void* activity = nullptr;
        const HRESULT ah = seh_call([&] { return create_activity(container, kCmsActivityManagedWindowsVMDefault, &activity); });
        detail["early_create_activity_hresult"] = hex_code(static_cast<unsigned long>(ah));
        if (SUCCEEDED(ah) && activity) {
            const HRESULT sth = seh_call([&] { return start_activity_async(activity, reinterpret_cast<void*>(&container_notify_stub), nullptr); });
            detail["early_start_activity_hresult"] = hex_code(static_cast<unsigned long>(sth));
            // Do not place synchronous I/O between create and immediate activity acquisition.
            emit_created();
            // vm_started drives conservative cleanup: a successful start call hands the VM to CmService,
            // so terminate even if polling never confirmed it. It is NOT the same as "the VM actually ran".
            if (SUCCEEDED(sth)) vm_started = true;
            std::string outcome = "not_polled";
            bool observed_running = false;
            if (has_started) {
                Json poll = Json::array();
                bool query_ok = false, ever = false, dropped = false;
                // Hold the running reference up to ~45s, but stop early once the VM, having started, stops
                // (dropped): that measures how long it stays up while we hold the reference. If it stops
                // well before 45s, the running reference does not keep the guest alive (H-157/H-158).
                bool timed_out = false;
                for (uint64_t i = 0; (lifetime || i < hold_iters) && !dropped; ++i) {
                    if (lifetime && (lifetime->stop.stop_requested() || status_stream_failed)) break;
                    if (lifetime && !ever && GetTickCount64() >= startup_deadline) { timed_out = true; break; }
                    int s = 0;
                    const HRESULT hh = seh_call([&] { return has_started(container, &s); });
                    if (!lifetime || poll.size() < 256)
                        poll.push_back(Json{{"t_ms", i * (lifetime ? 250 : 1500)},
                                            {"hresult", hex_code(static_cast<unsigned long>(hh))}, {"started", s}});
                    if (SUCCEEDED(hh)) {
                        query_ok = true;
                        if (s) { if (!ever) emit_status("running", container_guid); ever = true; }
                        else if (ever) { emit_status("stopped", container_guid); dropped = true; }
                    }
                    if (lifetime && FAILED(hh)) { query_ok = false; break; }
                    Sleep(lifetime ? 250 : 1500);
                }
                observed_running = ever;
                outcome = timed_out ? "startup_timeout" : (!query_ok ? "query_failed" : (dropped ? "started_then_stopped"
                           : (ever ? (lifetime ? "held_until_cancelled" : "held_running") : "never_started")));
                if (lifetime && (timed_out || !query_ok || dropped || status_stream_failed))
                    detail["error"] = {{"code", status_stream_failed ? "status_record_failed" : outcome}};
                detail["early_has_started_poll"] = poll;
            }
            detail["early_start_outcome"] = outcome;
            // Honest: "container_started" is what we actually observed running, not merely that the async
            // start call returned S_OK (reviewer note). Keep the raw start hresult separately above.
            detail["container_started"] = observed_running;
            detail["activity_path"] = "immediate";
            emit_status("releasing", container_guid);  // readiness ends BEFORE the reference is closed
            if (close_activity) seh_call([&] { return close_activity(&activity); });  // release reference last
        } else if (activity && close_activity) {
            seh_call([&] { return close_activity(&activity); });
        }
    }

    // Managed mode attached its storage during create. Do not run the research
    // probe's alternate map forms after releasing the activity.
    if (SUCCEEDED(ch) && open_container && !lifetime) {
        // Open the container by its id to get a handle map accepts. cmdiag's ContainerHelper passes a
        // constant 2 as the 2nd arg (not the create client_id) and MAXIMUM_ALLOWED as the access.
        const HRESULT oh = seh_call([&] { return open_container(&container_guid, 2, 0x02000000, &opened); });
        detail["open_container_hresult"] = hex_code(static_cast<unsigned long>(oh));

        // Open the STORAGE by id too: map wants an opened storage handle, not the create handle (H-129).
        if (get_storage_id && open_storage) {
            GUID sguid{};
            const HRESULT gh = seh_call([&] { return get_storage_id(storage, &sguid); });
            detail["get_storage_id_hresult"] = hex_code(static_cast<unsigned long>(gh));
            if (SUCCEEDED(gh)) detail["storage_id"] = guid_to_utf8(sguid);
            if (SUCCEEDED(gh)) {
                const HRESULT osh = seh_call([&] { return open_storage(&sguid, client_id, &storage_open); });
                detail["open_storage_hresult"] = hex_code(static_cast<unsigned long>(osh));
            }
        }

        // diagnostic: the opaque handle layouts, to find where the mappable context handle sits.
        detail["dump_create_storage"] = dump_handle(storage);
        detail["dump_open_storage"] = dump_handle(storage_open);
        detail["dump_create_container"] = dump_handle(container);
        detail["dump_open_container"] = dump_handle(opened);

        if (SUCCEEDED(ch)) {
            // 3) map. CmsMapStorageToContainer reads v9=*(a1+8) and v8=*a2. The container RPC context
            // handle sits at +0x18 of a container handle (what CmsTerminate reads at +24); the storage
            // one at +0x00 of a storage handle (what CmsCloseStorage reads). Try the create and the
            // opened handles in both slots - the diagnostic reports which form the service accepts.
            auto c10 = [](void* h) -> void* { return h ? static_cast<char*>(h) + 0x10 : nullptr; };
            void* cwrap_open[2] = {nullptr, opened};
            void* cwrap_create[2] = {nullptr, container};
            struct Form { const char* name; void* a1; void* a2; };
            const Form forms[] = {
                {"a1=createC+0x10 a2=createS", c10(container), storage},
                {"a1=openC+0x10 a2=openS",     c10(opened),    storage_open},
                {"a1=createC+0x10 a2=openS",   c10(container), storage_open},
                {"a1=openC+0x10 a2=createS",   c10(opened),    storage},
                {"a1=cwrap(openC) a2=openS",   cwrap_open,     storage_open},
                {"a1=cwrap(createC) a2=createS", cwrap_create, storage},
            };
            Json map_attempts = Json::array();
            bool mapped = false;
            for (const auto& f : forms) {
                if (!f.a1 || !f.a2) continue;
                const HRESULT mh = seh_call([&] { return map_storage(f.a1, f.a2, L""); });
                map_attempts.push_back(Json{{"form", f.name}, {"hresult", hex_code(static_cast<unsigned long>(mh))}});
                if (SUCCEEDED(mh)) { mapped = true; detail["map_form"] = f.name; detail["map_storage_hresult"] = hex_code(static_cast<unsigned long>(mh)); break; }
            }
            detail["map_attempts"] = map_attempts;
            detail["mapped"] = mapped;

            // 4) boot (H-151). Create the VM-default activity on the container and start it; CmService
            // then drives HcsCreate/StartComputeSystem itself. Try the opened handle first (registered,
            // the one map/terminate use), then the create handle. Poll CmsHasContainerStarted.
            if (start_activity && !activity_attempted) {
                if (!create_activity || !start_activity_async) {
                    detail["start_skipped"] = "CmsCreateActivity/CmsStartActivityAsync not exported";
                } else {
                    Json act_log = Json::array();
                    void* activity = nullptr;
                    HRESULT ah = E_FAIL;
                    void* used_container = nullptr;
                    // The create HANDLE (with access 0xF00FF, H-154) is what MWVM hands to CmsCreateActivity,
                    // so try it first; fall back to the opened handle.
                    for (void* handle : {container, opened}) {
                        if (!handle) continue;
                        activity = nullptr;
                        ah = seh_call([&] { return create_activity(handle, kCmsActivityManagedWindowsVMDefault, &activity); });
                        act_log.push_back(Json{{"handle", handle == container ? "create" : "opened"},
                                               {"hresult", hex_code(static_cast<unsigned long>(ah))}});
                        if (SUCCEEDED(ah) && activity) { used_container = handle; break; }
                        if (activity && close_activity) { seh_call([&] { return close_activity(&activity); }); activity = nullptr; }
                    }
                    detail["create_activity_attempts"] = act_log;
                    detail["create_activity_hresult"] = hex_code(static_cast<unsigned long>(ah));
                    if (SUCCEEDED(ah) && activity) {
                        const HRESULT sth = seh_call([&] { return start_activity_async(activity, reinterpret_cast<void*>(&container_notify_stub), nullptr); });
                        detail["start_activity_hresult"] = hex_code(static_cast<unsigned long>(sth));
                        emit_created();
                        if (SUCCEEDED(sth)) vm_started = true;
                        // Hold the activity handle open and keep polling for ~45s. Holding the running
                        // reference is what keeps the VM alive (H-154); if the container stays "started"
                        // past the ~14s at which an unheld boot self-terminated (H-153), persistence holds.
                        std::string outcome = "not_polled";
                        unsigned long last_hh = 0;
                        if (has_started && used_container) {
                            Json poll = Json::array();
                            bool query_ok = false, ever_started = false, dropped = false;
                            for (uint64_t i = 0; i < hold_iters && !dropped; ++i) {
                                int s = 0;
                                const HRESULT hh = seh_call([&] { return has_started(used_container, &s); });
                                last_hh = static_cast<unsigned long>(hh);
                                poll.push_back(Json{{"t_s", i * 15 / 10}, {"hresult", hex_code(last_hh)}, {"started", s}});
                                if (SUCCEEDED(hh)) {
                                    query_ok = true;
                                    if (s) { if (!ever_started) emit_status("running", container_guid); ever_started = true; }
                                    else if (ever_started) { emit_status("stopped", container_guid); dropped = true; }
                                }
                                Sleep(1500);
                            }
                            outcome = !query_ok ? "query_failed" : (dropped ? "started_then_stopped"
                                       : (ever_started ? "held_running_45s" : "never_started"));
                            detail["has_started_poll"] = poll;
                            detail["has_started_last_hresult"] = hex_code(last_hh);
                        }
                        detail["start_outcome"] = outcome;
                        detail["container_started"] = outcome == "held_running_45s" || outcome == "started_then_stopped";
                        // Release the running reference last (this is what triggers teardown, H-154).
                        emit_status("releasing", container_guid);
                        if (close_activity) seh_call([&] { return close_activity(&activity); });
                    }
                }
            }
        }
    }

    emit_created();
    // cleanup (unless keeping): shut down + close container, delete + close storage.
    if (!keep) {
        // Terminate removes the container; a close alone leaves it registered and the next create
        // then fails 0x80070522. Terminate the mappable (opened) handle, else the create handle.
        void* to_term = opened ? opened : container;
        HRESULT th = E_FAIL;
        bool terminated = false;
        if (to_term && terminate) { th = seh_call([&] { return terminate(to_term, 0, 0); }); terminated = SUCCEEDED(th); }
        else if (to_term && shutdown) { th = seh_call([&] { return shutdown(to_term, 0); }); terminated = SUCCEEDED(th); }
        detail["terminate_hresult"] = hex_code(static_cast<unsigned long>(th));
        if (opened && close_container) seh_call([&] { return close_container(&opened); });
        if (container && close_container) seh_call([&] { return close_container(&container); });
        if (storage_open && close_storage) seh_call([&] { return close_storage(&storage_open); });
        // Do not delete the storage out from under a VM that terminate failed to stop.
        HRESULT deleted = E_FAIL, closed = E_FAIL;
        // A create-with-storage may have started boot even if activity acquisition
        // failed. Any created container must be terminated before storage deletion.
        if (delete_storage && (!SUCCEEDED(ch) || terminated))
            deleted = seh_call([&] { return delete_storage(storage); });
        if (close_storage) closed = seh_call([&] { return close_storage(&storage); });
        detail["delete_storage_hresult"] = hex_code(static_cast<unsigned long>(deleted));
        detail["close_storage_hresult"] = hex_code(static_cast<unsigned long>(closed));
        // Honest: a container was registered whenever create succeeded, so "cleaned_up" tracks whether
        // terminate actually removed it - not just whether we booted a VM. A left-over container makes
        // the next create fail 0x80070522, so reporting a failed terminate as cleaned_up would hide it.
        detail["cleaned_up"] = (!SUCCEEDED(ch) || terminated) && SUCCEEDED(deleted) && SUCCEEDED(closed);
        if (SUCCEEDED(ch) && !terminated) detail["warning"] = "container not confirmed terminated; it may remain registered (next create may get 0x80070522) or a VM may still run";
    } else {
        detail["kept"] = true;
    }
    // Keep cmclient mapped when we set up a notification subscription (activity_attempted): an in-flight
    // WNF/threadpool notification firing after FreeLibrary would call into unmapped cmclient code
    // (use-after-unload). Leaking the module for the short remaining process lifetime is the safe choice.
    if (!(keep && SUCCEEDED(ch)) && !activity_attempted) FreeLibrary(cm);
    if (SUCCEEDED(ch)) emit_status("holder_finished", container_guid);
    if (status_stream_failed) detail["status_stream_failed"] = true;
    return detail;
}

Json hold_existing_container(const std::string& container_id, int client_id, unsigned hold_seconds) {
    Json detail{{"kind", "dbi.cms-hold-existing"}, {"container_id", container_id},
                {"client_id", client_id}, {"hold_seconds", hold_seconds}};
    if (client_id < 1 || client_id > 32) throw Error("invalid_arguments", "a CmService client id is 1..32");
    GUID guid{};
    if (FAILED(CLSIDFromString((L"{" + wide(container_id) + L"}").c_str(), &guid)))
        throw Error("invalid_arguments", "--container-id is not a GUID: " + container_id);
    const HMODULE cm = LoadLibraryExW(L"cmclient.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!cm) { detail["cmclient_loaded"] = false; detail["load_error"] = hex_code(GetLastError()); return detail; }
    const auto open_container = reinterpret_cast<PfnOpenContainer>(GetProcAddress(cm, "CmsOpenContainer"));
    const auto register_notifications = reinterpret_cast<PfnRegisterNotifications>(GetProcAddress(cm, "CmsRegisterForContainerNotifications"));
    const auto create_activity = reinterpret_cast<PfnCreateActivity>(GetProcAddress(cm, "CmsCreateActivity"));
    const auto start_activity_async = reinterpret_cast<PfnStartActivityAsync>(GetProcAddress(cm, "CmsStartActivityAsync"));
    const auto has_started = reinterpret_cast<PfnHasContainerStarted>(GetProcAddress(cm, "CmsHasContainerStarted"));
    const auto close_activity = reinterpret_cast<PfnCloseActivity>(GetProcAddress(cm, "CmsCloseActivity"));
    const auto close_container = reinterpret_cast<PfnCloseContainer>(GetProcAddress(cm, "CmsCloseContainer"));
    detail["exports"] = Json{{"CmsOpenContainer", open_container != nullptr},
                             {"CmsCreateActivity", create_activity != nullptr},
                             {"CmsStartActivityAsync", start_activity_async != nullptr}};
    if (!open_container || !create_activity || !start_activity_async) { FreeLibrary(cm); return detail; }

    // Open the platform-created container by its id (cmdiag passes a constant 2 and MAXIMUM_ALLOWED access).
    void* opened = nullptr;
    const HRESULT oh = seh_call([&] { return open_container(&guid, 2, 0x02000000, &opened); });
    detail["open_container_hresult"] = hex_code(static_cast<unsigned long>(oh));
    if (FAILED(oh) || !opened) { FreeLibrary(cm); return detail; }

    // Enable notifications, then take our own activity reference and hold it. This is the same sequence
    // create-cms uses, but on a container we did not create - it adds a reference to the platform's VM.
    if (register_notifications) {
        const HRESULT rh = seh_call([&] { return register_notifications(opened, reinterpret_cast<void*>(&container_notify_stub), nullptr); });
        detail["register_notifications_hresult"] = hex_code(static_cast<unsigned long>(rh));
    }
    void* activity = nullptr;
    const HRESULT ah = seh_call([&] { return create_activity(opened, kCmsActivityManagedWindowsVMDefault, &activity); });
    detail["create_activity_hresult"] = hex_code(static_cast<unsigned long>(ah));
    if (SUCCEEDED(ah) && activity) {
        const HRESULT sth = seh_call([&] { return start_activity_async(activity, reinterpret_cast<void*>(&container_notify_stub), nullptr); });
        detail["start_activity_hresult"] = hex_code(static_cast<unsigned long>(sth));
        const int iters = static_cast<int>((hold_seconds * 1000u) / 1500u) + 1;
        Json poll = Json::array();
        bool query_ok = false, ever = false, dropped = false;
        for (int i = 0; i < iters && !dropped; ++i) {
            int s = 0;
            const HRESULT hh = has_started ? seh_call([&] { return has_started(opened, &s); }) : E_NOTIMPL;
            poll.push_back(Json{{"t_ms", i * 1500}, {"hresult", hex_code(static_cast<unsigned long>(hh))}, {"started", s}});
            if (SUCCEEDED(hh)) { query_ok = true; if (s) ever = true; else if (ever) dropped = true; }
            Sleep(1500);
        }
        detail["hold_poll"] = poll;
        detail["outcome"] = !query_ok ? "query_failed" : (dropped ? "started_then_stopped"
                             : (ever ? "held" : "never_started"));
        if (close_activity) seh_call([&] { return close_activity(&activity); });  // release the reference last
    } else if (activity && close_activity) {
        seh_call([&] { return close_activity(&activity); });
    }
    if (opened && close_container) seh_call([&] { return close_container(&opened); });
    // Leak cmclient: a notification firing after FreeLibrary would call unmapped code (same reason as above).
    return detail;
}

bool valid_kernel_debug_pipe(const std::wstring& name) {
    return !name.empty() && name.size() <= 80 &&
           name.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") == std::wstring::npos;
}
bool kernel_debug_available() {
    // Kept loaded for the process lifetime, like the other cmclient users here.
    const HMODULE cm = LoadLibraryExW(L"cmclient.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return cm && GetProcAddress(cm, "CmsInternalSetDebugConfiguration") != nullptr;
}

Json delete_cms_storage(const std::string& storage_id, int client_id, bool disable_debug) {
    Json detail{{"storage_id", storage_id}, {"client_id", client_id}, {"opened", false}, {"deleted", false}};
    if (client_id < 1 || client_id > 32) throw Error("invalid_arguments", "a CmService client id is 1..32");
    GUID id{};
    if (FAILED(CLSIDFromString((L"{" + wide(storage_id) + L"}").c_str(), &id)))
        throw Error("invalid_arguments", "storage id is not a GUID: " + storage_id);
    // Kept loaded for the process lifetime, like the other cmclient users here.
    const HMODULE cm = LoadLibraryExW(L"cmclient.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!cm) { detail["load_error"] = hex_code(GetLastError()); return detail; }
    const auto open_storage = reinterpret_cast<PfnOpenStorage>(GetProcAddress(cm, "CmsOpenStorage"));
    const auto delete_storage = reinterpret_cast<PfnDeleteStorage>(GetProcAddress(cm, "CmsDeleteStorage"));
    const auto close_storage = reinterpret_cast<PfnCloseStorage>(GetProcAddress(cm, "CmsCloseStorage"));
    if (!open_storage || !delete_storage || !close_storage) { detail["error"] = "storage_exports_missing"; return detail; }
    void* storage = nullptr;
    const HRESULT opened = seh_call([&] { return open_storage(&id, client_id, &storage); });
    detail["open_hresult"] = hex_code(static_cast<unsigned long>(opened));
    if (FAILED(opened) || !storage) return detail;
    detail["opened"] = true;
    // A kernel-debug workspace whose broker ended without cleanup: only CmService's disable path removes
    // the host timeout overrides its VM set (code, I-148). If the disable does not succeed the storage is
    // kept (closed, not deleted) so a later reconcile can try again; the caller reports it.
    if (disable_debug) {
        const auto set_debug = reinterpret_cast<PfnSetDebugConfiguration>(GetProcAddress(cm, "CmsInternalSetDebugConfiguration"));
        HRESULT off = E_NOINTERFACE;
        int attempts = 0;
        while (set_debug && attempts < 100) {  // the same bounded wait as a workspace stop (cms_lifetime.cpp)
            if (attempts) Sleep(100);
            ++attempts;
            CmsDebugTarget target{1, 0, storage};
            off = seh_call([&] { return set_debug(&target, nullptr); });
            if (off != HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION) && off != HRESULT_FROM_WIN32(ERROR_INVALID_STATE)) break;
        }
        detail["kernel_debug_disable_hresult"] = hex_code(static_cast<unsigned long>(off));
        detail["kernel_debug_disable_attempts"] = attempts;
        detail["kernel_debug_disabled"] = SUCCEEDED(off);
        if (FAILED(off)) {
            detail["close_hresult"] = hex_code(static_cast<unsigned long>(seh_call([&] { return close_storage(&storage); })));
            return detail;
        }
    }
    const HRESULT deleted = seh_call([&] { return delete_storage(storage); });
    const HRESULT closed = seh_call([&] { return close_storage(&storage); });
    detail["delete_hresult"] = hex_code(static_cast<unsigned long>(deleted));
    detail["close_hresult"] = hex_code(static_cast<unsigned long>(closed));
    detail["deleted"] = SUCCEEDED(deleted);
    return detail;
}
}
