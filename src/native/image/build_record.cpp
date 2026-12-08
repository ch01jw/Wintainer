#include "image/build_record.hpp"

#include <algorithm>
#include <cctype>

namespace dbi::image {
namespace {

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

ResourceKind kind_from_name(std::string_view name) {
    if (name == "layer") return ResourceKind::Layer;
    if (name == "storage") return ResourceKind::Storage;
    if (name == "snapshot") return ResourceKind::Snapshot;
    if (name == "directory") return ResourceKind::Directory;
    if (name == "file") return ResourceKind::File;
    throw Error("image_record_unknown_resource_kind", "unknown resource kind: " + std::string(name));
}
}

std::string_view resource_kind_name(ResourceKind kind) {
    switch (kind) {
        case ResourceKind::Layer: return "layer";
        case ResourceKind::Storage: return "storage";
        case ResourceKind::Snapshot: return "snapshot";
        case ResourceKind::Directory: return "directory";
        case ResourceKind::File: return "file";
    }
    // Not a default: a new enumerator should break the build here rather than be written to disk as
    // "layer". Recording a file as a directory is exactly the kind of error this prevents.
    throw Error("build_record_unknown_resource_kind", "unknown ResourceKind");
}

void note_owned(std::vector<OwnedResource>& owns, ResourceKind kind, std::string id, std::string path) {
    if (id.empty()) {
        throw Error("image_record_resource_without_id", "a resource was noted without an id");
    }
    id = lower(std::move(id));
    const auto already = std::find_if(owns.begin(), owns.end(),
                                      [&](const OwnedResource& r) { return r.id == id; });
    if (already != owns.end()) {
        throw Error("image_record_resource_twice", "resource already recorded: " + id);
    }
    owns.push_back(OwnedResource{kind, std::move(id), std::move(path), utc_now()});
}

bool note_owned_once(ImageRecord& record, ResourceKind kind, std::string id, std::string path) {
    if (id.empty()) {
        throw Error("image_record_resource_without_id", "a resource was noted without an id");
    }
    const std::string lowered = lower(id);
    const auto already = std::find_if(record.owns.begin(), record.owns.end(),
                                      [&](const OwnedResource& r) { return r.id == lowered; });
    if (already != record.owns.end()) return false;
    note_owned(record, kind, std::move(id), std::move(path));
    return true;
}

void note_owned(ImageRecord& record, ResourceKind kind, std::string id, std::string path) {
    note_owned(record.owns, kind, std::move(id), std::move(path));
}

size_t begin_step(std::vector<OperationEntry>& log, std::string step, Json detail) {
    if (step.empty()) throw Error("image_record_step_without_name", "a step was opened without a name");
    OperationEntry entry;
    entry.step = std::move(step);
    entry.started_at = utc_now();
    entry.detail = std::move(detail);
    log.push_back(std::move(entry));
    return log.size() - 1;
}

void end_step(std::vector<OperationEntry>& log, size_t index, std::string_view result, Json detail) {
    if (index >= log.size()) {
        throw Error("image_record_step_out_of_range", "no such step index");
    }
    OperationEntry& entry = log[index];
    if (!entry.finished_at.empty()) {
        throw Error("image_record_step_closed_twice", "step already closed: " + entry.step);
    }
    entry.finished_at = utc_now();
    entry.result = std::string(result);
    for (auto& [key, value] : detail.items()) entry.detail[key] = value;
}

size_t begin_step(ImageRecord& record, std::string step, Json detail) {
    return begin_step(record.log, std::move(step), std::move(detail));
}

void end_step(ImageRecord& record, size_t index, std::string_view result, Json detail) {
    end_step(record.log, index, result, std::move(detail));
}

Json owns_to_json(const std::vector<OwnedResource>& owns) {
    Json result = Json::array();
    for (const auto& r : owns) {
        result.push_back(Json{{"kind", resource_kind_name(r.kind)},
                              {"id", r.id},
                              {"path", r.path},
                              {"noted_at", r.noted_at}});
    }
    return result;
}

Json log_to_json(const std::vector<OperationEntry>& log) {
    Json result = Json::array();
    for (const auto& e : log) {
        result.push_back(Json{{"step", e.step},
                              {"started_at", e.started_at},
                              {"finished_at", e.finished_at},
                              {"result", e.result},
                              {"detail", e.detail}});
    }
    return result;
}

std::vector<OwnedResource> owns_from_json(const Json& document) {
    std::vector<OwnedResource> result;
    if (!document.is_array()) return result;
    for (const auto& r : document) {
        result.push_back(OwnedResource{kind_from_name(r.value("kind", std::string("layer"))),
                                       r.value("id", std::string()), r.value("path", std::string()),
                                       r.value("noted_at", std::string())});
    }
    return result;
}

std::vector<OperationEntry> log_from_json(const Json& document) {
    std::vector<OperationEntry> result;
    if (!document.is_array()) return result;
    for (const auto& e : document) {
        OperationEntry entry;
        entry.step = e.value("step", std::string());
        entry.started_at = e.value("started_at", std::string());
        entry.finished_at = e.value("finished_at", std::string());
        entry.result = e.value("result", std::string());
        entry.detail = e.value("detail", Json::object());
        result.push_back(std::move(entry));
    }
    return result;
}

Json host_fingerprint(const fs::path& recipe_directory, const fs::path& servicing_stack,
                      std::string_view build, std::string_view edition) {
    Json files = Json::object();
    const auto note = [&](const fs::path& path) {
        std::error_code ec;
        if (fs::is_regular_file(path, ec)) files[path_utf8(path)] = file_identity(path);
    };
    for (const auto* name : {L"Professional.xml", L"Metadata.json", L"Adjustments.json",
                             L"unattend_container.xml"}) {
        if (!recipe_directory.empty()) note(recipe_directory / name);
    }
    if (!servicing_stack.empty()) {
        note(servicing_stack / L"turbostack.dll");
        note(servicing_stack / L"containerworker.exe");
    }
    return Json{{"taken_at", utc_now()},
                {"os_build", std::string(build)},
                {"os_edition", std::string(edition)},
                {"files", files}};
}

std::vector<std::string> fingerprint_differences(const Json& before, const Json& after) {
    std::vector<std::string> differences;
    if (before.is_null() || after.is_null() || before.empty() || after.empty()) {
        differences.emplace_back("one of the fingerprints was never taken");
        return differences;
    }
    for (const auto* key : {"os_build", "os_edition"}) {
        if (before.value(key, std::string()) != after.value(key, std::string())) {
            differences.emplace_back(std::string(key) + " changed during the build");
        }
    }
    const Json& a = before.contains("files") ? before.at("files") : Json::object();
    const Json& b = after.contains("files") ? after.at("files") : Json::object();
    for (const auto& [path, identity] : a.items()) {
        if (!b.contains(path)) { differences.push_back(path + " disappeared during the build"); continue; }
        if (b.at(path) != identity) differences.push_back(path + " changed during the build");
    }
    for (const auto& [path, identity] : b.items()) {
        (void)identity;
        if (!a.contains(path)) differences.push_back(path + " appeared during the build");
    }
    return differences;
}

Json to_json(const ImageRecord& record) {
    const Json owns = owns_to_json(record.owns);
    const Json log = log_to_json(record.log);
    return Json{{"kind", "dbi.image_record"},
                {"schema_version", 1},
                {"tool_version", tool_version},
                {"image_id", record.image_id},
                {"layer_id", record.layer_id},
                {"storage_id", record.storage_id},
                {"host_build", record.host_build},
                {"host_edition", record.host_edition},
                {"recipe_component", record.recipe_component},
                {"recipe_version", record.recipe_version},
                {"packages", record.packages},
                {"started_at", record.started_at},
                {"finished_at", record.finished_at},
                {"outcome", record.outcome},
                {"host_before", record.host_before},
                {"host_after", record.host_after},
                {"owns", owns},
                {"log", log}};
}

ImageRecord from_json(const Json& document) {
    if (!document.is_object() || document.value("kind", std::string()) != "dbi.image_record") {
        throw Error("image_record_not_a_record", "document is not a dbi.image_record");
    }
    ImageRecord record;
    record.image_id = document.value("image_id", std::string());
    record.layer_id = document.value("layer_id", std::string());
    record.storage_id = document.value("storage_id", std::string());
    record.host_build = document.value("host_build", std::string());
    record.host_edition = document.value("host_edition", std::string());
    record.recipe_component = document.value("recipe_component", std::string());
    record.recipe_version = document.value("recipe_version", std::string());
    record.started_at = document.value("started_at", std::string());
    record.finished_at = document.value("finished_at", std::string());
    record.outcome = document.value("outcome", std::string("incomplete"));
    record.host_before = document.value("host_before", Json::object());
    record.host_after = document.value("host_after", Json::object());
    if (document.contains("packages")) {
        for (const auto& name : document["packages"]) record.packages.push_back(name.get<std::string>());
    }
    if (document.contains("owns")) record.owns = owns_from_json(document["owns"]);
    if (document.contains("log")) record.log = log_from_json(document["log"]);
    return record;
}

void write_image_record(const fs::path& path, const ImageRecord& record) {
    if (record.image_id.empty()) {
        throw Error("image_record_without_id", "an image record needs an image_id before it is written");
    }
    write_new_json(path, to_json(record));
}

void replace_image_record(const fs::path& path, const ImageRecord& record) {
    // The record is rewritten after every build step, and it is the only thing that names the
    // resources we own. Deleting it and writing a new one in its place leaves two windows in which
    // a killed process loses it outright: after the remove, and part-way through the write. The
    // resources would still exist on the machine with nothing left to claim them.
    //
    // Write a sibling temp file, then replace in one move. MOVEFILE_REPLACE_EXISTING is atomic for
    // a same-volume rename on NTFS, so a reader either sees the previous record or the new one.
    if (record.image_id.empty()) {
        throw Error("image_record_without_id", "an image record needs an image_id before it is written");
    }
    fs::path temporary = path;
    temporary += L".partial";
    std::error_code ec;
    fs::remove(temporary, ec);
    write_new_json(temporary, to_json(record));
    // A reader that holds the record open for a moment (another command's layer census, an indexer, a
    // scanner) fails this move with access denied or a sharing violation whatever its share mode: a
    // rename cannot replace an open file (checked 2026-11-15). Tried again for a second before a build
    // gives up over it.
    DWORD error = ERROR_SUCCESS;
    for (int attempt = 0; attempt < 50; ++attempt) {
        if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return;
        error = GetLastError();
        if (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION) break;
        Sleep(20);
    }
    fs::remove(temporary, ec);
    throw Error("image_record_replace_failed",
                "could not replace the image record: " + std::to_string(error));
}

std::vector<OwnedResource> resources_to_reconcile(const ImageRecord& record) {
    // A step that never closed means we do not know whether the resource it was creating exists, so
    // everything recorded stays on the list: a build that died mid-step is exactly the case where
    // guessing is worst.
    return record.owns;
}
}
