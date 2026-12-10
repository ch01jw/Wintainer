#include "runtime/workspace_reconcile.hpp"
#include "runtime/workspace.hpp"
#include "runtime/workspace_image.hpp"
#include "runtime/cms_container.hpp"
#include "runtime/hcs_runtime.hpp"
#include "runtime/sandbox_presence.hpp"
#include "image/build_record.hpp"
#include "image/operation_log.hpp"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace dbi::workspace {
namespace {
using runtime::kHcsSystemNotFound;

std::string lower(std::string value) {
    if (value.size() == 38 && value.front() == '{' && value.back() == '}') value = value.substr(1, 36);
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}
bool client_is(const Json& client, int expected) {
    return (client.is_number_unsigned() && client.get<unsigned>() == static_cast<unsigned>(expected)) ||
           (client.is_number_integer() && client.get<int64_t>() == expected) ||
           (client.is_string() && client.get<std::string>() == std::to_string(expected));
}
std::string text_field(const Json& record, const char* key) {
    return record.contains(key) && record[key].is_string() ? record[key].get<std::string>() : std::string();
}
bool exists_path(const fs::path& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
    const auto error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return false;
    throw Error("image_cache_unreadable", "Cannot inspect the image cache: " + hex_code(error));
}
std::string read_bounded(const fs::path& path, size_t limit) {
    if (GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)
        throw Error("image_needs_reconcile", "Unfinished image metadata cannot be a reparse point");
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw Error("image_needs_reconcile", "Unfinished image metadata is unreadable");
    std::string bytes;
    bytes.resize(limit + 1);
    stream.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<size_t>(stream.gcount()));
    if (bytes.size() > limit) throw Error("image_needs_reconcile", "Unfinished image metadata is too large");
    return bytes;
}
// Directories an earlier start already set aside for this key (".interrupted-*" or ".failed-*").
size_t set_aside_count(const fs::path& directory) {
    size_t count = 0;
    const auto prefix = path_utf8(directory.filename());
    for (const auto& entry : fs::directory_iterator(directory.parent_path())) {
        const auto name = path_utf8(entry.path().filename());
        if (name.starts_with(prefix + ".interrupted-") || name.starts_with(prefix + ".failed-")) ++count;
    }
    return count;
}
}

Json assess_stale_storage(const ServiceState& state, const std::string& storage_id, const std::string& layer_id) {
    const auto storage = lower(storage_id), layer = lower(layer_id);
    Json result{{"storage_id", storage}, {"present", false}, {"refusals", Json::array()}};
    const auto found = state.storages.find(storage);
    if (found == state.storages.end()) return result;
    result["present"] = true;
    const auto& entry = found->second;
    result["client"] = entry.client;
    result["parent"] = entry.parent;
    const auto refuse = [&](const char* code) {
        if (std::find(result["refusals"].begin(), result["refusals"].end(), code) == result["refusals"].end())
            result["refusals"].push_back(code);
    };
    if (!client_is(entry.client, kWorkspaceStorageClient)) refuse("storage_foreign_client");
    // A workspace storage is made from the image layer (CmsCreateStorage with its LayerId); the service
    // records it as a child of a storage whose parent is that layer. Observed 2026-11-01: on L0 that is the
    // client-31 storage 806c7c20 under layer b256283a, while the layer's own StorageId names a client-1
    // storage (49849245); in the lab, 2b08500f under layer 8d364772.
    const auto base = state.storages.find(entry.parent);
    const auto own_layer = state.layers.find(layer);
    if (own_layer == state.layers.end() || entry.parent.empty() || base == state.storages.end() || base->second.parent != layer)
        refuse("storage_not_on_layer");
    // The base is a client-31 storage, or the layer's own base storage (its StorageId) as client 1.
    // Observed 2026-11-17 on 26300.9974 (I-194): on the user PC the layer's StorageId is a client-31 storage
    // and the workspace storage hangs off it; in the lab the layer's StorageId is a client-1 storage and
    // the workspace storage hangs off that one. Inferred from I-109: the service had made the lab layer's
    // base again. With client 31 as the only accepted base, a VM a restart ended in the lab layout could
    // never be cleaned up (storage_base_unexpected), and a kernel-debug VM's host timeouts stayed.
    else if (!client_is(base->second.client, 31) &&
             !(client_is(base->second.client, 1) && own_layer->second.storage == entry.parent))
        refuse("storage_base_unexpected");
    for (const auto* collection : {&state.layers, &state.snapshots, &state.storages})
        for (const auto& [id, other] : *collection)
            if (id != storage && (other.parent == storage || other.storage == storage)) refuse("storage_has_dependents");
    return result;
}

