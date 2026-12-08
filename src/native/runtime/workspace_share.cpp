#include "runtime/workspace_share.hpp"
#include "runtime/workspace.hpp"
#include "runtime/hcs_runtime.hpp"
#include "common/execution_identity.hpp"
#include <algorithm>
#include <cwctype>
#include <array>
#include <shlobj.h>

namespace dbi::workspace {
namespace {
std::wstring folded(std::wstring value) {
    for (auto& c : value) c = static_cast<wchar_t>(std::towlower(c));
    while (value.size() > 3 && value.back() == L'\\') value.pop_back();
    return value;
}
bool within(const fs::path& child, const fs::path& parent) {
    const auto c = folded(child.native()), p = folded(parent.native());
    return c == p || (c.size() > p.size() && c.starts_with(p) && c[p.size()] == L'\\');
}
fs::path final_path(HANDLE handle) {
    std::array<wchar_t, 32768> text{};
    const auto size = GetFinalPathNameByHandleW(handle, text.data(), static_cast<DWORD>(text.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!size || size >= text.size()) throw Error("unsafe_share_path", "Could not resolve shared directory identity");
    const std::wstring value(text.data(), size);
    if (!value.starts_with(LR"(\\?\)") || value.size() < 7 || value[5] != L':')
        throw Error("unsafe_share_path", "A local DOS drive path is required");
    return value.substr(4);
}
fs::path resolved_directory(const fs::path& path) {
    Handle handle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!handle) throw Error("unsafe_share_path", "Could not resolve a protected directory");
    return final_path(handle.get());
}
class NativeFolderShare final : public FolderShare {
public:
    NativeFolderShare(const Json& workspace, const Json& share, const fs::path& root)
        : directory_(wide(share.at("host_path").get<std::string>()), root), share_(share) {
        require_process_execution_context();
        const auto container = workspace.at("container_id").get<std::string>();
        if (!valid_id(container)) throw Error("workspace_not_owned", "A live owned runtime identity is required");
        Json detail;
        const auto hr = hcs_.open_existing(container, system_, detail);
        if (FAILED(hr)) throw Error("share_runtime_unavailable", "Could not open owned runtime: " + hex_code(static_cast<unsigned long>(hr)));
        share_["host_path"] = path_utf8(directory_.path());
        share_["host_identity"] = directory_.identity();
        share_["guest_path"] = share_guest_path(share.at("id").get<std::string>());
        share_["share_name"] = "dbi-" + share.at("id").get<std::string>();
    }
    Json description() const override { return share_; }
    Json attach() override { return modify(true); }
    Json detach() override { return modify(false); }
private:
    Json modify(bool add) {
        require_process_execution_context();
        const auto request = share_modification(share_, add);
        Json detail;
        const auto hr = hcs_.modify(system_, request, detail);
        return {{"succeeded", SUCCEEDED(hr)}, {"hresult", hex_code(static_cast<unsigned long>(hr))},
                {"request", request}, {"detail", detail}, {"at", utc_now()}};
    }
    ShareDirectory directory_; // pinned until successful detach or confirmed VM absence
    Json share_;
    runtime::Hcs hcs_;
    runtime::ComputeSystem system_;
};
}
ShareDirectory::ShareDirectory(const fs::path& path, const fs::path& workspace_root) {
    const auto input = path.native();
    if (input.size() < 4 || input.size() > 30000 || !std::iswalpha(input[0]) || input[1] != L':' || input[2] != L'\\' ||
        input.find_first_of(L"/\"*?<>|") != std::wstring::npos || input.find(L'\0') != std::wstring::npos ||
        input.find(L':', 2) != std::wstring::npos)
        throw Error("unsafe_share_path", "Choose an absolute local directory, not a drive root, device or network path");
    auto canonical = path;
    if (canonical.filename().empty()) canonical = canonical.parent_path();
    if (canonical == canonical.root_path() || GetDriveTypeW(canonical.root_path().c_str()) != DRIVE_FIXED)
        throw Error("unsafe_share_path", "Choose a directory on a fixed local drive");
    auto current = canonical.root_path();
    for (const auto& component : canonical.relative_path()) {
        const auto text = component.native();
        if (text.empty() || text == L"." || text == L".." || text.back() == L'.' || text.back() == L' ')
            throw Error("unsafe_share_path", "Share paths cannot contain dot components or ambiguous names");
        current /= component;
        // Attribute-only handles do not enforce the rename sharing exclusion.
        // Directory read access is required for the actual lifetime pin.
        Handle handle(CreateFileW(current.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        if (!handle || !GetFileInformationByHandle(handle.get(), &info) ||
            !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw Error("unsafe_share_path", "Every share path component must be an existing ordinary directory");
        const auto resolved = final_path(handle.get());
        if (folded(resolved.native()) != folded(current.native()))
            throw Error("unsafe_share_path", "Use the full directory path without aliases or redirected ancestors");
        pins_.push_back(std::move(handle)); // deny deletion/rename of each ancestor during the attachment
    }
    if (pins_.empty()) throw Error("unsafe_share_path", "A directory below the drive root is required");
    path_ = final_path(pins_.back().get());
    const auto overlaps = [&](const fs::path& protected_path) {
        return !protected_path.empty() && (within(path_, protected_path) || within(protected_path, path_));
    };
    std::array<wchar_t, 32768> windows{};
    const auto count = GetWindowsDirectoryW(windows.data(), static_cast<UINT>(windows.size()));
    if (!count || count >= windows.size()) throw Error("unsafe_share_path", "Could not identify the Windows directory");
    if (overlaps(resolved_directory(workspace_root)) || overlaps(resolved_directory(executable_directory())) || overlaps(resolved_directory(fs::path(windows.data()))))
        throw Error("protected_share_path", "The shared directory cannot overlap Windows, product binaries or broker state");
    PWSTR program_data = nullptr;
    const auto pd = SHGetKnownFolderPath(FOLDERID_ProgramData, KF_FLAG_DONT_VERIFY, nullptr, &program_data);
    struct KnownFolder { PWSTR value; ~KnownFolder() { CoTaskMemFree(value); } } memory{program_data};
    if (FAILED(pd) || !program_data) throw Error("unsafe_share_path", "Could not identify ProgramData");
    if (overlaps(resolved_directory(fs::path(program_data))))
        throw Error("protected_share_path", "System application data cannot be shared");
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(pins_.back().get(), &info))
        throw Error("unsafe_share_path", "Could not read the shared directory file identity");
    identity_ = {{"volume_serial", info.dwVolumeSerialNumber}, {"file_index_high", info.nFileIndexHigh},
                 {"file_index_low", info.nFileIndexLow}};
}
std::string share_guest_path(std::string_view share_id) {
    if (!valid_id(share_id)) throw Error("invalid_share", "A canonical share GUID is required");
    return R"(\\?\VMSMB\VSMB-{dcc079ae-60ba-4d07-847c-3493609c0870}\dbi-)" + std::string(share_id);
}
Json share_modification(const Json& share, bool add) {
    const auto id = share.at("id").get<std::string>();
    if (!valid_id(id)) throw Error("invalid_share", "A canonical share GUID is required");
    Json settings{{"Name", "dbi-" + id}};
    if (add) {
        settings["Path"] = share.at("host_path");
        settings["Options"] = {{"ReadOnly", share.at("read_only")}, {"NoDirectmap", true}};
    }
    return {{"ResourcePath", "VirtualMachine/Devices/VirtualSmb/Shares"},
            {"RequestType", add ? "Add" : "Remove"}, {"Settings", settings}};
}
ShareFactory native_share_factory(const fs::path& workspace_root) {
    return [workspace_root](const Json& workspace, const Json& share) {
        return std::make_shared<NativeFolderShare>(workspace, share, workspace_root);
    };
}
}
