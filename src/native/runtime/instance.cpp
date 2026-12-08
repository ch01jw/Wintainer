#include "runtime/instance.hpp"

#include <cstdio>
#include "runtime/hcs_runtime.hpp"
#include "runtime/instance_storage.hpp"
#include "runtime/layer_filter.hpp"
#include "runtime/layer_handle.hpp"

#include <objbase.h>
#include <memory>

#include <algorithm>
#include <cctype>
#include <fstream>

namespace dbi::runtime {
namespace {

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

std::string new_guid() {
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) throw Error("guid_failed", "CoCreateGuid failed");
    wchar_t text[64]{};
    if (StringFromGUID2(guid, text, 64) == 0) throw Error("guid_failed", "StringFromGUID2 failed");
    std::string value = utf8(text);
    if (value.size() >= 2 && value.front() == '{') value = value.substr(1, value.size() - 2);
    return lower(value);
}

void write_text(const fs::path& path, std::string_view text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) throw Error("write_failed", path_utf8(path));
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!file) throw Error("write_failed", path_utf8(path));
}
}

Json to_json(const InstanceRecord& record) {
    return Json{{"kind", "dbi.instance_record"},
                {"schema_version", 1},
                {"tool_version", tool_version},
                {"instance_id", record.instance_id},
                {"image_id", record.image_id},
                {"layer_id", record.layer_id},
                {"layer_files", record.layer_files},
                {"storage_directory", record.storage_directory},
                {"disk", record.disk},
                {"guest_state", record.guest_state},
                {"system_id", record.system_id},
                {"host_build", record.host_build},
                {"created_at", record.created_at},
                {"started_at", record.started_at},
                {"stopped_at", record.stopped_at},
                {"state", record.state},
                {"owns", image::owns_to_json(record.owns)},
                {"log", image::log_to_json(record.log)}};
}

InstanceRecord instance_from_json(const Json& document) {
    if (!document.is_object() || document.value("kind", std::string()) != "dbi.instance_record") {
        throw Error("instance_record_not_a_record", "document is not a dbi.instance_record");
    }
    InstanceRecord record;
    record.instance_id = document.value("instance_id", std::string());
    record.image_id = document.value("image_id", std::string());
    record.layer_id = document.value("layer_id", std::string());
    record.layer_files = document.value("layer_files", std::string());
    record.storage_directory = document.value("storage_directory", std::string());
    record.disk = document.value("disk", std::string());
    record.guest_state = document.value("guest_state", std::string());
    record.system_id = document.value("system_id", std::string());
    record.host_build = document.value("host_build", std::string());
    record.created_at = document.value("created_at", std::string());
    record.started_at = document.value("started_at", std::string());
    record.stopped_at = document.value("stopped_at", std::string());
    record.state = document.value("state", std::string("created"));
    if (document.contains("owns")) record.owns = image::owns_from_json(document["owns"]);
    if (document.contains("log")) record.log = image::log_from_json(document["log"]);
    return record;
}

void write_instance_record(const fs::path& path, const InstanceRecord& record) {
    if (record.instance_id.empty()) {
        throw Error("instance_record_without_id", "an instance record needs an instance_id");
    }
    write_new_json(path, to_json(record));
}

void save_instance_record(const fs::path& path, const InstanceRecord& record) {
    write_text(path, to_json(record).dump(2));
}

