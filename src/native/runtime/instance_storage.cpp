#include "runtime/instance_storage.hpp"

#include <initguid.h>
#include <virtdisk.h>
#include <sddl.h>

#include <algorithm>
#include <array>
#include <cctype>

namespace dbi::runtime {
namespace {

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

bool is_guid(std::string_view value) {
    if (value.size() != 36) return false;
    for (size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != '-') return false; }
        else if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

// The only names an instance storage directory of ours ever holds. Anything else means something
// other than us wrote there, and then the directory is not ours to delete.
constexpr std::array<const wchar_t*, 3> kOurFiles{L"sandbox.vhdx", L"sandbox.vmgs", L"storage.json"};

bool is_one_of_ours(const std::wstring& name) {
    return std::any_of(kOurFiles.begin(), kOurFiles.end(),
                       [&](const wchar_t* ours) { return name == ours; });
}
}

StorageResult create_instance_storage(const StorageRequest& request) {
    if (!is_guid(request.instance_id)) {
        throw Error("instance_storage_bad_id", "an instance storage is named for a GUID instance id");
    }
    if (request.root.empty() || !request.root.is_absolute()) {
        throw Error("instance_storage_bad_root", "the storage root must be an absolute path");
    }
    if (request.maximum_bytes < 4ull * 1024 * 1024 * 1024) {
        throw Error("instance_storage_too_small", "a Windows guest needs a disk of at least 4 GiB");
    }

    StorageResult result;
    result.directory = request.root / wide(lower(request.instance_id));
    result.disk = result.directory / L"sandbox.vhdx";
    result.guest_state = result.directory / L"sandbox.vmgs";

    std::error_code ec;
    if (fs::exists(result.disk, ec)) {
        // Not an error for a caller that is re-running a start; an error for one that meant to make a
        // new instance. We say which it is and let the caller decide, rather than deciding by
        // deleting.
        result.detail = Json{{"existing", true}, {"size", fs::file_size(result.disk, ec)}};
        return result;
    }
    fs::create_directories(result.directory, ec);
    if (ec) {
        throw Error("instance_storage_directory_failed",
                    path_utf8(result.directory) + ": " + ec.message());
    }

    VIRTUAL_STORAGE_TYPE type{VIRTUAL_STORAGE_TYPE_DEVICE_VHDX, VIRTUAL_STORAGE_TYPE_VENDOR_MICROSOFT};
    CREATE_VIRTUAL_DISK_PARAMETERS parameters{};
    parameters.Version = CREATE_VIRTUAL_DISK_VERSION_2;
    parameters.Version2.UniqueId = GUID{};  // the platform assigns one
    parameters.Version2.BlockSizeInBytes = request.block_bytes;
    parameters.Version2.SectorSizeInBytes = 512;
    parameters.Version2.PhysicalSectorSizeInBytes = 4096;

    std::wstring parent;
    if (!request.parent_disk.empty()) {
        if (!fs::exists(request.parent_disk, ec)) {
            throw Error("instance_storage_parent_missing", path_utf8(request.parent_disk));
        }
        parent = request.parent_disk.wstring();
        parameters.Version2.ParentPath = parent.c_str();
        // A differencing disk takes its size from the parent; passing one as well is how you get
        // 0x80070057 from an otherwise correct call.
        parameters.Version2.MaximumSize = 0;
    } else {
        parameters.Version2.MaximumSize = request.maximum_bytes;
    }

    HANDLE raw = nullptr;
    const std::wstring path = result.disk.wstring();
    const DWORD status = CreateVirtualDisk(&type, path.c_str(), VIRTUAL_DISK_ACCESS_NONE, nullptr,
                                           CREATE_VIRTUAL_DISK_FLAG_NONE, 0, &parameters, nullptr, &raw);
    Handle disk(raw);
    if (status != ERROR_SUCCESS) {
        // Leave the directory: it is empty, and removing it on a failure path is one more thing that
        // can go wrong while reporting a failure.
        throw Error("instance_storage_create_failed",
                    path_utf8(result.disk) + ": " + hex_code(status));
    }

    // A fresh VHDX holds no partition table and no volume. The platform lays one down before its own
    // first boot (cmservice Storage::InitializeSandbox, H-27); the public way to do the same thing is
    // HcsFormatWritableLayerVhd, which wants the disk attached without a drive letter.
    Json format_detail{{"formatted", false}};
    if (request.format) {
        ATTACH_VIRTUAL_DISK_PARAMETERS attach{};
        attach.Version = ATTACH_VIRTUAL_DISK_VERSION_1;
        const DWORD attached = AttachVirtualDisk(
            disk.get(), nullptr,
            static_cast<ATTACH_VIRTUAL_DISK_FLAG>(ATTACH_VIRTUAL_DISK_FLAG_NO_DRIVE_LETTER),
            0, &attach, nullptr);
        format_detail["attach"] = hex_code(attached);
        if (attached != ERROR_SUCCESS) {
            throw Error("instance_storage_attach_failed", path_utf8(result.disk) + ": " + hex_code(attached));
        }
        const HMODULE storage = LoadLibraryExW(L"computestorage.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        const auto format = storage ? reinterpret_cast<HRESULT(WINAPI*)(HANDLE)>(
                                          GetProcAddress(storage, "HcsFormatWritableLayerVhd"))
                                    : nullptr;
        if (!format) {
            format_detail["why"] = "computestorage.dll does not offer HcsFormatWritableLayerVhd";
        } else {
            const HRESULT hr = format(disk.get());
            format_detail["hresult"] = hex_code(static_cast<unsigned long>(hr));
            format_detail["formatted"] = SUCCEEDED(hr);
        }
        if (storage) FreeLibrary(storage);
        DetachVirtualDisk(disk.get(), DETACH_VIRTUAL_DISK_FLAG_NONE, 0);
        if (format && !format_detail.value("formatted", false)) {
            throw Error("instance_storage_format_failed",
                        path_utf8(result.disk) + ": " + format_detail.value("hresult", std::string()));
        }
    }
    // Closed before the guest state file is made, so nothing holds the disk open afterwards.
    disk = Handle{};

    // The guest state file. The platform's own documents all name one in the storage directory, and
    // every observed storage directory already has it: the service creates it before the compute
    // system is constructed. Without it HcsCreateComputeSystem fails in "Construct" with 0x80070002,
    // which is the file it means.
    // The platform makes sandbox.vmgs with VirtDisk!CreateVirtualDisk and never calls
    // HcsCreateEmptyGuestStateFile (observed with cdb on CmService, 2026-10-02). We use the public
    // call anyway, because it produces a byte-identical size to the platform's (4,194,816 = 4 MiB plus
    // a 512-byte footer) and is documented. Making the file as a plain 4 MiB VHDX instead gives
    // 4,194,304 bytes and the platform then refuses the system with 0x80070570 (ERROR_FILE_CORRUPT) -
    // which is how we know the file this call produces is the right shape.
    Json guest_state_detail{{"path", path_utf8(result.guest_state)}};
    if (!fs::exists(result.guest_state, ec)) {
        const HMODULE core = LoadLibraryExW(L"computecore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        const auto make = core ? reinterpret_cast<HRESULT(WINAPI*)(PCWSTR)>(
                                     GetProcAddress(core, "HcsCreateEmptyGuestStateFile"))
                               : nullptr;
        if (!make) {
            guest_state_detail["created"] = false;
            guest_state_detail["why"] = "computecore.dll does not offer HcsCreateEmptyGuestStateFile";
        } else {
            const HRESULT hr = make(result.guest_state.c_str());
            guest_state_detail["created"] = SUCCEEDED(hr);
            guest_state_detail["hresult"] = hex_code(static_cast<unsigned long>(hr));
            if (FAILED(hr)) {
                throw Error("instance_guest_state_failed",
                            path_utf8(result.guest_state) + ": " + hex_code(static_cast<unsigned long>(hr)));
            }
        }
        if (core) FreeLibrary(core);
    } else {
        guest_state_detail["created"] = false;
        guest_state_detail["why"] = "already there";
    }

    result.created = true;
    result.detail = Json{{"maximum_bytes", parameters.Version2.MaximumSize},
                         {"block_bytes", request.block_bytes},
                         {"parent", request.parent_disk.empty() ? Json(nullptr)
                                                                : Json(path_utf8(request.parent_disk))},
                         {"size_on_disk", fs::file_size(result.disk, ec)},
                         {"format", format_detail},
                         {"guest_state", guest_state_detail},
                         {"guest_state_bytes", fs::exists(result.guest_state, ec)
                                                   ? Json(fs::file_size(result.guest_state, ec))
                                                   : Json(nullptr)}};
    return result;
}

Json grant_vm_access(std::string_view system_id, const std::vector<fs::path>& files) {
    Json report = Json::array();
    const HMODULE core = LoadLibraryExW(L"computecore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto grant = core ? reinterpret_cast<HRESULT(WINAPI*)(PCWSTR, PCWSTR)>(
                                  GetProcAddress(core, "HcsGrantVmAccess"))
                            : nullptr;
    if (!grant) {
        if (core) FreeLibrary(core);
        return Json{{"granted", false}, {"why", "computecore.dll does not offer HcsGrantVmAccess"}};
    }
    const std::wstring id = wide(system_id);
    for (const auto& file : files) {
        const HRESULT hr = grant(id.c_str(), file.c_str());
        report.push_back(Json{{"path", path_utf8(file)},
                              {"hresult", hex_code(static_cast<unsigned long>(hr))},
                              {"ok", SUCCEEDED(hr)}});
    }
    FreeLibrary(core);
    return Json{{"granted", true}, {"files", report}};
}

std::string current_user_sid() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::string out;
    if (size) {
        std::vector<unsigned char> buffer(size);
        if (GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) {
            auto* user = reinterpret_cast<TOKEN_USER*>(buffer.data());
            LPWSTR text = nullptr;
            if (ConvertSidToStringSidW(user->User.Sid, &text) && text) {
                out = utf8(text);
                LocalFree(text);
            }
        }
    }
    CloseHandle(token);
    return out;
}