Json record_image_binding(const fs::path& root, const Json& record) {
    const auto key = text_field(record, "image_key"), layer = text_field(record, "layer_id");
    if (!valid_image_key(key) || !valid_id(layer)) return {{"bound", false}, {"reason", "record_image_unknown"}};
    try {
        const auto image = read_image_cache(root / L"images" / wide(key), key);
        if (!image) return {{"bound", false}, {"reason", "image_not_ready"}};
        if (lower(image->layer_id) != layer) return {{"bound", false}, {"reason", "layer_differs"}};
    } catch (const Error& error) {
        return {{"bound", false}, {"reason", error.code()}};
    } catch (const std::exception&) {
        return {{"bound", false}, {"reason", "image_cache_unreadable"}};
    }
    return {{"bound", true}};
}

// Observed (research/raw/2026-11-01-l1-recovery-verify-210705): on 29683.1000 a reconcile and a launcher
// cleanup each removed exactly the dead workspace's client-32 storage (open/delete/close 0x0), nothing else.
bool stale_storage_delete_observed_on(std::string_view build_ubr) { return build_ubr == "29683.1000"; }

StaleStorageStep stale_storage_step(const StaleStorageView& view) {
    if (!view.listed_present && !view.lookup_present)
        return view.lookup_again_present ? StaleStorageStep::unsteady : StaleStorageStep::settle_absent;
    // A kept VM's disk: nothing below this line (a refusal, a delete) is reached.
    if (view.keep_storage) return StaleStorageStep::keep;
    if (view.refused || !view.listed_present) return StaleStorageStep::refuse;
    if (view.dry_run) return StaleStorageStep::would_delete;
    if (!view.expected) return StaleStorageStep::not_expected;
    if (!view.observed_build && !view.trial) return StaleStorageStep::unverified_build;
    if (view.sandbox_running) return StaleStorageStep::sandbox_running;
    return StaleStorageStep::delete_storage;
}

