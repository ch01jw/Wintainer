#pragma once
#include "common/platform.hpp"
#include <array>

// Whether the user's own Windows Sandbox is running, or the platform it shares with this product is busy
// preparing a template (rule 3: the user's Sandbox is never touched; gap #1 / platform-dependencies.md §5 item 2).
//
// Two independent signals, both names the platform chose (neither is a public contract):
// - processes: the Sandbox app's own process names (Store app WindowsSandboxRemoteSession, the VM memory
//   process vmmemWindowsSandbox, and the System32 client WindowsSandboxClient, which the Wintainer viewer
//   also starts). A Store update that renamed them would hide the app from this check alone.
// - compute systems (public HcsEnumerateComputeSystems): the Sandbox app's VM has HCS Owner
//   "WindowsSandbox" (observed 2026-09-23/24 on L0 and in the lab, research/raw/2026-09-23-wsb-admin-225615,
//   2026-10-01-trc05-vm-storage); CmService's own VMs (template preparation, the saved templates) have
//   Owner "CmService"; this product's workspaces have their CmService friendly name "dbi-workspace-<id>"
//   (H-153/H-159: the friendly name becomes the Owner).
namespace dbi::runtime {
inline constexpr std::array<const wchar_t*, 3> kSandboxProcessNames{
    L"WindowsSandboxRemoteSession.exe", L"vmmemWindowsSandbox", L"WindowsSandboxClient.exe"};

// Pure: the rows of an HcsEnumerateComputeSystems result that concern the user's Sandbox, each as
// {id, owner, state, runtime_template_id, kind, basis, template_owner}, for rows in any state but SavedAsTemplate
// (owner "" when the row has none; template_owner = the Owner of the listed system the row was restored
// from, "" when there is none or it is not listed):
//   kind "user_sandbox", basis "owner"           - Owner WindowsSandbox
//   kind "platform_busy", basis "owner"          - Owner CmService (a template being prepared or serviced: the
//                                                  user's Sandbox starting after an update, or an image preparation)
//   kind "user_sandbox", basis "template_clone"  - any other owner (or none) with a RuntimeTemplateId: a VM
//                                                  restored from a saved template, as the Sandbox's VM is
// Owners are compared without case. Left out: this product's dbi-workspace-<id> containers, saved templates,
// and VMs not restored from a template (Hyper-V/VMMS, WSL).
Json classify_sandbox_systems(const Json& systems);

// Pure: the distinct HCS Owners that are none of WindowsSandbox, CmService, VMMS, WSL or dbi-workspace-<id>
// (sorted). Nothing is decided from them; they are recorded so that a platform update renaming the
// Sandbox's owner (and its processes) leaves a visible trace in the qualification record.
Json unrecognized_owners(const Json& systems);

// Read-only: {kind dbi.sandbox-status, running, platform_busy, processes, systems, other_owners,
// hcs{status, hresult, error?}}. running = a Sandbox process name or a user_sandbox system; platform_busy =
// a platform_busy system. hcs.status is "unavailable" when the compute systems cannot be listed (waits
// 15 s at most); then only the process names decided running. Throws process_query_failed when the
// process list cannot be read.
Json sandbox_presence();

// What a delete waits for: "windows_sandbox_running", "sandbox_platform_busy", or "" (nothing).
// Throws sandbox_presence_unknown when the compute systems cannot be listed (a delete waits rather than guesses).
std::string sandbox_wait_reason();
}
