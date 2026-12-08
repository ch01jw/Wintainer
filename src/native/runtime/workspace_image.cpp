#include "runtime/workspace_image.hpp"
#include "runtime/workspace.hpp"
#include <algorithm>
#include <cctype>

namespace dbi::workspace {
namespace {
std::string canonical(std::string value) {
    if (value.size() == 38 && value.front() == '{' && value.back() == '}') value = value.substr(1, 36);
    std::transform(value.begin(), value.end(), value.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!valid_id(value)) throw Error("invalid_image_cache", "Image cache resource identity is invalid");
    return value;
}
void ordinary_path(const fs::path& path) {
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw Error("unsafe_image_cache", "Image cache files cannot be reparse points");
}
}
namespace {
bool exists_path(const fs::path& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
    const auto error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return false;
    throw Error("image_cache_unreadable", "Cannot inspect the image cache: " + hex_code(error));
}
}
bool image_ready(const fs::path& directory) {
    return exists_path(directory / L"ready.json") && !exists_path(directory / L"retirement.json");
}
bool set_aside_retired_image(const fs::path& directory) {
    if (!exists_path(directory / L"retirement.json")) return false;
    ordinary_path(directory);
    Json marker;
    try { marker = read_json(directory / L"retirement.json"); }
    catch (const std::exception&) { throw Error("image_retirement_unreadable", "The retirement marker cannot be read"); }
    if (!marker.is_object() || marker.value("kind", "") != "dbi.image-retirement" || marker.value("outcome", "") != "deleted")
        throw Error("image_retirement_unresolved", "This image has a retained retirement intent; reconcile it before reuse");
    const auto aside = directory.native() + L".retired-" + std::to_wstring(GetTickCount64());
    if (!MoveFileExW(directory.c_str(), aside.c_str(), 0))
        throw Error("image_retirement_unresolved", "A retired image's record could not be set aside: " + hex_code(GetLastError()));
    return true;
}
void require_image_not_retiring(const fs::path& directory) {
    ordinary_path(directory);
    const auto marker = directory / L"retirement.json";
    if (GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES)
        throw Error("image_retirement_unresolved", "This image has a retained retirement intent; reconcile it before reuse");
    const auto error = GetLastError();
    if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
        throw Error("image_retirement_unreadable", "Cannot determine image retirement state: " + hex_code(error));
}
std::optional<image::ImageRecord> read_image_cache(const fs::path& directory, const std::string& image_key) {
    require_image_not_retiring(directory);
    if (!fs::exists(directory)) return std::nullopt;
    const auto index_path = directory / L"ready.json";
    ordinary_path(index_path);
    if (!fs::exists(index_path)) {
        if (!fs::is_empty(directory))
            throw Error("image_needs_reconcile", "An earlier image build has no verified ready record");
        return std::nullopt;
    }
    const auto index = read_json(index_path);
    const auto id = index.value("record_id", std::string());
    if (!valid_id(id) || index.value("image_key", "") != image_key)
        throw Error("invalid_image_cache", "Image cache index identity is invalid");
    const auto path = directory / (wide(id) + L".imagerecord.json");
    ordinary_path(path);
    if (file_identity(path).value("sha256", "") != index.value("record_sha256", "invalid"))
        throw Error("invalid_image_cache", "Image cache record changed");
    auto record = image::from_json(read_json(path));
    bool owns_layer = false;
    for (const auto& resource : record.owns)
        if (resource.kind == image::ResourceKind::Layer && canonical(resource.id) == canonical(record.layer_id))
            owns_layer = fs::is_directory(wide(resource.path));
    if (record.outcome != "ready" || !owns_layer || record.host_before.empty() || record.host_after.empty() ||
        !image::fingerprint_differences(record.host_before, record.host_after).empty())
        throw Error("image_needs_reconcile", "Cached image is not an unchanged, ready, owned layer");
    return record;
}
}