Json reconcile_stale_runtime(const fs::path& root, const Json& record, const Json& options) {
    const bool dry_run = options.value("dry_run", false), trial = options.value("trial_unverified_build", false);
    Json result{{"settled", false}, {"checked_at", utc_now()}};
    if (dry_run) result["would_settle"] = false;
    const auto container = text_field(record, "container_id"), storage = text_field(record, "storage_id"),
               layer = text_field(record, "layer_id");
    // Removing a kept VM (options.absent_settles_unbound): a record that does not name everything, or whose image
    // is no longer this root's, still settles when its storage is not registered at all. Nothing is deleted then,
    // whatever the image; the listing and two direct lookups 1 s apart must agree.
    const auto settles_absent = [&] {
        if (!options.value("absent_settles_unbound", false) || !valid_id(storage)) return false;
        StaleStorageView seen;
        seen.listed_present = assess_stale_storage(read_service_state(), storage, std::string()).value("present", false);
        seen.lookup_present = seen.lookup_again_present = service_entry_present("storage", storage);
        if (!seen.listed_present && !seen.lookup_present) {
            Sleep(1000);
            seen.lookup_again_present = service_entry_present("storage", storage);
        }
        if (stale_storage_step(seen) != StaleStorageStep::settle_absent) return false;
        result["storage"] = "absent";
        result["reason"] = "storage_absent";
        result[dry_run ? "would_settle" : "settled"] = true;
        return true;
    };
    // A kept VM's record (D-20261209-03) deletes nothing here: it needs the VM's id to see that the VM is gone,
    // and its storage's to look for the disk. The layer and the image binding are reported, not required.
    const bool keep = options.value("keep_storage", false);
    if (!valid_id(container) || !valid_id(storage) || (!keep && !valid_id(layer))) {
        if (settles_absent()) return result;
        result["reason"] = "record_identity_incomplete";
        return result;
    }
    result["binding"] = record_image_binding(root, record);
    const bool bound = result["binding"].value("bound", false);
    if (!bound && !keep) {
        if (settles_absent()) return result;
        result["reason"] = "record_not_bound_to_image";
        return result;
    }
    // The exact VM must be unknown to the platform twice (a direct open, with the enumeration agreeing);
    // any other answer decides nothing.
    runtime::Hcs hcs;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (attempt) Sleep(1000);
        runtime::ComputeSystem system;
        Json detail = Json::object();
        const auto opened = hcs.open_existing(container, system, detail);
        if (opened >= 0) {
            result["vm"] = "present";
            result["reason"] = "vm_present";
            return result;
        }
        Json systems;
        bool listed = false;
        if (SUCCEEDED(hcs.enumerate(systems)) && systems.is_array()) {
            listed = true;
            for (const auto& item : systems)
                if (!item.is_object() || !item.contains("Id") || !item["Id"].is_string() || lower(item["Id"].get<std::string>()) == container)
                    listed = false;
        }
        if (opened != kHcsSystemNotFound || !listed) {
            result["vm"] = "query_failed";
            result["vm_open_hresult"] = hex_code(static_cast<unsigned long>(opened));
            result["reason"] = "compute_query_failed";
            return result;
        }
    }
    result["vm"] = "absent";
    const auto assessment = assess_stale_storage(read_service_state(), storage, layer);
    result["storage_assessment"] = assessment;
    StaleStorageView view;
    view.listed_present = assessment.value("present", false);
    view.refused = !assessment["refusals"].empty();
    view.lookup_present = view.lookup_again_present = service_entry_present("storage", storage);
    // Absent counts only when it stays absent: the VM gets two looks 1 s apart, and so does its storage.
    if (!view.listed_present && !view.lookup_present) {
        Sleep(1000);
        view.lookup_again_present = service_entry_present("storage", storage);
    }
    view.dry_run = dry_run;
    view.expected = options.value("storage_expected", false);  // set by Manager::reconcile from expect_storages
    view.trial = trial;
    view.keep_storage = keep;
    // Deleting a storage a dead broker left, through a handle opened by id, is observed on the builds
    // stale_storage_delete_observed_on lists; elsewhere the request must accept that (D-20261028-01 style).
    if (view.listed_present && !view.refused) {
        view.observed_build = stale_storage_delete_observed_on(host_build_ubr());
        result["delete_observed_on_this_build"] = view.observed_build;
    }
    auto step = stale_storage_step(view);
    // The user's Sandbox (or a Wintainer viewer client), or CmService preparing a template; throws when the
    // compute systems cannot be listed (the record then stays unsettled).
    std::string sandbox_reason;
    if (step == StaleStorageStep::delete_storage) {
        sandbox_reason = runtime::sandbox_wait_reason();
        view.sandbox_running = !sandbox_reason.empty();
        step = stale_storage_step(view);
    }
    switch (step) {
    case StaleStorageStep::settle_absent:
        result["storage"] = "absent";
        result[dry_run ? "would_settle" : "settled"] = true;
        return result;
    case StaleStorageStep::keep:
        // The kept VM's VM is gone and its disk is left as it is. A disk the assessment would not take for this
        // record's own (or an image that is no longer this root's) settles too: the record would otherwise wait
        // for ever with nothing to delete, and the next start checks the disk before it opens it.
        result["storage"] = "kept";
        if (view.refused || !view.listed_present || !bound) result["storage_unverified"] = true;
        result[dry_run ? "would_settle" : "settled"] = true;
        return result;
    case StaleStorageStep::unsteady:
        result["storage"] = "unsteady";
        result["reason"] = "storage_lookup_unsteady";
        return result;
    case StaleStorageStep::refuse:
        result["storage"] = "refused";
        result["reason"] = "storage_refused";
        return result;
    case StaleStorageStep::would_delete:
        result["storage"] = "present";
        result["would_delete_storage"] = storage;
        result["would_settle"] = true;
        return result;
    case StaleStorageStep::not_expected:
        result["storage"] = "present";
        result["reason"] = "storage_not_expected";
        return result;
    case StaleStorageStep::unverified_build:
        result["storage"] = "present";
        result["reason"] = "storage_delete_unverified";
        return result;
    case StaleStorageStep::sandbox_running:
        result["storage"] = "present";
        result["reason"] = sandbox_reason.empty() ? std::string("windows_sandbox_running") : sandbox_reason;
        return result;
    case StaleStorageStep::delete_storage: {
        result["delete"] = runtime::delete_cms_storage(storage, kWorkspaceStorageClient,
                                                       record.contains("kernel_debug") && record["kernel_debug"].is_object());
        if (!result["delete"].value("kernel_debug_disabled", true)) {
            // Its kernel debug configuration is still on: kept, so a later reconcile can turn it off first.
            result["storage"] = "present";
            result["reason"] = "kernel_debug_disable_failed";
            return result;
        }
        if (!result["delete"].value("opened", false) || !result["delete"].value("deleted", false)) {
            result["storage"] = service_entry_present("storage", storage) ? "delete_failed" : "absent_after_failed_delete";
            result["reason"] = "storage_delete_failed";
            return result;
        }
        // Gone when two consecutive direct lookups agree, within about 30 s.
        int confirmations = 0;
        for (int i = 0; i < 30 && confirmations < 2; ++i) {
            Sleep(1000);
            confirmations = service_entry_present("storage", storage) ? 0 : confirmations + 1;
        }
        result["storage"] = confirmations >= 2 ? "deleted" : "delete_unconfirmed";
        result["settled"] = confirmations >= 2;
        if (confirmations < 2) result["reason"] = "storage_delete_unconfirmed";
        return result;
    }
    }
    // A step without its own case above (a future one) deletes nothing.
    result["storage"] = "refused";
    result["reason"] = "storage_step_unhandled";
    return result;
}

