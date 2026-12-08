#include "runtime/image_retire.hpp"
#include "runtime/hcs_runtime.hpp"
#include "runtime/layer_handle.hpp"
#include "runtime/workspace.hpp"
#include <shlobj.h>
#include <algorithm>
#include <cctype>
#include <set>

namespace dbi::workspace {
namespace {
constexpr const wchar_t* kCmService = LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion\Containers\CmService)";
constexpr int kClientId = 31;  // the client id the build creates layers with (build_runner create_layer)

std::string lower_id(std::string value) {
    if (value.size() == 38 && value.front() == '{' && value.back() == '}') value = value.substr(1, 36);
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}
std::string id_text(const Json& value) { return value.is_string() ? lower_id(value.get<std::string>()) : std::string(); }
struct Key {
    HKEY value{};
    ~Key() { if (value) RegCloseKey(value); }
};
// false when the key does not exist (or was deleted under us); every other failure throws.
bool open_key(const std::wstring& path, Key& key) {
    const auto status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &key.value);
    if (status == ERROR_SUCCESS) return true;
    if (status == ERROR_FILE_NOT_FOUND || status == ERROR_KEY_DELETED) return false;
    throw Error("retire_service_unreadable", "CmService registry read failed: " + hex_code(static_cast<unsigned long>(status)));
}
// A value as text (REG_SZ) or number (REG_DWORD); null when absent or of another type.
// `deleted` is set when the service removed the key while it was being read (cascade delete).
Json read_value(HKEY key, const wchar_t* name, bool& deleted) {
    DWORD type{}, bytes{};
    auto status = RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes);
    if (status == ERROR_KEY_DELETED) { deleted = true; return nullptr; }
    if (status == ERROR_FILE_NOT_FOUND) return nullptr;
    if (status != ERROR_SUCCESS || bytes > 1024 * 1024)
        throw Error("retire_service_unreadable", "CmService value read failed: " + hex_code(static_cast<unsigned long>(status)));
    std::vector<BYTE> data(bytes + sizeof(wchar_t), 0);
    status = RegQueryValueExW(key, name, nullptr, &type, data.data(), &bytes);
    if (status == ERROR_KEY_DELETED) { deleted = true; return nullptr; }
    if (status != ERROR_SUCCESS)
        throw Error("retire_service_unreadable", "CmService value read failed: " + hex_code(static_cast<unsigned long>(status)));
    if (type == REG_DWORD && bytes == sizeof(DWORD)) return *reinterpret_cast<const DWORD*>(data.data());
    if (type == REG_SZ || type == REG_EXPAND_SZ) return utf8(reinterpret_cast<const wchar_t*>(data.data()));
    return nullptr;
}
std::map<std::string, ServiceEntry> read_collection(const wchar_t* collection, bool layers) {
    std::map<std::string, ServiceEntry> result;
    Key key;
    const auto base = std::wstring(kCmService) + L"\\" + collection;
    if (!open_key(base, key)) return result;
    for (DWORD index = 0;; ++index) {
        wchar_t name[256]{};
        DWORD length = 256;
        const auto status = RegEnumKeyExW(key.value, index, name, &length, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS) break;
        if (status != ERROR_SUCCESS)
            throw Error("retire_service_unreadable", "CmService enumeration failed: " + hex_code(static_cast<unsigned long>(status)));
        if (result.size() >= 4096) throw Error("retire_service_unreadable", "Too many CmService entries");
        Key child;
        if (!open_key(base + L"\\" + std::wstring(name, length), child)) continue;  // removed meanwhile
        bool deleted = false;
        ServiceEntry entry;
        entry.parent = id_text(read_value(child.value, L"ParentId", deleted));
        entry.storage = id_text(read_value(child.value, L"StorageId", deleted));
        // Every collection carries ClientId (workspace storages 32, a layer's build storage 31, the
        // service's own 1; L0 and lab 2026-11-01); only layers carry metadata and a path.
        entry.client = read_value(child.value, L"ClientId", deleted);
        if (layers) {
            entry.metadata = read_value(child.value, L"LayerMetadata", deleted);
            entry.path = read_value(child.value, L"Path", deleted);
            entry.os_version = read_value(child.value, L"OSVersion", deleted);
            entry.state = read_value(child.value, L"State", deleted);
        }
        if (!deleted) result[lower_id(utf8(std::wstring(name, length)))] = std::move(entry);
    }
    return result;
}
// Present unless the lookup says it is gone. A directory being deleted answers access denied:
// that is still present, never absence.
bool path_present(const std::wstring& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
    const auto error = GetLastError();
    return !(error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
}
// Direct lookup of one entry, so absence is never inferred from an enumeration that skipped it.
bool entry_present(const char* kind, const std::string& id) {
    const wchar_t* collection = std::string_view(kind) == "layer" ? L"Layers"
                              : std::string_view(kind) == "snapshot" ? L"Snapshots" : L"PersistedStorages";
    Key key;
    return open_key(std::wstring(kCmService) + L"\\" + collection + L"\\" + wide(id), key);
}
void write_marker(const fs::path& directory, const Json& value, bool replace) {
    const auto marker = directory / L"retirement.json";
    const auto pending = directory / (L"retirement." + wide(new_id()) + L".pending");
    write_new_json(pending, value);
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
    if (!MoveFileExW(pending.c_str(), marker.c_str(), flags))
        throw Error("retire_marker_failed", "Could not commit the retirement marker: " + hex_code(GetLastError()));
}
std::set<std::string> claim_ids(const Json& claims) {
    std::set<std::string> ids;
    if (claims.is_array())
        for (const auto& claim : claims)
            if (claim.is_object()) ids.insert(lower_id(claim.value("id", std::string())));
    return ids;
}
// Everything the service deletes with a layer (it gathers all incoming references, H-163): the layer,
// its StorageId, entries whose ParentId or StorageId points into the reached set, and the storage each
// reached entry names.
std::set<std::string> reached_from(const ServiceState& state, const std::string& layer_id) {
    std::set<std::string> reached{layer_id};
    const auto layer = state.layers.find(layer_id);
    if (layer != state.layers.end() && !layer->second.storage.empty()) reached.insert(layer->second.storage);
    for (bool grew = true; grew;) {
        grew = false;
        for (const auto* collection : {&state.snapshots, &state.storages})
            for (const auto& [id, entry] : *collection) {
                if (!reached.contains(id) && ((!entry.parent.empty() && reached.contains(entry.parent)) ||
                                              (!entry.storage.empty() && reached.contains(entry.storage)))) {
                    reached.insert(id); grew = true;
                }
                if (reached.contains(id) && !entry.storage.empty() && !reached.contains(entry.storage)) {
                    reached.insert(entry.storage); grew = true;
                }
            }
    }
    return reached;
}
// The compute systems the platform reports, reduced to what a reviewer compares (id, owner,
// state). Recorded around the delete because a CmService template on the layer goes with it.
Json compute_systems() {
    try {
        runtime::Hcs hcs;
        Json systems;
        const auto hr = hcs.enumerate(systems);
        Json rows = Json::array();
        if (SUCCEEDED(hr) && systems.is_array())
            for (const auto& row : systems)
                rows.push_back({{"id", lower_id(row.value("Id", std::string()))}, {"owner", row.value("Owner", std::string())},
                                {"state", row.value("State", std::string())}});
        return {{"hresult", hex_code(static_cast<unsigned long>(hr))}, {"systems", rows}};
    } catch (const std::exception& error) {
        return {{"hresult", "unavailable"}, {"error", error.what()}, {"systems", Json::array()}};
    }
}
Json vanished_systems(const Json& before, const Json& after) {
    std::set<std::string> now;
    for (const auto& row : after.value("systems", Json::array())) now.insert(row.value("id", std::string()));
    Json gone = Json::array();
    for (const auto& row : before.value("systems", Json::array()))
        if (!now.contains(row.value("id", std::string()))) gone.push_back(row);
    return gone;
}
// Whether the layer, its directory and every claimed entry are gone, by direct lookups.
Json absence(const std::string& layer_id, const std::wstring& directory, const Json& claims) {
    Json left = Json::array();
    if (claims.is_array())
        for (const auto& claim : claims) {
            const auto kind = claim.value("kind", std::string());
            if (kind != "layer" && kind != "snapshot" && kind != "storage") continue;
            const auto id = lower_id(claim.value("id", std::string()));
            if (entry_present(kind.c_str(), id)) left.push_back({{"kind", kind}, {"id", id}});
        }
    const bool key = entry_present("layer", layer_id), folder = path_present(directory);
    return {{"layer_key_present", key}, {"layer_directory_present", folder}, {"claims_present", left},
            {"gone", !key && !folder && left.empty()}};
}
}

