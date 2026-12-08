#include "runtime/layer_census.hpp"
#include "image/recipe.hpp"
#include <algorithm>
#include <cctype>

namespace dbi::workspace {
namespace {
// A GUID as the service writes it (with or without braces, any case) in lowercase; "" when it is not one.
std::string lower_guid(std::string value) {
    if (value.size() == 38 && value.front() == '{' && value.back() == '}') value = value.substr(1, 36);
    if (value.size() != 36) return {};
    for (size_t i = 0; i < value.size(); ++i) {
        const auto c = static_cast<unsigned char>(value[i]);
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != '-') return {}; }
        else if (!std::isxdigit(c)) return {};
        value[i] = static_cast<char>(std::tolower(c));
    }
    return value;
}
// "10.0.26300.9974" -> {"26300", "9974"}; empty strings when the value is not four dotted numbers.
std::pair<std::string, std::string> build_of(const Json& os_version) {
    if (!os_version.is_string()) return {};
    const auto& text = os_version.get_ref<const std::string&>();
    std::vector<std::string> parts(1);
    for (const char c : text) {
        if (c == '.') parts.emplace_back();
        else if (std::isdigit(static_cast<unsigned char>(c)) && parts.back().size() < 10) parts.back() += c;
        else return {};
    }
    if (parts.size() != 4 || std::any_of(parts.begin(), parts.end(), [](const std::string& p) { return p.empty(); })) return {};
    return {parts[2], parts[3]};
}
// The revision of "26300.9974" ("9974"); the whole text when it has no dot.
std::string revision_of(const std::string& build) {
    const auto dot = build.rfind('.');
    return dot == std::string::npos ? build : build.substr(dot + 1);
}
// A REG_DWORD, or the same number as text, as a number; null otherwise.
Json number_of(const Json& value) {
    if (value.is_number_unsigned()) return value;
    if (value.is_string()) {
        const auto& text = value.get_ref<const std::string&>();
        if (!text.empty() && text.size() <= 9 && std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
            return static_cast<unsigned>(std::stoul(text));
    }
    return nullptr;
}
bool plain_directory(const fs::path& path) {
    const auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) &&
           !(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}
// The whole file when it is an ordinary file of at most `limit` bytes; empty otherwise. Opened with every
// share mode and held only while it is read: a rename still cannot replace an open file, so a build that
// replaces its record in that moment tries again (replace_image_record, build_record.cpp). The attributes
// are read from the open handle, not from the name.
std::string small_file(const fs::path& path, size_t limit) {
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!file) return {};
    BY_HANDLE_FILE_INFORMATION information{};
    if (!GetFileInformationByHandle(file.get(), &information) ||
        (information.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        information.nFileSizeHigh != 0 || information.nFileSizeLow > limit)
        return {};
    std::string bytes(information.nFileSizeLow, '\0');
    size_t total = 0;
    while (total < bytes.size()) {
        DWORD read = 0;
        if (!ReadFile(file.get(), bytes.data() + total, static_cast<DWORD>(bytes.size() - total), &read, nullptr) || read == 0) break;
        total += read;
    }
    bytes.resize(total);
    return bytes;
}
std::string host_edition() {
    wchar_t buffer[128]{};
    DWORD bytes = sizeof(buffer) - sizeof(wchar_t);
    const auto status = RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion)", L"EditionID",
                                     RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, buffer, &bytes);
    return status == ERROR_SUCCESS ? utf8(buffer) : std::string();
}
}

Json layer_census(const ServiceState& state, const LayerCensusOptions& options) {
    Json rows = Json::array();
    unsigned total = 0, base = 0, own = 0, other = 0, other_builds = 0;
    const auto host_revision = revision_of(options.host_build);
    for (const auto& [id, entry] : state.layers) {
        Json metadata;
        if (entry.metadata.is_string()) {
            try { metadata = parse_json(entry.metadata.get_ref<const std::string&>()); }
            catch (const std::exception&) { metadata = nullptr; }
        }
        const bool readable = metadata.is_object();
        const auto descriptor = readable && metadata.contains("LayerId") && metadata["LayerId"].is_string()
                                    ? lower_guid(metadata["LayerId"].get<std::string>()) : std::string();
        const auto [build, revision] = build_of(entry.os_version);
        // An unreadable OSVersion counts for this build: the layer is on this PC either way.
        const bool current = revision.empty() || revision == host_revision;
        const std::string_view role = options.own_layers.contains(id) ? "this_root"
                                    : (!options.base_descriptor.empty() && descriptor == options.base_descriptor) ? "sandbox_base" : "other";
        if (!current) ++other_builds;
        else {
            ++total;
            if (role == "this_root") ++own;
            else if (role == "sandbox_base") ++base;
            else ++other;
        }
        rows.push_back({{"id", id}, {"client", number_of(entry.client)},
                        {"os_version", entry.os_version.is_string() ? entry.os_version : Json(nullptr)},
                        {"build", revision.empty() ? Json(nullptr) : Json(build + "." + revision)}, {"current_build", current},
                        {"state", number_of(entry.state)}, {"descriptor", descriptor.empty() ? Json(nullptr) : Json(descriptor)},
                        {"first_boot_actions", readable && metadata.contains("FirstBootActions") && metadata["FirstBootActions"].is_number_unsigned()
                                                   ? metadata["FirstBootActions"] : Json(nullptr)},
                        {"role", std::string(role)}});
    }
    return {{"kind", "dbi.layer-census"}, {"schema_version", 1}, {"read_only", true}, {"host_build", options.host_build},
            {"base_descriptor", options.base_descriptor.empty() ? Json(nullptr) : Json(options.base_descriptor)},
            {"layers", rows},
            {"this_build", {{"total", total}, {"sandbox_base", base}, {"this_root", own}, {"other", other}}},
            {"other_builds", other_builds}, {"other_image_limit", kOtherImageLimit},
            {"room_for_new_image", other < kOtherImageLimit}};
}

