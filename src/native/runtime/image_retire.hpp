#pragma once
#include "common/platform.hpp"
#include <map>
#include <string>
#include <vector>

// Retiring (deleting) one image this root built (D-20261028-04, P3-06).
//
// Observed on 29683 (I-89): CmsServicingDeleteLayer on an open handle of an owned, persisted
// layer removed its snapshot, storages and CmService template within ~45-90 s, and no other
// CmService entry changed. The service also deletes everything built on the layer, so the
// broker deletes only when every such dependent is one the image record claims, and only on a
// build where that was observed or with an explicit per-request trial consent.
namespace dbi::workspace {
// One CmService entry (Layers, Snapshots or PersistedStorages key) as the checks need it.
struct ServiceEntry {
    std::string parent, storage;  // lowercase GUIDs or empty
    Json client, metadata, path;  // raw values (number or text), null when absent
    // Layers only, for the census (layer_census.hpp): OSVersion ("10.0.26300.9974") and State (1 while a
    // layer is being built, 3 once persisted; user PC 2026-11-15). Not part of the retirement checks.
    Json os_version, state;
};
struct ServiceState {
    std::map<std::string, ServiceEntry> layers, snapshots, storages;
};
// Live read of HKLM\...\Containers\CmService. Throws on any read failure other than absence.
ServiceState read_service_state();
// Direct lookup of one CmService entry (kind layer, snapshot or storage); absence is never inferred
// from an enumeration that may have skipped it.
bool service_entry_present(const char* kind, const std::string& id);
// Builds whose CmService delete was observed end to end (I-89). Others need trial consent.
bool delete_observed_on(std::string_view build_ubr);
// "CurrentBuild.UBR" of this host, and its System32 directory.
std::string host_build_ubr();
fs::path system_directory();

// Blockers of a cleanup plan that do not stop retirement. The plan always reports the first
// two (the second is answered by delete_observed_on or trial consent instead).
std::vector<std::string> retire_refusals(const Json& plan);
// The one readable, journal-backed record of the plan that claims its layer, with its claims.
Json retire_target(const Json& plan);
// Pure decision over a service state: the layer exists with the product client id, its
// LayerMetadata.LayerId is the record id, its Path is expected_directory, no other layer is
// built on it, and every snapshot/storage reachable from it (ParentId or StorageId) is one the
// record claims. Returns {present, path, dependents, unclaimed, refusals}.
//
// A restart replaces part of a layer's template chain with new ids (I-109: on 29683 the client-1 leaf
// storage of every layer, on 26200 the layer's whole storage chain). When host_restarted_since_build,
// unclaimed dependents are accepted as rebuilt_by_service only if every one is a client-1 (CmService)
// snapshot or storage and they number no more than the claimed snapshots/storages that are gone; any
// other unclaimed entry (a workspace disk, client 32; an unknown client; a missing id) still refuses.
Json assess_retire_layer(const ServiceState& state, const std::string& layer_id, const std::string& record_id,
                         const Json& claims, const std::wstring& expected_directory, bool host_restarted_since_build = false);
// The claims plus the entries an assessment accepted as rebuilt by the service: what must be gone after a delete.
Json claims_with_rebuilt(const Json& claims, const Json& assessment);
// Ids the record claims (layer/snapshot/storage) that are still present in the state.
Json claims_present(const ServiceState& state, const Json& claims);
// %ProgramData%-independent layer directory (known folder).
std::wstring layer_directory(const std::string& layer_id);

// Opens the layer, re-assesses with it held open, writes retirement.json (intent), deletes,
// closes and waits until budget_ms for the layer and every claim to disappear. Nothing is
// written when the layer cannot be opened or the re-assessment differs.
Json retire_image(const fs::path& image_directory, const Json& target, const Json& assessment, const Json& host,
                  DWORD budget_ms);
// Finishes a retirement whose marker did not end in "deleted" (pending, failed close, broker
// death): when two direct lookups agree the layer, its directory and every claim are gone,
// the marker becomes "deleted". Otherwise it is returned unchanged with the check attached.
Json reconcile_retirement(const fs::path& image_directory);
}
