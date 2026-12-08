#include "runtime/workspace_image.hpp"
#include "runtime/workspace.hpp"
#include "image/operation_log.hpp"
#include "runtime/workspace_reconcile.hpp"
#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>
#include <tlhelp32.h>

namespace dbi::workspace {
namespace {
constexpr DWORD kMetadataLimit = 2 * 1024 * 1024;
Handle pin(const fs::path& path, bool directory) {
    Handle handle(CreateFileW(path.c_str(), directory ? FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES : GENERIC_READ,
        directory ? FILE_SHARE_READ | FILE_SHARE_WRITE : FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr));
    if (!handle) throw Error("cleanup_metadata_unreadable", "Cannot pin image metadata: " + hex_code(GetLastError()));
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (!GetFileInformationByHandleEx(handle.get(), FileAttributeTagInfo, &info, sizeof(info)))
        throw Error("cleanup_metadata_unreadable", "Cannot inspect image metadata handle");
    if ((info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        !!(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory)
        throw Error("unsafe_image_cache", "Image metadata must be ordinary files and directories");
    return handle;
}
bool metadata_exists(const fs::path& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
    const auto error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return false;
    throw Error("cleanup_metadata_unreadable", "Image metadata lookup failed: " + hex_code(error));
}
std::string read_metadata(const fs::path& path, std::vector<Handle>& pins) {
    pins.push_back(pin(path, false));
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(pins.back().get(), &size) || size.QuadPart < 0 || size.QuadPart > kMetadataLimit)
        throw Error("cleanup_metadata_limit", "Image metadata exceeds the 2 MiB inspection limit");
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    DWORD done{};
    if (!ReadFile(pins.back().get(), bytes.data(), static_cast<DWORD>(bytes.size()), &done, nullptr) || done != bytes.size())
        throw Error("cleanup_metadata_unreadable", "Image metadata read was incomplete");
    return bytes;
}
void block(Json& report, std::string_view value) {
    auto& list = report["blockers"];
    const Json item = std::string(value);
    if (std::find(list.begin(), list.end(), item) == list.end()) list.push_back(item);
}
std::string guid(std::string value) {
    if (value.size() == 38 && value.front() == '{' && value.back() == '}') value = value.substr(1, 36);
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (!valid_id(value)) throw Error("invalid_image_record", "Image resource identity is invalid");
    return value;
}
Json resource_claims(const std::vector<image::OwnedResource>& resources) {
    if (resources.size() > 128) throw Error("cleanup_metadata_limit", "Too many image resource claims");
    Json claims = Json::array();
    std::set<std::string> seen;
    for (const auto& item : resources) {
        if (item.kind != image::ResourceKind::Layer && item.kind != image::ResourceKind::Storage &&
            item.kind != image::ResourceKind::Snapshot) continue;
        const auto kind = std::string(image::resource_kind_name(item.kind));
        const auto id = guid(item.id);
        if (!seen.insert(kind + ":" + id).second) throw Error("invalid_image_record", "Duplicate image resource claim");
        claims.push_back({{"kind", kind}, {"id", id}, {"presence", "not_queried"}});
    }
    std::sort(claims.begin(), claims.end(), [](const Json& a, const Json& b) { return a.dump() < b.dump(); });
    return claims;
}
}
// containerworker installs the packages into a layer; cmimageworker applies CmService's adjustments and can
// outlive the call that gave up waiting for it (user PC 2026-11-14: adjust_layer, 0x800705b4 after 60 s).
// A process list that cannot be read, or that ends before a single process was seen, throws: unknown is never
// taken for "no worker".
bool image_worker_running() {
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snapshot) throw Error("process_query_failed", "Cannot list processes: " + hex_code(GetLastError()));
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    size_t seen = 0;
    for (BOOL more = Process32FirstW(snapshot.get(), &entry); more; more = Process32NextW(snapshot.get(), &entry)) {
        ++seen;
        for (const auto* name : {L"cmimageworker.exe", L"containerworker.exe"})
            if (_wcsicmp(entry.szExeFile, name) == 0) return true;
    }
    const auto error = GetLastError();
    if (seen == 0 || error != ERROR_NO_MORE_FILES)
        throw Error("process_query_failed", "Process list ended early: " + hex_code(error));
    return false;
}
bool valid_image_key(std::string_view key) {
    return key.size() == 64 && key.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}
Json cleanup_workspace_references(std::string_view key, const Json& records, const Json& workspaces) {
    std::set<std::string> layers;
    for (const auto& record : records)
        if (record.contains("layer_id") && record["layer_id"].is_string()) layers.insert(record["layer_id"].get<std::string>());
    Json result = Json::array();
    for (const auto& workspace : workspaces) {
        const auto state = workspace.value("state", std::string());
        const auto workspace_key = workspace.value("image_key", std::string());
        const auto layer_text = workspace.value("layer_id", std::string());
        std::string layer;
        bool invalid = !workspace_key.empty() && !valid_image_key(workspace_key);
        try { if (!layer_text.empty()) layer = guid(layer_text); }
        catch (const Error&) { invalid = true; }
        const bool uncertain = !terminal(state) || state == "NeedsReconcile" ||
            !workspace.value("cleanup_confirmed", false) || workspace.value("image_preparation_pending", false);
        const bool matches = workspace_key == key || (!layer.empty() && layers.contains(layer));
        if (matches || (uncertain && (workspace_key.empty() || invalid)))
            result.push_back({{"id", workspace.at("id")}, {"state", state}, {"image_key", workspace_key},
                {"layer_id", layer_text}, {"blocks_cleanup", uncertain},
                {"runtime_creation", workspace.value("runtime_creation", "unknown")},
                {"reason", matches ? "image_or_layer_reference" : "unresolved_image_reference"}});
    }
    return result;
}
Json plan_image_cleanup(const fs::path& root, std::string_view key, const Json& workspaces) {
    if (!valid_image_key(key)) throw Error("invalid_image_key", "Use a lowercase 64-digit image key");
    Json report{{"kind", "dbi.image-cleanup-plan"}, {"schema_version", 1}, {"checked_at", utc_now()},
        {"dry_run", true}, {"can_execute", false}, {"image_key", key}, {"records", Json::array()},
        {"ownership_basis", "record_claims_only"}, {"system_reference_graph", "not_collected"},
        {"blockers", Json::array({"system_reference_graph_unknown", "delete_contract_not_live_validated"})}};
    const auto images = root / L"images";
    const auto directory = images / wide(key);
    report["cache"] = {{"directory", path_utf8(directory)}, {"index_present", false}};
    for (const auto& workspace : workspaces) {
        // A preparation is busy only while this broker runs it. A record a previous broker left
        // (NeedsReconcile, loaded from disk) never resumes; its preparation ended with that broker.
        const auto state = workspace.value("state", std::string());
        if (state == "Preparing" || (!terminal(state) && workspace.value("image_preparation_pending", false))) {
            block(report, "image_preparation_busy");
            report["metadata_inspected"] = false;
            report["workspace_references"] = cleanup_workspace_references(key, report["records"], workspaces);
            return report;
        }
    }
    report["metadata_inspected"] = true;
    try {
        std::vector<Handle> pins;
        pins.push_back(pin(root, true));
        if (!metadata_exists(images) || !metadata_exists(directory)) throw Error("image_cache_missing", "Image cache does not exist");
        pins.push_back(pin(images, true));
        pins.push_back(pin(directory, true));
        const bool retiring = metadata_exists(directory / L"retirement.json");
        report["cache"]["retirement_marker_present"] = retiring;
        if (retiring) block(report, "image_retirement_unresolved");
        Json index;
        const auto index_path = directory / L"ready.json";
        const bool indexed = metadata_exists(index_path);
        report["cache"]["index_present"] = indexed;
        std::vector<fs::path> paths;
        if (indexed) {
            index = parse_json(read_metadata(index_path, pins));
            const auto id = index.value("record_id", std::string());
            if (!valid_id(id) || index.value("image_key", "") != key)
                throw Error("invalid_image_cache", "Image index identity does not match the requested cache");
            paths.push_back(directory / (wide(id) + L".imagerecord.json"));
        } else {
            block(report, "image_index_missing");
            size_t inspected_entries = 0;
            for (const auto& entry : fs::directory_iterator(directory)) {
                if (++inspected_entries > 128) throw Error("cleanup_metadata_limit", "Image directory exceeds 128 entries");
                const auto name = path_utf8(entry.path().filename());
                if (!name.ends_with(".imagerecord.json")) continue;
                if (paths.size() == 8) throw Error("cleanup_metadata_limit", "More than eight unpublished image records");
                paths.push_back(entry.path());
            }
            std::sort(paths.begin(), paths.end());
            if (paths.empty()) block(report, "image_record_missing");
            if (paths.size() > 1) block(report, "multiple_image_records");
        }
        std::vector<image::OperationRecord> journal;
        const auto journal_path = directory / L"operations.jsonl";
        if (metadata_exists(journal_path)) {
            const auto bytes = read_metadata(journal_path, pins);
            report["cache"]["journal_sha256"] = sha256(bytes);
            std::istringstream stream(bytes);
            std::string line;
            size_t lines = 0;
            while (std::getline(stream, line)) {
                if (++lines > 64) throw Error("cleanup_metadata_limit", "Image journal exceeds 64 lines");
                if (line.empty()) continue;
                try { journal.push_back(image::operation_from_json(parse_json(line))); }
                catch (const std::exception&) { block(report, "image_journal_damaged"); }
            }
        } else block(report, "image_journal_missing");
        for (const auto& path : paths) {
            Json row{{"record_file", path_utf8(path.filename())}};
            try {
                const auto name = path_utf8(path.filename());
                const auto id = name.substr(0, name.size() - std::string_view(".imagerecord.json").size());
                if (!valid_id(id)) throw Error("invalid_image_record", "Image record filename is not a canonical ID");
                const auto bytes = read_metadata(path, pins);
                const auto digest = sha256(bytes);
                row["record_id"] = id; row["record_sha256"] = digest;
                if (indexed && index.value("record_sha256", "") != digest)
                    throw Error("invalid_image_cache", "Image record bytes do not match the index");
                const auto record = image::from_json(parse_json(bytes));
                row["image_id"] = guid(record.image_id); row["outcome"] = record.outcome;
                row["layer_id"] = record.layer_id.empty() ? "" : guid(record.layer_id);
                row["claimed_resources"] = resource_claims(record.owns);
                // When the last claim was noted: a restart after it may have rebuilt part of the layer's chain.
                std::string noted_last;
                for (const auto& owned : record.owns) noted_last = std::max(noted_last, owned.noted_at);
                row["claims_noted_last"] = noted_last;
                row["host_build"] = record.host_build;
                const bool unchanged = !record.host_before.empty() && !record.host_after.empty() &&
                    image::fingerprint_differences(record.host_before, record.host_after).empty();
                row["host_inputs_unchanged"] = unchanged;
                if (record.outcome != "ready") block(report, "image_not_ready");
                size_t pairs = 0, intents_only = 0, failed_pairs = 0, intents = 0;
                std::string intent_started, failed_started, failed_step;
                for (const auto& intent : journal) {
                    if (intent.phase != "intent" || intent.kind != "image_build" || intent.image_id != record.image_id ||
                        intent.before.value("planned_layer_id", "") != id || !valid_id(intent.operation_id)) continue;
                    const auto same_operation = std::count_if(journal.begin(), journal.end(), [&](const auto& entry) {
                        return entry.operation_id == intent.operation_id;
                    });
                    ++intents;
                    if (same_operation == 1) { ++intents_only; intent_started = intent.started_at; }
                    if (same_operation != 2) continue; // duplicate or conflicting phases cannot establish provenance
                    for (const auto& outcome : journal) {
                        if (outcome.phase == "outcome" && outcome.operation_id == intent.operation_id &&
                            outcome.kind == "image_build" && outcome.image_id == record.image_id &&
                            outcome.result == "0x00000000" && outcome.failed_step.empty() &&
                            outcome.layer_id == record.layer_id && outcome.outcome == record.outcome &&
                            resource_claims(outcome.created) == row["claimed_resources"])
                            ++pairs;
                        // The same pair for a build that ended in a named failure: the outcome line repeats the
                        // record's own failed outcome, layer and claims.
                        // (The result is not asked: a worker that exits 0 without its cleanup confirmed is a
                        // failed step whose result reads 0x00000000, build_worker.cpp.)
                        if (outcome.phase == "outcome" && outcome.operation_id == intent.operation_id &&
                            outcome.kind == "image_build" && outcome.image_id == record.image_id &&
                            !outcome.failed_step.empty() &&
                            record.outcome.starts_with("failed") && outcome.outcome == record.outcome &&
                            outcome.layer_id == record.layer_id &&
                            resource_claims(outcome.created) == row["claimed_resources"]) {
                            ++failed_pairs;
                            failed_started = intent.started_at;
                            failed_step = outcome.failed_step;
                        }
                    }
                }
                row["journal_pair_matches"] = pairs == 1;
                // A build its broker or the PC ended midway (lab 2026-11-01) leaves the record
                // "incomplete", only its intent in the journal and no host fingerprint after; the
                // record still claims what it created. Retirement then rests on that single intent
                // naming this record and on the service's own LayerId for the layer (assess_retire_layer).
                const bool interrupted = pairs == 0 && intents_only == 1 && record.outcome == "incomplete";
                row["journal_intent_only"] = interrupted;
                // A build that finished by failing (user PC 2026-11-14: adjust_layer, 0x800705b4) keeps the layer it
                // made, unpersisted until the PC restarts and for good once persisted, and its directory refuses
                // every later start. It is as well backed as a cut-off build - one intent naming this record,
                // its one outcome repeating the record's failure, layer and claims - so retirement accepts it the
                // same way; without this nothing but a restart could remove such a layer.
                const bool failed = !interrupted && pairs == 0 && intents == 1 && intents_only == 0 && failed_pairs == 1;
                row["journal_failed_pair"] = failed;
                if (interrupted) {
                    block(report, "image_build_interrupted");
                    // Its servicing can outlive the broker (lab: TiWorker kept running) until the PC restarts.
                    if (!booted_after(host_boot_filetime(), intent_started)) block(report, "image_build_may_be_running");
                }
                else if (failed) {
                    block(report, "image_build_failed");
                    // A build that failed while its packages were being installed, or in a way it could not
                    // name, may have left servicing at work as a cut-off build does (TiWorker outlived the
                    // worker in the lab): the same wait for a restart. Other steps end with their own call;
                    // the retirement still looks for a servicing worker (Manager, image_worker_running).
                    if ((failed_step == "install_packages" || record.outcome == "failed_unexpectedly") &&
                        !booted_after(host_boot_filetime(), failed_started))
                        block(report, "image_build_may_be_running");
                }
                else {
                    if (!unchanged) block(report, "image_inputs_not_verified");
                    if (pairs != 1) block(report, "image_provenance_unconfirmed");
                }
                const auto& claims = row["claimed_resources"];
                const bool layer_claim = std::any_of(claims.begin(), claims.end(), [&](const Json& claim) {
                    return claim["kind"] == "layer" && claim["id"] == row["layer_id"];
                });
                if (!layer_claim) block(report, "image_layer_unclaimed");
                row["readable"] = true;
            } catch (const Error& error) {
                row["readable"] = false; row["error"] = error.code(); block(report, error.code());
            } catch (const std::exception&) {
                row["readable"] = false; row["error"] = "invalid_image_metadata"; block(report, "invalid_image_metadata");
            }
            report["records"].push_back(std::move(row));
        }
    } catch (const Error& error) { block(report, error.code()); }
      catch (const std::exception&) { block(report, "image_metadata_query_failed"); }
    report["workspace_references"] = cleanup_workspace_references(key, report["records"], workspaces);
    for (const auto& ref : report["workspace_references"])
        if (ref["blocks_cleanup"].get<bool>()) block(report, "workspace_reference_unresolved");
    return report;
}
}
