#pragma once
#include "common/platform.hpp"
#include <functional>
#include <stop_token>

// Create a VM the way the platform does: through CmService, not HcsCreateComputeSystem.
//
// H-121/H-126 (observed by debugger capture of ManagedWindowsVM, the real caller): the platform makes
// a Windows Sandbox VM with CmsCreateContainer(container_guid, client_id=32, props, sd=NULL, flags,
// &out). H-127: the layer is NOT in the container props - it rides on the storage (CmsCreateStorage
// takes the LayerId, H-118/H-120). So the full flow is:
//   1. CmsCreateStorage(client_id, {LayerId})            -> storage (knows its layer)   [H-120 works]
//   2. CmsCreateContainer(guid, client_id, props, ...)   -> empty container
//   3. CmsMapStorageToContainer(storage, container, path)-> attach the layered storage
//
// _CMS_CONTAINER_PROPERTIES is a C++ object captured at 136 bytes (H-126): friendlyname wstring,
// a type GUID, memory, an owner SID, and an HvSocket service list. This probe reconstructs the
// top-level object from the capture and starts with SID/HvSocket null, reading every real HRESULT
// (which cmdiag could never show, H-119/H-123) so the missing pieces can be found by iteration.
//
// Reversible: best-effort shutdown + close + delete at the end unless `keep`. L1, after a checkpoint.
namespace dbi::runtime {
// Product lifetime is explicit cancellation, never a fixed "hold 600 seconds".
// Polling enforces a startup deadline; it cannot interrupt a synchronous OS RPC.
struct CmsLifetime {
    std::stop_token stop;
    unsigned startup_timeout_ms = 180000;
    ULONGLONG startup_deadline_tick = 0;
};

// A kept VM (D-20261209-03), managed lifetimes only.
//   keep: the storage this start creates is not deleted once its VM has run; a later start opens it again.
//   reopen_id: start on that existing storage (CmsOpenStorage by id, the same client) instead of creating
//              one. This start never deletes it. The caller has checked that it is this product's own
//              storage on the layer it passes (assess_stale_storage). That no VM uses it is the manager's
//              bookkeeping (a kept VM is given to one workspace at a time), not asked of the platform here.
// Not together with kernel debugging: a debug configuration lives on the storage.
struct CmsStorageChoice {
    bool keep = false;
    std::string reopen_id;
};

// start_activity (H-151): after create+map, boot the VM the way the platform does -
// CmsCreateActivity(container, CmsActivityManagedWindowsVMDefault=31000) -> CmsStartActivityAsync ->
// poll CmsHasContainerStarted. CmService then drives HcsCreateComputeSystem/HcsStartComputeSystem
// itself, so this is the independent-boot path that does not hand-build an HCS document (P4-01).
// hold_seconds: how long to hold the activity running reference while polling (default ~45s). A longer
// hold lets a separate observer confirm the VM stays running windowless for that whole time (P4-01
// persistence is bound to a live reference holder; the product's resident component would hold it).
// rdp_access_sids: string SIDs allowed to open the enhanced-mode video pipe. When non-empty they are
// written to props+0x48, which CmService turns into EnhancedModeVideo.ConnectionOptions.AccessSids - the
// ACL on \\.\pipe\<system id>. A viewer (WindowsSandboxClient) running as one of these SIDs can then
// attach and see the windowless VM's screen. Empty leaves the pipe with no viewer access (the default).
// mirror_networks: set props.field_58 bit0 (the cmdiag `-mirrornetworks` flag; binary-analyst aea90877 located
// it at SetupVirtualMachineProperties 0x140028CE7 -> the +0x20 sub-struct +0x38 = props+0x58 bit0). With it set,
// CmService's ContainerObject::OnComputeSystemCreated (gated on ContainerObject+152) calls
// Hns::StartMirroredNetworking at create time (HcnCreateGuestNetworkService), giving the VM host-mirrored
// networking without a separate endpoint RPC. (The real Sandbox instead uses NAT via the post-create
// CmsAddHostNetworkToContainer RPC; mirror is the simpler create-time route to internet.) Default off keeps the
// windowless product's isolated VM unchanged.
Json probe_cms_create_container(const std::string& layer_id, int client_id,
                                unsigned long long memory_mb, const std::wstring& friendly_name,
                                bool keep, bool start_activity = false, unsigned hold_seconds = 45,
                                const std::vector<std::wstring>& rdp_access_sids = {},
                                bool restore = false, const std::string& deployment_guid = {},
                                bool mirror_networks = false,
                                const std::function<void(const Json&)>& on_status = {},
                                const CmsLifetime* lifetime = nullptr,
                                // Network mode "proxy" (D-20261103-05): also list the egress relay service
                                // in the viewer table (five entries). Managed viewer workspaces only.
                                bool egress_service = false,
                                // Kernel debugging (D-20261104-05): a COM1 named pipe name (the service adds the \\.\pipe\ prefix)
                                // set on the new storage before the VM exists, so this VM alone boots with
                                // the kernel debugger on and gets that pipe. Empty = off. Managed only.
                                const std::wstring& kernel_debug_pipe = {},
                                // A kept VM: keep the new storage, or start on an existing one. Managed only.
                                const CmsStorageChoice& storage_choice = {});

// Hold an ALREADY-RUNNING container alive (P4-01 Option A). When session keys are baked into the layer,
// booting it makes CmService run its own first-boot pipeline whose logged-in VM (WDAGUtilityAccount
// desktop) is torn down ~30s after login once the platform's first-boot activity releases its reference
// (H-154: a container dies when its reference map empties). This opens that container by GUID and takes
// OUR OWN activity reference (CmsOpenContainer -> CmsRegisterForContainerNotifications -> CmsCreateActivity
// -> CmsStartActivityAsync), so the container keeps a live reference and survives the platform's release.
// Holds for hold_seconds while polling CmsHasContainerStarted, then releases. L1, after a checkpoint.
Json hold_existing_container(const std::string& container_id, int client_id, unsigned hold_seconds = 120);

// Kernel debugging (D-20261104-05), checked before any resource exists: the pipe name rule (1..80 letters,
// digits or '-') and whether this build's cmclient exports CmsInternalSetDebugConfiguration.
bool valid_kernel_debug_pipe(const std::wstring& name);
bool kernel_debug_available();

// CmsOpenStorage(id, client_id) -> CmsDeleteStorage -> CmsCloseStorage on an existing storage: the
// step a workspace stop performs on its own storage handle, for a storage a previous broker left
// (Manager reconcile). Reports each HRESULT; the caller confirms the storage is gone.
// disable_debug: first turn off a kernel-debug configuration on it (the record said --kernel-debug); when that
// does not succeed the storage is kept and kernel_debug_disabled is false.
Json delete_cms_storage(const std::string& storage_id, int client_id, bool disable_debug = false);
}
