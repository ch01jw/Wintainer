#pragma once
#include "image/build_record.hpp"
#include "runtime/boot_contract.hpp"

// One running image, and the record that outlives it.
//
// The product's instance id and the platform's compute system id are deliberately different things
// (P4-01). A compute system cannot be restarted once terminated - the platform's own documentation
// says a new object is needed (D-02) - so an instance that is stopped and started again necessarily
// gets a new system id. If the two were the same value, "the instance that was running yesterday"
// would have no name today. So: instance_id is ours and permanent; system_id belongs to one run.
namespace dbi::runtime {

using image::OperationEntry;
using image::OwnedResource;
using image::ResourceKind;

struct InstanceRecord {
    std::string instance_id;    // ours, stable
    std::string image_id;       // the ImageRecord this instance boots, when we know it
    std::string layer_id;       // what the platform calls the layer
    std::string layer_files;
    std::string storage_directory;
    std::string disk;
    std::string guest_state;
    std::string system_id;      // the compute system currently backing it, empty when not running
    std::string host_build;
    std::string created_at;
    std::string started_at;
    std::string stopped_at;
    std::string state = "created";  // created | ready | running | stopped | failed
    std::vector<OwnedResource> owns;
    std::vector<OperationEntry> log;
};

Json to_json(const InstanceRecord& record);
InstanceRecord instance_from_json(const Json& document);
void write_instance_record(const fs::path& path, const InstanceRecord& record);
void save_instance_record(const fs::path& path, const InstanceRecord& record);  // overwrites: a record
                                                                               // is rewritten on every
                                                                               // step of its life
struct CreateInstanceRequest {
    fs::path layer_files;        // the layer to boot
    std::string layer_id;
    std::string image_id;
    fs::path storage_root;       // where our instance storages live
    fs::path record_directory;   // where the instance record is written
    fs::path parent_disk;        // empty for a first boot
    unsigned memory_mb = 2048;
    unsigned processor_count = 2;
    std::string host_build;
    bool format_disk = false;
};

// Creates the storage and the record. Creates nothing in the platform: no compute system exists yet,
// so nothing is running and nothing needs stopping if the caller changes its mind.
InstanceRecord create_instance(const CreateInstanceRequest& request, bool confirmed, fs::path& record_path);

struct StartResult {
    Json report;
    bool running = false;
};

// Boots it. The record is written before the create call and after every step, so an instance that
// takes the process down with it still leaves a system id to find and stop.
struct StartOptions {
    unsigned memory_mb = 2048;
    unsigned processor_count = 2;
    bool memory_sharing = true;
    // A named pipe for the firmware console; empty leaves it out.
    std::string firmware_console_pipe;
    bool stop_on_reset = false;
    bool configure_guest = true;
    // Send only what the platform's creation document sends (H-104, H-105). See BootContract.
    bool match_platform_document = false;
    bool transient_guest_state = false;
    std::string hosting_process_suffix = "DbiInstance";
    // Attach the layer storage filter before the VM starts, so the share serves the merged
    // view rather than the unspecialised Files tree.
    bool attach_layer_filter = false;
    // Hold the layer open (CmsOpenLayer) while the instance is created and started.
    //
    // Off, because calling it from this process ends the process: exit code 3, no output, no compute
    // system, and a structured handler around the call does not see it - the signature recovered from
    // cmclient.dll holds for the lab probe but not from here. Whether holding the layer open is what
    // lets the share resolve the layer's placeholders is therefore still untested.
    bool open_layer = false;
    // Impersonate this service's token for the platform calls; empty means our own identity.
    std::string impersonate_service;
    std::string secure_boot_template;
    bool uefi_debugger = false;
    std::string uefi_console;
    bool no_boot_entry = false;
    std::string memory_backing = "Virtual";
    bool crash_reporting = false;
    std::string owner = "dbictl";
    bool terminate_on_last_handle_closed = false;
    // Boot by restoring a zygote template (H-16) instead of a cold boot. Empty = cold boot. See BootContract.
    std::string restore_template_id;
    std::string restore_runtime_state;
};

StartResult start_instance(const fs::path& record_path, const StartOptions& options, bool confirmed);

// Stops it. Terminate rather than shut down by default: shutting down asks the guest politely, and a
// guest that is still in its first boot has nothing listening to be polite to.
Json stop_instance(const fs::path& record_path, bool graceful, bool confirmed);

// What the platform says about the instances we have records for. The answer "the record says
// running and the platform has never heard of it" is the one worth printing.
Json reconcile_instances(const fs::path& record_directory);

// Terminates compute systems that say they are ours and that no record accounts for.
//
// Only systems whose Owner is exactly `owner` are touched, and only when `confirmed`. Everything else
// on the machine is listed and left alone: a system we cannot prove is ours is the NeedsReconcile
// case, not something to stop.
Json sweep_orphans(const fs::path& record_directory, std::string_view owner, bool confirmed);
}