Json delete_instance_storage(const fs::path& root, std::string_view instance_id, bool confirmed) {
    if (!is_guid(instance_id)) {
        throw Error("instance_storage_bad_id", "an instance storage is named for a GUID instance id");
    }
    const fs::path directory = root / wide(lower(std::string(instance_id)));
    Json report{{"directory", path_utf8(directory)}, {"deleted", false}};

    std::error_code ec;
    if (!fs::is_directory(directory, ec)) {
        report["status"] = "absent";
        return report;
    }

    std::vector<std::string> strangers;
    for (const auto& entry : fs::directory_iterator(directory, ec)) {
        const std::wstring name = entry.path().filename().wstring();
        if (!is_one_of_ours(name)) strangers.push_back(path_utf8(entry.path().filename()));
    }
    if (!strangers.empty()) {
        // Someone else's file in a directory we named means we no longer know what this is.
        report["status"] = "needs_reconcile";
        report["unexpected_files"] = strangers;
        return report;
    }
    if (!confirmed) {
        report["status"] = "would_delete";
        return report;
    }
    const auto removed = fs::remove_all(directory, ec);
    if (ec) {
        report["status"] = "error";
        report["error"] = ec.message();
        return report;
    }
    report["status"] = "deleted";
    report["deleted"] = true;
    report["entries_removed"] = static_cast<unsigned long long>(removed);
    return report;
}
}