InstanceRecord create_instance(const CreateInstanceRequest& request, bool confirmed,
                               fs::path& record_path) {
    std::error_code ec;
    if (!fs::is_directory(request.layer_files, ec)) {
        throw Error("instance_layer_missing", path_utf8(request.layer_files));
    }
    if (request.record_directory.empty() || request.storage_root.empty()) {
        throw Error("instance_paths_required", "a record directory and a storage root are required");
    }
    if (!confirmed) {
        throw Error("instance_create_not_confirmed",
                    "creating an instance writes a disk on this machine: pass the confirmation flag");
    }

    InstanceRecord record;
    record.instance_id = new_guid();
    record.image_id = request.image_id;
    record.layer_id = request.layer_id;
    record.layer_files = path_utf8(request.layer_files);
    record.host_build = request.host_build;
    record.created_at = utc_now();

    fs::create_directories(request.record_directory, ec);
    record_path = request.record_directory / (wide(record.instance_id) + L".instancerecord.json");

    const size_t step = image::begin_step(record.log, "create_storage",
                                          Json{{"root", path_utf8(request.storage_root)}});
    save_instance_record(record_path, record);

    StorageRequest storage;
    storage.instance_id = record.instance_id;
    storage.root = request.storage_root;
    storage.parent_disk = request.parent_disk;
    storage.format = request.format_disk;
    StorageResult made;
    try {
        made = create_instance_storage(storage);
    } catch (const Error& error) {
        image::end_step(record.log, step, "error", Json{{"code", error.code()}, {"message", error.what()}});
        record.state = "failed";
        save_instance_record(record_path, record);
        throw;
    }

    record.storage_directory = path_utf8(made.directory);
    record.disk = path_utf8(made.disk);
    record.guest_state = path_utf8(made.guest_state);
    image::note_owned(record.owns, ResourceKind::Directory, record.instance_id + "-storage",
                      path_utf8(made.directory));
    image::end_step(record.log, step, made.created ? "0x00000000" : "existing", made.detail);
    record.state = "ready";
    save_instance_record(record_path, record);
    return record;
}

