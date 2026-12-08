#include "image/build_runner.hpp"
#include "image/build_worker.hpp"
#include "common/execution_identity.hpp"
#include "image/automation_assets.hpp"

#include "image/operation_log.hpp"

#include "image/layer_metadata.hpp"

#include <combaseapi.h>
#include <objbase.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>

namespace dbi::image {
namespace {

// The servicing side of cmclient.dll's CmsServicingCreateLayer descriptor (_CMS_LAYER_PROPERTIES). Its NDR
// layout (proc 52, RPC iface F1C37891-201F-4AA3-94B1-A5D131B04920 v1.0) GREW across Windows builds:
//   26100.9444: FC_BOGUS_STRUCT memory_size 8 = one [unique,string] wchar_t* (the LayerMetadata path).
//   29683.1000: FC_BOGUS_STRUCT memory_size 16 = metadata_path (offset 0, unchanged) + a SECOND [unique]
//               pointer (offset 8) to a nested complex struct (binary-analyst 2026-10-12, NDR TYPE bytes).
// dbictl's 8-byte struct made the 29683 marshaller read offset+8 out of the uninitialized debug-fill stack
// (0xCC...) and dereference it -> 0xC0000005 in NdrComplexArrayBufferSize. The second field is a UNIQUE
// pointer, so NULL is legal (the marshaller emits a null refid, no deref) and the 26100 service only reads
// the first 8 bytes - so a 16-byte struct with extended_props=nullptr is correct on BOTH builds.
struct LayerProperties {
    const wchar_t* metadata_path;   // offset 0  (all builds)
    const void*    extended_props;  // offset 8  (added 29683.1000; MUST stay null - unique ptr)
};
static_assert(sizeof(LayerProperties) == 2 * sizeof(void*), "29683 NDR reads a 16-byte complex struct");

using PfnCreateLayer = HRESULT(WINAPI*)(int client_id, const LayerProperties* properties, void** out_layer);
using PfnGetLayerId = GUID*(WINAPI*)(GUID* out, void* layer);
using PfnGetLayerPath = const wchar_t*(WINAPI*)(void* layer);
using PfnSetupView = HRESULT(WINAPI*)(void* layer, void** out_silo_job);
using PfnAdjustLayer = HRESULT(WINAPI*)(void* layer, const wchar_t* adjustments_path);
using PfnPersistLayer = HRESULT(WINAPI*)(void* layer);
using PfnWaitReady = HRESULT(WINAPI*)(void* layer);
using PfnCloseLayer = HRESULT(WINAPI*)(void** layer);
using PfnInitBaseImage = HRESULT(WINAPI*)(const GUID* image_type, const wchar_t* host_root,
                                          const wchar_t* container_root, const wchar_t* stack_dir,
                                          const wchar_t* log_name);

struct Library {
    HMODULE handle = nullptr;
    DWORD load_error = ERROR_SUCCESS;

    explicit Library(const wchar_t* name, DWORD flags) {
        handle = LoadLibraryExW(name, nullptr, flags);
        if (!handle) load_error = GetLastError();
    }
    ~Library() { if (handle) FreeLibrary(handle); }
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;

    template <typename T>
    T resolve(const char* name, std::vector<std::string>& missing) const {
        if (!handle) return nullptr;
        auto* address = GetProcAddress(handle, name);
        if (!address) missing.emplace_back(name);
        return reinterpret_cast<T>(address);
    }
};

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

std::string guid_text(const GUID& value) {
    wchar_t text[40]{};
    if (!StringFromGUID2(value, text, 40)) return {};
    std::wstring braced(text);
    if (braced.size() >= 2) braced = braced.substr(1, braced.size() - 2);
    return lower(utf8(braced));
}

// Borrows a primary token from the running TrustedInstaller service.
//
// That is the account the OS services with, so it is what we prefer for the worker. It is not what
// makes the install work - the metadata's wcifs descriptor id is (H-55) - and schtasks accepts the
// account name only to run as SYSTEM anyway, so borrowing is the only way to actually get it.
//
// Returns a null handle and fills `why` when the token cannot be borrowed; the caller then runs the
// worker as itself and says so in the record.
Handle borrow_trustedinstaller_token(Json& why) {
    why = Json{{"wanted", "NT SERVICE\\TrustedInstaller"}};
    HANDLE self = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &self)) {
        const Handle own(self);
        TOKEN_PRIVILEGES privileges{};
        privileges.PrivilegeCount = 1;
        if (LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &privileges.Privileges[0].Luid)) {
            privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            AdjustTokenPrivileges(own.get(), FALSE, &privileges, 0, nullptr, nullptr);
            why["se_debug"] = GetLastError() == ERROR_SUCCESS;
        }
    }
    const SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) {
        why["error"] = "OpenSCManager";
        why["last_error"] = GetLastError();
        return Handle{};
    }
    const SC_HANDLE service = OpenServiceW(manager, L"TrustedInstaller", SERVICE_START | SERVICE_QUERY_STATUS);
    if (!service) {
        why["error"] = "OpenService";
        why["last_error"] = GetLastError();
        CloseServiceHandle(manager);
        return Handle{};
    }
    if (!StartServiceW(service, 0, nullptr)) {
        const DWORD error = GetLastError();
        why["already_running"] = error == ERROR_SERVICE_ALREADY_RUNNING;
        if (error != ERROR_SERVICE_ALREADY_RUNNING) why["start_error"] = error;
    } else {
        why["started_service"] = true;
    }
    DWORD pid = 0;
    for (int attempt = 0; attempt < 50 && pid == 0; ++attempt) {
        SERVICE_STATUS_PROCESS status{};
        DWORD needed = 0;
        if (QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&status),
                                 sizeof(status), &needed) &&
            status.dwCurrentState == SERVICE_RUNNING) {
            pid = status.dwProcessId;
            break;
        }
        Sleep(200);
    }
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    why["service_pid"] = pid;
    if (pid == 0) {
        why["error"] = "service did not reach SERVICE_RUNNING";
        return Handle{};
    }
    const Handle target(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!target) {
        why["error"] = "OpenProcess";
        why["last_error"] = GetLastError();
        return Handle{};
    }
    HANDLE borrowed = nullptr;
    if (!OpenProcessToken(target.get(), TOKEN_DUPLICATE | TOKEN_QUERY, &borrowed)) {
        why["error"] = "OpenProcessToken";
        why["last_error"] = GetLastError();
        return Handle{};
    }
    const Handle keep(borrowed);
    HANDLE primary = nullptr;
    if (!DuplicateTokenEx(keep.get(), TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation, TokenPrimary, &primary)) {
        why["error"] = "DuplicateTokenEx";
        why["last_error"] = GetLastError();
        return Handle{};
    }
    why["ok"] = true;
    return Handle{primary};
}

void save(const fs::path& path, const ImageRecord& record) {
    if (path.empty()) return;
    try {
        // Atomic replace, not remove-then-write: a build step can be the last thing that happens
        // before the process is killed, and the record is the only claim on what it created.
        replace_image_record(path, record);
    } catch (const Error&) {
        // A record we cannot write must not take the build down: the build itself is the thing that
        // created state, and losing the log is worse than losing it loudly but not worth aborting for.
    }
}
}

Json prepare_build_automation_assets(const BuildRequest& request, const fs::path& tools) {
    const auto windows = request.automation_windows_directory.empty()
        ? request.host_root / L"Windows" : request.automation_windows_directory;
    return stage_automation_assets(windows, tools, request.work_directory / L"automation-assets",
                                   request.automation_expected_inputs, request.automation_viewer_listener);
}

// What the service recorded for a layer once it was persisted.
//
// PersistLayer creates more than the layer key: a persisted storage, a child storage and a snapshot
// (H-51). Our record used to name only the layer, while the header next to it claimed to mirror the
// whole chain - so a later cleanup would not have known about the rest. The service's own registry is
// the only place those ids appear, so that is where we read them.
Json persisted_resources(std::string_view layer_id) {
    // What the service recorded for a layer once it was persisted.
    //
    // The shape, read off the registry (26200.9457): a PersistedStorages entry with ParentType 2 is
    // parented by the LAYER, and one with ParentType 1 by another STORAGE. A build leaves two of the
    // first kind - the layer's own StorageId and the one the platform materialises - and a chain of
    // the second hanging off the first. A snapshot names the layer in ParentId and a storage in
    // StorageId. Seeding only from the layer's StorageId missed the materialised one entirely.
    Json found{{"storage_id", ""}, {"storages", Json::array()}, {"snapshots", Json::array()}};
    const std::wstring root = LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion\Containers\CmService\)";
    const auto read_string = [](HKEY key, const wchar_t* name) -> std::string {
        wchar_t buffer[128]{};
        DWORD bytes = sizeof(buffer);
        if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, buffer, &bytes) != ERROR_SUCCESS) return {};
        return utf8(buffer);
    };
    const auto same = [](const std::string& a, const std::string& b) {
        return !a.empty() && !b.empty() && _stricmp(a.c_str(), b.c_str()) == 0;
    };

    HKEY layer_key = nullptr;
    const std::wstring layer_path = root + L"Layers\\" + wide(layer_id);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, layer_path.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &layer_key) !=
        ERROR_SUCCESS) {
        found["read"] = false;
        return found;
    }
    found["read"] = true;
    found["storage_id"] = read_string(layer_key, L"StorageId");
    DWORD state = 0, size = sizeof(state);
    if (RegGetValueW(layer_key, nullptr, L"State", RRF_RT_REG_DWORD, nullptr, &state, &size) == ERROR_SUCCESS) {
        found["state"] = state;
    }
    RegCloseKey(layer_key);

    // Every PersistedStorages row, read once, then closed over by parentage.
    struct Row { std::string id, parent; };
    std::vector<Row> rows;
    HKEY storages = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, (root + L"PersistedStorages").c_str(), 0,
                      KEY_READ | KEY_WOW64_64KEY, &storages) == ERROR_SUCCESS) {
        for (DWORD i = 0;; ++i) {
            wchar_t name[128]{};
            DWORD length = 128;
            if (RegEnumKeyExW(storages, i, name, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            HKEY one = nullptr;
            if (RegOpenKeyExW(storages, name, 0, KEY_READ | KEY_WOW64_64KEY, &one) != ERROR_SUCCESS) continue;
            rows.push_back(Row{utf8(name), read_string(one, L"ParentId")});
            RegCloseKey(one);
        }
        RegCloseKey(storages);
    }

    std::vector<std::string> mine;
    const std::string layer(layer_id);
    for (const auto& row : rows) {
        if (same(row.parent, layer)) mine.push_back(row.id);
    }
    for (int depth = 0; depth < 8; ++depth) {
        const size_t before = mine.size();
        for (const auto& row : rows) {
            const bool known = std::any_of(mine.begin(), mine.end(),
                                           [&](const std::string& m) { return same(m, row.id); });
            if (known) continue;
            const bool child = std::any_of(mine.begin(), mine.end(),
                                           [&](const std::string& m) { return same(m, row.parent); });
            if (child) mine.push_back(row.id);
        }
        if (mine.size() == before) break;
    }
    for (const auto& id : mine) found["storages"].push_back(id);

    HKEY snaps = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, (root + L"Snapshots").c_str(), 0, KEY_READ | KEY_WOW64_64KEY,
                      &snaps) == ERROR_SUCCESS) {
        for (DWORD i = 0;; ++i) {
            wchar_t name[128]{};
            DWORD length = 128;
            if (RegEnumKeyExW(snaps, i, name, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            HKEY one = nullptr;
            if (RegOpenKeyExW(snaps, name, 0, KEY_READ | KEY_WOW64_64KEY, &one) != ERROR_SUCCESS) continue;
            const std::string parent_id = read_string(one, L"ParentId");
            const std::string storage_id = read_string(one, L"StorageId");
            RegCloseKey(one);
            const bool ours = same(parent_id, layer) ||
                              std::any_of(mine.begin(), mine.end(),
                                          [&](const std::string& m) { return same(m, storage_id); });
            if (ours) found["snapshots"].push_back(utf8(name));
        }
        RegCloseKey(snaps);
    }
    return found;
}

Json registry_resources() {
    // Per bucket, not one flag for the service: if PersistedStorages opens and Snapshots does not,
    // a single flag would say "read" and every claimed snapshot would be reported gone.
    Json found{{"storages", Json::array()},
               {"snapshots", Json::array()},
               {"storages_read", false},
               {"snapshots_read", false},
               {"read", false}};
    const std::wstring root = LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion\Containers\CmService\)";
    bool any = false;
    for (const auto* which : {L"PersistedStorages", L"Snapshots"}) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, (root + which).c_str(), 0,
                          KEY_READ | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) {
            continue;
        }
        any = true;
        const bool is_snapshots = std::wstring(which) == L"Snapshots";
        const char* bucket = is_snapshots ? "snapshots" : "storages";
        found[is_snapshots ? "snapshots_read" : "storages_read"] = true;
        for (DWORD i = 0;; ++i) {
            wchar_t name[256]{};
            DWORD size = 256;
            const LSTATUS status =
                RegEnumKeyExW(key, i, name, &size, nullptr, nullptr, nullptr, nullptr);
            if (status == ERROR_NO_MORE_ITEMS) break;
            if (status != ERROR_SUCCESS) {
                // Anything else means the list we have is short, and a short list turns into
                // "the service lost your resource". Say so instead.
                found[is_snapshots ? "snapshots_read" : "storages_read"] = false;
                found["truncated"] = true;
                found["enumerate_error"] = static_cast<uint32_t>(status);
                break;
            }
            found[bucket].push_back(lower(utf8(name)));
        }
        RegCloseKey(key);
    }
    found["read"] = any;
    return found;
}

