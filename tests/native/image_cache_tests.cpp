// Filesystem-only admission tests; no host discovery, service, layer or VM call.
#include "runtime/workspace_image.hpp"
#include "runtime/image_retire.hpp"
#include "runtime/workspace_reconcile.hpp"
#include "runtime/workspace.hpp"
#include "image/operation_log.hpp"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <winioctl.h>
#include <cstring>
#include <iostream>

using namespace dbi;
void expect(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
bool blocked(const Json& report, const char* code) {
    const auto& list = report.at("blockers");
    return std::find(list.begin(), list.end(), code) != list.end();
}
void junction(const fs::path& link, const fs::path& target) {
    fs::create_directory(link);
    const auto substitute = L"\\??\\" + target.native();
    const auto print = target.native();
    struct Header { DWORD tag; WORD length, reserved, sub_offset, sub_length, print_offset, print_length; };
    static_assert(sizeof(Header) == 16);
    std::vector<unsigned char> bytes(sizeof(Header) + (substitute.size() + print.size() + 2) * sizeof(wchar_t));
    auto* header = reinterpret_cast<Header*>(bytes.data());
    *header = {IO_REPARSE_TAG_MOUNT_POINT, static_cast<WORD>(bytes.size() - 8), 0, 0,
        static_cast<WORD>(substitute.size() * 2), static_cast<WORD>((substitute.size() + 1) * 2), static_cast<WORD>(print.size() * 2)};
    auto* text = bytes.data() + sizeof(Header);
    std::memcpy(text, substitute.c_str(), (substitute.size() + 1) * 2);
    std::memcpy(text + header->print_offset, print.c_str(), (print.size() + 1) * 2);
    Handle handle(CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    DWORD written{};
    expect(handle && DeviceIoControl(handle.get(), FSCTL_SET_REPARSE_POINT, bytes.data(),
        static_cast<DWORD>(bytes.size()), nullptr, 0, &written, nullptr), "cannot create real junction fixture");
}
void cleanup_inspection() {
    const auto root = executable_directory() / L"image-cleanup-tests" / wide(workspace::new_id());
    const std::string key(64, 'b');
    const auto directory = root / L"images" / wide(key);
    fs::create_directories(directory);
    const auto record_id = workspace::new_id();
    const auto path = directory / (wide(record_id) + L".imagerecord.json");
    image::ImageRecord record;
    record.image_id = workspace::new_id(); record.layer_id = workspace::new_id(); record.outcome = "ready";
    record.host_before = {{"build", "fixture"}}; record.host_after = record.host_before;
    // This path is never opened: a record claim cannot select an inspection path.
    image::note_owned(record, image::ResourceKind::Layer, record.layer_id, "Z:\\untrusted-record-path");
    image::write_image_record(path, record);
    image::OperationRecord intent;
    intent.operation_id = workspace::new_id(); intent.kind = "image_build"; intent.phase = "intent";
    intent.image_id = record.image_id; intent.before = {{"planned_layer_id", record_id}};
    image::append_operation(directory / L"operations.jsonl", intent);
    auto outcome = intent; outcome.phase = "outcome"; outcome.layer_id = record.layer_id;
    outcome.outcome = "ready"; outcome.result = "0x00000000"; outcome.created = record.owns;
    image::append_operation(directory / L"operations.jsonl", outcome);
    const auto digest = file_identity(path).at("sha256");
    write_new_json(directory / L"ready.json", {{"record_id", record_id}, {"image_key", key}, {"record_sha256", digest}});
    const auto inspect = [&](const Json& refs = Json::array()) { return workspace::plan_image_cleanup(root, key, refs); };
    auto report = inspect();
    expect(report["records"][0]["journal_pair_matches"] == true && report["records"][0]["record_id"] != record.layer_id,
        "creation journal did not bind distinct record/image/platform identities");
    expect(report["can_execute"] == false && blocked(report, "system_reference_graph_unknown") &&
        report["records"][0]["claimed_resources"][0]["presence"] == "not_queried", "record claims granted deletion or presence");
    expect(file_identity(path).at("sha256") == digest, "inspection modified image record");
    const auto noted_last = report["records"][0].value("claims_noted_last", std::string());
    expect(workspace::utc_filetime(noted_last) != 0 && !workspace::booted_after(workspace::host_boot_filetime(), noted_last),
           "the plan row's last claim time is unreadable, or a claim just noted counts as before this boot");
    const auto retirement = directory / L"retirement.json";
    { std::ofstream stream(retirement, std::ios::binary); stream << "{torn-retirement-intent"; }
    report = inspect();
    expect(blocked(report, "image_retirement_unresolved") && report["cache"]["retirement_marker_present"] == true &&
        report["records"][0]["record_sha256"] == digest && report["can_execute"] == false,
        "retirement intent lost the block or diagnostic ownership record");
    fs::remove(retirement);
    auto refs = Json::array({{{"id", workspace::new_id()}, {"state", "Running"}, {"image_key", std::string(64, 'c')},
        {"layer_id", record.layer_id}, {"cleanup_confirmed", false}}});
    expect(inspect(refs)["workspace_references"].size() == 1, "different key sharing the same layer was missed");
    auto upper_layer = record.layer_id;
    std::transform(upper_layer.begin(), upper_layer.end(), upper_layer.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    refs[0]["layer_id"] = "{" + upper_layer + "}";
    expect(inspect(refs)["workspace_references"].size() == 1, "equivalent layer GUID spelling was missed");
    refs[0]["layer_id"] = "invalid-layer";
    expect(blocked(inspect(refs), "workspace_reference_unresolved"), "malformed active reference was treated as unrelated");
    refs[0]["layer_id"] = ""; refs[0]["image_key"] = "";
    expect(blocked(inspect(refs), "workspace_reference_unresolved"), "preparing unknown image reference was ignored");
    refs[0]["state"] = "NeedsReconcile";
    expect(blocked(inspect(refs), "workspace_reference_unresolved"), "terminal uncertainty was ignored");
    refs[0]["state"] = "Stopped"; refs[0]["cleanup_confirmed"] = true; refs[0]["image_key"] = key;
    expect(inspect(refs)["workspace_references"][0]["blocks_cleanup"] == false, "confirmed stopped reference was active");
    refs[0]["state"] = "Preparing";
    expect(blocked(inspect(refs), "image_preparation_busy") && inspect(refs)["metadata_inspected"] == false,
        "preparing cache was opened before returning busy");
    const auto journal_path = directory / L"operations.jsonl";
    const auto good_journal = image::to_json(intent).dump() + "\n" + image::to_json(outcome).dump() + "\n";
    auto conflicting = outcome; conflicting.outcome = "failed";
    image::append_operation(journal_path, conflicting);
    expect(blocked(inspect(), "image_provenance_unconfirmed"), "conflicting duplicate outcome established provenance");
    { std::ofstream stream(journal_path, std::ios::binary | std::ios::trunc); stream << good_journal; }
    for (const auto& lines : {std::string(65, '\n'), std::string()}) {
        std::ofstream stream(journal_path, std::ios::binary | std::ios::trunc);
        if (lines.empty()) for (int i = 0; i < 65; ++i) stream << "{broken\n";
        else stream << lines;
        stream.close();
        expect(blocked(inspect(), "cleanup_metadata_limit"), "empty or damaged journal lines bypassed the bound");
    }
    { std::ofstream stream(journal_path, std::ios::binary | std::ios::trunc); stream << good_journal; }
    const auto index_path = directory / L"ready.json";
    { std::ofstream stream(index_path, std::ios::binary | std::ios::trunc); stream << std::string(66, '[') << "0" << std::string(66, ']'); }
    expect(blocked(inspect(), "json_depth_limit"), "deep metadata bypassed the shared parser limit");
    fs::remove(index_path);
    write_new_json(index_path, {{"record_id", record_id}, {"image_key", key}, {"record_sha256", digest}});
    {
        Handle held(CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr));
        expect(!!held, "could not lock real metadata fixture");
        expect(blocked(inspect(), "cleanup_metadata_unreadable"), "locked metadata was reported missing or usable");
    }
    record.outcome = "incomplete"; image::replace_image_record(path, record);
    expect(blocked(inspect(), "invalid_image_cache"), "changed bytes were accepted through old index");
    fs::remove(directory / L"ready.json");
    report = inspect();
    expect(blocked(report, "image_index_missing") && blocked(report, "image_not_ready") &&
        blocked(report, "image_provenance_unconfirmed"), "partial cache diagnostics lost uncertainty");
    image::write_image_record(directory / (wide(workspace::new_id()) + L".imagerecord.json"), record);
    expect(blocked(inspect(), "multiple_image_records") && inspect()["records"].size() == 2,
        "multiple unpublished records were silently selected by recency");
    std::ofstream(directory / L"operations.jsonl", std::ios::app) << "{torn";
    expect(blocked(inspect(), "image_journal_damaged"), "damaged journal was ignored");
    for (int i = 0; i < 128; ++i) std::ofstream(directory / (L"unrelated-" + std::to_wstring(i)));
    expect(blocked(inspect(), "cleanup_metadata_limit"), "unrelated directory entries bypassed the bound");
    bool refused = false;
    try { (void)workspace::plan_image_cleanup(root, "../escape", Json::array()); }
    catch (const Error&) { refused = true; }
    expect(refused, "image key accepted traversal");
    const auto alias_root = root / L"alias-root";
    fs::create_directory(alias_root);
    junction(alias_root / L"images", root / L"images");
    expect(blocked(workspace::plan_image_cleanup(alias_root, key, Json::array()), "unsafe_image_cache"),
        "image-cache ancestor junction was followed");
    const std::string alias_key(64, 'd');
    junction(root / L"images" / wide(alias_key), directory);
    expect(blocked(workspace::plan_image_cleanup(root, alias_key, Json::array()), "unsafe_image_cache"),
        "image-cache root junction was followed");
}
// Retirement acceptance is pure over the plan: only the always-present blockers and those of an
// unpublished, persisted-but-not-ready image pass (a platform-ready timeout, I-84); a build that
// failed at a step is refused earlier by the plan's provenance and input checks. Exactly one
// readable, journal-backed record that claims its layer is the target.
void retire_acceptance() {
    const auto layer = workspace::new_id(), record = workspace::new_id();
    const auto row = [&](bool readable, bool journal, bool claims) {
        Json claimed = Json::array();
        if (claims) claimed.push_back({{"kind", "layer"}, {"id", layer}});
        return Json{{"readable", readable}, {"journal_pair_matches", journal}, {"record_id", record},
                    {"layer_id", layer}, {"outcome", "persisted"}, {"claimed_resources", claimed}};
    };
    Json plan{{"blockers", {"system_reference_graph_unknown", "delete_contract_not_live_validated",
                            "image_index_missing", "image_not_ready"}}, {"records", Json::array({row(true, true, true)})}};
    expect(workspace::retire_refusals(plan).empty(), "failed-build plan refused for retirement");
    expect(workspace::retire_target(plan).at("layer_id") == layer, "retirement target lost the layer");
    for (const auto* code : {"workspace_reference_unresolved", "image_preparation_busy", "image_provenance_unconfirmed",
                             "image_retirement_unresolved", "multiple_image_records", "image_layer_unclaimed"}) {
        auto blocked_plan = plan;
        blocked_plan["blockers"].push_back(code);
        expect(workspace::retire_refusals(blocked_plan) == std::vector<std::string>{code}, "unaccepted blocker allowed retirement");
    }
    auto changed = plan; changed["references_changed"] = true;
    expect(!workspace::retire_refusals(changed).empty(), "changed references allowed retirement");
    expect(!workspace::retire_refusals(Json::object()).empty(), "plan without blockers allowed retirement");
    const auto rejects = [&](const Json& records) {
        auto bad = plan; bad["records"] = records;
        try { (void)workspace::retire_target(bad); return false; } catch (const Error&) { return true; }
    };
    expect(rejects(Json::array()) && rejects(Json::array({row(true, true, true), row(true, true, true)})),
           "retirement accepted no record or several");
    expect(rejects(Json::array({row(false, true, true)})) && rejects(Json::array({row(true, false, true)})) &&
           rejects(Json::array({row(true, true, false)})), "retirement accepted an unproven record");
}
// The service-state decision: identity of the layer, no child layer, and every snapshot/storage
// the service would delete with it (ParentId or StorageId reachable) claimed by the record.
void retire_service_state() {
    const std::string layer = "11111111-1111-1111-1111-111111111111", record = "22222222-2222-2222-2222-222222222222";
    const std::string s1 = "33333333-3333-3333-3333-333333333333", s2 = "44444444-4444-4444-4444-444444444444";
    const std::string s3 = "55555555-5555-5555-5555-555555555555", snap = "66666666-6666-6666-6666-666666666666";
    const std::wstring dir = LR"(C:\ProgramData\Microsoft\Windows\Containers\Layers\)" + wide(layer);
    workspace::ServiceState state;
    workspace::ServiceEntry own;
    own.storage = s1; own.client = 31u; own.path = path_utf8(dir);
    own.metadata = Json{{"Version", 1}, {"LayerId", record}}.dump();
    state.layers[layer] = own;
    state.layers["77777777-7777-7777-7777-777777777777"] = {"", "", 31u, Json{{"LayerId", "x"}}.dump(), "C:\\other"};
    state.storages[s1] = {layer, "", nullptr, nullptr, nullptr};
    state.storages[s2] = {s1, "", nullptr, nullptr, nullptr};
    state.storages[s3] = {s2, "", nullptr, nullptr, nullptr};
    state.snapshots[snap] = {layer, s2, nullptr, nullptr, nullptr};
    Json claims = Json::array({{{"kind", "layer"}, {"id", layer}}, {{"kind", "storage"}, {"id", s1}}, {{"kind", "storage"}, {"id", s2}},
                               {{"kind", "storage"}, {"id", s3}}, {{"kind", "snapshot"}, {"id", snap}}});
    auto assess = [&](const workspace::ServiceState& value, const Json& owned) {
        return workspace::assess_retire_layer(value, layer, record, owned, dir);
    };
    const auto clean = assess(state, claims);
    expect(clean["present"] == true && clean["refusals"].empty() && clean["dependents"].size() == 4, "owned layer refused");
    const auto refused = [&](const Json& result, const char* code) {
        return std::find(result["refusals"].begin(), result["refusals"].end(), code) != result["refusals"].end();
    };
    auto changed = state; changed.layers[layer].client = 30u;
    expect(refused(assess(changed, claims), "retire_layer_foreign_client"), "foreign client id accepted");
    changed = state; changed.layers[layer].metadata = Json{{"LayerId", "88888888-8888-8888-8888-888888888888"}}.dump();
    expect(refused(assess(changed, claims), "retire_layer_metadata_mismatch"), "foreign metadata accepted");
    changed = state; changed.layers[layer].metadata = "{torn";
    expect(refused(assess(changed, claims), "retire_layer_metadata_mismatch"), "unparsable metadata accepted");
    changed = state; changed.layers[layer].path = "C:\\elsewhere";
    expect(refused(assess(changed, claims), "retire_layer_path_mismatch"), "foreign path accepted");
    changed = state; changed.layers["99999999-9999-9999-9999-999999999999"] = {layer, "", 31u, nullptr, nullptr};
    expect(refused(assess(changed, claims), "retire_layer_has_children"), "child layer accepted");
    changed = state; changed.storages["aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa"] = {s3, "", nullptr, nullptr, nullptr};
    expect(refused(assess(changed, claims), "retire_unclaimed_dependents"), "unclaimed dependent storage accepted");
    // Reached only through a snapshot's StorageId (its own parent is empty).
    changed = state; changed.snapshots[snap].storage = "bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb";
    changed.storages["bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb"] = {"", "", nullptr, nullptr, nullptr};
    const auto via_storage = assess(changed, claims);
    expect(refused(via_storage, "retire_unclaimed_dependents") && via_storage["unclaimed"].size() == 1, "StorageId-only dependent missed");
    // Reached only backwards through StorageId: parent elsewhere, StorageId one of ours.
    changed = state; changed.snapshots["cccccccc-cccc-cccc-cccc-cccccccccccc"] = {"77777777-7777-7777-7777-777777777777", s2, nullptr, nullptr, nullptr};
    const auto backwards = assess(changed, claims);
    expect(refused(backwards, "retire_unclaimed_dependents") && backwards["unclaimed"].size() == 1, "reverse StorageId dependent missed");
    // Another layer built on one of our storages is a child layer.
    changed = state; changed.layers["dddddddd-dddd-dddd-dddd-dddddddddddd"] = {s1, "", 31u, nullptr, nullptr};
    expect(refused(assess(changed, claims), "retire_layer_has_children"), "layer on our storage accepted");
    changed = state; changed.layers.erase(layer);
    expect(assess(changed, claims)["present"] == false, "absent layer reported present");
    expect(workspace::claims_present(state, claims).size() == 5 &&
           workspace::claims_present(workspace::ServiceState{}, claims).empty(), "claim presence wrong");

    // A restart rebuilt part of the chain (I-109). 29683: the client-1 leaf under the claimed chain got a new id.
    const auto after_restart = [&](const workspace::ServiceState& value, const Json& owned) {
        return workspace::assess_retire_layer(value, layer, record, owned, dir, true);
    };
    const std::string fresh = "eeeeeeee-eeee-eeee-eeee-eeeeeeeeeeee", fresh2 = "ffffffff-ffff-ffff-ffff-ffffffffffff";
    auto leaf = state; leaf.storages.erase(s3); leaf.storages[fresh] = {s2, "", 1u, nullptr, nullptr};
    expect(refused(assess(leaf, claims), "retire_unclaimed_dependents"), "a rebuilt leaf accepted without a restart since the build");
    const auto rebuilt = after_restart(leaf, claims);
    expect(rebuilt["refusals"].empty() && rebuilt["unclaimed"].empty() && rebuilt["rebuilt_by_service"].size() == 1 &&
           rebuilt["rebuilt_by_service"][0]["id"] == fresh, "the service's rebuilt leaf refused after a restart");
    const auto checked = workspace::claims_with_rebuilt(claims, rebuilt);
    expect(checked.size() == claims.size() + 1 && checked.back()["id"] == fresh, "a rebuilt entry left out of the post-delete check");
    expect(workspace::claims_with_rebuilt(claims, clean).size() == claims.size(), "claims grew without a rebuilt entry");
    auto text_client = leaf; text_client.storages[fresh].client = "1";
    expect(after_restart(text_client, claims)["refusals"].empty(), "a client written as text refused");
    // Entry by entry: a workspace disk (client 32) stays unclaimed and refuses, while the rebuilt leaf
    // beside it is still recognised (the launcher deletes the disk first, then retires).
    auto disk = leaf; disk.storages[fresh2] = {s1, "", 32u, nullptr, nullptr};
    const auto mixed = after_restart(disk, claims);
    expect(refused(mixed, "retire_unclaimed_dependents") && mixed["unclaimed"].size() == 1 && mixed["unclaimed"][0]["id"] == fresh2 &&
           mixed["rebuilt_by_service"].size() == 1 && mixed["rebuilt_by_service"][0]["id"] == fresh,
           "a workspace disk accepted as rebuilt, or it hid the rebuilt leaf beside it");
    auto unknown = leaf; unknown.storages[fresh].client = nullptr;
    expect(refused(after_restart(unknown, claims), "retire_unclaimed_dependents"), "an entry of unknown client accepted as rebuilt");
    auto more = leaf; more.storages[fresh2] = {s2, "", 1u, nullptr, nullptr};
    const auto grown = after_restart(more, claims);
    expect(refused(grown, "retire_unclaimed_dependents") && grown["rebuilt_check"]["gone_storages"] == 1 && grown["rebuilt_by_service"].empty(),
           "more rebuilt storages than claimed storages gone accepted");
    auto kept = state; kept.storages[fresh] = {s2, "", 1u, nullptr, nullptr};
    expect(refused(after_restart(kept, claims), "retire_unclaimed_dependents"), "a new entry beside a complete chain accepted");
    // Kinds are counted apart: a claimed snapshot gone does not admit a new storage.
    auto swapped = state; swapped.snapshots.erase(snap); swapped.storages[fresh] = {s3, "", 1u, nullptr, nullptr};
    expect(refused(after_restart(swapped, claims), "retire_unclaimed_dependents"), "a gone snapshot admitted a new storage");
    // A reached id that does not exist is never rebuilt.
    auto absent = leaf; absent.snapshots[snap].storage = fresh2;
    expect(refused(after_restart(absent, claims), "retire_unclaimed_dependents"), "a missing id accepted as rebuilt");
    // Pulled in through a StorageId only (its ParentId is a client-1 storage no layer reaches): not rebuilt.
    const std::string loose = "dededede-dede-dede-dede-dededededede";
    auto pulled = leaf; pulled.storages.erase(fresh);
    pulled.storages[loose] = {"", "", 1u, nullptr, nullptr};
    pulled.storages[fresh2] = {loose, s2, 1u, nullptr, nullptr};
    const auto via_storage_only = after_restart(pulled, claims);
    expect(refused(via_storage_only, "retire_unclaimed_dependents") && via_storage_only["rebuilt_check"]["candidate_storages"] == 0,
           "an entry reached only through a StorageId accepted");
    // A client-1 entry under a workspace disk (client 32) is not the service's rebuild of our chain.
    const std::string under_disk = "cdcdcdcd-cdcd-cdcd-cdcd-cdcdcdcdcdcd";
    auto beneath = disk; beneath.storages[under_disk] = {fresh2, "", 1u, nullptr, nullptr};
    const auto below = after_restart(beneath, claims);
    expect(refused(below, "retire_unclaimed_dependents") && below["rebuilt_check"]["candidate_storages"] == 1 &&
           below["rebuilt_by_service"].size() == 1 && below["rebuilt_by_service"][0]["id"] == fresh,
           "an entry under a workspace disk accepted as rebuilt");
    // Also reached from another layer: not rebuilt.
    auto shared = leaf; shared.snapshots["abababab-abab-abab-abab-abababababab"] = {"77777777-7777-7777-7777-777777777777", fresh, 1u, nullptr, nullptr};
    const auto overlap = after_restart(shared, claims);
    expect(refused(overlap, "retire_unclaimed_dependents") &&
           std::none_of(overlap["rebuilt_by_service"].begin(), overlap["rebuilt_by_service"].end(), [&](const Json& e) { return e["id"] == fresh; }),
           "an entry another layer reaches accepted as rebuilt");
    // 26200 (L0 2026-10-31 restart): the layer's whole chain and its snapshot got new ids, the layer a new client-1 StorageId.
    const std::string n1 = "12121212-1212-1212-1212-121212121212", n2 = "13131313-1313-1313-1313-131313131313",
                      n3 = "14141414-1414-1414-1414-141414141414", nsnap = "15151515-1515-1515-1515-151515151515";
    auto chain = state;
    chain.storages.erase(s1); chain.storages.erase(s2); chain.storages.erase(s3); chain.snapshots.erase(snap);
    chain.layers[layer].storage = n1;
    chain.storages[n1] = {layer, "", 1u, nullptr, nullptr};
    chain.storages[n2] = {n1, "", 1u, nullptr, nullptr};
    chain.storages[n3] = {n2, "", 1u, nullptr, nullptr};
    chain.snapshots[nsnap] = {layer, n2, 1u, nullptr, nullptr};
    const auto whole = after_restart(chain, claims);
    expect(whole["refusals"].empty() && whole["rebuilt_by_service"].size() == 4, "a rebuilt chain and snapshot refused after a restart");
    auto chain_disk = chain; chain_disk.storages[fresh2] = {n1, "", 32u, nullptr, nullptr};
    expect(refused(after_restart(chain_disk, claims), "retire_unclaimed_dependents"), "a disk on the rebuilt chain accepted");
    // The old base kept alive by a dead disk (L0 before 81e0f63f was deleted): three new storages against two
    // claimed storages gone do not fit, so none is accepted (the snapshot still is).
    auto old_base = chain; old_base.storages[s1] = {layer, "", 31u, nullptr, nullptr}; old_base.storages[fresh2] = {s1, "", 32u, nullptr, nullptr};
    const auto held = after_restart(old_base, claims);
    const auto in_rebuilt = [](const Json& result, const std::string& id) {
        return std::any_of(result["rebuilt_by_service"].begin(), result["rebuilt_by_service"].end(), [&](const Json& e) { return e["id"] == id; });
    };
    expect(refused(held, "retire_unclaimed_dependents") && held["rebuilt_check"]["candidate_storages"] == 3 &&
           held["rebuilt_check"]["gone_storages"] == 2 && !in_rebuilt(held, n1) && !in_rebuilt(held, n2) && !in_rebuilt(held, n3) &&
           in_rebuilt(held, nsnap), "rebuilt storages beyond the gone ones accepted");
    // Once the disk is deleted the service drops the old base, and the same layer's rebuilt set grows: what the
    // first dry run showed is not what retirement would take, hence the launcher's second confirmation.
    auto released = old_base; released.storages.erase(fresh2); released.storages.erase(s1);
    const auto freed = after_restart(released, claims);
    expect(freed["refusals"].empty() && freed["rebuilt_by_service"].size() == 4 && held["rebuilt_by_service"].size() == 1,
           "the rebuilt set did not change when the old base went");
    // Markers written before this rule have no rebuilt list (or no assessment at all).
    expect(workspace::claims_with_rebuilt(claims, Json::object()).size() == claims.size() &&
           workspace::claims_with_rebuilt(claims, Json{{"rebuilt_by_service", nullptr}}).size() == claims.size(),
           "an old marker changed the post-delete check");
}
// Recovery after a broker or the PC ended (workspace_reconcile.hpp): an interrupted build is retirable on
// its single intent, a previous broker's preparation is not busy, a workspace's own storage is deletable
// only as a child of the layer's storage with nothing on it, and an unfinished directory still has
// something present while any claimed or planned layer remains.
void recovery_decisions() {
    const auto root = executable_directory() / L"image-recovery-tests" / wide(workspace::new_id());
    const std::string key(64, 'e');
    const auto directory = root / L"images" / wide(key);
    fs::create_directories(directory);
    const auto record_id = workspace::new_id(), storage_claim = workspace::new_id();
    image::ImageRecord record;
    record.image_id = workspace::new_id(); record.layer_id = workspace::new_id(); record.outcome = "incomplete";
    record.host_before = {{"build", "fixture"}};  // cut off: no fingerprint after
    image::note_owned(record, image::ResourceKind::Layer, record.layer_id, "Z:\\untrusted-record-path");
    image::note_owned(record, image::ResourceKind::Storage, storage_claim, "cmservice storage");
    image::write_image_record(directory / (wide(record_id) + L".imagerecord.json"), record);
    image::OperationRecord intent;
    intent.operation_id = workspace::new_id(); intent.kind = "image_build"; intent.phase = "intent";
    intent.image_id = record.image_id; intent.before = {{"planned_layer_id", record_id}};
    intent.started_at = utc_now();  // after this host's boot: its servicing may still run
    image::append_operation(directory / L"operations.jsonl", intent);
    const auto plan = [&](const Json& refs) { return workspace::plan_image_cleanup(root, key, refs); };
    auto report = plan(Json::array());
    expect(blocked(report, "image_build_may_be_running") && !workspace::retire_refusals(report).empty(),
           "a build cut off since this boot was retirable");
    intent.started_at = "2000-01-01T00:00:00.000Z";  // before this host's boot
    { std::ofstream stream(directory / L"operations.jsonl", std::ios::binary | std::ios::trunc); }
    image::append_operation(directory / L"operations.jsonl", intent);
    report = plan(Json::array());
    expect(report["records"][0]["journal_intent_only"] == true && blocked(report, "image_build_interrupted") &&
           !blocked(report, "image_provenance_unconfirmed") && !blocked(report, "image_inputs_not_verified"),
           "interrupted build lost its intent provenance");
    expect(workspace::retire_refusals(report).empty() && workspace::retire_target(report).at("layer_id") == record.layer_id,
           "interrupted build is not retirable");
    Json refs = Json::array({{{"id", workspace::new_id()}, {"state", "NeedsReconcile"}, {"image_key", key},
                              {"image_preparation_pending", true}, {"cleanup_confirmed", false}, {"runtime_creation", "not_attempted"}}});
    expect(!blocked(plan(refs), "image_preparation_busy"), "a previous broker's preparation counted as busy");
    refs[0]["state"] = "Starting";
    expect(blocked(plan(refs), "image_preparation_busy"), "a live pending preparation was not busy");
    auto again = intent; again.operation_id = workspace::new_id();
    image::append_operation(directory / L"operations.jsonl", again);
    report = plan(Json::array());
    expect(report["records"][0]["journal_intent_only"] == false && blocked(report, "image_provenance_unconfirmed") &&
           !workspace::retire_refusals(report).empty(), "two intents passed as one interrupted build");

    const std::string layer = "11111111-1111-1111-1111-111111111111", base = "22222222-2222-2222-2222-222222222222";
    const std::string own = "33333333-3333-3333-3333-333333333333", other = "44444444-4444-4444-4444-444444444444";
    // L0 layout (2026-11-01): the layer's StorageId names a client-1 storage; the workspace storage hangs
    // off a different, client-31 storage of the same layer.
    const std::string service = "88888888-8888-8888-8888-888888888888";
    workspace::ServiceState state;
    state.layers[layer] = {"", service, 31u, Json{{"LayerId", record_id}}.dump(), nullptr};
    state.storages[service] = {layer, "", 1u, nullptr, nullptr};
    state.storages[base] = {layer, "", 31u, nullptr, nullptr};
    const std::string under_service = "aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa";
    state.storages[under_service] = {service, "", 32u, nullptr, nullptr};
    state.storages[own] = {base, "", 32u, nullptr, nullptr};
    state.storages[other] = {base, "", 1u, nullptr, nullptr};  // the service's own child of the same base
    const auto refused = [](const Json& result, const char* code) {
        return std::find(result["refusals"].begin(), result["refusals"].end(), code) != result["refusals"].end();
    };
    auto stale = workspace::assess_stale_storage(state, "{33333333-3333-3333-3333-333333333333}", layer);
    expect(stale["present"] == true && stale["refusals"].empty(), "the workspace's own storage was refused");
    expect(refused(workspace::assess_stale_storage(state, other, layer), "storage_foreign_client"), "a foreign client's storage accepted");
    expect(refused(workspace::assess_stale_storage(state, own, "55555555-5555-5555-5555-555555555555"), "storage_not_on_layer"),
           "storage of an unknown layer accepted");
    auto changed = state; changed.storages[own].parent = layer;
    expect(refused(workspace::assess_stale_storage(changed, own, layer), "storage_not_on_layer"), "storage off the layer's storage accepted");
    changed = state; changed.storages[base].parent = "99999999-9999-9999-9999-999999999999";
    expect(refused(workspace::assess_stale_storage(changed, own, layer), "storage_not_on_layer"), "storage under another layer accepted");
    changed = state; changed.snapshots["66666666-6666-6666-6666-666666666666"] = {own, "", nullptr, nullptr, nullptr};
    expect(refused(workspace::assess_stale_storage(changed, own, layer), "storage_has_dependents"), "storage with a snapshot on it accepted");
    changed = state; changed.storages.erase(own);
    expect(workspace::assess_stale_storage(changed, own, layer)["present"] == false, "absent storage reported present");
    // Lab layout (2026-11-17, 26300.9974, I-194): the layer's StorageId is a client-1 storage and the workspace
    // storage hangs off that one. It is still a storage on this layer.
    auto under = workspace::assess_stale_storage(state, under_service, layer);
    expect(under["present"] == true && under["refusals"].empty(), "a storage under the layer's own client-1 base was refused");
    // ... but not under any other client-1 storage of the layer (the service's own, not the layer's StorageId),
    // nor under a base of another client.
    const std::string stray = "bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb", under_stray = "cccccccc-cccc-cccc-cccc-cccccccccccc";
    changed = state;
    changed.storages[stray] = {layer, "", 1u, nullptr, nullptr};
    changed.storages[under_stray] = {stray, "", 32u, nullptr, nullptr};
    expect(refused(workspace::assess_stale_storage(changed, under_stray, layer), "storage_base_unexpected"),
           "a storage under a client-1 storage that is not the layer's base accepted");
    changed = state; changed.storages[service].client = 7u;
    expect(refused(workspace::assess_stale_storage(changed, under_service, layer), "storage_base_unexpected"),
           "a storage under the layer's base of an unknown client accepted");
    changed = state; changed.storages[base].client = 7u;
    expect(refused(workspace::assess_stale_storage(changed, own, layer), "storage_base_unexpected"),
           "a storage under a base of an unknown client accepted");
    // The layer names no StorageId: a client-1 storage under it is not known to be its base.
    changed = state; changed.layers[layer].storage = "";
    expect(refused(workspace::assess_stale_storage(changed, under_service, layer), "storage_base_unexpected"),
           "a storage under a client-1 storage of a layer without a StorageId accepted");
    // User PC layout (2026-11-17, 26300.9974): the layer's StorageId is the client-31 base itself. The workspace's
    // own storage passes; one under another client-1 storage of the layer does not.
    changed = state; changed.layers[layer].storage = base;
    expect(workspace::assess_stale_storage(changed, own, layer)["refusals"].empty(), "a storage under the client-31 StorageId was refused");
    expect(refused(workspace::assess_stale_storage(changed, under_service, layer), "storage_base_unexpected"),
           "a storage under a client-1 storage that is not the StorageId accepted");
    // A storage under another layer's client-1 StorageId is not on this layer.
    const std::string layer2 = "dddddddd-dddd-dddd-dddd-dddddddddddd", base2 = "eeeeeeee-eeee-eeee-eeee-eeeeeeeeeeee",
                      under2 = "ffffffff-ffff-ffff-ffff-ffffffffffff";
    changed = state;
    changed.layers[layer2] = {"", base2, 31u, nullptr, nullptr};
    changed.storages[base2] = {layer2, "", 1u, nullptr, nullptr};
    changed.storages[under2] = {base2, "", 32u, nullptr, nullptr};
    expect(refused(workspace::assess_stale_storage(changed, under2, layer), "storage_not_on_layer"),
           "a storage under another layer's base accepted for this layer");
    expect(workspace::assess_stale_storage(changed, under2, layer2)["refusals"].empty(), "a storage under its own layer's client-1 base was refused");
    {
        // The lab's entries of 2026-11-17 19:53 (research/raw/2026-11-17-l1-kd-restart-cleanup-194222,
        // lab/kdrestart-20261117a/attempt1/dryrun.txt): the dead VM's storage and the service's template storage
        // (State 1) hang off the same client-1 base, and a snapshot names the template storage. Only the VM's
        // storage may go.
        workspace::ServiceState lab;
        const std::string lab_layer = "6de3ef8a-597f-42b9-a518-a120e7a21adf", lab_base = "c82d7406-97b2-4002-ba11-8b845de9d3df";
        const std::string lab_disk = "ade989fa-d601-4058-88fc-1ca93481f4e4", lab_template = "f51dac1a-fe22-4e2a-b524-24ecbbcc239f";
        lab.layers[lab_layer] = {"00000000-0000-0000-0000-000000000000", lab_base, 31u, nullptr, nullptr};
        lab.storages[lab_base] = {lab_layer, "", 1u, nullptr, nullptr};
        lab.storages[lab_disk] = {lab_base, "", 32u, nullptr, nullptr};
        lab.storages[lab_template] = {lab_base, "", 1u, nullptr, nullptr};
        lab.storages["808ead8f-abbb-4ca0-965f-b8ad7d6327b5"] = {lab_template, "", 1u, nullptr, nullptr};
        lab.snapshots["573e6502-d72a-4764-81d0-3cd52e570a3e"] = {lab_layer, lab_template, 1u, nullptr, nullptr};
        const auto lab_result = workspace::assess_stale_storage(lab, lab_disk, lab_layer);
        expect(lab_result["present"] == true && lab_result["refusals"].empty(), "the lab's dead VM storage was refused");
        expect(refused(workspace::assess_stale_storage(lab, lab_template, lab_layer), "storage_foreign_client"),
               "the service's template storage accepted");
    }
    {
        // The order of checks before a dead workspace's storage is deleted (reconcile_stale_runtime).
        using workspace::StaleStorageStep;
        using workspace::StaleStorageView;
        const auto step = [](const StaleStorageView& view) { return workspace::stale_storage_step(view); };
        StaleStorageView ss_gone;
        ss_gone.listed_present = false; ss_gone.lookup_present = false; ss_gone.lookup_again_present = false;
        expect(step(ss_gone) == StaleStorageStep::settle_absent, "an absent storage settles without deleting");
        auto ss_gone_dry = ss_gone; ss_gone_dry.dry_run = true;
        expect(step(ss_gone_dry) == StaleStorageStep::settle_absent, "a dry run reports an absent storage as settled");
        auto ss_flapping = ss_gone; ss_flapping.lookup_again_present = true;
        expect(step(ss_flapping) == StaleStorageStep::unsteady, "a storage found again 1 s later is not taken as absent");
        auto ss_unlisted_found = ss_gone; ss_unlisted_found.lookup_present = true; ss_unlisted_found.lookup_again_present = true;
        expect(step(ss_unlisted_found) == StaleStorageStep::refuse, "listing and direct lookup disagreeing refuses");
        StaleStorageView ss_ready;
        ss_ready.listed_present = true; ss_ready.lookup_present = true; ss_ready.lookup_again_present = true;
        ss_ready.expected = true; ss_ready.observed_build = true;
        expect(step(ss_ready) == StaleStorageStep::delete_storage, "a listed, unrefused storage on an observed build is deleted");
        auto ss_refused = ss_ready; ss_refused.refused = true;
        expect(step(ss_refused) == StaleStorageStep::refuse, "an assessment refusal stops the delete even when listed");
        auto ss_refused_dry = ss_refused; ss_refused_dry.dry_run = true;
        expect(step(ss_refused_dry) == StaleStorageStep::refuse, "a dry run reports a refused storage as refused, not as a delete");
        auto ss_listed_not_found = ss_ready; ss_listed_not_found.lookup_present = false; ss_listed_not_found.lookup_again_present = false;
        expect(step(ss_listed_not_found) == StaleStorageStep::delete_storage,
               "still listed by the service: the delete step runs (by id) and reports what it found");
        auto ss_dry = ss_ready; ss_dry.dry_run = true;
        expect(step(ss_dry) == StaleStorageStep::would_delete, "a dry run never deletes");
        auto ss_unlisted = ss_ready; ss_unlisted.expected = false;
        expect(step(ss_unlisted) == StaleStorageStep::not_expected, "a present storage the dry run did not list is not deleted");
        auto ss_unverified = ss_ready; ss_unverified.observed_build = false;
        expect(step(ss_unverified) == StaleStorageStep::unverified_build, "an unobserved build needs trial consent");
        auto ss_trial = ss_unverified; ss_trial.trial = true;
        expect(step(ss_trial) == StaleStorageStep::delete_storage, "trial consent allows the delete on an unobserved build");
        auto ss_sandbox = ss_ready; ss_sandbox.sandbox_running = true;
        expect(step(ss_sandbox) == StaleStorageStep::sandbox_running, "a running Windows Sandbox defers the delete");
        auto ss_unlisted_unverified = ss_gone; ss_unlisted_unverified.expected = false; ss_unlisted_unverified.observed_build = false;
        expect(step(ss_unlisted_unverified) == StaleStorageStep::settle_absent, "absent settles whatever the list, build or consent");
        // A kept VM's disk (keep_storage): seen in any way it is left as it is, and it is never deleted.
        auto ss_keep = ss_ready; ss_keep.keep_storage = true;
        expect(step(ss_keep) == StaleStorageStep::keep, "a kept VM's disk is kept");
        auto ss_keep_refused = ss_refused; ss_keep_refused.keep_storage = true;
        auto ss_keep_unlisted = ss_unlisted_found; ss_keep_unlisted.keep_storage = true;
        expect(step(ss_keep_refused) == StaleStorageStep::keep && step(ss_keep_unlisted) == StaleStorageStep::keep,
               "a kept VM's disk the assessment would not take is kept all the same");
        auto ss_keep_gone = ss_gone; ss_keep_gone.keep_storage = true;
        auto ss_keep_flapping = ss_flapping; ss_keep_flapping.keep_storage = true;
        expect(step(ss_keep_gone) == StaleStorageStep::settle_absent && step(ss_keep_flapping) == StaleStorageStep::unsteady,
               "a kept VM's disk that is gone settles as absent, and only when it stays gone");
        bool keep_never_deletes = true;
        for (unsigned bits = 0; bits < 512; ++bits) {
            StaleStorageView any;
            any.listed_present = (bits & 1) != 0; any.refused = (bits & 2) != 0; any.lookup_present = (bits & 4) != 0;
            any.lookup_again_present = (bits & 8) != 0; any.dry_run = (bits & 16) != 0; any.expected = (bits & 32) != 0;
            any.observed_build = (bits & 64) != 0; any.trial = (bits & 128) != 0; any.sandbox_running = (bits & 256) != 0;
            any.keep_storage = true;
            const auto next = step(any);
            if (next != StaleStorageStep::keep && next != StaleStorageStep::settle_absent && next != StaleStorageStep::unsteady)
                keep_never_deletes = false;
        }
        expect(keep_never_deletes, "whatever else was seen, a kept VM's disk reaches neither a delete nor a refusal");
    }
    expect(workspace::stale_storage_delete_observed_on("29683.1000") && !workspace::stale_storage_delete_observed_on("26200.9711") &&
               !workspace::stale_storage_delete_observed_on(""),
           "the stale-storage delete counted as observed on a build the lab did not observe");
    // Boot gate: unreadable or later timestamps never count as "before this boot".
    const auto boot = workspace::host_boot_filetime();
    expect(workspace::booted_after(boot, "2000-01-01T00:00:00.000Z") && !workspace::booted_after(boot, utc_now()) &&
           !workspace::booted_after(boot, "") && !workspace::booted_after(boot, "2026-11-01 11:44:52") &&
           workspace::utc_filetime("2026-11-01T11:44:52.333Z") < workspace::utc_filetime("2026-11-01T11:44:52.334Z"),
           "boot gate misread a timestamp");
    // A record binds to this root only through its own ready image's layer.
    const std::string ready_key(64, 'f');
    const auto ready_dir = root / L"images" / wide(ready_key);
    fs::create_directories(ready_dir);
    const auto ready_id = workspace::new_id();
    image::ImageRecord ready;
    ready.image_id = workspace::new_id(); ready.layer_id = workspace::new_id(); ready.outcome = "ready";
    ready.host_before = {{"build", "fixture"}}; ready.host_after = ready.host_before;
    const auto owned_layer = ready_dir / L"owned-layer"; fs::create_directory(owned_layer);
    image::note_owned(ready, image::ResourceKind::Layer, ready.layer_id, path_utf8(owned_layer));
    image::write_image_record(ready_dir / (wide(ready_id) + L".imagerecord.json"), ready);
    write_new_json(ready_dir / L"ready.json", {{"record_id", ready_id}, {"image_key", ready_key},
        {"record_sha256", file_identity(ready_dir / (wide(ready_id) + L".imagerecord.json")).at("sha256")}});
    const Json bound{{"image_key", ready_key}, {"layer_id", ready.layer_id}};
    expect(workspace::record_image_binding(root, bound)["bound"] == true, "a record of this root's image did not bind");
    auto foreign = bound; foreign["layer_id"] = workspace::new_id();
    expect(workspace::record_image_binding(root, foreign)["reason"] == "layer_differs", "a record naming another layer bound");
    foreign = bound; foreign["image_key"] = std::string(64, '9');
    expect(workspace::record_image_binding(root, foreign)["bound"] == false, "a record of an absent image bound");
    foreign = bound; foreign["image_key"] = key;  // the unfinished image above
    expect(workspace::record_image_binding(root, foreign)["bound"] == false, "a record of an unfinished image bound");

    const Json claims = Json::array({{{"kind", "layer"}, {"id", "77777777-7777-7777-7777-777777777777"}}});
    expect(workspace::interrupted_image_present(state, claims, {}).empty(), "absent claims reported present");
    const auto planned = workspace::interrupted_image_present(state, claims, {record_id});
    expect(planned.size() == 1 && planned[0]["id"] == layer, "a layer carrying the planned LayerId was missed");
    expect(workspace::interrupted_image_present(state, Json::array({{{"kind", "storage"}, {"id", own}}}), {}).size() == 1,
           "a claimed storage still present was missed");
    // Built on a claim (the claim itself gone), or a build-client layer whose metadata cannot be read.
    auto orphan = state; orphan.storages.erase(base);
    expect(!workspace::interrupted_image_present(orphan, Json::array({{{"kind", "storage"}, {"id", base}}}), {}).empty(),
           "an entry built on a claimed id was not counted");
    auto torn = state; torn.layers[layer].metadata = "{torn";
    const auto unreadable = workspace::interrupted_image_present(torn, Json::array(), {record_id});
    expect(unreadable.size() == 1 && unreadable[0]["metadata"] == "unreadable", "a build layer with unreadable metadata was not counted");
    expect(workspace::interrupted_image_present(torn, Json::array(), {}).empty(), "unreadable metadata counted when nothing was planned");

    // set_aside_interrupted_image over an injected service state.
    const auto stage = [&](const char* name, bool outcome, const std::string& started, bool claim) {
        const auto dir = root / L"images" / wide(std::string(name));
        fs::create_directories(dir);
        image::ImageRecord r; r.image_id = workspace::new_id(); r.layer_id = workspace::new_id(); r.outcome = outcome ? "failed_at_step" : "incomplete";
        if (claim) image::note_owned(r, image::ResourceKind::Layer, layer, "Z:\\x");
        const auto rid = workspace::new_id();
        image::write_image_record(dir / (wide(rid) + L".imagerecord.json"), r);
        image::OperationRecord in; in.operation_id = workspace::new_id(); in.kind = "image_build"; in.phase = "intent";
        in.image_id = r.image_id; in.before = {{"planned_layer_id", rid}}; in.started_at = started;
        image::append_operation(dir / L"operations.jsonl", in);
        if (outcome) { auto done = in; done.phase = "outcome"; done.outcome = r.outcome; image::append_operation(dir / L"operations.jsonl", done); }
        return dir;
    };
    const auto empty_state = [] { return workspace::ServiceState{}; };
    const auto with_layer = [&] { return state; };
    const std::string old = "2000-01-01T00:00:00.000Z";
    auto moved = workspace::set_aside_interrupted_image(stage("aside-a", false, old, true), empty_state);
    expect(moved["set_aside"] == true && moved["moved_to"].get<std::string>().find(".interrupted-") != std::string::npos &&
           !fs::exists(root / L"images" / L"aside-a"), "a cut-off build with nothing left was not set aside");
    auto kept = workspace::set_aside_interrupted_image(stage("aside-b", false, old, true), with_layer);
    expect(kept["set_aside"] == false && !kept["present"].empty() && fs::exists(root / L"images" / L"aside-b"),
           "a cut-off build whose layer remains was set aside");
    kept = workspace::set_aside_interrupted_image(stage("aside-c", false, utc_now(), false), empty_state);
    expect(kept["set_aside"] == false && kept.contains("build_may_be_running"), "a build cut off in this boot was set aside");
    kept = workspace::set_aside_interrupted_image(stage("aside-d", false, "not-a-time", false), empty_state);
    expect(kept["set_aside"] == false && kept.contains("start_time_unreadable"), "an unreadable start time counted as ended");
    moved = workspace::set_aside_interrupted_image(stage("aside-e", true, utc_now(), false), empty_state);
    expect(moved["set_aside"] == true && moved["moved_to"].get<std::string>().find(".failed-") != std::string::npos,
           "a finished, failed build was not set aside as failed");
    for (int i = 0; i < 3; ++i) fs::create_directories(root / L"images" / (L"aside-f.failed-" + std::to_wstring(i)));
    kept = workspace::set_aside_interrupted_image(stage("aside-f", true, old, false), empty_state);
    expect(kept["set_aside"] == false && kept["keeps_failing"] == true, "a key that keeps failing kept being set aside");
    expect(workspace::set_aside_interrupted_image(root / L"images" / L"absent", empty_state)["set_aside"] == false &&
           !workspace::set_aside_interrupted_image(root / L"images" / wide(ready_key), empty_state).contains("claims"),
           "an absent or ready directory was examined");
}
// A build that finished by failing (workspace_cleanup.cpp, user PC 2026-11-14: adjust_layer 0x800705b4): its record
// is backed by its one intent and its one outcome repeating the record's failure, layer and claims, and is then
// retirable like a cut-off build. Anything less keeps the earlier refusal. A build that failed while its packages
// were being installed, or in a way it could not name, also waits for a restart, as a cut-off build does.
void failed_build_retirement() {
    const auto root = executable_directory() / L"image-failed-tests" / wide(workspace::new_id());
    const std::string before_boot = "2000-01-01T00:00:00.000Z";
    size_t built = 0;
    struct Built { Json report; std::string layer; fs::path journal; image::OperationRecord intent, outcome; std::string key; };
    const auto build = [&](const auto& twist) {
        const std::string key = std::string(63, 'a') + "0123456789abcdef"[built++ % 16];  // an image key is 64 hex digits
        const auto directory = root / L"images" / wide(key);
        fs::create_directories(directory);
        const auto record_id = workspace::new_id();
        image::ImageRecord record;
        record.image_id = workspace::new_id(); record.layer_id = workspace::new_id(); record.outcome = "failed_at_adjust_layer";
        record.host_before = {{"build", "fixture"}};  // a failed build has no fingerprint after
        image::note_owned(record, image::ResourceKind::Layer, record.layer_id, "Z:\\untrusted-record-path");
        image::note_owned(record, image::ResourceKind::Storage, workspace::new_id(), "cmservice storage");
        image::OperationRecord intent;
        intent.operation_id = workspace::new_id(); intent.kind = "image_build"; intent.phase = "intent";
        intent.image_id = record.image_id; intent.before = {{"planned_layer_id", record_id}}; intent.started_at = utc_now();
        auto outcome = intent;
        outcome.phase = "outcome"; outcome.layer_id = record.layer_id; outcome.outcome = record.outcome;
        outcome.result = "0x800705b4"; outcome.failed_step = "adjust_layer"; outcome.created = record.owns;
        twist(record, intent, outcome);
        image::write_image_record(directory / (wide(record_id) + L".imagerecord.json"), record);
        image::append_operation(directory / L"operations.jsonl", intent);
        image::append_operation(directory / L"operations.jsonl", outcome);
        return Built{workspace::plan_image_cleanup(root, key, Json::array()), record.layer_id, directory / L"operations.jsonl", intent, outcome, key};
    };
    const auto nothing = [](image::ImageRecord&, image::OperationRecord&, image::OperationRecord&) {};
    const auto replan = [&](const Built& b) { return workspace::plan_image_cleanup(root, b.key, Json::array()); };
    const auto refused = [](const Json& report) {
        return report["records"][0]["journal_failed_pair"] == false && blocked(report, "image_provenance_unconfirmed") &&
               !blocked(report, "image_build_failed") && !workspace::retire_refusals(report).empty();
    };
    const auto retirable = [](const Json& report) {
        return report["records"][0]["journal_failed_pair"] == true && blocked(report, "image_build_failed") &&
               !blocked(report, "image_build_may_be_running") && workspace::retire_refusals(report).empty();
    };
    const auto plain = build(nothing);
    expect(plain.report["records"][0]["journal_failed_pair"] == true && plain.report["records"][0]["journal_intent_only"] == false &&
           plain.report["records"][0]["journal_pair_matches"] == false, "a failed build's intent and outcome did not pair");
    expect(blocked(plain.report, "image_build_failed") && blocked(plain.report, "image_not_ready") &&
           !blocked(plain.report, "image_provenance_unconfirmed") && !blocked(plain.report, "image_inputs_not_verified") &&
           !blocked(plain.report, "image_build_may_be_running"), "a failed build was planned as unproven");
    expect(retirable(plain.report) && workspace::retire_target(plain.report).at("layer_id") == plain.layer &&
           workspace::retire_target(plain.report).at("outcome") == "failed_at_adjust_layer", "a failed build is not retirable");
    // The planner takes a settled record of the start that failed as no obstacle (the Manager hands it such rows).
    const Json settled = Json::array({{{"id", workspace::new_id()}, {"state", "Failed"}, {"image_key", plain.key},
                                       {"image_preparation_pending", false}, {"cleanup_confirmed", true}, {"runtime_creation", "not_attempted"}}});
    expect(workspace::retire_refusals(workspace::plan_image_cleanup(root, plain.key, settled)).empty(),
           "a settled record of the failed start blocked the retirement");
    // A second outcome line of the same operation: the journal no longer says one thing.
    image::append_operation(plain.journal, plain.outcome);
    expect(refused(replan(plain)), "an intent with two outcome lines passed as one failed build");

    // A second build of the same record whose own lines do not make a pair: only the count of intents stops it.
    const auto twice = build(nothing);
    auto again = twice.intent; again.operation_id = workspace::new_id();
    auto again_outcome = twice.outcome; again_outcome.operation_id = again.operation_id;
    image::append_operation(twice.journal, again);
    image::append_operation(twice.journal, again_outcome);
    image::append_operation(twice.journal, again_outcome);
    expect(refused(replan(twice)), "two builds of one record passed as one failed build");

    expect(refused(build([](image::ImageRecord&, image::OperationRecord&, image::OperationRecord& outcome) { outcome.outcome = "failed_at_install_packages"; }).report),
           "an outcome naming another failure backed the record");
    expect(refused(build([](image::ImageRecord&, image::OperationRecord&, image::OperationRecord& outcome) { outcome.layer_id = workspace::new_id(); }).report),
           "an outcome naming another layer backed the record");
    expect(refused(build([](image::ImageRecord& record, image::OperationRecord&, image::OperationRecord&) {
               image::note_owned(record, image::ResourceKind::Storage, workspace::new_id(), "claimed after the outcome"); }).report),
           "a record claiming more than its outcome was backed");
    expect(refused(build([](image::ImageRecord&, image::OperationRecord&, image::OperationRecord& outcome) { outcome.failed_step.clear(); }).report),
           "an outcome that names no failed step backed a failed record");
    expect(refused(build([](image::ImageRecord& record, image::OperationRecord&, image::OperationRecord& outcome) { record.outcome = "ready"; outcome.outcome = "ready"; }).report),
           "a record that says ready was retired as a failed build");
    expect(refused(build([](image::ImageRecord& record, image::OperationRecord&, image::OperationRecord& outcome) { record.outcome = "incomplete"; outcome.outcome = "incomplete"; }).report),
           "an incomplete record with an outcome line passed as a failed build");

    // A step can fail with a result that reads as success (a worker that exits 0 without its cleanup confirmed).
    const auto zero = build([&](image::ImageRecord& record, image::OperationRecord& intent, image::OperationRecord& outcome) {
        record.outcome = "failed_at_install_packages"; outcome.outcome = record.outcome; outcome.failed_step = "install_packages";
        outcome.result = "0x00000000"; intent.started_at = before_boot; });
    expect(retirable(zero.report), "a failed step whose result reads 0x00000000 was not taken as a failed build");
    // Packages being installed may leave servicing at work: in the same boot such a build waits, like a cut-off one.
    const auto packages = build([](image::ImageRecord& record, image::OperationRecord&, image::OperationRecord& outcome) {
        record.outcome = "failed_at_install_packages"; outcome.outcome = record.outcome; outcome.failed_step = "install_packages"; outcome.result = "0x80070002"; });
    expect(packages.report["records"][0]["journal_failed_pair"] == true && blocked(packages.report, "image_build_may_be_running") &&
           !workspace::retire_refusals(packages.report).empty(), "a build that failed installing packages in this boot was retirable");
    const auto unnamed = build([](image::ImageRecord& record, image::OperationRecord&, image::OperationRecord& outcome) {
        record.outcome = "failed_unexpectedly"; outcome.outcome = record.outcome; outcome.failed_step = "unknown"; outcome.result = "threw"; });
    expect(unnamed.report["records"][0]["journal_failed_pair"] == true && blocked(unnamed.report, "image_build_may_be_running"),
           "a build that failed without naming its step in this boot was retirable");
    const auto unnamed_old = build([&](image::ImageRecord& record, image::OperationRecord& intent, image::OperationRecord& outcome) {
        record.outcome = "failed_unexpectedly"; outcome.outcome = record.outcome; outcome.failed_step = "unknown"; outcome.result = "threw";
        intent.started_at = before_boot; });
    expect(retirable(unnamed_old.report), "a build that threw before this boot was not retirable");
    std::error_code ignored;
    fs::remove_all(root, ignored);
}
int main() {
    try {
        retire_acceptance();
        retire_service_state();
        recovery_decisions();
        failed_build_retirement();
        cleanup_inspection();
        const auto root = executable_directory() / L"image-cache-tests" / wide(workspace::new_id());
        const std::string key(64, 'a');
        expect(!workspace::read_image_cache(root, key) && !fs::exists(root), "read-only absent cache created files");
        fs::create_directories(root);
        expect(!workspace::read_image_cache(root, key), "empty cache was not empty");
        for (const auto* outcome : {"incomplete", "failed_at_install_packages", "failed_unexpectedly", "ready"}) {
            const auto directory = root / wide(outcome); fs::create_directory(directory);
            const auto id = workspace::new_id();
            const auto path = directory / (wide(id) + L".imagerecord.json");
            image::ImageRecord record;
            record.image_id = workspace::new_id(); record.layer_id = workspace::new_id(); record.outcome = outcome;
            record.host_before = {{"build", "fixture"}}; record.host_after = record.host_before;
            const auto layer = directory / L"owned-layer"; fs::create_directory(layer);
            image::note_owned(record, image::ResourceKind::Layer, record.layer_id, path_utf8(layer));
            image::write_image_record(path, record);
            const auto hash = file_identity(path).at("sha256");
            const auto refused = [&] {
                try { (void)workspace::read_image_cache(directory, key); return false; }
                catch (const Error&) { return true; }
            };
            expect(refused(), "unpublished cache silently reused");
            write_new_json(directory / L"ready.json", {{"record_id", id}, {"image_key", key}, {"record_sha256", hash}});
            if (std::string(outcome) == "ready") {
                expect(workspace::read_image_cache(directory, key)->layer_id == record.layer_id, "ready owned cache refused");
                const auto retirement = directory / L"retirement.json";
                { std::ofstream stream(retirement, std::ios::binary); stream << "{torn"; }
                for (int restart = 0; restart < 2; ++restart) {
                    bool retired = false;
                    try { (void)workspace::read_image_cache(directory, key); }
                    catch (const Error& error) { retired = error.code() == "image_retirement_unresolved"; }
                    expect(retired, "partial durable retirement was lost on a fresh admission call");
                }
                expect(file_identity(path).at("sha256") == hash, "retirement refusal modified the original record");
                fs::remove(retirement);
                write_new_json(retirement, {{"state", "complete"}});
                expect(refused(), "completed retirement reused a stale ready index");
                fs::remove(retirement);
                junction(retirement, layer);
                expect(refused(), "retirement marker junction was followed or ignored");
                fs::remove(retirement);
                record.outcome = "incomplete"; image::replace_image_record(path, record);
                expect(refused(), "modified record accepted");
            } else {
                expect(refused(), "nonready cache accepted through index");
                expect(file_identity(path).at("sha256") == hash, "cache refusal modified original evidence");
            }
        }
        std::cout << "PASS missing/empty, partial/failure, unpublished, ready and hash-drift cache admission\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; return 1; }
}