StartResult start_instance(const fs::path& record_path, const StartOptions& options, bool confirmed) {
    InstanceRecord record = instance_from_json(read_json(record_path));
    StartResult result;

    if (record.state == "running" && !record.system_id.empty()) {
        result.report = Json{{"status", "already_running"},
                             {"instance_id", record.instance_id},
                             {"system_id", record.system_id}};
        result.running = true;
        return result;
    }

    BootContract contract;
    contract.instance_id = record.instance_id;
    contract.system_id = new_guid();
    contract.layer_files = wide(record.layer_files);
    contract.instance_disk = wide(record.disk);
    contract.guest_state = wide(record.guest_state);
    contract.memory_mb = options.memory_mb;
    contract.processor_count = options.processor_count;
    contract.memory_sharing = options.memory_sharing;
    contract.firmware_console_pipe = options.firmware_console_pipe;
    contract.stop_on_reset = options.stop_on_reset;
    contract.configure_guest = options.configure_guest;
    contract.match_platform_document = options.match_platform_document;
    contract.transient_guest_state = options.transient_guest_state;
    contract.hosting_process_suffix = options.hosting_process_suffix;
    contract.secure_boot_template = options.secure_boot_template;
    contract.uefi_debugger = options.uefi_debugger;
    contract.uefi_console = options.uefi_console;
    contract.no_boot_entry = options.no_boot_entry;
    contract.memory_backing = options.memory_backing;
    // The platform gives every VM a crash dump path and grants the VM access to it. We leave it
    // off by default - a dump is guest memory on disk - and turn it on when a boot needs
    // explaining, which is exactly the case this gate is in.
    if (options.crash_reporting) {
        contract.crash_dump = fs::path(wide(record.storage_directory)) / L"crash.dmp";
    }
    contract.owner = options.owner;
    contract.terminate_on_last_handle_closed = options.terminate_on_last_handle_closed;
    contract.restore_template_id = options.restore_template_id;
    contract.restore_runtime_state = options.restore_runtime_state;
    // Let the launching user's viewer attach to the enhanced-mode video pipe (Path B: a Sandbox-style
    // window on demand). Only meaningful with a boot that actually reaches a running guest (restore).
    contract.video_access_sid = current_user_sid();

    const auto problems = check_boot_contract(contract);
    Json listed = Json::array();
    for (const auto& p : problems) listed.push_back(Json{{"field", p.field}, {"reason", p.reason}});
    result.report = Json{{"kind", "dbi.instance_start"},
                         {"schema_version", 1},
                         {"tool_version", tool_version},
                         {"instance_id", record.instance_id},
                         {"system_id", contract.system_id},
                         {"record", path_utf8(record_path)},
                         {"contract_problems", listed}};
    if (!problems.empty()) {
        result.report["status"] = "contract_invalid";
        return result;
    }

    const Json document = boot_document(contract);
    result.report["document_bytes"] = document.dump().size();
    if (!confirmed) {
        result.report["status"] = "would_start";
        result.report["document"] = document;
        return result;
    }

    // The layer's specialised hives live beside Files, not inside it, so a share of Files alone is
    // not what the guest needs. Attaching the filter first is what makes the share show the merge.
    if (options.attach_layer_filter) {
        const fs::path layer_root = fs::path(wide(record.layer_files)).parent_path();
        const auto filter = attach_layer_filter(layer_root, record.layer_id);
        result.report["layer_filter"] = filter.detail;
        result.report["layer_filter"]["attached"] = filter.attached;
    }

    // Everything the token holds, turned on before the platform is asked to build a VM.
    result.report["privileges"] = enable_all_privileges();

    // Hold the layer open for as long as the VM is being built and started. The service does this for
    // its own compute systems, and it is what lets the "os" share resolve the layer's placeholders.
    OpenLayer layer;
    if (options.open_layer) {
        layer = OpenLayer::open_by_id(record.layer_id, 0);
        result.report["layer_handle"] = layer.detail();
    }

    // The caller is the last thing that differs from the platform. Held for the whole create/start.
    std::unique_ptr<ServiceIdentity> identity;
    if (!options.impersonate_service.empty()) {
        identity = std::make_unique<ServiceIdentity>(options.impersonate_service);
        result.report["identity"] = identity->detail();
    }

    Hcs hcs;
    result.report["hcs_module"] = hcs.module_name();

    // The VM's own identity must be able to open the two files it writes. Ours live outside the
    // platform's storage directory, whose ACL would have done this for us.
    std::vector<fs::path> ours{contract.instance_disk, contract.guest_state};
    if (!contract.crash_dump.empty()) {
        // There is nothing to grant access on until the file exists, and the worker will not create
        // it with an ACL of its own.
        std::error_code dump_ec;
        fs::create_directories(contract.crash_dump.parent_path(), dump_ec);
        if (!fs::exists(contract.crash_dump, dump_ec)) {
            std::ofstream(contract.crash_dump, std::ios::binary).flush();
        }
        ours.push_back(contract.crash_dump);
    }
    result.report["access"] = grant_vm_access(contract.system_id, ours);

    // The system id is written down BEFORE the create call. A create that takes the process down
    // still leaves the name of the thing it may have made - without which the only way to find it is
    // to guess among every compute system on the machine.
    record.system_id = contract.system_id;
    const size_t create_step = image::begin_step(record.log, "hcs_create",
                                                 Json{{"system_id", contract.system_id},
                                                      {"memory_mb", options.memory_mb},
                                                      {"processor_count", options.processor_count},
                                                      {"memory_sharing", options.memory_sharing}});
    save_instance_record(record_path, record);

    ComputeSystem system;
    Json create_detail = Json::object();
    const long created = hcs.create(contract.system_id, document, system, create_detail);
    image::end_step(record.log, create_step, hex_code(static_cast<unsigned long>(created)), create_detail);
    result.report["create"] = create_detail;
    if (created < 0) {
        record.state = "failed";
        save_instance_record(record_path, record);
        result.report["status"] = "create_failed";
        return result;
    }
    image::note_owned(record.owns, ResourceKind::Snapshot, contract.system_id, "hcs compute system");
    save_instance_record(record_path, record);

    const size_t start_step = image::begin_step(record.log, "hcs_start", Json::object());
    save_instance_record(record_path, record);
    Json start_detail = Json::object();
    const long started = hcs.start(system, start_detail);
    image::end_step(record.log, start_step, hex_code(static_cast<unsigned long>(started)), start_detail);
    result.report["start"] = start_detail;
    if (started < 0) {
        // A compute system that was created and then failed to start is still there, holding its id
        // and its name, until someone takes it away. Leaving it is how a machine ends up with a list
        // of dead systems nobody can account for - so the start that made it is the start that
        // removes it, and the record says so either way.
        const size_t cleanup = image::begin_step(record.log, "hcs_terminate_after_failed_start",
                                                 Json{{"system_id", record.system_id}});
        Json cleanup_detail = Json::object();
        const long terminated = hcs.terminate(system, cleanup_detail);
        image::end_step(record.log, cleanup, hex_code(static_cast<unsigned long>(terminated)), cleanup_detail);
        result.report["cleanup"] = cleanup_detail;
        if (terminated >= 0) {
            record.system_id.clear();
            const auto owned = std::find_if(record.owns.begin(), record.owns.end(),
                                            [&](const OwnedResource& r) { return r.path == "hcs compute system"; });
            if (owned != record.owns.end()) record.owns.erase(owned);
        }
        record.state = "failed";
        save_instance_record(record_path, record);
        result.report["status"] = "start_failed";
        return result;
    }

    record.state = "running";
    record.started_at = utc_now();
    save_instance_record(record_path, record);

    Json properties = Json::object();
    Json query_detail = Json::object();
    hcs.properties(system, properties, query_detail);
    if (!properties.empty()) {
        Json summary = Json::object();
        for (const auto* key : {"Id", "SystemType", "State", "Owner", "RuntimeId"}) {
            if (properties.contains(key)) summary[key] = properties.at(key);
        }
        result.report["properties"] = summary;
    }

    result.report["status"] = "running";
    result.running = true;
    return result;
}

