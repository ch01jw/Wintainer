#pragma once
#include "runtime/image_retire.hpp"
#include <functional>

// Recovery from a broker or PC that ended while workspaces ran or an image was being built.
//
// Observed 2026-11-01 (L0 26200.9711 after a restart; lab 29683.1000 after a broker kill and a restart):
// a workspace's VM ends with its broker (gone from HCS within 30 s of the kill) or the restart, but its
// CmService storage stays registered, and it is built on the image layer's storage, so the layer's
// retirement refuses it as an unclaimed dependent. A build cut off by a broker kill leaves its layer
// (client 31) and the layer's storage until a restart; after the restart both are gone, while the
// image directory still has no ready.json, which refuses every later start (image_needs_reconcile).
namespace dbi::workspace {
// Runtime client the product creates workspace storage with (probe_cms_create_container, client 32).
constexpr int kWorkspaceStorageClient = 32;

// Pure: whether storage_id, recorded by a workspace on layer_id, may be deleted as that workspace's
// own storage. Refusals: its client is not the workspace client, its parent is not a storage whose
// parent is that layer (or the layer is unknown), that base is neither a client-31 storage nor the
// layer's own StorageId as client 1 (the layout seen in the lab on 2026-11-17, I-194), or another
// entry is built on it.
// Returns {present, client, parent, refusals}.
Json assess_stale_storage(const ServiceState& state, const std::string& storage_id, const std::string& layer_id);

// Whether the record's layer is the layer of this root's ready image under the record's image key
// (read_image_cache): a record copied from elsewhere or edited cannot name another root's storage.
// Returns {bound, reason}.
Json record_image_binding(const fs::path& root, const Json& record);

// Builds where deleting a storage a dead broker left, through a handle opened by its id, was observed.
bool stale_storage_delete_observed_on(std::string_view build_ubr);

// What reconcile_stale_runtime observed about a record's storage once its VM was confirmed gone.
struct StaleStorageView {
    bool listed_present = false;       // assess_stale_storage(...).present: in the service listing
    bool refused = false;              // assess_stale_storage(...).refusals is not empty
    bool lookup_present = true;        // a direct lookup by id found it
    bool lookup_again_present = true;  // a second direct lookup 1 s later found it (made when the first did not)
    bool dry_run = false;
    bool expected = false;             // the caller's dry run listed it (options.storage_expected)
    bool observed_build = false;       // stale_storage_delete_observed_on(host build); read on the paths that need it
    bool trial = false;                // options.trial_unverified_build
    // runtime::sandbox_wait_reason() is not empty: the user's Windows Sandbox (it creates its containers with
    // the same CmService client id, 32) or CmService preparing a template; asked only right before a delete.
    bool sandbox_running = false;
    // options.keep_storage: the record is a kept VM's and the storage is that VM's disk. It is never deleted.
    bool keep_storage = false;
};
enum class StaleStorageStep { settle_absent, unsteady, keep, refuse, would_delete, not_expected, unverified_build, sandbox_running, delete_storage };
// Pure: the next step for that storage. Absent (the listing and two direct lookups 1 s apart agree): settle
// without deleting anything, listed or not. A kept VM's disk that is seen in any way is left as it is (keep),
// whatever else was found. Otherwise a delete needs, in order: no refusal, not a dry run, listed by the caller's
// dry run, an observed build or trial consent, and no Windows Sandbox running.
StaleStorageStep stale_storage_step(const StaleStorageView& view);

// For a record a previous broker left after its VM was created: requires record_image_binding, confirms
// the exact VM is unknown to HCS (a direct open answering not-found twice, the enumeration agreeing),
// then - unless options.dry_run - deletes the record's own storage when assess_stale_storage allows,
// only when options.storage_expected (the caller's dry run listed it), only on an observed build or with
// options.trial_unverified_build, never while a Windows Sandbox process runs, and confirms it is gone by
// direct lookups. A storage already absent is settled without deleting anything (no expectation needed);
// the order of these checks is stale_storage_step.
// options.keep_storage (a kept VM's record): once the VM is confirmed gone, a storage the service still has is
// left as it is and the record settles with storage "kept"; nothing is deleted, so neither the image binding
// nor the assessment is required (both are reported; storage_unverified says one of them did not hold). The
// next start of the kept VM checks the disk again before it opens it.
// options.absent_settles_unbound (removing a kept VM): a record that does not name everything, or whose image
// is not this root's any more, still settles when its storage is not registered at all (storage "absent").
// Returns {settled, vm, storage, reason, ...}; a dry run {would_settle, would_delete_storage, ...}.
Json reconcile_stale_runtime(const fs::path& root, const Json& record, const Json& options);

// UTC text as utc_now() writes it, in FILETIME units; 0 when unreadable.
ULONGLONG utc_filetime(const std::string& text);
// Pure: whether a host that booted at boot_filetime started after `utc` (false when unreadable).
bool booted_after(ULONGLONG boot_filetime, const std::string& utc);
// This host's boot time in FILETIME units (now minus GetTickCount64, which counts sleep too).
ULONGLONG host_boot_filetime();

// Pure: which of the service resources an unfinished image directory claims (record owns) or planned
// (journal intents' planned_layer_id, matched against each layer's LayerMetadata.LayerId) still exist.
Json interrupted_image_present(const ServiceState& state, const Json& claims, const std::vector<std::string>& planned_layer_ids);

// A directory a build left without ready.json or a retirement marker: when every build it started has
// ended (an outcome line, or the PC restarted after the build's intent - a cut-off build's servicing can
// outlive its broker until then) and nothing it claims or planned exists any more
// (interrupted_image_present, and no claimed layer directory on disk), it is moved to
// <key>.interrupted-<tick> so the key can be prepared again, and the report says so ("set_aside").
// Otherwise the report says why ("build_may_be_running", "start_time_unreadable", "keeps_failing" after
// three earlier set-asides of this key, or what is "present") and nothing moves. A finished, failed
// build is set aside as <key>.failed-<tick>. Unreadable metadata or an invalid claimed id throws
// image_needs_reconcile. An absent, empty, ready or retiring directory is left alone.
Json set_aside_interrupted_image(const fs::path& directory,
                                 const std::function<ServiceState()>& read_state = read_service_state);
}