ULONGLONG utc_filetime(const std::string& text) {
    SYSTEMTIME time{};
    unsigned year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0, millis = 0;
    char zone = 0;
    if (sscanf_s(text.c_str(), "%4u-%2u-%2uT%2u:%2u:%2u.%3u%c", &year, &month, &day, &hour, &minute, &second, &millis,
                 &zone, 1) != 8 || zone != 'Z')
        return 0;
    time.wYear = static_cast<WORD>(year); time.wMonth = static_cast<WORD>(month); time.wDay = static_cast<WORD>(day);
    time.wHour = static_cast<WORD>(hour); time.wMinute = static_cast<WORD>(minute); time.wSecond = static_cast<WORD>(second);
    time.wMilliseconds = static_cast<WORD>(millis);
    FILETIME file{};
    if (!SystemTimeToFileTime(&time, &file)) return 0;
    return (static_cast<ULONGLONG>(file.dwHighDateTime) << 32) | file.dwLowDateTime;
}

bool booted_after(ULONGLONG boot_filetime, const std::string& utc) {
    const auto at = utc_filetime(utc);
    return at && boot_filetime > at;
}

ULONGLONG host_boot_filetime() {
    // Wall clock minus the tick count: a clock correction after boot shifts it (forward too, e.g. a
    // resumed saved state whose clock is synchronized), and with fast startup a power-off is not a
    // boot. For the interrupted-build gate this is never laxer than the correction: a build started
    // within the correction after the real boot may read as before it. For retirement
    // (host_restarted_since_build) it is a supporting signal only - what admits an entry there is the
    // per-kind count of claimed entries that are actually gone.
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const auto current = (static_cast<ULONGLONG>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    return current - GetTickCount64() * 10000ull;
}

Json interrupted_image_present(const ServiceState& state, const Json& claims, const std::vector<std::string>& planned_layer_ids) {
    Json present = claims_present(state, claims);
    std::set<std::string> listed, claimed;
    for (const auto& item : present) listed.insert(item.value("kind", "") + ":" + item.value("id", ""));
    for (const auto& claim : claims) claimed.insert(lower(claim.value("id", std::string())));
    std::set<std::string> planned;
    for (const auto& id : planned_layer_ids) planned.insert(lower(id));
    const auto add = [&](const char* kind, const std::string& id, Json why) {
        if (listed.insert(std::string(kind) + ":" + id).second) {
            why["kind"] = kind;
            why["id"] = id;
            present.push_back(std::move(why));
        }
    };
    // A layer the service created before the record claimed it still carries the planned LayerId; a
    // build-client layer whose metadata cannot be read could be one.
    for (const auto& [id, layer] : state.layers) {
        std::string named;
        bool readable = layer.metadata.is_string();
        try { if (readable) named = lower(parse_json(layer.metadata.get<std::string>()).value("LayerId", std::string())); }
        catch (const std::exception&) { readable = false; }
        if (!named.empty() && planned.contains(named)) add("layer", id, {{"planned_layer_id", named}});
        else if (!readable && client_is(layer.client, 31) && !planned.empty()) add("layer", id, {{"metadata", "unreadable"}});
    }
    // Anything built on what the build claimed keeps it in use.
    for (const auto* collection : {&state.layers, &state.snapshots, &state.storages})
        for (const auto& [id, entry] : *collection)
            if (claimed.contains(entry.parent) || claimed.contains(entry.storage))
                add(collection == &state.layers ? "layer" : collection == &state.snapshots ? "snapshot" : "storage", id,
                    {{"built_on_claim", true}});
    return present;
}

Json set_aside_interrupted_image(const fs::path& directory, const std::function<ServiceState()>& read_state) {
    Json report{{"directory", path_utf8(directory)}, {"set_aside", false}};
    if (!exists_path(directory) || exists_path(directory / L"ready.json") || exists_path(directory / L"retirement.json"))
        return report;
    if (GetFileAttributesW(directory.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)
        throw Error("unsafe_image_cache", "Image cache cannot be a reparse point");
    Json claims = Json::array();
    std::vector<std::string> planned;
    std::map<std::string, std::string> intents;  // operation id -> started_at
    std::set<std::string> ended;
    size_t entries = 0, records = 0;
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (++entries > 128) throw Error("image_needs_reconcile", "Unfinished image directory has too many entries");
        const auto name = path_utf8(entry.path().filename());
        if (name.ends_with(".imagerecord.json")) {
            if (++records > 8) throw Error("image_needs_reconcile", "Unfinished image directory has too many records");
            image::ImageRecord record;
            try { record = image::from_json(parse_json(read_bounded(entry.path(), 2 * 1024 * 1024))); }
            catch (const Error&) { throw; }
            catch (const std::exception&) { throw Error("image_needs_reconcile", "An unfinished image record is unreadable"); }
            for (const auto& owned : record.owns) {
                const auto kind = std::string(image::resource_kind_name(owned.kind));
                if (kind != "layer" && kind != "storage" && kind != "snapshot") continue;
                const auto id = lower(owned.id);
                if (!valid_id(id)) throw Error("image_needs_reconcile", "An unfinished image record claims an invalid resource id");
                claims.push_back({{"kind", kind}, {"id", id}});
                if (kind == "layer" && exists_path(layer_directory(id))) report["layer_directory_present"] = id;
            }
        } else if (name == "operations.jsonl") {
            std::istringstream lines(read_bounded(entry.path(), 2 * 1024 * 1024));
            std::string line;
            size_t count = 0;
            while (std::getline(lines, line)) {
                if (++count > 64) throw Error("image_needs_reconcile", "Unfinished image journal is too long");
                if (line.empty()) continue;
                image::OperationRecord operation;
                try { operation = image::operation_from_json(parse_json(line)); }
                catch (const std::exception&) { throw Error("image_needs_reconcile", "An unfinished image journal line is unreadable"); }
                const auto id = operation.before.value("planned_layer_id", std::string());
                if (operation.phase == "intent" && !id.empty()) planned.push_back(id);
                if (operation.phase == "intent") intents.emplace(operation.operation_id, operation.started_at);
                if (operation.phase == "outcome") ended.insert(operation.operation_id);
            }
        }
    }
    if (!entries) return report;  // empty: nothing was started here
    report["claims"] = claims;
    // A build without its outcome line may still be servicing until the PC restarts (lab 2026-11-01:
    // TiWorker outlived the killed broker); one whose start time cannot be read never counts as ended.
    const auto boot = host_boot_filetime();
    bool cut_off = false;
    for (const auto& [operation, started] : intents) {
        if (ended.contains(operation)) continue;
        cut_off = true;
        if (!utc_filetime(started)) { report["start_time_unreadable"] = operation; return report; }
        if (!booted_after(boot, started)) { report["build_may_be_running"] = operation; return report; }
    }
    report["present"] = interrupted_image_present(read_state(), claims, planned);
    if (!report["present"].empty() || report.contains("layer_directory_present")) return report;
    // A build that keeps failing must not leave one folder per start.
    if (set_aside_count(directory) >= 3) { report["keeps_failing"] = true; return report; }
    const auto aside = directory.native() + (cut_off || intents.empty() ? L".interrupted-" : L".failed-") + std::to_wstring(GetTickCount64());
    if (!MoveFileExW(directory.c_str(), aside.c_str(), 0))
        throw Error("image_needs_reconcile", "An interrupted image directory could not be set aside: " + hex_code(GetLastError()));
    report["set_aside"] = true;
    report["moved_to"] = path_utf8(fs::path(aside));
    return report;
}

Reconciler native_reconciler(const fs::path& root) {
    return [root](const Json& record, const Json& options) { return reconcile_stale_runtime(root, record, options); };
}
}