Json stop_instance(const fs::path& record_path, bool graceful, bool confirmed) {
    InstanceRecord record = instance_from_json(read_json(record_path));
    Json report{{"kind", "dbi.instance_stop"},
                {"schema_version", 1},
                {"tool_version", tool_version},
                {"instance_id", record.instance_id},
                {"system_id", record.system_id},
                {"graceful", graceful}};
    if (record.system_id.empty()) {
        report["status"] = "not_running";
        return report;
    }
    if (!confirmed) {
        report["status"] = "would_stop";
        return report;
    }

    Hcs hcs;
    ComputeSystem system;
    Json open_detail = Json::object();
    const long opened = hcs.open_existing(record.system_id, system, open_detail);
    report["open"] = open_detail;
    if (opened < 0) {
        // The platform does not know this system. Either it is already gone or it never existed;
        // either way the record must stop claiming it is running, and we say which we believe.
        record.state = "stopped";
        record.stopped_at = utc_now();
        record.system_id.clear();
        save_instance_record(record_path, record);
        report["status"] = "already_gone";
        return report;
    }

    const size_t step = image::begin_step(record.log, graceful ? "hcs_shutdown" : "hcs_terminate",
                                          Json{{"system_id", record.system_id}});
    save_instance_record(record_path, record);
    Json detail = Json::object();
    const long stopped = graceful ? hcs.shutdown(system, detail) : hcs.terminate(system, detail);
    image::end_step(record.log, step, hex_code(static_cast<unsigned long>(stopped)), detail);
    report["stop"] = detail;
    if (stopped < 0) {
        save_instance_record(record_path, record);
        report["status"] = "stop_failed";
        return report;
    }
    record.state = "stopped";
    record.stopped_at = utc_now();
    record.system_id.clear();
    save_instance_record(record_path, record);
    report["status"] = "stopped";
    return report;
}