Json reconcile_images(const fs::path& record_directory, const fs::path& layer_store, const Json* registry) {
    Json report{{"kind", "dbi.image_reconcile"},
                {"schema_version", 1},
                {"tool_version", tool_version},
                {"checked_at", utc_now()},
                {"records", Json::array()},
                {"layers_we_do_not_claim", Json::array()},
                {"problems", Json::array()}};
    const fs::path store = layer_store.empty()
                               ? fs::path(LR"(C:\ProgramData\Microsoft\Windows\Containers\Layers)")
                               : layer_store;
    report["record_directory"] = path_utf8(record_directory);
    report["layer_store"] = path_utf8(store);

    std::error_code ec;
    if (!fs::is_directory(record_directory, ec)) {
        report["problems"].push_back("the record directory does not exist: " +
                                     path_utf8(record_directory));
        report["verdict"] = "needs_reconcile";
        return report;
    }

    // What is actually on disk, lowercased so the comparison is not case-sensitive.
    std::vector<std::string> on_disk;
    if (fs::is_directory(store, ec)) {
        for (const auto& entry : fs::directory_iterator(store, fs::directory_options::skip_permission_denied, ec)) {
            // path_utf8, not .string(): the latter is the ANSI code page on MSVC, and a single
            // non-ASCII directory name would make dump() throw and lose the whole report.
            if (entry.is_directory(ec)) on_disk.push_back(lower(path_utf8(entry.path().filename())));
        }
    } else {
        report["problems"].push_back("the layer store does not exist: " + path_utf8(store));
    }
    // Whether the store could be listed at all. Without this the comparison below runs against an
    // empty list and reports every claimed layer as gone - the same overreach the service buckets
    // guard against, which had no equivalent here until an audit pointed it out.
    const bool store_read = fs::is_directory(store, ec);
    report["layer_store_read"] = store_read;
    report["layers_on_disk"] = on_disk.size();

    const Json service = registry != nullptr ? *registry : registry_resources();
    // Carry the per-bucket detail through. Computing which half could not be read and then
    // reporting only the aggregate leaves an operator looking at
    // `consistent_as_far_as_checked` with no way to tell WHICH half was skipped.
    report["service"] = Json{{"read", service.value("read", false)},
                             {"storages_read", service.value("storages_read", false)},
                             {"snapshots_read", service.value("snapshots_read", false)},
                             {"storages", service.value("storages", Json::array()).size()},
                             {"snapshots", service.value("snapshots", Json::array()).size()}};
    if (service.contains("truncated")) report["service"]["truncated"] = service.at("truncated");
    if (service.contains("enumerate_error")) {
        report["service"]["enumerate_error"] = service.at("enumerate_error");
    }
    if (!service.value("read", false)) {
        // Not a problem on its own: a host without CmService is a legitimate place to read records.
        report["service"]["note"] = "the CmService registry could not be read; storages and snapshots were not compared";
    }

    std::vector<std::string> claimed;
    unsigned finished = 0, unfinished = 0, missing = 0;
    for (const auto& entry : fs::directory_iterator(record_directory, fs::directory_options::skip_permission_denied, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const std::string name = lower(path_utf8(entry.path().filename()));
        if (name.find(".imagerecord.json") == std::string::npos) continue;
        Json row{{"file", path_utf8(entry.path())}};
        ImageRecord record;
        try {
            record = from_json(read_json(entry.path()));
        } catch (const Error& error) {
            row["readable"] = false;
            row["error"] = error.code();
            report["problems"].push_back("unreadable image record: " + path_utf8(entry.path()));
            report["records"].push_back(std::move(row));
            continue;
        } catch (const std::exception& error) {
            // Malformed JSON comes out of the parser, not as our Error, and catching only ours left
            // it to terminate the process. A reconcile run exists to survey wreckage; a single bad
            // file in the pile is the normal case, not a reason to take the survey down.
            row["readable"] = false;
            row["error"] = "parse_failed";
            row["message"] = error.what();
            report["problems"].push_back("unreadable image record: " + path_utf8(entry.path()));
            report["records"].push_back(std::move(row));
            continue;
        }
        row["readable"] = true;
        row["image_id"] = record.image_id;
        row["layer_id"] = record.layer_id;
        row["outcome"] = record.outcome;
        // A build that never wrote a terminal outcome is the interesting one: the process died
        // before it could say what happened, so nothing but the machine can settle it.
        const bool complete = record.outcome == "persisted" || record.outcome == "ready";
        if (complete) ++finished; else ++unfinished;
        row["finished"] = complete;

        Json present = Json::array(), gone = Json::array(), unknown_layers = Json::array();
        for (const auto& owned : record.owns) {
            if (owned.kind != ResourceKind::Layer) continue;
            claimed.push_back(lower(owned.id));
            if (!store_read) {
                unknown_layers.push_back(owned.id);
                continue;
            }
            const bool here = std::find(on_disk.begin(), on_disk.end(), lower(owned.id)) != on_disk.end();
            (here ? present : gone).push_back(owned.id);
            if (!here) ++missing;
        }
        row["layers_present"] = present;
        row["layers_gone"] = gone;
        row["layers_unknown"] = unknown_layers;
        // Records claim storages and snapshots too, and until now nothing looked at them: a layer
        // can still be on disk while the service has forgotten the storage that belongs with it.
        Json other_present = Json::array(), other_gone = Json::array(), other_unknown = Json::array();
        for (const auto& owned : record.owns) {
            const char* bucket = owned.kind == ResourceKind::Storage    ? "storages"
                                 : owned.kind == ResourceKind::Snapshot ? "snapshots"
                                                                        : nullptr;
            if (bucket == nullptr) continue;
            const std::string id = lower(owned.id);
            const Json have = service.value(bucket, Json::array());
            const bool here = std::any_of(have.begin(), have.end(), [&](const Json& k) {
                return k.is_string() && k.get<std::string>() == id;
            });
            Json claim{{"kind", resource_kind_name(owned.kind)}, {"id", owned.id}};
            const bool bucket_read =
                service.value(owned.kind == ResourceKind::Snapshot ? "snapshots_read" : "storages_read",
                              service.value("read", false));
            if (!bucket_read) {
                // Third bucket on purpose. An audit found that an unreadable registry put every
                // claimed storage into `gone`, and `gone` is exactly the field a future cleanup
                // would read. Not being able to look is not evidence of absence.
                other_unknown.push_back(std::move(claim));
            } else {
                (here ? other_present : other_gone).push_back(std::move(claim));
            }
        }
        row["service_resources_present"] = other_present;
        row["service_resources_gone"] = other_gone;
        row["service_resources_unknown"] = other_unknown;
        if (!other_gone.empty()) {
            report["problems"].push_back(
                "a record claims a storage or snapshot the service no longer has: " + record.image_id);
        }
        if (!gone.empty()) {
            report["problems"].push_back("a record claims a layer that is not in the store: " +
                                         record.image_id);
        }
        report["records"].push_back(std::move(row));
    }
    report["records_read"] = report["records"].size();
    report["finished_builds"] = finished;
    report["unfinished_builds"] = unfinished;
    report["claimed_layers_missing"] = missing;

    // The journal catches what the records cannot: a build that died before its ImageRecord was
    // ever written leaves no record at all, so comparing records against the machine would never
    // mention it. An intent line is written before anything is created, so it is still there.
    Json operations{{"entries", 0},
                    {"skipped_lines", 0},
                    {"without_a_record", Json::array()},
                    {"started_but_never_finished", Json::array()}};
    const fs::path journal = record_directory / L"operations.jsonl";
    operations["journal"] = path_utf8(journal);
    operations["journal_present"] = fs::is_regular_file(journal, ec);
    if (operations["journal_present"].get<bool>()) {
        JournalRead read;
        try {
            read = read_operations(journal);
        } catch (const std::exception& error) {
            report["problems"].push_back(std::string("the operation journal could not be read: ") +
                                         error.what());
        }
        operations["entries"] = read.entries.size();
        operations["skipped_lines"] = read.skipped;
        // Pair the lines by operation id: an intent with no outcome is an operation that was still
        // running when the process went away.
        std::vector<std::string> finished_ops;
        for (const auto& entry : read.entries) {
            if (entry.phase == "outcome") finished_ops.push_back(lower(entry.operation_id));
        }
        std::vector<std::string> seen_images;
        for (const auto& row : report["records"]) {
            seen_images.push_back(lower(row.value("image_id", std::string())));
        }
        for (const auto& entry : read.entries) {
            if (entry.phase != "intent") continue;
            const std::string op = lower(entry.operation_id);
            if (std::find(finished_ops.begin(), finished_ops.end(), op) == finished_ops.end()) {
                operations["started_but_never_finished"].push_back(
                    Json{{"operation_id", entry.operation_id},
                         {"image_id", entry.image_id},
                         {"planned_layer_id", entry.before.value("planned_layer_id", std::string())},
                         {"started_at", entry.started_at}});
            }
            const std::string image = lower(entry.image_id);
            if (!image.empty() &&
                std::find(seen_images.begin(), seen_images.end(), image) == seen_images.end()) {
                // This is the case the journal exists for.
                operations["without_a_record"].push_back(
                    Json{{"operation_id", entry.operation_id},
                         {"image_id", entry.image_id},
                         {"planned_layer_id", entry.before.value("planned_layer_id", std::string())}});
                report["problems"].push_back(
                    "an operation started but left no image record: " + entry.image_id);
            }
        }
        if (read.skipped > 0) {
            report["problems"].push_back("the operation journal has " + std::to_string(read.skipped) +
                                         " line(s) that could not be read");
        }
    }
    report["operations"] = operations;

    for (const auto& id : on_disk) {
        if (std::find(claimed.begin(), claimed.end(), id) == claimed.end()) {
            report["layers_we_do_not_claim"].push_back(id);
        }
    }
    // Not a problem. The machine's own layers live in the same store, and calling them orphans
    // would be exactly the overreach this command exists to avoid.
    report["note"] =
        "layers_we_do_not_claim includes the machine's own layers; it is not a list of orphans";

    const bool complete = store_read && service.value("storages_read", false) &&
                          service.value("snapshots_read", false);
    report["comparison_complete"] = complete;
    const bool clean = report["problems"].empty() && unfinished == 0;
    // Three values, not two. A run that could not read the store or the service compared less than
    // it was asked to, and reporting that as plain "consistent" tells automation the machine is
    // fine when the question was never put.
    report["verdict"] = !clean ? "needs_reconcile" : (complete ? "consistent" : "consistent_as_far_as_checked");
    return report;
}

// Experimental (H-147). Inject generalize/specialize scaffolding into the layer: copy the Sysprep
// ActionFiles, Pbr ActionFiles, Panther and Setup\State subtrees from `scaffold` into the layer's Files,
// and set Setup\Status\SysprepStatus\GeneralizationState=4 in the layer's offline SYSTEM hive. The native
// (CBS) layer has all of this and the dbictl layer does not; CmSysprep specialize consumes it. This lets
// a run test whether the missing scaffolding is why wait-for-platform-ready hangs.
// Returns a detail object carrying a bool "ok": true only when every subtree copied and the hive value
// was written. The caller turns that into the step result, so a run that injected nothing is not recorded
// as a success - that would quietly invalidate the H-147 experiment it exists for.
// Enable the auto-logon account and blank its password in the offline SAM, so the image's AutoAdminLogon
// (set to WDAGUtilityAccount by specialize, the same account Windows Sandbox uses) actually logs a desktop
// in on boot. The SAM denies normal access even to admins, so we open with REG_OPTION_BACKUP_RESTORE
// (SeBackup/SeRestore, enabled by the caller). Enabling = clear ACB_DISABLED (bit 0) at offset 0x38 of the
// account's F record; blanking the password = zero the LM/NT hash lengths in the V record (the chntpw
// technique; a zero-length hash is a blank password regardless of the hash encryption). Best-effort: a
// wrong edit leaves the account unusable, which is no worse than the disabled state we started from.
Json enable_sam_autologon(const fs::path& sam_hive, const std::wstring& account) {
    Json j = Json::object();
    const std::wstring mount = L"dbi_sam_" + wide(guid_text([] { GUID id{}; CoCreateGuid(&id); return id; }()));
    RegUnLoadKeyW(HKEY_LOCAL_MACHINE, mount.c_str());
    const LSTATUS ld = RegLoadKeyW(HKEY_LOCAL_MACHINE, mount.c_str(), sam_hive.c_str());
    j["load_code"] = static_cast<long>(ld);
    if (ld != ERROR_SUCCESS) return j;
    DWORD rid = 0;
    HKEY names = nullptr;
    const LSTATUS no = RegOpenKeyExW(HKEY_LOCAL_MACHINE, (mount + LR"(\SAM\Domains\Account\Users\Names\)" + account).c_str(),
                                     REG_OPTION_BACKUP_RESTORE, KEY_READ, &names);
    j["names_open_code"] = static_cast<long>(no);
    if (no == ERROR_SUCCESS) {
        DWORD type = 0, sz = 0;
        const LSTATUS q = RegQueryValueExW(names, L"", nullptr, &type, nullptr, &sz);  // default value's TYPE is the RID
        j["names_query_code"] = static_cast<long>(q);
        rid = type;
        RegCloseKey(names);
    }
    j["rid"] = static_cast<long>(rid);
    if (rid) {
        wchar_t ridkey[16] = {};
        swprintf(ridkey, 16, L"%08X", rid);
        HKEY user = nullptr;
        const LSTATUS uo = RegOpenKeyExW(HKEY_LOCAL_MACHINE, (mount + LR"(\SAM\Domains\Account\Users\)" + ridkey).c_str(),
                                         REG_OPTION_BACKUP_RESTORE, KEY_READ | KEY_SET_VALUE, &user);
        j["user_open_code"] = static_cast<long>(uo);
        if (uo == ERROR_SUCCESS) {
            BYTE f[0x200] = {}; DWORD flen = sizeof(f), ftype = 0;
            if (RegQueryValueExW(user, L"F", nullptr, &ftype, f, &flen) == ERROR_SUCCESS && flen > 0x3A) {
                f[0x38] = static_cast<BYTE>(f[0x38] & ~0x01);  // clear ACB_DISABLED
                j["f_set_code"] = static_cast<long>(RegSetValueExW(user, L"F", 0, REG_BINARY, f, flen));
            }
            DWORD vlen = 0;
            RegQueryValueExW(user, L"V", nullptr, nullptr, nullptr, &vlen);
            if (vlen > 0xB4) {
                std::vector<BYTE> v(vlen);
                DWORD vt = 0;
                if (RegQueryValueExW(user, L"V", nullptr, &vt, v.data(), &vlen) == ERROR_SUCCESS) {
                    std::memcpy(&v[0xA0], "\0\0\0\0", 4);  // LM hash length -> 0
                    std::memcpy(&v[0xAC], "\0\0\0\0", 4);  // NT hash length -> 0
                    j["v_set_code"] = static_cast<long>(RegSetValueExW(user, L"V", 0, REG_BINARY, v.data(), vlen));
                }
            }
            RegFlushKey(user);
            RegCloseKey(user);
        }
    }
    j["unload_code"] = static_cast<long>(RegUnLoadKeyW(HKEY_LOCAL_MACHINE, mount.c_str()));
    return j;
}

Json inject_generalize_scaffold(const fs::path& scaffold, const fs::path& layer_files) {
    Json detail = Json::object();
    bool ok = true;
    // Session-key mode (DBI_SESSION_KEYS): full|minimal|none|autologon. Computed once; used by both the SYSTEM
    // and SOFTWARE offline-hive edits below. "autologon" (2026-10-10, binary-analyst CmAgent RE): do NOT bake the
    // FirstBootExperienceEnabled gate (which makes CmAgent block logon at ConnQ waiting for a host RPC that never
    // comes on a plain restore); instead bake the ForceAutologon end-state so winlogon logs WDAGUtilityAccount in
    // at boot without the gate - so the restored VM comes up with a logged-in session to attach/automate.
    std::string mode = "full";
    {
        char envbuf[32] = {0};
        size_t envlen = 0;
        // getenv_s returns 0 on success (envlen includes the NUL, or is 0 when unset) and nonzero (e.g. ERANGE)
        // when the value didn't fit envbuf; in every non-success / unset / overflow case keep the default "full"
        // rather than a truncated/empty mode that would silently skip the full+autologon branches.
        if (getenv_s(&envlen, envbuf, sizeof(envbuf), "DBI_SESSION_KEYS") == 0 && envlen > 1) {
            mode = std::string(envbuf);
        }
    }
    detail["session_keys_mode"] = mode;
    Json copied = Json::array();
    for (const wchar_t* rel : {LR"(Windows\System32\Sysprep\ActionFiles)", LR"(Windows\System32\Pbr\ActionFiles)",
                               LR"(Windows\Panther)", LR"(Windows\Setup\State)"}) {
        std::error_code ec;
        const fs::path src = scaffold / rel;
        const fs::path dst = layer_files / rel;
        Json entry{{"rel", dbi::utf8(std::wstring(rel))}};
        if (!fs::exists(src, ec)) { entry["src_missing"] = true; ok = false; copied.push_back(entry); continue; }
        // The dbictl layer is expected to lack this scaffolding entirely; record it when it does not, so a
        // run that silently overwrote something adjust_layer wrote is visible rather than assumed away.
        entry["existed_before"] = fs::exists(dst, ec);
        fs::create_directories(dst.parent_path(), ec);
        fs::copy(src, dst, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
        entry["ok"] = !ec;
        if (ec) { entry["err_code"] = ec.value(); ok = false; }  // ec.value() is ASCII; .message() is CP949 and breaks the UTF-8 dump
        copied.push_back(entry);
    }
    detail["copied"] = copied;

    // Optional agent injection (build-time, so it reaches the guest): if the scaffold carries
    // agent\HvBeacon.exe, drop it into the layer's System32. Post-persist edits never reach the guest
    // (the layer registry/files are composed from a materialized base), so the agent must go in here,
    // before persist, exactly like the scaffold above. The matching service is added to the SYSTEM hive
    // below. Absent agent binary = nothing injected, which is the normal case for a plain build.
    bool inject_agent = false;
    {
        std::error_code ec;
        const fs::path agent_src = scaffold / LR"(agent\DbiLogon.exe)";
        if (fs::exists(agent_src, ec)) {
            const fs::path agent_dst = layer_files / LR"(Windows\System32\DbiLogon.exe)";
            fs::create_directories(agent_dst.parent_path(), ec);
            fs::copy_file(agent_src, agent_dst, fs::copy_options::overwrite_existing, ec);
            inject_agent = !ec;
            Json ae{{"rel", "Windows\\System32\\DbiLogon.exe"}, {"ok", !ec}};
            if (ec) { ae["err_code"] = ec.value(); ok = false; }
            detail["agent"] = ae;
            // SetupComplete.cmd runs once, as SYSTEM, at the end of Setup/specialize and BEFORE the first
            // interactive logon - the one hook that can beat Winlogon's boot auto-logon. Run DbiLogon
            // --setup-only there so WDAGUtilityAccount's password + DefaultPassword are set in time for the
            // auto-logon to create the console session. (It still races Winlogon and only intermittently wins;
            // reliable login would need the warm-template restore the real Sandbox uses - a platform path not
            // open to a custom layer.)
            if (inject_agent) {
                const fs::path sc_dir = layer_files / LR"(Windows\Setup\Scripts)";
                fs::create_directories(sc_dir, ec);
                const fs::path sc = sc_dir / L"SetupComplete.cmd";
                std::ofstream scf(sc, std::ios::binary | std::ios::trunc);
                scf << "@echo off\r\n"
                       "\"%SystemRoot%\\System32\\DbiLogon.exe\" --setup-only\r\n";
                // When the scaffold carries IddCx.dll, the enhanced-session's WDDM/IDD remote display (RdpIdd, a
                // UMDF driver needing UmdfExtensions=IddCx0102) can be installed at first boot - a full running OS,
                // so PnP/UMDF install works properly (offline registration of a class extension is impractical).
                // The rdpidd package is already in the container's DriverStore; pnputil adds+installs it so termsrv
                // can bind the IDD on connect. Logged to rdpidd-install.log for diagnosis. Gated so product layers
                // without the scaffold IddCx.dll are unaffected.
                std::error_code iec;
                if (fs::exists(scaffold / LR"(drivers\IddCx.dll)", iec)) {
                    scf << "for /d %%D in (C:\\Windows\\System32\\DriverStore\\FileRepository\\rdpidd.inf_amd64_*) do "
                           "pnputil /add-driver \"%%D\\rdpidd.inf\" /install >> C:\\Windows\\Temp\\rdpidd-install.log 2>&1\r\n"
                           "pnputil /enum-drivers >> C:\\Windows\\Temp\\rdpidd-install.log 2>&1\r\n";
                }
                scf << "exit /b 0\r\n";
                scf.close();
                detail["setup_complete"] = Json{{"rel", "Windows\\Setup\\Scripts\\SetupComplete.cmd"}, {"ok", !scf.fail()}};
            }
        }
    }
    // The AI-access agent: GuestBridge runs in the logged-in user session (Desktop Duplication needs one),
    // so it is autostarted via a SOFTWARE Run value (added below), not as a SYSTEM service. Drop the binary
    // here when the scaffold carries it.
    bool inject_bridge = false;
    {
        std::error_code ec;
        const fs::path bridge_src = scaffold / LR"(agent\GuestBridge.exe)";
        if (fs::exists(bridge_src, ec)) {
            const fs::path bridge_dst = layer_files / LR"(Windows\System32\GuestBridge.exe)";
            fs::create_directories(bridge_dst.parent_path(), ec);
            fs::copy_file(bridge_src, bridge_dst, fs::copy_options::overwrite_existing, ec);
            inject_bridge = !ec;
            Json be{{"rel", "Windows\\System32\\GuestBridge.exe"}, {"ok", !ec}};
            if (ec) { be["err_code"] = ec.value(); ok = false; }
            detail["bridge"] = be;
        }
    }

    // Optional lab tool: a portable PDF viewer (SumatraPDF) baked into the layer when the scaffold carries it.
    // The minimal DBI container has no PDF viewer (Edge.exe is absent) and external downloads of one are flaky
    // (sumatrapdfreader.org trips the container's schannel with SEC_E_ILLEGAL_MESSAGE); baking it makes the
    // "download a PDF and view it" demo reliable. Purely opt-in: absent from any product layer whose scaffold
    // does not include agent\SumatraPDF.exe.
    {
        std::error_code ec;
        const fs::path viewer_src = scaffold / LR"(agent\SumatraPDF.exe)";
        if (fs::exists(viewer_src, ec)) {
            const fs::path viewer_dst = layer_files / LR"(Windows\System32\SumatraPDF.exe)";
            fs::create_directories(viewer_dst.parent_path(), ec);
            fs::copy_file(viewer_src, viewer_dst, fs::copy_options::overwrite_existing, ec);
            Json ve{{"rel", "Windows\\System32\\SumatraPDF.exe"}, {"ok", !ec}};
            if (ec) { ve["err_code"] = ec.value(); ok = false; }
            detail["viewer"] = ve;
        }
    }

    // Optional (enhanced-session IDD): the IddCx UMDF class extension (drivers\UMDF\IddCx.dll) is absent from the
    // minimal container image, so RdpIdd (the enhanced-session WDDM remote display, UmdfExtensions=IddCx0102) can't
    // bind and the guest resets stage-2 -> winlogon stays at ConnQ (never logs on). Bake IddCx.dll from the scaffold
    // so the first-boot `pnputil /add-driver rdpidd.inf /install` (added to SetupComplete above) can resolve the
    // extension. Opt-in: absent from any product layer whose scaffold lacks drivers\IddCx.dll.
    {
        std::error_code ec;
        const fs::path idd_src = scaffold / LR"(drivers\IddCx.dll)";
        if (fs::exists(idd_src, ec)) {
            const fs::path idd_dst = layer_files / LR"(Windows\System32\drivers\UMDF\IddCx.dll)";
            fs::create_directories(idd_dst.parent_path(), ec);
            fs::copy_file(idd_src, idd_dst, fs::copy_options::overwrite_existing, ec);
            Json ie{{"rel", "Windows\\System32\\drivers\\UMDF\\IddCx.dll"}, {"ok", !ec}};
            if (ec) { ie["err_code"] = ec.value(); ok = false; }
            detail["iddcx"] = ie;
        }
    }

    // Enable the backup/restore privileges once, then load the layer's offline SYSTEM hive. SYSTEM holds
    // them; record whether the enable even found them so a failure here is not mistaken for missing input.
    HANDLE raw = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &raw)) {
        const Handle tok(raw);
        for (const wchar_t* name : {SE_BACKUP_NAME, SE_RESTORE_NAME}) {
            TOKEN_PRIVILEGES tp{}; tp.PrivilegeCount = 1; tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            if (LookupPrivilegeValueW(nullptr, name, &tp.Privileges[0].Luid))
                AdjustTokenPrivileges(tok.get(), FALSE, &tp, 0, nullptr, nullptr);
        }
    }
    const fs::path hive = layer_files / LR"(Windows\System32\config\SYSTEM)";
    // A fresh mount name per call: a fixed name leaks into the next run (or a concurrent one) if an unload
    // ever fails, and that collision would otherwise be hidden behind a hardcoded success.
    const std::wstring mount = L"dbi_inject_" + wide(guid_text([] { GUID id{}; CoCreateGuid(&id); return id; }()));
    const LSTATUS s = RegLoadKeyW(HKEY_LOCAL_MACHINE, mount.c_str(), hive.c_str());
    detail["reg_load_code"] = static_cast<long>(s);
    if (s != ERROR_SUCCESS) {
        ok = false;
    } else {
        HKEY key = nullptr;
        const LSTATUS cs = RegCreateKeyExW(HKEY_LOCAL_MACHINE, (mount + LR"(\Setup\Status\SysprepStatus)").c_str(),
                                           0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
        detail["create_key_code"] = static_cast<long>(cs);
        if (cs == ERROR_SUCCESS) {
            DWORD four = 4;
            const LSTATUS vs = RegSetValueExW(key, L"GeneralizationState", 0, REG_DWORD,
                                              reinterpret_cast<const BYTE*>(&four), sizeof(four));
            detail["set_value_code"] = static_cast<long>(vs);
            if (vs != ERROR_SUCCESS) ok = false;
            RegFlushKey(key);  // flushes the whole loaded hive, not all of HKLM
            RegCloseKey(key);
        } else {
            ok = false;
        }
        // Agent service, added to the same offline hive (build-time, so it is honored). An auto-start
        // SYSTEM service runs from early boot with no logon, which is what lets a windowless guest report
        // out before anyone signs in. Only when the binary was injected above.
        if (inject_agent) {
            HKEY svc = nullptr;
            const LSTATUS ss = RegCreateKeyExW(HKEY_LOCAL_MACHINE, (mount + LR"(\ControlSet001\Services\DbiLogon)").c_str(),
                                               0, nullptr, 0, KEY_SET_VALUE, nullptr, &svc, nullptr);
            Json svcj{{"create_key_code", static_cast<long>(ss)}};
            if (ss == ERROR_SUCCESS) {
                auto dword = [&](const wchar_t* name, DWORD v) {
                    return RegSetValueExW(svc, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof(v));
                };
                auto str = [&](const wchar_t* name, DWORD type, const wchar_t* v) {
                    return RegSetValueExW(svc, name, 0, type, reinterpret_cast<const BYTE*>(v),
                                          static_cast<DWORD>((wcslen(v) + 1) * sizeof(wchar_t)));
                };
                LSTATUS w = ERROR_SUCCESS;
                w |= dword(L"Type", 0x10);          // SERVICE_WIN32_OWN_PROCESS
                w |= dword(L"Start", 2);            // SERVICE_AUTO_START
                w |= dword(L"ErrorControl", 1);
                w |= str(L"ImagePath", REG_EXPAND_SZ, L"C:\\Windows\\System32\\DbiLogon.exe");
                w |= str(L"ObjectName", REG_SZ, L"LocalSystem");
                w |= str(L"DisplayName", REG_SZ, L"DBI Logon Bootstrap");
                svcj["set_values_code"] = static_cast<long>(w);
                if (w != ERROR_SUCCESS) ok = false;
                RegFlushKey(svc);
                RegCloseKey(svc);
            } else {
                ok = false;
            }
            detail["agent_service"] = svcj;
        }
        // Session-creation keys (H-21). The create-cms (CmService activity 31000) boot path is the one that
        // actually boots our layer to an OS, but it carries NO HCS RegistryChanges, so the booting container
        // comes up services-only: smss makes session 0 and stops, no winlogon/session 1 ever appears, and the
        // ForceAutoLogon/SAM edits below have nothing to log into. CmFirstBoot gets an interactive session
        // because its create document sets exactly these in the SYSTEM hive (H-21): NumberOfInitialSessions=2
        // makes smss start session 1, FirstBootExperienceEnabled drives the first-boot autologon in it, and
        // the CmAgent CreateSession winlogon notification lets the container manager learn a desktop exists.
        // We bake them into the layer instead, so the boot path that lacks RegistryChanges still gets them.
        // Gated on the bridge (an interactive session is exactly what the AI bridge needs).
        if (inject_bridge) {
            auto set_val = [&](const wchar_t* subkey, const wchar_t* name, DWORD type, const BYTE* data,
                               DWORD len) -> long {
                HKEY k = nullptr;
                // These live under Control\Session Manager and Control\Winlogon\Notifications, whose ACLs
                // deny write even to SYSTEM (TrustedInstaller-owned). REG_OPTION_BACKUP_RESTORE makes the
                // open use the SeRestore privilege (enabled above) and bypass the ACL, the standard way to
                // edit a protected key in an offline hive. The service/GeneralizationState writes above sit
                // on permissive keys so they did not need it (and an earlier build got 0x5 here without it).
                const LSTATUS c = RegCreateKeyExW(HKEY_LOCAL_MACHINE, (mount + subkey).c_str(), 0, nullptr,
                                                  REG_OPTION_BACKUP_RESTORE, KEY_SET_VALUE, nullptr, &k, nullptr);
                if (c != ERROR_SUCCESS) return static_cast<long>(c);
                const LSTATUS w = RegSetValueExW(k, name, 0, type, data, len);
                RegFlushKey(k);
                RegCloseKey(k);
                return static_cast<long>(w);
            };
            auto set_dword = [&](const wchar_t* subkey, const wchar_t* name, DWORD v) -> long {
                return set_val(subkey, name, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof(v));
            };
            auto set_sz = [&](const wchar_t* subkey, const wchar_t* name, const wchar_t* v) -> long {
                return set_val(subkey, name, REG_SZ, reinterpret_cast<const BYTE*>(v),
                               static_cast<DWORD>((wcslen(v) + 1) * sizeof(wchar_t)));
            };
            // Which keys to bake is selectable via DBI_SESSION_KEYS (full|minimal|none|autologon) so the behaviours
            // can be A/B'd without a code change. "full" (default) is CmFirstBoot's exact set and produces a
            // logged-in desktop, but FirstBootExperienceEnabled drives the OOBE first-boot which reseals and
            // shuts the VM down after ~30s (template-pipeline behaviour, since the layer is in generalize-
            // reseal state). "minimal" bakes only NumberOfInitialSessions=2 so smss starts session 1 and the
            // ForceAutoLogon/SAM edits log the account in, WITHOUT the reseal/shutdown, for a persistent
            // disposable runtime VM. "none" skips them (services-only).
            long w = 0;
            // Allow the blank-password auto-logon account to sign in (belt-and-suspenders; console logon is
            // allowed regardless, but this also covers the enhanced-session viewer path).
            w |= set_dword(LR"(\ControlSet001\Control\Lsa)", L"LimitBlankPasswordUse", 0);
            // Enhanced-session ACCEPT gate (H-200, binary-analyst Q15). Windows Sandbox's manager normally bakes
            // this in Container::Specialize; without it the guest termsrv RESETS the viewer's named-pipe RDP
            // connection (0x80072746 WSAECONNRESET) - exactly our symptom when WindowsSandboxClient connects to
            // a restored VM. The value is a bare-GUID-named DWORD=1 directly under Control\Terminal Server. We
            // bake it into the layer SYSTEM hive the same way as the session keys so the restored/booted VM's
            // enhanced-session RDP accepts the connection and winlogon can then auto-logon into the session.
            w |= set_dword(LR"(\ControlSet001\Control\Terminal Server)",
                           L"b8ba549e-fb39-441c-b71e-44e9e4818210", 1);
            // Enhanced-session listener gate (binary-analyst 2026-10-12 + lab proof, progress 296-299). termsrv's
            // CRemoteConnectionManager::StartVMListener refuses to create the enhanced-session VMBus/HvSocket listener
            // (rdpcorets.dll never loads) while kernel32!OOBEComplete() returns FALSE - which it does in a restored DBI
            // container, even with OOBEInProgress=0 and ImageState=IMAGE_STATE_COMPLETE. The decompiled gate also passes
            // via termsrv's CRegistry::QueryRegValue() "OS upgrade in progress" branch: HKLM\SYSTEM\Setup\Upgrade present
            // as a REG_DWORD. That is a legitimate Windows code path, not a bug. With the gate passed, StartVMListener
            // clears the remaining gates (EnforcementCore/SKU/policy) and both listeners start - captured live via the
            // Termsrv ETW provider {5283D5F6-...}: "Starting Listener 31C5CE94... Completed" (VMBus) and "OS is running
            // in VM. Starting the HvSocket listener"/"Starting Listener 41C5CE94... Completed" (HvSocket). We bake it into
            // the offline SYSTEM hive so the value is present at the restored VM's first boot, before TermService starts.
            w |= set_dword(LR"(\Setup)", L"Upgrade", 1);
            // The HvSocket listener (41C5CE94, the transport our create-cms HvSocketConfig uses) is only started when
            // CRemoteConnectionManager::StartStopHardcodedListeners sees WinStations\StartHvSocketListener != 0; the VMBus
            // listener (31C5CE94) is attempted unconditionally. Bake the flag so the HvSocket path is taken too.
            w |= set_dword(LR"(\ControlSet001\Control\Terminal Server\WinStations)", L"StartHvSocketListener", 1);
            if (mode != "none") {
                w |= set_dword(LR"(\ControlSet001\Control\Session Manager)", L"NumberOfInitialSessions", 2);
            }
            if (mode == "full") {
                w |= set_dword(LR"(\ControlSet001\Control\Containers)", L"FirstBootExperienceEnabled", 1);
                const wchar_t* cm = LR"(\ControlSet001\Control\Winlogon\Notifications\Components\CmAgent)";
                w |= set_sz(cm, L"Events", L"CreateSession");
                w |= set_sz(cm, L"Friendly Name", L"Container Manager Agent");
                w |= set_sz(cm, L"ServiceName", L"CmAgent");
            } else if (mode == "autologon") {
                // Explicitly DISABLE the first-boot-experience gate: CmAgent reads this at service start and, when
                // nonzero, installs a winlogon CreateSession hook that blocks logon until a host hvsocket RPC
                // (never sent on a plain restore) -> console stuck at ConnQ. With it 0, CmAgent installs no hook and
                // winlogon runs its normal autologon (driven by the ForceAutologon end-state baked in SOFTWARE).
                w |= set_dword(LR"(\ControlSet001\Control\Containers)", L"FirstBootExperienceEnabled", 0);
            }
            detail["session_keys"] = Json{{"set_values_code", w}, {"mode", mode}};
            if (w != 0) ok = false;

            // Optional: bake a larger simulated-display resolution into the CCD (Connecting & Configuring
            // Displays) database so the materialize first-boot initialises the MSNIL simulated display at that
            // size. The headless display otherwise offers only 640x480 and runtime ChangeDisplaySettings is
            // rejected (H-res, 2026-10-10); the CCD PrimSurfSize/ActiveSize is read at display init/boot, which
            // is where the mode is actually chosen. Keyed by the simulated monitor's SetId+hash observed on this
            // host; if a future Windows build changes that hash the entry simply isn't matched and the VM stays
            // 640x480 (safe no-op). Opt-in via DBI_DISPLAY_RES=WxH.
            char resbuf[32] = {0};
            size_t reslen = 0;
            getenv_s(&reslen, resbuf, sizeof(resbuf), "DBI_DISPLAY_RES");
            if (reslen > 0) {
                unsigned rw = 0, rh = 0;
                const char* p = resbuf;
                while (*p >= '0' && *p <= '9') { rw = rw * 10 + static_cast<unsigned>(*p - '0'); ++p; }
                if (*p == 'x' || *p == 'X') { ++p; while (*p >= '0' && *p <= '9') { rh = rh * 10 + static_cast<unsigned>(*p - '0'); ++p; } }
                if (rw >= 640 && rh >= 480 && rw <= 7680 && rh <= 4320) {
                    const wchar_t* setId = L"MSNILSIMULATED_1414_008D_FFFFFFFF_FFFFFFFF_0";
                    const std::wstring base = LR"(\ControlSet001\Control\GraphicsDrivers\Configuration\MSNILSIMULATED_1414_008D_FFFFFFFF_FFFFFFFF_0^E05DF7FBE6BC1262616DEB19B2C37C01)";
                    const std::wstring conn = LR"(\ControlSet001\Control\GraphicsDrivers\Connectivity\MSNILSIMULATED_1414_008D_FFFFFFFF_FFFFFFFF_0^E05DF7FBE6BC1262616DEB19B2C37C01)";
                    const DWORD W = rw, H = rh;
                    const std::wstring k0 = base + LR"(\00)";
                    const std::wstring k00 = base + LR"(\00\00)";
                    long rc = 0;
                    rc |= set_sz(base.c_str(), L"SetId", setId);
                    rc |= set_dword(k0.c_str(), L"PrimSurfSize.cx", W);
                    rc |= set_dword(k0.c_str(), L"PrimSurfSize.cy", H);
                    rc |= set_dword(k0.c_str(), L"PixelFormat", 0x15);
                    rc |= set_dword(k0.c_str(), L"Position.cx", 0);
                    rc |= set_dword(k0.c_str(), L"Position.cy", 0);
                    rc |= set_dword(k0.c_str(), L"CcdDbVersion", 4);
                    rc |= set_dword(k00.c_str(), L"Flags", 0x1830b8f);
                    rc |= set_dword(k00.c_str(), L"VideoStandard", 0xff);
                    rc |= set_dword(k00.c_str(), L"ActiveSize.cx", W);
                    rc |= set_dword(k00.c_str(), L"ActiveSize.cy", H);
                    rc |= set_dword(k00.c_str(), L"VSyncFreq.Numerator", 0xfffffffe);
                    rc |= set_dword(k00.c_str(), L"VSyncFreq.Denominator", 0xfffffffe);
                    rc |= set_dword(k00.c_str(), L"HSyncFreq.Numerator", 0xfffffffe);
                    rc |= set_dword(k00.c_str(), L"HSyncFreq.Denominator", 0xfffffffe);
                    rc |= set_dword(k00.c_str(), L"PixelRate", 0xfffffffe);
                    rc |= set_dword(k00.c_str(), L"ScanlineOrdering", 1);
                    rc |= set_dword(k00.c_str(), L"Scaling", 4);
                    rc |= set_dword(k00.c_str(), L"Rotation", 1);
                    rc |= set_dword(k00.c_str(), L"VirtualRefreshRate.Numerator", 0xfffffffe);
                    rc |= set_dword(k00.c_str(), L"VirtualRefreshRate.Denominator", 0xfffffffe);
                    rc |= set_dword(k00.c_str(), L"BoostRefreshRateMultiplier", 1);
                    rc |= set_dword(k00.c_str(), L"PrimSurfSize.cx", W);
                    rc |= set_dword(k00.c_str(), L"PrimSurfSize.cy", H);
                    rc |= set_dword(k00.c_str(), L"PixelFormat", 0x15);
                    rc |= set_dword(k00.c_str(), L"DwmClipBox.left", 0);
                    rc |= set_dword(k00.c_str(), L"DwmClipBox.top", 0);
                    rc |= set_dword(k00.c_str(), L"DwmClipBox.right", W);
                    rc |= set_dword(k00.c_str(), L"DwmClipBox.bottom", H);
                    rc |= set_sz(conn.c_str(), L"SetId", setId);
                    rc |= set_sz(conn.c_str(), L"Recent", setId);
                    rc |= set_sz(conn.c_str(), L"Internal", setId);
                    detail["display_res"] = Json{{"req", std::string(resbuf)}, {"w", static_cast<long>(W)},
                                                 {"h", static_cast<long>(H)}, {"set_values_code", rc}};
                    if (rc != 0) ok = false;
                } else {
                    detail["display_res"] = Json{{"req", std::string(resbuf)}, {"error", "unparseable/out of range"}};
                }
            }
        }
        const LSTATUS us = RegUnLoadKeyW(HKEY_LOCAL_MACHINE, mount.c_str());
        detail["reg_unload_code"] = static_cast<long>(us);
        if (us != ERROR_SUCCESS) ok = false;  // a stuck mount locks the hive and fails the persist that follows
    }

    // The AI-access agent autostarts in the user session via a Run value in the offline SOFTWARE hive. A
    // SYSTEM service (session 0) could not capture the user's desktop; HKLM..\Run launches GuestBridge at
    // each interactive logon, inside that session, where Desktop Duplication works. Build-time, so it is
    // composed into the guest like the service above.
    if (inject_bridge) {
        const fs::path software = layer_files / LR"(Windows\System32\config\SOFTWARE)";
        const std::wstring smount = L"dbi_inject_sw_" + wide(guid_text([] { GUID id{}; CoCreateGuid(&id); return id; }()));
        const LSTATUS sl = RegLoadKeyW(HKEY_LOCAL_MACHINE, smount.c_str(), software.c_str());
        Json rj{{"reg_load_code", static_cast<long>(sl)}};
        if (sl == ERROR_SUCCESS) {
            HKEY run = nullptr;
            const LSTATUS rc = RegCreateKeyExW(HKEY_LOCAL_MACHINE, (smount + LR"(\Microsoft\Windows\CurrentVersion\Run)").c_str(),
                                               0, nullptr, 0, KEY_SET_VALUE, nullptr, &run, nullptr);
            rj["create_key_code"] = static_cast<long>(rc);
            if (rc == ERROR_SUCCESS) {
                const wchar_t* cmd = L"C:\\Windows\\System32\\GuestBridge.exe";
                const LSTATUS vs = RegSetValueExW(run, L"DbiBridge", 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd),
                                                  static_cast<DWORD>((wcslen(cmd) + 1) * sizeof(wchar_t)));
                rj["set_value_code"] = static_cast<long>(vs);
                if (vs != ERROR_SUCCESS) ok = false;
                RegFlushKey(run);
                RegCloseKey(run);
            } else {
                ok = false;
            }
            // Belt-and-suspenders: also set ForceAutoLogon so the image's existing AutoAdminLogon takes even
            // after a disconnect. (DefaultUserName=WDAGUtilityAccount is set by specialize; DbiLogon
            // --setup-only sets the password + DefaultPassword at runtime, after specialize.)
            HKEY wl = nullptr;
            const LSTATUS wlc = RegCreateKeyExW(HKEY_LOCAL_MACHINE, (smount + LR"(\Microsoft\Windows NT\CurrentVersion\Winlogon)").c_str(),
                                                0, nullptr, 0, KEY_SET_VALUE, nullptr, &wl, nullptr);
            if (wlc == ERROR_SUCCESS) {
                long wlw = 0;  // accumulate value-write codes; for autologon mode these are load-bearing, so a
                               // failure must flip ok and be visible in detail (not silently reported as success).
                auto wlsz = [&](const wchar_t* name, const wchar_t* v) {
                    wlw |= RegSetValueExW(wl, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(v),
                                          static_cast<DWORD>((wcslen(v) + 1) * sizeof(wchar_t)));
                };
                wlsz(L"ForceAutoLogon", L"1");
                if (mode == "autologon") {
                    // The container autologon end-state winlogon honors (CmAgent ConfigureWdagUtilityAccount...
                    // writes exactly these). ForceDefaultUserName + DefaultDomainName=MINWINPC + the account name;
                    // DefaultPassword is left BLANK to match enable_sam_autologon's blanked SAM password (with
                    // LimitBlankPasswordUse=0 baked in SYSTEM) - so no credential is persisted (rule 9).
                    wlsz(L"ForceDefaultUserName", L"1");
                    wlsz(L"DefaultUserName", L"WDAGUtilityAccount");
                    wlsz(L"DefaultDomainName", L"MINWINPC");
                    wlsz(L"DefaultPassword", L"");
                    wlsz(L"AutoAdminLogon", L"1");
                }
                RegFlushKey(wl);
                RegCloseKey(wl);
                rj["winlogon_set_values_code"] = wlw;
                if (wlw != 0) ok = false;
            } else {
                rj["winlogon_create_key_code"] = static_cast<long>(wlc);
                ok = false;
            }
            // Companion enhanced-session settings the Sandbox manager's Specialize applies (binary-analyst Q15),
            // supporting the Terminal Server accept flag baked into the SYSTEM hive. Best-effort; a wrong path
            // just leaves an unused key. (DWORDs.)
            auto sw_dword = [&](const wchar_t* subkey, const wchar_t* name, DWORD v) {
                HKEY k = nullptr;
                if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, (smount + subkey).c_str(), 0, nullptr, 0,
                                    KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
                    RegSetValueExW(k, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof(v));
                    RegFlushKey(k); RegCloseKey(k);
                }
            };
            sw_dword(LR"(\Microsoft\Hvsi)", L"UIAutomationIsInRemoteOnlySession", 0);
            sw_dword(LR"(\Microsoft\Windows\CurrentVersion\Containers)", L"SendDnsToHost", 1);
            sw_dword(LR"(\Microsoft\Windows\CurrentVersion\Containers)", L"SecureAutoProxy", 1);
            // autologon only: tell the baked DbiLogon service to hold the system non-idle until an interactive
            // session logs on, so CmService's OptimizeSnapshot quiesce on the materialize snapshot VM saves a
            // DisconnectedLoggedOn template (not the pre-logon state a plain cold-boot snapshot captures). The
            // windowless product (full keys) never sets this, so its restore path is unaffected.
            if (mode == "autologon") sw_dword(LR"(\DBI)", L"DeferQuiesce", 1);
            // Tested 2026-10-12 and reverted: baking DisableEnhancedSessionConsoleConnection=1 in autologon mode did
            // NOT let winlogon autologon the console directly - the console stayed "Conn"/WaitForConnect with no
            // logon (and the listener was correctly skipped). The Krypton console's connect-wait is not governed by
            // that TS policy; completing a console logon needs CmService's warm-template/connection orchestration
            // (platform-internal, progress 331). So nothing baked here for that path.
            const LSTATUS su = RegUnLoadKeyW(HKEY_LOCAL_MACHINE, smount.c_str());
            rj["reg_unload_code"] = static_cast<long>(su);
            if (su != ERROR_SUCCESS) ok = false;
        } else {
            ok = false;
        }
        detail["bridge_run"] = rj;
        // Make the auto-logon account usable: enable WDAGUtilityAccount and blank its password in the SAM so
        // the image's auto-logon logs a desktop in on boot, where GuestBridge runs. Done after the SOFTWARE
        // hive is unloaded (different hive). Best-effort; detail records each step's code.
        detail["autologon_account"] = enable_sam_autologon(layer_files / LR"(Windows\System32\config\SAM)", L"WDAGUtilityAccount");
    }
    detail["ok"] = ok;
    return detail;
}

