#pragma once
#include "common/platform.hpp"

// What one instance needs in order to boot, written in our own terms and checked before any of it
// reaches the platform.
//
// Why a contract rather than a hand-built JSON document at the call site: the compute system document
// is 3-6 KB of settings, most of which must be exactly what the platform's own pipeline sends or the
// guest boots into something else (or not at all). Keeping the decisions in a small struct means the
// review question is "are these six values right", not "is this 200-line document right"; and it means
// the product's InstanceId never leaks into the document by accident - the document carries the HCS
// system id, which is a different thing (P4-01).
//
// Source of the shape: the CmFirstBoot CREATE document observed on 26200.9457 (H-20,
// research/raw/2026-10-01-trc06-template-lifecycle/evidence/hcs-documents-pipeline.json) and the user
// Sandbox CREATE document (H-16). Deliberate differences from CmFirstBoot are listed at
// boot_document() in the .cpp - each one is a product decision, not a transcription slip.
namespace dbi::runtime {

struct BootContract {
    std::string instance_id;           // ours. Stable across stop/start; never sent to HCS.
    std::string system_id;             // the compute system id for THIS run. Fresh every start.
    fs::path layer_files;              // the layer's Files directory, shared read-only as "os"
    fs::path instance_disk;            // the writable VHDX this instance owns
    fs::path guest_state;              // the .vmgs beside it
    fs::path crash_dump;               // where a guest bugcheck is written, empty to leave it out
    unsigned memory_mb = 1024;
    unsigned processor_count = 2;
    // How much of the layer share may be mapped straight into guest memory. The platform sets it
    // to the guest's memory size - 4096 with 4096 MB, 1024 with 1024 MB - so zero means "follow
    // memory_mb" rather than a number of our own choosing.
    unsigned direct_file_mapping_mb = 0;
    bool first_boot_experience = true; // the guest runs its first-boot work; false once an image is
                                       // specialised and we are only resuming it
    // The memory block the platform uses for its own VMs: a shared region, direct mapping and the
    // compression-store hints. They make many instances on one host affordable, and they are the
    // reason this product can run more than a couple at a time. Turning them off asks for a plain
    // virtual-backed VM instead, which is the comparison to make when a boot fails early.
    bool memory_sharing = true;
    bool terminate_on_last_handle_closed = false;  // see boot_document()
    std::string owner = "dbictl";
    // The job object the compute system is placed in. The platform puts its own systems in
    // \ContainerManager\Container_<id>, an object directory the container service owns; empty means
    // "do not ask for one", and the platform then uses its default.
    std::string job_name;
    // A named pipe for the firmware's own console, e.g. \\.\pipe\dbi-<id>. Empty leaves it out, which
    // is what a production instance wants. With it, UEFI and the boot manager write to the pipe - the
    // only way to see why a windowless guest stopped before the OS was up, since there is no screen
    // to look at and no event the host logs beyond "the guest reset".
    std::string firmware_console_pipe;
    // Stop the VM when the guest resets, instead of letting it reboot. The platform sets this
    // for its own pipeline VMs, where a reset marks the end of a phase. For an instance whose
    // firmware has never run, the first reset is the firmware writing its variable store and
    // restarting - stopping there means the guest never gets a second chance.
    bool stop_on_reset = false;
    // Configure the guest the way the platform configures its own: the registry values that
    // name the container and start its agent and its tracing, the HvSocket service table the
    // agent binds, and the video channel. False leaves a bare VM with nothing but the layer,
    // the disk and the firmware - no agent, no tracing, no channel. Useful to tell a boot that
    // fails in the firmware from one that fails because of what we asked the guest to be.
    bool configure_guest = true;
    // Send only what the platform's own creation document sends, and nothing more.
    //
    // A mechanical diff of our document against the captured platform one (H-104, H-105) found we
    // send four registry values and one HvSocket service that the platform does not send AT
    // CREATION: Control\Containers\FirstBootExperienceEnabled, three CmAgent Winlogon values, and
    // service f58797f6 (which appears only in a snapshot of an ALREADY-RUNNING Sandbox).
    //
    // "Every document field was eliminated" meant varying fields we emit - it never meant removing
    // things the platform omits. This flag is how that gets tested. It is off by default because
    // the extras were added for reasons (the agent notification, the first-boot switch) and
    // dropping them silently would trade one unexplained difference for another.
    bool match_platform_document = false;
    // Tell the platform the guest state is transient, so it initialises the firmware's variable
    // store rather than expecting to find one. A .vmgs we created ourselves is empty, and an
    // empty variable store is not the same as a fresh one.
    bool transient_guest_state = false;
    // Names the hosting worker process, and with it the shared-memory objects the platform
    // creates for a VM. Empty leaves the field out entirely.
    std::string hosting_process_suffix = "DbiInstance";
    // What to put in the firmware's variable store. A .vmgs we created with
    // HcsCreateEmptyGuestStateFile is empty, and empty is not the same as initialised: the
    // firmware comes up, finds no store, and resets. "skip", "windows" or "uefi-ca"; empty
    // leaves the field out, which is what the platform's own documents do.
    std::string secure_boot_template;
    // Turn on the firmware's own debugger output. The platform leaves it off; with no screen
    // and no viewer it is the only way to hear the firmware say why it stopped.
    bool uefi_debugger = false;
    // Which console the firmware writes to. Empty leaves the field out, as the platform does.
    std::string uefi_console;
    // Leave out the UEFI boot entry entirely. Not a product mode - a way to ask whether a VM
    // that is told to boot nothing still dies the way one told to boot the layer does.
    bool no_boot_entry = false;
    // How the guest's memory is backed. "Virtual" is what the platform uses for container VMs:
    // guest pages are mapped from the host, which is what makes the layer share cheap. A plain
    // VM uses "Physical". The difference matters because the firmware executes the boot image
    // straight out of the share.
    std::string memory_backing = "Virtual";
    // Boot by restoring a zygote template instead of a cold firmware boot. This is the path the platform's
    // own per-VM Sandbox uses (H-16: RestoreState.TemplateSystemId = the current template) and the only
    // boot that reaches 18601 for these layers - a cold boot of the base layer resets in ~0.2s because the
    // firmware cannot execute the placeholder OS files out of the share (H-66/H-69/H-71/H-77). Empty = cold
    // boot (the previous behaviour). restore_runtime_state, when set, adds RuntimeStateFilePath (restore
    // from a saved .vmrs, H-20) instead of / alongside a live template system id.
    std::string restore_template_id;
    std::string restore_runtime_state;
    // The string SID allowed to open the enhanced-mode video pipe. With it, EnhancedModeVideo gets
    // AccessSids and the same user's viewer (WindowsSandboxClient) can attach to \\.\pipe\<system_id>
    // and see the screen; empty leaves the pipe without an ACL grant (no viewer), which was the prior
    // behaviour.
    std::string video_access_sid;
};

struct ContractProblem {
    std::string field;
    std::string reason;
};

// Every problem at once rather than the first: someone fixing a configuration wants the whole list.
std::vector<ContractProblem> check_boot_contract(const BootContract& contract);

// The HCS compute system document. Throws if the contract has problems - a document built from a
// contract that did not pass is not something to hand to the platform.
Json boot_document(const BootContract& contract);

// The computer name the guest gets. HCS truncates to 15 characters, and the platform derives it from
// the system id; we keep that rule rather than invent a name, because the guest's own first-boot work
// reads it back.
std::string guest_computer_name(std::string_view system_id);
}