Json reconcile_instances(const fs::path& record_directory) {
    Json report{{"kind", "dbi.instance_reconcile"},
                {"schema_version", 1},
                {"tool_version", tool_version},
                {"record_directory", path_utf8(record_directory)},
                {"checked_at", utc_now()}};

    Json live = Json::array();
    try {
        Hcs hcs;
        hcs.enumerate(live);
        report["hcs_module"] = hcs.module_name();
    } catch (const Error& error) {
        report["hcs_error"] = Json{{"code", error.code()}, {"message", error.what()}};
    }
    std::vector<std::string> live_ids;
    if (live.is_array()) {
        for (const auto& item : live) live_ids.push_back(lower(item.value("Id", std::string())));
    }
    report["compute_systems"] = static_cast<unsigned>(live_ids.size());

    Json instances = Json::array();
    std::error_code ec;
    if (fs::is_directory(record_directory, ec)) {
        for (const auto& entry : fs::directory_iterator(record_directory, ec)) {
            if (entry.path().extension() != L".json") continue;
            if (entry.path().filename().wstring().find(L".instancerecord.") == std::wstring::npos) continue;
            Json row{{"record", path_utf8(entry.path())}};
            try {
                const InstanceRecord record = instance_from_json(read_json(entry.path()));
                row["instance_id"] = record.instance_id;
                row["state"] = record.state;
                row["system_id"] = record.system_id;
                const bool backed = !record.system_id.empty() &&
                                    std::find(live_ids.begin(), live_ids.end(), lower(record.system_id)) !=
                                        live_ids.end();
                row["backed_by_compute_system"] = backed;
                row["disk_present"] = fs::exists(wide(record.disk), ec);
                if (record.state == "running" && !backed) {
                    // Not an error we can fix by deleting: the disk still holds the instance's state.
                    row["verdict"] = "needs_reconcile: the record says running, the platform has no such system";
                } else if (record.state != "running" && backed) {
                    row["verdict"] = "needs_reconcile: a compute system is running that the record does not claim";
                } else {
                    row["verdict"] = "consistent";
                }
            } catch (const std::exception& error) {
                row["verdict"] = std::string("unreadable: ") + error.what();
            }
            instances.push_back(std::move(row));
        }
    }
    report["instances"] = instances;
    return report;
}
}

namespace dbi::runtime {

Json sweep_orphans(const fs::path& record_directory, std::string_view owner, bool confirmed) {
    Json report{{"kind", "dbi.instance_sweep"},
                {"schema_version", 1},
                {"tool_version", tool_version},
                {"owner", std::string(owner)},
                {"confirmed", confirmed},
                {"checked_at", utc_now()}};

    // What our records still claim, so a running instance is never swept.
    std::vector<std::string> claimed;
    std::error_code ec;
    if (fs::is_directory(record_directory, ec)) {
        for (const auto& entry : fs::directory_iterator(record_directory, ec)) {
            if (entry.path().filename().wstring().find(L".instancerecord.") == std::wstring::npos) continue;
            try {
                const InstanceRecord record = instance_from_json(read_json(entry.path()));
                if (!record.system_id.empty()) claimed.push_back(lower(record.system_id));
            } catch (const std::exception&) { /* an unreadable record claims nothing */ }
        }
    }
    report["claimed_by_records"] = claimed;

    Hcs hcs;
    Json live = Json::array();
    hcs.enumerate(live);
    Json acted = Json::array();
    unsigned swept = 0;
    for (const auto& item : live) {
        const std::string id = item.value("Id", std::string());
        const std::string its_owner = item.value("Owner", std::string());
        if (id.empty() || its_owner != owner) continue;
        if (std::find(claimed.begin(), claimed.end(), lower(id)) != claimed.end()) {
            acted.push_back(Json{{"id", id}, {"action", "kept: a record claims it"}});
            continue;
        }
        Json row{{"id", id}, {"state", item.value("State", std::string())}};
        if (!confirmed) {
            row["action"] = "would_terminate";
            acted.push_back(std::move(row));
            continue;
        }
        ComputeSystem system;
        Json detail = Json::object();
        if (hcs.open_existing(id, system, detail) < 0) {
            row["action"] = "could not open";
            row["detail"] = detail;
        } else {
            Json stop = Json::object();
            const long hr = hcs.terminate(system, stop);
            row["action"] = hr >= 0 ? "terminated" : "terminate failed";
            row["hresult"] = hex_code(static_cast<unsigned long>(hr));
            if (hr >= 0) ++swept;
        }
        acted.push_back(std::move(row));
    }
    report["systems"] = acted;
    report["terminated"] = swept;
    return report;
}
}