std::set<std::string> root_image_layers(const fs::path& root) {
    std::set<std::string> layers;
    if (root.empty()) return layers;
    const auto images = root / L"images";
    if (!plain_directory(images)) return layers;
    const auto note = [&](const Json& value) {
        if (!value.is_string()) return;
        const auto id = lower_guid(value.get<std::string>());
        if (!id.empty()) layers.insert(id);
    };
    const std::wstring_view suffix = L".imagerecord.json";
    std::error_code error;
    size_t directories = 0;
    for (fs::directory_iterator it(images, error), end; !error && it != end; it.increment(error)) {
        if (++directories > 1024) break;
        if (!plain_directory(it->path())) continue;
        std::error_code inner;
        size_t files = 0;
        for (fs::directory_iterator file(it->path(), inner), last; !inner && file != last; file.increment(inner)) {
            if (++files > 128) break;
            // Compared as it is on disk: a name that is not valid UTF-16 is simply not a record.
            const auto name = file->path().filename().native();
            if (name.size() <= suffix.size() || name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) continue;
            try {
                const auto bytes = small_file(file->path(), 4 * 1024 * 1024);
                if (bytes.empty()) continue;
                const auto record = parse_json(bytes);
                if (!record.is_object()) continue;
                if (record.contains("layer_id")) note(record["layer_id"]);
                if (record.contains("owns") && record["owns"].is_array())
                    for (const auto& owned : record["owns"])
                        if (owned.is_object() && owned.value("kind", std::string()) == "layer" && owned.contains("id")) note(owned["id"]);
            } catch (const std::exception&) {}
        }
    }
    return layers;
}

std::string recipe_base_descriptor(const fs::path& metadata_json) {
    try {
        const auto bytes = small_file(metadata_json, 1024 * 1024);
        if (bytes.size() < 2) return {};
        std::string text;
        const auto byte = [&](size_t i) { return static_cast<unsigned char>(bytes[i]); };
        const bool bom16 = byte(0) == 0xFF && byte(1) == 0xFE;
        if (bom16 || byte(1) == 0) {  // UTF-16LE, as the recipe ships it (no BOM)
            std::wstring wide_text;
            for (size_t i = bom16 ? 2 : 0; i + 1 < bytes.size(); i += 2)
                wide_text.push_back(static_cast<wchar_t>(byte(i) | (byte(i + 1) << 8)));
            text = utf8(wide_text);
        } else {
            text = bytes.size() >= 3 && byte(0) == 0xEF && byte(1) == 0xBB && byte(2) == 0xBF ? bytes.substr(3) : bytes;
        }
        const auto document = parse_json(text);
        if (!document.is_object() || !document.contains("LayerId") || !document["LayerId"].is_string()) return {};
        return lower_guid(document["LayerId"].get<std::string>());
    } catch (const std::exception&) { return {}; }
}

std::string host_base_descriptor() {
    try { return recipe_base_descriptor(image::find_recipe(system_directory().parent_path(), host_edition()).metadata); }
    catch (const std::exception&) { return {}; }
}

Json host_layer_census(const fs::path& root, const fs::path& windows_directory, const std::string& edition,
                       const std::string& host_build) {
    LayerCensusOptions options;
    options.host_build = host_build;
    try { options.base_descriptor = recipe_base_descriptor(image::find_recipe(windows_directory, edition).metadata); }
    catch (const std::exception&) { options.base_descriptor.clear(); }
    options.own_layers = root_image_layers(root);
    auto census = layer_census(read_service_state(), options);
    census["checked_at"] = utc_now();
    census["root"] = root.empty() ? Json(nullptr) : Json(path_utf8(root));
    return census;
}
Json host_layer_census(const fs::path& root) {
    return host_layer_census(root, system_directory().parent_path(), host_edition(), host_build_ubr());
}

void require_image_room(const Json& census, bool allow_extra_image) {
    const auto other = census.at("this_build").value("other", 0u);
    if (allow_extra_image || other < kOtherImageLimit) return;
    std::string ids;
    size_t shown = 0;
    for (const auto& row : census.value("layers", Json::array()))
        if (row.value("role", std::string()) == "other" && row.value("current_build", false) && shown++ < 4)
            ids += (ids.empty() ? "" : ", ") + row.value("id", std::string());
    // Without the recipe's descriptor the Sandbox base cannot be told apart and is one of the layers counted.
    const bool base_known = census.contains("base_descriptor") && census["base_descriptor"].is_string();
    throw Error("image_limit_reached",
                "This PC already holds " + std::to_string(other) + " container layers for this Windows build that are not this work folder's" +
                (base_known ? " and not the Windows Sandbox base" : " (the Windows Sandbox base could not be told apart and is counted)") +
                " (" + ids + (other > 4 ? ", ..." : "") + "). Use the work folder that prepared them, or delete them with that "
                "folder's cleanup; --allow-extra-image prepares one more anyway");
}
}