BuildOutcome execute_build_inner(const BuildRequest& request, const BuildPlan& plan, bool confirmed,
                                 const fs::path& requested_record_path, fs::path& record_path, OperationRecord& operation,
                                 fs::path& journal_out, bool& intent_written_out,
                                 BuildOutcome& outcome_out, const BeforePackages& before_packages, const BeforeCreate& before_create) {
    // outcome_out is the same object, filled as we go: if a step throws, the caller still has the
    // record built so far and can say what happened instead of leaving it at "incomplete".
    BuildOutcome& outcome = outcome_out;
    outcome.record = start_record(request, guid_text([] {
                                      GUID id{};
                                      CoCreateGuid(&id);
                                      return id;
                                  }()));
    // The host as it is now. Taken again at the end: a build whose recipe or servicing stack changed
    // underneath it produced an image from two different hosts, and the record has to show that.
    outcome.record.host_before = host_fingerprint(request.recipe.where.directory, request.servicing_stack,
                                                  request.host_build, request.host_edition);
    const auto fail = [&](const char* step, Json detail) {
        outcome.failed_step = step;
        outcome.record.outcome = std::string("failed_at_") + step;
        outcome.record.host_after = host_fingerprint(request.recipe.where.directory, request.servicing_stack,
                                                     request.host_build, request.host_edition);
        outcome.host_changes = fingerprint_differences(outcome.record.host_before, outcome.record.host_after);
        outcome.record.finished_at = utc_now();
        const size_t at = begin_step(outcome.record, step, std::move(detail));
        end_step(outcome.record, at, "refused");
        save(record_path, outcome.record);
        return outcome;
    };

    if (!plan.can_execute) return fail("plan", Json{{"blockers", plan.blockers}});
    if (!confirmed) return fail("confirm", Json{{"reason", "a build creates state and must be asked for"}});
    if (requested_record_path.empty()) return fail("initial_record", {{"reason", "a new durable image record is required"}});
    outcome.failed_step = "initial_record";
    write_image_record(requested_record_path, outcome.record); // create-new; never replace a refused existing record
    record_path = requested_record_path; // only this call's newly acquired record may be replaced below
    outcome.failed_step.clear();

    // The journal line goes down BEFORE anything is created (architecture.md: 자원을 만들기 전에
    // 의도와 예정 ID를 기록). The ImageRecord below is the first thing that would otherwise record
    // this build, and a process killed before it is written leaves nothing at all - which is
    // exactly the hole an append-only journal is for.
    const fs::path journal = record_path.empty() ? fs::path()
                                                 : record_path.parent_path() / L"operations.jsonl";
    journal_out = journal;
    operation.operation_id = guid_text([] { GUID id{}; CoCreateGuid(&id); return id; }());
    operation.kind = "image_build";
    operation.phase = "intent";
    operation.started_at = outcome.record.started_at;
    operation.image_id = outcome.record.image_id;
    operation.before = Json{{"planned_layer_id", request.layer_id},
                            {"work_directory", path_utf8(request.work_directory)},
                            {"servicing_stack", path_utf8(request.servicing_stack)},
                            {"recipe", path_utf8(request.recipe.where.directory)},
                            {"host_build", request.host_build}};
    outcome.failed_step = "persist_intent";
    append_operation(journal, operation); // failure stops before any layer/service resource is created
    intent_written_out = true;
    outcome.failed_step.clear();

    Json caller_identity;
    if (!request.worker_as_trustedinstaller) {
        outcome.failed_step = "prepare_worker_identity";
        caller_identity = prepare_high_execution_context();
        const size_t at = begin_step(outcome.record, "prepare_worker_identity", caller_identity);
        end_step(outcome.record, at, "0x00000000");
        replace_image_record(record_path, outcome.record);
        outcome.failed_step.clear();
    }

    const LayerMetadataOptions metadata_options = metadata_options_for(request);
    save(record_path, outcome.record);

    const fs::path automation_path = request.work_directory / L"automation-assets";
    Json automation_manifest;
    if (request.automation) {
        const size_t at = begin_step(outcome.record, "prepare_automation_assets", Json::object());
        try {
            const auto manifest = prepare_build_automation_assets(request, executable_directory());
            automation_manifest = manifest;
            end_step(outcome.record, at, "0x00000000", manifest);
        } catch (const std::exception& error) {
            end_step(outcome.record, at, "failed", {{"error", error.what()}});
            return fail("prepare_automation_assets", {{"error", error.what()}});
        }
        save(record_path, outcome.record);
    }

    // 1 - the metadata document. Its encoding is the one thing the service will not explain: anything
    // but BOM-less UTF-16LE comes back as 0x8007000D with nothing else to go on.
    const fs::path metadata_path = request.work_directory / (request.layer_id + ".layermetadata.json");
    {
        const size_t at = begin_step(outcome.record, "write_metadata", Json{{"path", path_utf8(metadata_path)}});
        try {
            write_layer_metadata(metadata_path, layer_metadata(metadata_options));
            end_step(outcome.record, at, "0x00000000");
        } catch (const Error& error) {
            end_step(outcome.record, at, "error", Json{{"code", error.code()}, {"message", error.what()}});
            save(record_path, outcome.record);
            outcome.failed_step = "write_metadata";
            outcome.record.outcome = "failed_at_write_metadata";
            outcome.record.finished_at = utc_now();
            save(record_path, outcome.record);
            return outcome;
        }
        // A file, not a directory. It was recorded as a directory until an evidence audit read the
        // record back and caught the mismatch against what is on disk.
        note_owned(outcome.record, ResourceKind::File, request.layer_id + "-metadata",
                   path_utf8(metadata_path));
        save(record_path, outcome.record);
    }

    outcome.failed_step = "before_create";
    if (before_create) before_create(metadata_path);
    outcome.failed_step.clear();
    const Library cmclient(L"cmclient.dll", LOAD_LIBRARY_SEARCH_SYSTEM32);
    std::vector<std::string> missing;
    auto create_layer = cmclient.resolve<PfnCreateLayer>("CmsServicingCreateLayer", missing);
    auto get_layer_id = cmclient.resolve<PfnGetLayerId>("CmsServicingGetLayerId", missing);
    auto get_layer_path = cmclient.resolve<PfnGetLayerPath>("CmsServicingGetLayerPath", missing);
    auto setup_view = cmclient.resolve<PfnSetupView>("CmsServicingSetupViewOfLayer", missing);
    auto adjust_layer = cmclient.resolve<PfnAdjustLayer>("CmsServicingAdjustLayer", missing);
    auto persist_layer = cmclient.resolve<PfnPersistLayer>("CmsServicingPersistLayer", missing);
    auto wait_ready = cmclient.resolve<PfnWaitReady>("CmsServicingWaitForPlatformReady", missing);
    auto close_layer = cmclient.resolve<PfnCloseLayer>("CmsServicingCloseLayer", missing);
    if (!cmclient.handle || !missing.empty()) {
        return fail("resolve_cmclient", Json{{"load_error", cmclient.load_error}, {"missing", missing}});
    }

    // 2 - create the layer. The service assigns the GUID; the one in our metadata names the content.
    void* layer = nullptr;
    struct CloseGuard {
        PfnCloseLayer close;
        void** layer;
        ~CloseGuard() { if (close && *layer) close(layer); }
    } guard{close_layer, &layer};
    {
        const LayerProperties properties{metadata_path.c_str(), nullptr};  // extended_props MUST be null (29683 unique ptr)
        const size_t at = begin_step(outcome.record, "create_layer", Json{{"client_id", 31}});
        outcome.failed_step = "record_create_intent";
        replace_image_record(record_path, outcome.record);
        outcome.failed_step.clear();
        const HRESULT hr = create_layer(31, &properties, &layer);
        end_step(outcome.record, at, hex_code(static_cast<unsigned long>(hr)));
        if (FAILED(hr) || !layer) {
            outcome.failed_step = "create_layer";
            outcome.record.outcome = "failed_at_create_layer";
            outcome.record.finished_at = utc_now();
            save(record_path, outcome.record);
            return outcome;
        }
        GUID assigned{};
        get_layer_id(&assigned, layer);
        outcome.layer_id = guid_text(assigned);
        const wchar_t* path = get_layer_path(layer);
        outcome.layer_path = path ? fs::path(path) : fs::path();
        outcome.record.layer_id = outcome.layer_id;
        note_owned(outcome.record, ResourceKind::Layer, outcome.layer_id, path_utf8(outcome.layer_path));
        // Claim the layer's storage NOW, not after persist.
        //
        // Observed by killing containerworker mid-install (H-89): CreateLayer already gives the
        // layer a StorageId and the service already has a PersistedStorages row for it, but the
        // only place that recorded storages ran after PersistLayer. A build that died before that
        // left a storage on the machine that its own record did not claim - which is exactly what
        // "clean up only our own resources" cannot do anything about.
        const Json early = persisted_resources(outcome.layer_id);
        const std::string early_storage = early.value("storage_id", std::string());
        if (!early_storage.empty()) {
            outcome.record.storage_id = early_storage;
            note_owned(outcome.record, ResourceKind::Storage, early_storage,
                       "cmservice storage, claimed at create_layer");
        }
        outcome.failed_step = "record_created_layer";
        replace_image_record(record_path, outcome.record);
        outcome.failed_step.clear();
    }

    // 3 - the nucleus.
    {
        // LOAD_WITH_ALTERED_SEARCH_PATH, not 0: turbostack.dll resolves its own imports out of the
        // servicing stack directory, and loading it by full path without this fails with
        // ERROR_MOD_NOT_FOUND (126) even though the file is right there.
        const Library turbostack((request.servicing_stack / "turbostack.dll").c_str(),
                                 LOAD_WITH_ALTERED_SEARCH_PATH);
        std::vector<std::string> stack_missing;
        auto init = turbostack.resolve<PfnInitBaseImage>("InitializeContainerBaseImage", stack_missing);
        const size_t at = begin_step(outcome.record, "nucleus",
                                     Json{{"turbostack", path_utf8(request.servicing_stack / "turbostack.dll")},
                                          {"host_root", path_utf8(request.host_root)},
                                          {"image_type", "00000000-0000-0000-0000-000000000000"}});
        if (!turbostack.handle || !init) {
            end_step(outcome.record, at, "error",
                     Json{{"load_error", turbostack.load_error}, {"missing", stack_missing}});
            outcome.failed_step = "nucleus";
            outcome.record.outcome = "failed_at_nucleus";
            outcome.record.finished_at = utc_now();
            save(record_path, outcome.record);
            return outcome;
        }
        const GUID image_type{};
        const std::wstring stack_dir = (request.servicing_stack.wstring() + L"\\");
        const HRESULT hr = init(&image_type, request.host_root.c_str(), outcome.layer_path.c_str(),
                                stack_dir.c_str(), L"dbi-nucleus");
        end_step(outcome.record, at, hex_code(static_cast<unsigned long>(hr)));
        save(record_path, outcome.record);
        if (FAILED(hr)) {
            outcome.failed_step = "nucleus";
            outcome.record.outcome = "failed_at_nucleus";
            outcome.record.finished_at = utc_now();
            save(record_path, outcome.record);
            return outcome;
        }
    }

    // 4 - the servicing view. Its projection of the host's WinSxS is what the worker installs against.
    {
        void* silo = nullptr;
        const size_t at = begin_step(outcome.record, "setup_view", Json::object());
        const HRESULT hr = setup_view(layer, &silo);
        end_step(outcome.record, at, hex_code(static_cast<unsigned long>(hr)));
        save(record_path, outcome.record);
        if (FAILED(hr)) {
            outcome.failed_step = "setup_view";
            outcome.record.outcome = "failed_at_setup_view";
            outcome.record.finished_at = utc_now();
            save(record_path, outcome.record);
            return outcome;
        }
    }

    // 5 - the worker. TrustedInstaller when we can get it, our own identity when we cannot.
    //
    // The fallback is deliberate and was not always here: the install completes under plain SYSTEM too,
    // once the metadata carries the recipe's wcifs descriptor id (H-55, isolated by experiment). So a
    // token we cannot borrow is worth recording, not worth refusing over - and running with the lower
    // privilege is the better of the two outcomes.
    {
        outcome.failed_step = "record_before_packages";
        replace_image_record(record_path, outcome.record); // actual returned layer/storage ownership, not only planned IDs
        outcome.failed_step = "before_packages";
        if (before_packages) before_packages(outcome);
        outcome.failed_step.clear();
        Json identity;
        Handle token;
        if (request.worker_as_trustedinstaller) {
            token = borrow_trustedinstaller_token(identity);
            if (!token) identity["fell_back_to"] = "the calling identity";
        } else {
            identity = caller_identity;
        }
        const size_t at = begin_step(outcome.record, "install_packages",
                                     Json{{"packages", request.recipe.packages}, {"identity", identity}});
        GUID client{}, session{};
        CoCreateGuid(&client);
        CoCreateGuid(&session);
        std::wstring arguments = L"-hostRoot " + request.host_root.wstring();
        arguments += L" -containerRoot \"" + outcome.layer_path.wstring() + L"\"";
        arguments += L" -ssu \"" + request.servicing_stack.wstring() + L"\"";
        arguments += L" -clientId " + wide(guid_text(client));
        arguments += L" -sessionId " + wide(guid_text(session));
        arguments += L" -sourceList \"" + (request.host_root / "Windows" / "servicing" / "packages").wstring() + L"\"";
        // No quotes around the list: this is an argv the CRT parses, not a shell line. The ';' is the
        // separator LoadFromStringList splits on, and a shell would have eaten it.
        arguments += L" -packageList " + wide(package_list_argument(request.recipe.packages));
        replace_image_record(record_path, outcome.record);
        const Json worker = run_build_worker(request.servicing_stack / "containerworker.exe", arguments, token.get(),
            30 * 60 * 1000, [&](const Json& observation) {
                outcome.record.log.at(at).detail["worker"] = observation;
                replace_image_record(record_path, outcome.record); // strict; suspended child cannot run after a failed commit
            });
        const bool ok = worker.value("successful", false);
        end_step(outcome.record, at, ok ? "0x00000000" : worker.value("exit_code", std::string("error")),
                 Json{{"packages", request.recipe.packages}, {"identity", identity}, {"worker", worker}});
        save(record_path, outcome.record);
        if (!ok) {
            outcome.failed_step = "install_packages";
            outcome.record.outcome = "failed_at_install_packages";
            outcome.record.finished_at = utc_now();
            save(record_path, outcome.record);
            return outcome;
        }
    }

    // 6 - the recipe's adjustments.
    {
        const size_t at = begin_step(outcome.record, "adjust_layer",
                                     Json{{"adjustments", path_utf8(request.recipe.where.adjustments)}});
        const HRESULT hr = adjust_layer(layer, request.recipe.where.adjustments.c_str());
        end_step(outcome.record, at, hex_code(static_cast<unsigned long>(hr)));
        save(record_path, outcome.record);
        if (FAILED(hr)) {
            outcome.failed_step = "adjust_layer";
            outcome.record.outcome = "failed_at_adjust_layer";
            outcome.record.finished_at = utc_now();
            save(record_path, outcome.record);
            return outcome;
        }
    }

    if (request.automation) {
        const size_t at = begin_step(outcome.record, "install_automation_assets", Json::object());
        Json detail;
        try { detail = install_automation_assets(automation_path, outcome.layer_path, automation_manifest); }
        catch (const std::exception& error) { detail = {{"ok", false}, {"error", error.what()}}; }
        end_step(outcome.record, at, detail.value("ok", false) ? "0x00000000" : "failed", detail);
        save(record_path, outcome.record);
        if (!detail.value("ok", false)) return fail("install_automation_assets", detail);
    }

    // 6b - experimental generalize-scaffold injection (H-147), between adjust and persist so it is
    // persisted with the layer. Only runs when a scaffold directory was given.
    if (!request.generalize_scaffold.empty()) {
        const size_t at = begin_step(outcome.record, "inject_generalize_scaffold",
                                     Json{{"scaffold", path_utf8(request.generalize_scaffold)}});
        const Json detail = inject_generalize_scaffold(request.generalize_scaffold, outcome.layer_path);  // layer_path already ends in Files (H-29)
        // Honest result: "0x00000000" only when everything injected. A partial injection is reported as
        // such, not as success, so wait_for_platform_ready's outcome can be read against a known input.
        end_step(outcome.record, at, detail.value("ok", false) ? "0x00000000" : "injection_incomplete", detail);
        save(record_path, outcome.record);
    }

    // 7 - persist. This is what registers the layer, its storage and its snapshot.
    {
        const size_t at = begin_step(outcome.record, "persist_layer", Json::object());
        const HRESULT hr = persist_layer(layer);
        end_step(outcome.record, at, hex_code(static_cast<unsigned long>(hr)));
        outcome.persisted = SUCCEEDED(hr);
        save(record_path, outcome.record);
        if (FAILED(hr)) {
            outcome.failed_step = "persist_layer";
            outcome.record.outcome = "failed_at_persist_layer";
            outcome.record.finished_at = utc_now();
            save(record_path, outcome.record);
            return outcome;
        }
        // Persist created more than the layer. Write down what, so a later cleanup is not guessing.
        const Json persisted = persisted_resources(outcome.record.layer_id);
        const size_t noting = begin_step(outcome.record, "note_persisted_resources", persisted);
        outcome.record.storage_id = persisted.value("storage_id", std::string());
        if (!outcome.record.storage_id.empty()) {
            note_owned_once(outcome.record, ResourceKind::Storage, outcome.record.storage_id, "cmservice storage");
        }
        for (const auto& child : persisted.value("storages", Json::array())) {
            const std::string id = child.get<std::string>();
            if (_stricmp(id.c_str(), outcome.record.storage_id.c_str()) == 0) continue;
            note_owned_once(outcome.record, ResourceKind::Storage, id, "cmservice storage in the layer's chain");
        }
        for (const auto& snapshot : persisted.value("snapshots", Json::array())) {
            note_owned_once(outcome.record, ResourceKind::Snapshot, snapshot.get<std::string>(), "cmservice snapshot");
        }
        end_step(outcome.record, noting, persisted.value("read", false) ? "0x00000000" : "unreadable");
        save(record_path, outcome.record);
    }

    // 8 - let the platform build the storage and specialisation. Observed to return ERROR_TIMEOUT
    // after its own ten minutes while still having done the work, so a timeout here is recorded and
    // not treated as the build having failed.
    {
        const size_t at = begin_step(outcome.record, "wait_for_platform_ready", Json::object());
        const HRESULT hr = wait_ready(layer);
        end_step(outcome.record, at, hex_code(static_cast<unsigned long>(hr)));
        outcome.platform_ready = SUCCEEDED(hr);
        save(record_path, outcome.record);

        // Post-specialize: make the auto-logon account usable so a desktop session exists on boot for the
        // AI agent. Specialize finalizes the accounts and sets DefaultUserName=WDAGUtilityAccount but leaves
        // that account disabled (the Windows Sandbox manager would enable + password it); we do that here,
        // the one place the accounts are final and still editable. An inject-time edit was too early.
        if (!request.generalize_scaffold.empty()) {
            const fs::path sam = outcome.layer_path / LR"(Windows\System32\config\SAM)";
            const size_t sat = begin_step(outcome.record, "enable_autologon_account", Json{{"sam", path_utf8(sam)}});
            const Json sd = enable_sam_autologon(sam, L"WDAGUtilityAccount");
            end_step(outcome.record, sat, sd.value("rid", 0) != 0 ? "0x00000000" : "account_not_enabled", sd);
            save(record_path, outcome.record);
        }

        // Step 8 is where the platform makes the rest of the chain, so the ownership list is read a
        // second time. The first read, right after persist, saw only what persist itself had made.
        const Json later = persisted_resources(outcome.record.layer_id);
        const size_t again = begin_step(outcome.record, "note_resources_after_wait", later);
        unsigned added = 0;
        const auto note_if_new = [&](ResourceKind kind, const std::string& id, const char* what) {
            if (id.empty()) return;
            const auto known = std::find_if(outcome.record.owns.begin(), outcome.record.owns.end(),
                                            [&](const OwnedResource& r) { return _stricmp(r.id.c_str(), id.c_str()) == 0; });
            if (known != outcome.record.owns.end()) return;
            note_owned_once(outcome.record, kind, id, what);
            ++added;
        };
        for (const auto& child : later.value("storages", Json::array())) {
            note_if_new(ResourceKind::Storage, child.get<std::string>(), "cmservice child storage");
        }
        for (const auto& snapshot : later.value("snapshots", Json::array())) {
            note_if_new(ResourceKind::Snapshot, snapshot.get<std::string>(), "cmservice snapshot");
        }
        end_step(outcome.record, again, later.value("read", false) ? "0x00000000" : "unreadable",
                 Json{{"added", added}});
        save(record_path, outcome.record);
    }

    outcome.record.host_after = host_fingerprint(request.recipe.where.directory, request.servicing_stack,
                                                 request.host_build, request.host_edition);
    outcome.host_changes = fingerprint_differences(outcome.record.host_before, outcome.record.host_after);
    outcome.record.outcome = outcome.platform_ready ? "ready" : "persisted";
    outcome.record.finished_at = utc_now();
    outcome.failed_step = "record_final_outcome";
    replace_image_record(record_path, outcome.record);
    outcome.failed_step.clear();
    return outcome;
}

