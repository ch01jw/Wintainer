#include "image/layer_metadata.hpp"

#include <algorithm>

namespace dbi::image {
namespace {

// Read out of cmservice.dll's reflection table and confirmed against the live layer's stored value.
constexpr std::string_view kKeys[] = {
    "Version",       "EncryptedFileSystemSupport", "SnapshotActions",    "FirstBootActions",
    "MapEdge",       "CreateZygote",               "LayerId",            "WcifsConfiguration",
    "LayeringMode",  "OverlayDirectories",         "SysprepActions",     "SpecializationFlags",
};

// A malformed GUID costs the same single 0x8007000D as a malformed document, so check the shape here.
bool looks_like_guid(const std::string& value) {
    if (value.size() != 36) return false;
    for (size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') return false;
        } else if (!std::isxdigit(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}

}  // namespace

std::vector<std::string_view> layer_metadata_keys() {
    return {std::begin(kKeys), std::end(kKeys)};
}

LayerJson layer_metadata(const LayerMetadataOptions& options) {
    for (const auto& [name, value] : {std::pair{"layer_id", options.layer_id},
                                      std::pair{"wcifs_layer_id", options.wcifs_layer_id}}) {
        if (value.empty()) {
            throw Error("layer_metadata_ids_required", std::string(name) + " must be set");
        }
        if (!looks_like_guid(value)) {
            throw Error("layer_metadata_id_not_a_guid", std::string(name) + " is not a GUID: " + value);
        }
    }
    // The two ids have opposite requirements, and getting them the same way round costs a four-minute
    // lab run to discover: the wcifs descriptor is sent as the recipe's shared id (see the header for
    // how far that is established), while the layer id must be one this machine has not persisted.
    if (options.layer_id == options.wcifs_layer_id) {
        throw Error("layer_metadata_ids_identical",
                    "layer_id must differ from wcifs_layer_id: the first names this layer, the second "
                    "names the shared wcifs descriptor (" + std::string(kRecipeWcifsLayerId) + ")");
    }
    LayerJson document;
    document["Version"] = 1;
    document["EncryptedFileSystemSupport"] = options.encrypted_file_system_support;
    document["SnapshotActions"] = options.snapshot_actions;
    document["FirstBootActions"] = options.first_boot_actions;
    document["MapEdge"] = options.map_edge;
    document["CreateZygote"] = options.create_zygote;
    document["LayerId"] = options.layer_id;
    document["WcifsConfiguration"] = LayerJson{
        {"LayerDescriptors",
         LayerJson::array({LayerJson{{"LayerId", options.wcifs_layer_id}, {"Path", "%SYSTEMDRIVE%"}}})}};
    document["LayeringMode"] = "Wcifs";
    // These are the two trees the servicing view materialises inside the layer before anything fills it.
    document["OverlayDirectories"] = LayerJson::array({LayerJson{{"RelativePath", "Windows\\Servicing\\Packages"}},
                                                       LayerJson{{"RelativePath", "Windows\\WinSxS"}}});
    document["SysprepActions"] = options.sysprep_actions;
    document["SpecializationFlags"] = options.specialization_flags;
    return document;
}

std::vector<std::string> unknown_layer_metadata_keys(const LayerJson& document) {
    std::vector<std::string> unknown;
    if (!document.is_object()) return unknown;
    for (const auto& entry : document.items()) {
        const std::string_view name = entry.key();
        if (std::find(std::begin(kKeys), std::end(kKeys), name) == std::end(kKeys)) {
            unknown.emplace_back(entry.key());
        }
    }
    return unknown;
}

std::vector<std::string> missing_layer_metadata_keys(const LayerJson& document) {
    std::vector<std::string> missing;
    if (!document.is_object()) {
        for (const std::string_view name : kKeys) missing.emplace_back(name);
        return missing;
    }
    for (const std::string_view name : kKeys) {
        if (!document.contains(std::string(name))) missing.emplace_back(name);
    }
    return missing;
}

std::vector<unsigned char> encode_layer_metadata(const LayerJson& document) {
    // Compact, because the one indented document we offered was also rejected; that run also carried a
    // BOM, so indentation alone has not been shown to matter. Compact is what we have seen accepted.
    const std::wstring text = wide(document.dump());
    std::vector<unsigned char> bytes;
    bytes.reserve(text.size() * 2);
    for (const wchar_t unit : text) {
        bytes.push_back(static_cast<unsigned char>(static_cast<unsigned>(unit) & 0xFFu));
        bytes.push_back(static_cast<unsigned char>((static_cast<unsigned>(unit) >> 8) & 0xFFu));
    }
    return bytes;  // no BOM, little endian
}

fs::path write_layer_metadata(const fs::path& path, const LayerJson& document) {
    if (!document.is_object()) {
        throw Error("layer_metadata_not_object", "LayerMetadata must be a JSON object");
    }
    if (const auto unknown = unknown_layer_metadata_keys(document); !unknown.empty()) {
        throw Error("layer_metadata_unknown_key", "LayerMetadata has keys the service ignores: " + unknown.front());
    }
    if (const auto missing = missing_layer_metadata_keys(document); !missing.empty()) {
        throw Error("layer_metadata_missing_key", "LayerMetadata is missing a key the service reads: " + missing.front());
    }
    const std::vector<unsigned char> bytes = encode_layer_metadata(document);
    DWORD write_error = ERROR_SUCCESS;
    {
        const Handle file(CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                                      FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file) {
            const DWORD error = GetLastError();
            throw Error("layer_metadata_create_failed", "cannot create " + path_utf8(path) + ": " + hex_code(error));
        }
        DWORD written = 0;
        const BOOL ok = WriteFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
        const DWORD error = GetLastError();
        if (!ok || written != bytes.size()) {
            write_error = (!ok && error) ? error : ERROR_WRITE_FAULT;
        } else {
            FlushFileBuffers(file.get());
        }
    }  // the handle closes here, before the delete below
    if (write_error != ERROR_SUCCESS) {
        // Leave nothing half written: the service answers 0x8007000D for a truncated file too, and we
        // would not be able to tell that apart from an encoding mistake.
        DeleteFileW(path.c_str());
        throw Error("layer_metadata_write_failed", "cannot write " + path_utf8(path) + ": " + hex_code(write_error));
    }
    return path;
}
}  // namespace dbi::image
