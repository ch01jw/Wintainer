#pragma once
#include "common/platform.hpp"

// The writable disk one instance boots with.
//
// A DBI instance reads the OS through a read-only share of the layer, so every byte it writes - the
// guest's own registry, its page file, the files a user makes - has to land somewhere else. That
// somewhere is this disk, and it belongs to exactly one instance: two instances sharing one disk is
// not isolation, it is corruption.
//
// How the platform does it (H-23, observed on 26200.9457): CmService calls VirtDisk!CreateVirtualDisk
// itself, with ParentPath set to the template storage's sandbox.vhdx for a Sandbox VM, and with no
// parent for the first boot of a fresh image. We do the same call, and we do it under a directory we
// name, so that cleanup never has to guess whether a disk in the platform's store is ours.
namespace dbi::runtime {

struct StorageRequest {
    std::string instance_id;        // the directory is named after it
    fs::path root;                  // where our instance storages live
    fs::path parent_disk;           // empty for a first boot; a base disk to diff from otherwise
    unsigned long long maximum_bytes = 80ull * 1024 * 1024 * 1024;  // the platform's own 80 GiB
    unsigned long block_bytes = 1024 * 1024;                        // H-23: 1 MiB
    // Lay a container writable-layer volume on the new disk (HcsFormatWritableLayerVhd).
    //
    // Off, because the platform does not do it: a cdb capture of CmService building and booting a
    // layer shows CreateVirtualDisk for the vmgs and the vhdx, then HcsGrantVmAccess, then the compute
    // system - and no format call anywhere. Its first boot runs on a raw disk and the guest lays the
    // volume down itself. Formatting made no difference to the boot either way when tested.
    bool format = false;
};

struct StorageResult {
    fs::path directory;
    fs::path disk;        // sandbox.vhdx
    fs::path guest_state; // sandbox.vmgs
    bool created = false; // false when the disk was already there and we left it alone
    Json detail = Json::object();
};

// Creates the disk. Refuses rather than overwrites: a disk that already exists holds an instance's
// state, and replacing it silently is the one mistake that cannot be undone.
StorageResult create_instance_storage(const StorageRequest& request);

// Deletes a storage directory, and only one we can tell is ours: it must sit under `root`, be named
// for `instance_id`, and contain nothing but the files we create. Anything else is left alone and
// reported, which is the NeedsReconcile case rather than a deletion.
Json delete_instance_storage(const fs::path& root, std::string_view instance_id, bool confirmed);

// Adds the compute system's own SID to a file's ACL.
//
// The VM worker runs under a per-VM identity, not ours. The platform's own storages sit in a
// directory whose ACL already allows it; a storage of ours, anywhere else, does not - and the VM
// then fails to construct with 0x80070002, which reads like a missing file because to that identity
// it is one. Granting is per file and per compute system id, so it happens at start, not at create.
Json grant_vm_access(std::string_view system_id, const std::vector<fs::path>& files);

// The string SID of the account this process runs as. The enhanced-mode video pipe's ACL is built from
// it (EnhancedModeVideo.ConnectionOptions.AccessSids), which is what lets the same user's viewer open the
// pipe and see the screen. Empty if the token cannot be read.
std::string current_user_sid();
}