BuildOutcome execute_build(const BuildRequest& request, const BuildPlan& plan, bool confirmed,
                           const fs::path& requested_record_path, const BeforePackages& before_packages, const BeforeCreate& before_create) {
    // A pair is left only once the build has started creating things. The early refusals
    // (plan, confirm) return before the intent line is written, so they leave no lines at all -
    // which is right, since they create nothing. An earlier version of this comment claimed the
    // opposite and a review caught it.
    OperationRecord operation;
    fs::path journal;
    bool intent_written = false;
    BuildOutcome outcome;
    fs::path record_path; // stays empty unless this call acquired a new record
    try {
        execute_build_inner(request, plan, confirmed, requested_record_path, record_path, operation, journal, intent_written,
                            outcome, before_packages, before_create);
    } catch (const std::exception& error) {
        // Say that it threw.
        //
        // Without this the record is left at its initial "incomplete", which is the same value a
        // process killed mid-build leaves - and an audit caught exactly that confusion in this
        // repository's own evidence: two records both read "incomplete", one from a kill and one
        // from an exception after the last save, and a summary two bundles later called them both
        // kills. An operator reading "incomplete" as "it died, wait and restart" was then wrong
        // half the time. These are different events and the record now says which.
        outcome.record.outcome = "failed_unexpectedly";
        outcome.failed_step = outcome.failed_step.empty() ? "unknown" : outcome.failed_step;
        outcome.record.finished_at = utc_now();
        const size_t at = begin_step(outcome.record, "unhandled_error",
                                     Json{{"what", error.what()}});
        end_step(outcome.record, at, "threw");
        save(record_path, outcome.record);
    }
    if (!journal.empty() && !operation.operation_id.empty()) {
        operation.phase = "outcome";
        operation.finished_at = outcome.record.finished_at.empty() ? utc_now() : outcome.record.finished_at;
        operation.layer_id = outcome.layer_id;
        operation.outcome = outcome.record.outcome;
        operation.failed_step = outcome.failed_step;
        operation.created = outcome.record.owns;
        operation.after = Json{{"persisted", outcome.persisted},
                               {"platform_ready", outcome.platform_ready},
                               {"host_changes", outcome.host_changes}};
        if (!outcome.record.log.empty()) operation.result = outcome.record.log.back().result;
        if (!intent_written) operation.after["intent_missing"] = true;
        try {
            append_operation(journal, operation);
        } catch (const std::exception&) {
        }
    }
    return outcome;
}
}
