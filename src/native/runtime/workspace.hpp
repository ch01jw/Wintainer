#pragma once
#include "common/platform.hpp"
#include "inspect/query_worker.hpp"
#include "runtime/workspace_share.hpp"
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <thread>

#include "../../shared/egress_policy.hpp"

namespace dbi::runtime::egress { class Listener; }  // runtime/egress_proxy.hpp; complete where Manager is defined

namespace dbi::workspace {

// Test hook (tests/native/workspace_network_tests.cpp): replaces how a proxy workspace's egress listener is started
// (production binds AF_HYPERV for the VM id). The starter gets the listener, the VM id, the audit path and the
// rules, and returns 0 or a WSA error like Listener::start. Process-wide; set before any start, empty restores.
using EgressStarter = std::function<int(runtime::egress::Listener&, const GUID&, const std::wstring& audit_path,
                                        const std::vector<dbi::egress::Rule>& rules)>;
void set_egress_starter_for_tests(EgressStarter starter);

bool valid_id(std::string_view id);
std::string new_id();
bool terminal(std::string_view state);

// Kept VMs (D-20261209-03). A kept VM is a workspace whose disk (its CmService storage) is not deleted when the
// VM ends; a later start opens that disk again, so what was installed and written is still there. Observed in
// the lab on 26300.9974 (I-236, I-238). It is one VM, not a template: it runs at most once at a time, and it is
// bound to the image it was made on (that image's layer cannot be retired while the kept VM exists).
// One record per kept VM, <root>\kept\vm-<name>.json:
//   {kind "dbi.kept-vm", schema_version 1, name, owner_sid, state, workspace_id, created_at, updated_at,
//    viewer, storage_id, layer_id, image_key, image_id, last_container_id, starts, last_started_at,
//    last_stopped_at, ended_by}
//   state: creating (its first VM has not run yet), running, stopped, needs_reconcile (its VM's broker ended;
//          `reconcile` settles it and keeps the disk), lost (Windows no longer has the disk).
// The record follows its workspace's: a kept VM is taken while the workspace it names has not ended, and a record
// left behind by a failed write is brought in line the next time the kept VM is listed, started or removed, or
// its image's retirement is looked at (a dry run of that included: only the product's own record changes).
// A name is 1 to 32 of a-z, 0-9, '-' and '_' and starts with a letter or a digit.
bool valid_kept_name(std::string_view name);
// Every kept VM record under root, by name; one that cannot be read is listed as {name, error}. No owner check
// (the manager makes it): used for listings when no broker runs.
Json read_kept_records(const fs::path& root);
// Pure: what the kept VM of an ended workspace becomes, from that workspace's record alone: stopped, lost,
// needs_reconcile, or drop (the workspace left nothing of its own: a new kept VM never came to be, a resumed one
// is as it was).
std::string kept_target(const Json& record);
// Pure: the same after a reconcile settled the record. settled_state is the record's new state, storage_outcome
// what the reconciler said about the disk ("kept", "absent", or none when no VM was ever asked for), resumed
// whether the workspace had opened an existing kept VM, ever_ran whether the kept VM has run at least once.
std::string kept_after_reconcile(const std::string& settled_state, const std::string& storage_outcome, bool resumed, bool ever_ran);

// The memory a workspace VM may be asked for, in MB: what `workspace start --memory-mb` and a start request's
// memory_mb accept. The lower bound is what a Windows GUI guest needs. The upper bound was 8192 until 2026-11-26
// (the front end has always taken 1g..128g, so `run -m 16g` was refused here); it is a sanity limit only.
constexpr int kWorkspaceMemoryMinMb = 512;
constexpr int kWorkspaceMemoryMaxMb = 131072;
// This PC's memory in MB: the larger of what is installed (GetPhysicallyInstalledSystemMemory) and what Windows
// sees of it (GlobalMemoryStatusEx), so that asking for the PC's nominal size passes (a 16 GB PC shows about
// 15.9 GB). 0 when neither can be read.
uint64_t host_memory_mb();
// Refuses (memory_exceeds_host) a VM of more memory than this PC has. A sanity rule rather than a known platform
// limit: the Sandbox VM's memory was observed to be backed virtually (knowledge/dbi-mechanism.md), and what the
// service does with more than the PC has is not observed. Called by the CLI parser (so no broker is started for such a request), by the
// start request (every client, before a record is made) and by the management service before it records a
// creation as requested. A PC whose memory cannot be read is not refused on this ground.
void require_memory_fits_host(int64_t memory_mb);
// Test hook: a fixed answer for host_memory_mb (0 = "cannot be read"); nullopt restores the real one.
// Process-wide; set while no other thread starts a workspace.
void set_host_memory_mb_for_tests(std::optional<uint64_t> mb);

// Only the authenticated broker supplies owner_sid. A request cannot supply a
// container ID, process ID, cleanup path, or owner to act on.
using Events = std::function<void(const Json&)>;
using Runner = std::function<Json(const Json&, std::stop_token, const Events&)>;
using Controller = std::function<Json(const Json&, const Json&, std::stop_token)>;
// Judges (options.dry_run) or settles one record a previous broker left after its VM was created:
// {"settled": bool, ...}; a dry run reports {"would_settle": bool, ...} and changes nothing.
// options: {dry_run, trial_unverified_build, storage_expected}; Manager::reconcile sets storage_expected from
// the request's expect_storages (clients cannot send it). keep_storage: the record is a kept VM's, its storage
// stays. absent_settles_unbound: a removal of a kept VM; a storage that is not registered at all settles the
// record even when it cannot be bound to an image.
using Reconciler = std::function<Json(const Json& record, const Json& options)>;
void validate_action(const Json& action);
// The GuestControl command words for an action validate_action accepted (they follow --vmid and
// --accept-timeout-ms); capture_file is where a capture is saved. No side effects, so the mapping
// (count 2 -> --dblclick, chords as three-digit codes) can be checked against GuestControl's parser.
std::vector<std::wstring> guest_control_arguments(const Json& action, const std::wstring& capture_file);

class Manager {
public:
    Manager(fs::path root, std::string owner_sid, Runner runner, Controller controller = {}, ShareFactory shares = {},
            Reconciler reconciler = {});
    ~Manager();
    Manager(const Manager&) = delete;
    Manager& operator=(const Manager&) = delete;
    Json dispatch(const Json& request, std::string_view authenticated_sid);
    bool idle() const;
    // "reconcile" request. Records a previous broker left (NeedsReconcile): those whose VM was created
    // are settled (Stopped, cleanup confirmed) when the reconciler confirms their VM and storage are
    // gone - it deletes the storage, so only an explicit request does this, never a broker start, and
    // only storages named in expect_storages (from the dry run; passed to the reconciler as
    // storage_expected, so a record whose storage is already absent still settles); the reconciler runs
    // without the lock.
    // Those that never reached creation and have no open image preparation or query uncertainty are
    // settled as Failed. A dry run deletes and settles nothing (it may complete a kept VM's workspace record with
    // the ids its kept record has, adopt_kept_identity). One call stops starting records after ~200 s.
    // A kept VM's record (record.kept) settles without its storage being deleted: the storage is the kept
    // VM's disk, and the kept VM becomes "stopped" again ("lost" when Windows no longer has the disk).
    Json reconcile(const Json& request);

private:
    struct Entry {
        Json record;
        std::stop_source cancel;
        std::stop_source runtime_cancel;
        std::thread worker;
        std::thread share_worker;
        bool share_busy = false;
        std::map<std::string, std::shared_ptr<FolderShare>> shares;
        std::mutex control_mutex;
        HANDLE viewer_slot = nullptr;  // host-wide viewer slot (named mutex) held while this workspace's viewer session is logged on
        // Network mode "proxy" (D-20261103-05): this VM's egress listener, from "running" until the VM ends.
        std::unique_ptr<runtime::egress::Listener> egress;
    };
    // Kept VM records; mutex_ is held by every caller.
    fs::path kept_file(const std::string& name) const;
    Json read_kept(const std::string& name) const;  // null when there is none
    void write_kept(Json kept);
    void erase_kept(const std::string& name);
    // Copies what the workspace record learned (storage, layer, image, container) into its kept VM's record and
    // marks it running; throws when a resumed kept VM came up on another storage than its own.
    void follow_kept(const Json& record, const std::string& phase);
    // The kept VM of an ended workspace: `to` is stopped, lost, needs_reconcile, or drop (the workspace made
    // nothing that is kept: a new kept VM's record is removed, a resumed one is stopped as it was). A drop does
    // not remove a kept record that names a disk which a cut-off workspace's record does not name: that kept VM
    // waits with its workspace, or is stopped once the workspace was closed without the disk.
    // Does nothing when the kept VM belongs to another workspace by now. Never throws.
    void settle_kept(const Json& record, const std::string& to, const std::string& ended_by) noexcept;
    // A kept record that still says its workspace runs (or waits for a reconcile) after that workspace ended
    // otherwise: brought in line with the workspace's record. Returns the record as it then is (null: erased).
    Json heal_kept(Json kept);
    // Every kept record of this root after heal_kept; one that cannot be read is {name, error}.
    Json healed_kept_records();
    // A new kept VM's workspace record that lacks the ids its kept record already has (the broker ended between
    // the two writes of one event) takes them over, so the disk is not forgotten: at broker start, and again
    // whenever the kept VM is looked at or a reconcile runs while the record still waits (the kept record may
    // not have been readable before). Returns whether the record changed. Never throws.
    bool adopt_kept_identity(Json& record) noexcept;
    // "kept_remove" request: deletes a kept VM's disk through the reconciler, then its record. The reconciler
    // runs without mutex_; the name is in kept_removing_ meanwhile.
    Json kept_remove(const Json& request);
    void start_egress(const std::string& id, Entry& entry);
    void stop_egress(Entry& entry) noexcept;
    void persist(const Json& record);
    void event(const std::string& id, const Json& value);
    void settle_stale_preparations(const std::string& image_key, const std::string& by_id, const Json& reason);
    void run(const std::string& id, const Json& request) noexcept;
    void run_share(const std::string& id, const std::string& share_id, bool attach) noexcept;
    fs::path root_;
    std::string owner_;
    Runner runner_;
    Controller controller_;
    ShareFactory shares_;
    Reconciler reconciler_;
    mutable std::mutex mutex_;
    std::mutex reconcile_mutex_;  // one reconcile or kept VM removal at a time; never held with mutex_ across a reconciler call
    std::set<std::string> kept_removing_;  // kept VMs whose disk is being deleted right now (mutex_)
    std::map<std::string, std::unique_ptr<Entry>> entries_;
};

// The host admits one logged-on enhanced-session viewer at a time (I-55). Brokers of
// other roots or users on the same host share that limit, so a claim also takes a
// host-wide named mutex (Global namespace, open to every local user); one owned by
// another process is Error("viewer_busy"). Ownership belongs to the acquiring thread
// and dies with its process, so a crashed broker never leaves the host blocked (its
// guest session may still hold the real slot; the next viewer then meets the 30 s
// guest stall). acquire returns the owned handle; release gives it back and closes
// it. Cross-process refusal is an inference until the lab runs two brokers.
HANDLE acquire_viewer_slot();
void release_viewer_slot(HANDLE& slot) noexcept;
constexpr const wchar_t* kViewerSlotMutex = LR"(Global\DBI.WorkspaceViewerSession)";

// Production adapter. No simulated runner is reachable through the CLI.
Runner native_runner(const fs::path& root);
Controller native_controller(const fs::path& root);
Reconciler native_reconciler(const fs::path& root);
// Persist uncertainty before a cancellation/timeout can report pre-VM cleanup.
void require_inspection_cleanup(const inspection::QueryResult& query, const Events& events);
}
