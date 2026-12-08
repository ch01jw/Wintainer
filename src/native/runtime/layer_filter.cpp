#include "runtime/layer_filter.hpp"

namespace dbi::runtime {
namespace {

using AttachFn = HRESULT(WINAPI*)(PCWSTR, PCWSTR);
using DetachFn = HRESULT(WINAPI*)(PCWSTR);

// computestorage.dll holds the layer and overlay filter calls. Resolved by name, like every other
// platform entry point here, because the DLL is only present where containers are.
struct Storage {
    HMODULE module = nullptr;
    Storage() { module = LoadLibraryExW(L"computestorage.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); }
    ~Storage() { if (module) FreeLibrary(module); }
    Storage(const Storage&) = delete;
    Storage& operator=(const Storage&) = delete;
    template <class Fn> Fn get(const char* name) const {
        return module ? reinterpret_cast<Fn>(GetProcAddress(module, name)) : nullptr;
    }
};

// What the filter is told about the layer. The shape is the public LayerData: a schema version and
// the layers to project, newest first. One layer here - ours - because a DBI image is not a stack of
// container layers, it is one layer over the host.
std::wstring layer_data(const fs::path& layer_root, std::string_view layer_id) {
    const Json document{{"SchemaVersion", Json{{"Major", 2}, {"Minor", 1}}},
                        {"Layers", Json::array({Json{{"Id", std::string(layer_id)},
                                                     {"Path", path_utf8(layer_root)}}})}};
    return wide(document.dump());
}
}

FilterResult attach_layer_filter(const fs::path& layer_root, std::string_view layer_id) {
    FilterResult result;
    std::error_code ec;
    if (!fs::is_directory(layer_root, ec)) {
        result.detail = Json{{"error", "layer root is not a directory"}, {"path", path_utf8(layer_root)}};
        return result;
    }

    const Storage storage;
    if (!storage.module) {
        result.detail = Json{{"error", "computestorage.dll is not available"},
                             {"last_error", GetLastError()}};
        return result;
    }

    const std::wstring path = layer_root.wstring();
    const std::wstring data = layer_data(layer_root, layer_id);
    result.detail = Json{{"layer_root", path_utf8(layer_root)}, {"layer_data", utf8(data)}};

    // Two names do nearly the same job and which one a build offers varies, so try the layer filter
    // first and fall back to the overlay filter, recording both answers.
    Json attempts = Json::array();
    for (const char* name : {"HcsAttachLayerStorageFilter", "HcsAttachOverlayFilter"}) {
        const auto attach = storage.get<AttachFn>(name);
        if (!attach) {
            attempts.push_back(Json{{"export", name}, {"available", false}});
            continue;
        }
        const HRESULT hr = attach(path.c_str(), data.c_str());
        attempts.push_back(Json{{"export", name},
                                {"available", true},
                                {"hresult", hex_code(static_cast<unsigned long>(hr))}});
        if (SUCCEEDED(hr)) {
            result.attached = true;
            result.detail["used"] = name;
            break;
        }
    }
    result.detail["attempts"] = attempts;
    return result;
}

Json detach_layer_filter(const fs::path& layer_root) {
    const Storage storage;
    if (!storage.module) return Json{{"detached", false}, {"error", "computestorage.dll is not available"}};
    const std::wstring path = layer_root.wstring();
    Json attempts = Json::array();
    bool detached = false;
    for (const char* name : {"HcsDetachLayerStorageFilter", "HcsDetachOverlayFilter"}) {
        const auto detach = storage.get<DetachFn>(name);
        if (!detach) { attempts.push_back(Json{{"export", name}, {"available", false}}); continue; }
        const HRESULT hr = detach(path.c_str());
        attempts.push_back(Json{{"export", name},
                                {"available", true},
                                {"hresult", hex_code(static_cast<unsigned long>(hr))}});
        if (SUCCEEDED(hr)) { detached = true; break; }
    }
    return Json{{"detached", detached}, {"layer_root", path_utf8(layer_root)}, {"attempts", attempts}};
}
}