bool service_entry_present(const char* kind, const std::string& id) { return entry_present(kind, lower_id(id)); }
ServiceState read_service_state() {
    // Two reads must agree: an index-based enumeration can skip an entry while the service
    // deletes the one before it.
    for (int attempt = 0; attempt < 5; ++attempt) {
        ServiceState first{read_collection(L"Layers", true), read_collection(L"Snapshots", false), read_collection(L"PersistedStorages", false)};
        ServiceState second{read_collection(L"Layers", true), read_collection(L"Snapshots", false), read_collection(L"PersistedStorages", false)};
        const auto same = [](const auto& a, const auto& b) {
            if (a.size() != b.size()) return false;
            for (const auto& [id, entry] : a) {
                const auto other = b.find(id);
                if (other == b.end() || other->second.parent != entry.parent || other->second.storage != entry.storage ||
                    other->second.client != entry.client || other->second.metadata != entry.metadata || other->second.path != entry.path)
                    return false;
            }
            return true;
        };
        if (same(first.layers, second.layers) && same(first.snapshots, second.snapshots) && same(first.storages, second.storages))
            return first;
        Sleep(500);
    }
    throw Error("retire_service_unstable", "CmService state kept changing while it was read");
}
bool delete_observed_on(std::string_view build_ubr) { return build_ubr == "29683.1000"; }
std::string host_build_ubr() {
    Key key;
    if (!open_key(LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion)", key))
        throw Error("retire_service_unreadable", "Windows version key is missing");
    bool deleted = false;
    const auto build = read_value(key.value, L"CurrentBuild", deleted);
    const auto ubr = read_value(key.value, L"UBR", deleted);
    if (!build.is_string() || !ubr.is_number_unsigned())
        throw Error("retire_service_unreadable", "Windows build or UBR is unreadable");
    return build.get<std::string>() + "." + std::to_string(ubr.get<unsigned>());
}
fs::path system_directory() {
    wchar_t buffer[MAX_PATH + 1]{};
    const auto chars = GetSystemDirectoryW(buffer, MAX_PATH + 1);
    if (chars == 0 || chars > MAX_PATH) throw Error("retire_service_unreadable", "System directory is unavailable");
    return fs::path(std::wstring(buffer, chars));
}
std::wstring layer_directory(const std::string& layer_id) {
    PWSTR folder = nullptr;
    const auto hr = SHGetKnownFolderPath(FOLDERID_ProgramData, KF_FLAG_DEFAULT, nullptr, &folder);
    std::wstring base = SUCCEEDED(hr) && folder ? folder : L"";
    CoTaskMemFree(folder);
    if (base.empty()) throw Error("retire_service_unreadable", "ProgramData known folder is unavailable");
    return base + LR"(\Microsoft\Windows\Containers\Layers\)" + wide(layer_id);
}

std::vector<std::string> retire_refusals(const Json& plan) {
    static const std::set<std::string> accepted{"system_reference_graph_unknown", "delete_contract_not_live_validated",
                                                "image_index_missing", "image_not_ready", "image_build_interrupted",
                                                "image_build_failed"};
    std::vector<std::string> refusals;
    if (!plan.contains("blockers") || !plan["blockers"].is_array()) return {"plan_without_blockers"};
    for (const auto& blocker : plan["blockers"])
        if (!blocker.is_string() || !accepted.contains(blocker.get<std::string>()))
            refusals.push_back(blocker.is_string() ? blocker.get<std::string>() : "invalid_blocker");
    if (plan.value("references_changed", false)) refusals.push_back("references_changed");
    return refusals;
}

Json retire_target(const Json& plan) {
    if (!plan.contains("records") || !plan["records"].is_array() || plan["records"].size() != 1)
        throw Error("retire_record_ambiguous", "Retirement needs exactly one image record");
    const auto& row = plan["records"][0];
    // An interrupted build's record is backed by its journal intent alone, a failed build's by its intent and
    // its failed outcome (plan_image_cleanup).
    if (!row.value("readable", false) || !(row.value("journal_pair_matches", false) || row.value("journal_intent_only", false) ||
                                           row.value("journal_failed_pair", false)))
        throw Error("retire_record_unproven", "The image record is unreadable or not backed by its journal");
    const auto record_id = row.value("record_id", std::string());
    const auto layer_id = row.value("layer_id", std::string());
    if (!valid_id(record_id) || !valid_id(layer_id))
        throw Error("retire_record_unproven", "The image record names no layer");
    const auto claims = row.contains("claimed_resources") && row["claimed_resources"].is_array()
        ? row["claimed_resources"] : Json::array();
    bool claimed = false;
    for (const auto& claim : claims)
        claimed = claimed || (claim.value("kind", "") == "layer" && claim.value("id", "") == layer_id);
    if (!claimed) throw Error("retire_record_unproven", "The image record does not claim its layer");
    return {{"record_id", record_id}, {"layer_id", layer_id}, {"outcome", row.value("outcome", "")},
            {"record_file", row.value("record_file", "")}, {"claims", claims},
            {"claims_noted_last", row.value("claims_noted_last", std::string())}};
}

Json assess_retire_layer(const ServiceState& state, const std::string& layer_id, const std::string& record_id,
                         const Json& claims, const std::wstring& expected_directory, bool host_restarted_since_build) {
    Json result{{"layer_id", layer_id}, {"present", false}, {"dependents", Json::array()},
                {"unclaimed", Json::array()}, {"refusals", Json::array()}};
    if (host_restarted_since_build) result["rebuilt_by_service"] = Json::array();
    const auto found = state.layers.find(layer_id);
    if (found == state.layers.end()) return result;
    result["present"] = true;
    const auto& layer = found->second;
    const auto refuse = [&](const char* code) {
        if (std::find(result["refusals"].begin(), result["refusals"].end(), code) == result["refusals"].end())
            result["refusals"].push_back(code);
    };
    const bool product_client = layer.client.is_number_unsigned() ? layer.client.get<unsigned>() == kClientId
                              : layer.client.is_string() && layer.client.get<std::string>() == std::to_string(kClientId);
    if (!product_client) refuse("retire_layer_foreign_client");
    std::string planned;
    try { planned = layer.metadata.is_string() ? lower_id(parse_json(layer.metadata.get<std::string>()).value("LayerId", std::string())) : ""; }
    catch (const std::exception&) { planned.clear(); }
    if (planned.empty() || planned != lower_id(record_id)) refuse("retire_layer_metadata_mismatch");
    result["path"] = layer.path;
    if (!layer.path.is_string() || _wcsicmp(wide(layer.path.get<std::string>()).c_str(), expected_directory.c_str()) != 0)
        refuse("retire_layer_path_mismatch");
    const auto reached = reached_from(state, layer_id);
    for (const auto& [id, other] : state.layers)
        if (id != layer_id && ((!other.parent.empty() && reached.contains(other.parent)) ||
                               (!other.storage.empty() && reached.contains(other.storage))))
            refuse("retire_layer_has_children");
    const auto claimed = claim_ids(claims);
    for (const auto& id : reached) {
        if (id == layer_id) continue;
        const char* kind = state.snapshots.contains(id) ? "snapshot" : state.storages.contains(id) ? "storage" : "missing";
        result["dependents"].push_back({{"kind", kind}, {"id", id}});
        if (!claimed.contains(id)) result["unclaimed"].push_back({{"kind", kind}, {"id", id}});
    }
    if (host_restarted_since_build && !result["unclaimed"].empty()) {
        // What a restart left in place of claimed entries (I-109). An unclaimed entry counts as rebuilt
        // by the service only when it is CmService's own (client 1), hangs from this layer by ParentId
        // alone (not pulled in through a StorageId), and no other layer reaches it; per kind, no more
        // are accepted than claimed entries of that kind are gone, else none of that kind is. The rest
        // (a workspace disk, an unknown client, a missing id) stays unclaimed and refuses.
        size_t gone_snapshots = 0, gone_storages = 0;
        if (claims.is_array())
            for (const auto& claim : claims) {
                const auto kind = claim.value("kind", std::string());
                const auto id = lower_id(claim.value("id", std::string()));
                if (kind == "snapshot" && !state.snapshots.contains(id)) ++gone_snapshots;
                if (kind == "storage" && !state.storages.contains(id)) ++gone_storages;
            }
        std::set<std::string> elsewhere;
        for (const auto& [id, other] : state.layers) {
            (void)other;
            if (id == layer_id) continue;
            const auto theirs = reached_from(state, id);
            elsewhere.insert(theirs.begin(), theirs.end());
        }
        const auto service_client = [](const Json& client) {
            return client.is_number_unsigned() ? client.get<unsigned>() == 1u : client.is_string() && client.get<std::string>() == "1";
        };
        // ParentId only, up to the layer; every entry passed on the way is claimed or CmService's own
        // (so nothing under a workspace disk, client 32, counts as rebuilt).
        const auto hangs_from_layer = [&](std::string id) {
            for (size_t hops = 0; hops <= state.snapshots.size() + state.storages.size(); ++hops) {
                const auto snapshot = state.snapshots.find(id);
                const auto storage = state.storages.find(id);
                const ServiceEntry* entry = snapshot != state.snapshots.end() ? &snapshot->second
                                          : storage != state.storages.end() ? &storage->second : nullptr;
                if (!entry || entry->parent.empty()) return false;
                if (hops > 0 && !claimed.contains(id) && !service_client(entry->client)) return false;
                if (entry->parent == layer_id) return true;
                id = entry->parent;
            }
            return false;
        };
        Json candidates = Json::array(), rest = Json::array();
        size_t candidate_snapshots = 0, candidate_storages = 0;
        for (const auto& entry : result["unclaimed"]) {
            const auto id = entry["id"].get<std::string>();
            const auto kind = entry["kind"].get<std::string>();
            const auto snapshot = state.snapshots.find(id);
            const auto storage = state.storages.find(id);
            const ServiceEntry* found_entry = snapshot != state.snapshots.end() ? &snapshot->second
                                            : storage != state.storages.end() ? &storage->second : nullptr;
            if (found_entry && service_client(found_entry->client) && hangs_from_layer(id) && !elsewhere.contains(id)) {
                candidates.push_back(entry);
                ++(kind == "snapshot" ? candidate_snapshots : candidate_storages);
            } else {
                rest.push_back(entry);
            }
        }
        const bool snapshots_fit = candidate_snapshots <= gone_snapshots, storages_fit = candidate_storages <= gone_storages;
        Json accepted = Json::array();
        for (const auto& entry : candidates)
            ((entry["kind"] == "snapshot" ? snapshots_fit : storages_fit) ? accepted : rest).push_back(entry);
        result["rebuilt_check"] = {{"gone_snapshots", gone_snapshots}, {"gone_storages", gone_storages},
                                   {"candidate_snapshots", candidate_snapshots}, {"candidate_storages", candidate_storages},
                                   {"accepted", accepted.size()}, {"left", rest.size()}};
        result["rebuilt_by_service"] = accepted;
        result["unclaimed"] = rest;
    }
    if (!result["unclaimed"].empty()) refuse("retire_unclaimed_dependents");
    return result;
}

Json claims_with_rebuilt(const Json& claims, const Json& assessment) {
    Json checked = claims.is_array() ? claims : Json::array();
    if (assessment.contains("rebuilt_by_service") && assessment["rebuilt_by_service"].is_array())
        for (const auto& entry : assessment["rebuilt_by_service"]) checked.push_back(entry);
    return checked;
}

Json claims_present(const ServiceState& state, const Json& claims) {
    Json present = Json::array();
    if (!claims.is_array()) return present;
    for (const auto& claim : claims) {
        const auto kind = claim.value("kind", std::string());
        const auto id = lower_id(claim.value("id", std::string()));
        const bool here = (kind == "layer" && state.layers.contains(id)) || (kind == "snapshot" && state.snapshots.contains(id)) ||
                          (kind == "storage" && state.storages.contains(id));
        if (here) present.push_back({{"kind", kind}, {"id", id}});
    }
    return present;
}

Json retire_image(const fs::path& image_directory, const Json& target, const Json& assessment, const Json& host,
                  DWORD budget_ms) {
    const auto started = GetTickCount64();
    const auto layer_id = target.at("layer_id").get<std::string>();
    const auto record_id = target.at("record_id").get<std::string>();
    const auto& record_claims = target.at("claims");
    const bool restarted = target.value("host_restarted_since_build", false);
    // What must be gone afterwards: the claims and what the service rebuilt in their place.
    const auto claims = claims_with_rebuilt(record_claims, assessment);
    Json outcome{{"kind", "dbi.image-retirement"}, {"schema_version", 1}, {"requested_at", utc_now()},
                 {"record_id", record_id}, {"layer_id", layer_id}, {"claims", record_claims}, {"host", host},
                 {"assessment", assessment}, {"delete_attempted", false}};
    const auto directory = layer_directory(layer_id);
    if (!assessment.value("present", false)) {
        const auto state = absence(layer_id, directory, claims);
        outcome["after"] = state;
        outcome["outcome"] = state.value("gone", false) ? "already_absent" : "registry_absent_residue";
        return outcome;  // nothing deleted, no marker
    }
    auto layer = runtime::OpenLayer::open_by_id(layer_id, kClientId);
    outcome["open"] = layer.detail();
    if (!layer.open()) { outcome["outcome"] = "open_failed"; return outcome; }
    // The handle names the GUID we passed in (CmsOpenLayer copies it), so it is a sanity
    // check only; the service-side identity is the re-assessment taken while it is held open.
    outcome["handle_layer_id"] = layer.handle_layer_id();
    const auto again = assess_retire_layer(read_service_state(), layer_id, record_id, record_claims, directory, restarted);
    if (outcome["handle_layer_id"] != layer_id || again != assessment) {
        Json closed;
        outcome["close"] = Json{{"hresult", hex_code(static_cast<unsigned long>(layer.close(closed)))}, {"detail", closed}};
        outcome["reassessment"] = again;
        outcome["outcome"] = "state_changed";
        return outcome;  // nothing deleted, no marker
    }
    outcome["compute_systems_before"] = compute_systems();
    outcome["phase"] = "intent";
    outcome["delete_attempted"] = true;
    write_marker(image_directory, outcome, false);
    try {
        Json deleted, closed, closed_again;
        const HRESULT hr = layer.request_delete(deleted);
        outcome["delete"] = deleted;
        // The service collects the layer when the handle closes (H-163); a failed close is
        // retried once at once, so the outcome below describes the final handle state.
        HRESULT close_hr = layer.close(closed);
        outcome["close"] = Json{{"hresult", hex_code(static_cast<unsigned long>(close_hr))}, {"detail", closed}};
        if (FAILED(close_hr)) {
            close_hr = layer.close(closed_again);
            outcome["close_retry"] = Json{{"hresult", hex_code(static_cast<unsigned long>(close_hr))}, {"detail", closed_again}};
        }
        if (FAILED(hr)) {
            outcome["after"] = absence(layer_id, directory, claims);
            outcome["outcome"] = "delete_failed";
        } else if (FAILED(close_hr)) {
            outcome["after"] = absence(layer_id, directory, claims);
            outcome["outcome"] = "close_failed";
        } else {
            // Gone only when two consecutive direct lookups agree; a read error is recorded and
            // the wait goes on within the budget.
            Json state = Json::object();
            int confirmations = 0;
            for (;;) {
                try {
                    state = absence(layer_id, directory, claims);
                    confirmations = state.value("gone", false) ? confirmations + 1 : 0;
                } catch (const Error& error) {
                    outcome["last_read_error"] = {{"code", error.code()}, {"message", error.what()}};
                    confirmations = 0;
                }
                if (confirmations >= 2 || GetTickCount64() - started >= budget_ms) break;
                Sleep(confirmations ? 1000 : 2000);
            }
            outcome["after"] = state;
            outcome["outcome"] = confirmations >= 2 ? "deleted" : "delete_pending";
        }
    } catch (const Error& error) {
        outcome["outcome"] = "delete_requested_unverified";
        outcome["error"] = {{"code", error.code()}, {"message", error.what()}};
    } catch (const std::exception& error) {
        outcome["outcome"] = "delete_requested_unverified";
        outcome["error"] = {{"code", "unexpected"}, {"message", error.what()}};
    }
    outcome["compute_systems_after"] = compute_systems();
    outcome["compute_systems_vanished"] = vanished_systems(outcome["compute_systems_before"], outcome["compute_systems_after"]);
    outcome["waited_ms"] = GetTickCount64() - started;
    outcome["phase"] = "outcome";
    outcome["finished_at"] = utc_now();
    try { write_marker(image_directory, outcome, true); }
    catch (const Error& error) { outcome["marker_error"] = error.code(); }
    return outcome;
}

Json reconcile_retirement(const fs::path& image_directory) {
    const auto marker_path = image_directory / L"retirement.json";
    Json marker;
    try { marker = read_json(marker_path); }
    catch (const std::exception&) { throw Error("retire_marker_unreadable", "The retirement marker cannot be read"); }
    if (marker.value("kind", "") != "dbi.image-retirement" || !marker.contains("layer_id") || !marker.contains("claims"))
        throw Error("retire_marker_unreadable", "The retirement marker is not one this tool wrote");
    if (marker.value("outcome", "") == "deleted") return marker;
    const auto layer_id = marker.at("layer_id").get<std::string>();
    if (!valid_id(layer_id)) throw Error("retire_marker_unreadable", "The retirement marker names no layer");
    const auto directory = layer_directory(layer_id);
    const auto checked = claims_with_rebuilt(marker.at("claims"), marker.value("assessment", Json::object()));
    const auto first = absence(layer_id, directory, checked);
    Sleep(1000);
    const auto second = absence(layer_id, directory, checked);
    marker["reconciled_at"] = utc_now();
    marker["reconcile_check"] = second;
    if (first.value("gone", false) && second.value("gone", false)) {
        marker["previous_outcome"] = marker.value("outcome", "");
        marker["outcome"] = "deleted";
        marker["phase"] = "outcome";
        write_marker(image_directory, marker, true);
    }
    return marker;
}
}
