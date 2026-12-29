#pragma once
// Makes a folder the host shared with this workspace (workspace share: a VSMB share named dbi-<share id>) visible
// where people and programs look: a symbolic link on the Public Desktop, C:\Users\Public\Desktop\<name>, to the
// share (a directory link) or to one file in it (a file link). The host names only the share id, a display name
// and the file's name; the target is built here, so a request cannot point the link anywhere else.
// The share also gets a drive letter (Z: downward, the same letter again for the same share), and the link points
// there (Z:\ or Z:\<file>). Observed (lab 2026-11-04, I-142): VS Code (Node realpath) fails through a link whose
// target is the \??\VMSMB\... device path, and Code.exe started directly from a letter defined this way (by
// SYSTEM) opens. Inference until the L1 check of this code: a link to the letter works too, and the letter, defined
// by this agent (LocalSystem) in the global namespace, is seen by every session. Without a free letter (or when
// defining one fails) the link points at the share's own path as before, and the answer says why (drive_error).
// Letters are not taken back while the VM runs (a share removed leaves its letter naming nothing). A kept VM
// retains its Desktop links but loses the live drive definitions. The guest records successful definitions so an
// absent letter's old link can still be recognized on resume. A current definition always takes precedence; the
// record never defines a drive or replaces a volume. New mounts allocate from the current free letters as usual.
// An existing entry of that name is replaced only when it is one of these links (a symbolic link whose target is
// exactly a dbi- VSMB share, or a file in one, directly or through a drive letter that names such a share now);
// anything else of that name (a file, a folder, a junction, another link, a placeholder) is left alone and the
// answer is name_taken. The entry is checked and deleted through one handle, so what was checked is what is deleted.
#include <Windows.h>
#include <KnownFolders.h>
#include <shlobj.h>
#include <winioctl.h>

#include <nlohmann/json.hpp>

#include <cwchar>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dbi::agent::mount {

inline constexpr wchar_t kSharePrefix[] = L"\\\\?\\VMSMB\\VSMB-{dcc079ae-60ba-4d07-847c-3493609c0870}\\dbi-";
// The same place as the link stores it (CreateSymbolicLinkW turns \\?\ into the NT prefix \??\).
inline constexpr std::wstring_view kStoredPrefix = L"\\??\\VMSMB\\VSMB-{dcc079ae-60ba-4d07-847c-3493609c0870}\\dbi-";

inline bool valid_share_id(std::string_view id) {
    if (id.size() != 36) return false;
    for (std::size_t i = 0; i < id.size(); ++i) {
        const char c = id[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != '-') return false; }
        else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

// One path component Windows accepts: 1..limit UTF-16 units, no control characters, none of \ / : * ? " < > |,
// not "." or "..", no trailing space or dot, not a reserved device name (CON, PRN, AUX, NUL, CONIN$, CONOUT$,
// COM1-9, LPT1-9 and COM/LPT with a superscript 1, 2 or 3), with or without an extension.
inline bool valid_component(const std::wstring& name, std::size_t limit) {
    if (name.empty() || name.size() > limit || name == L"." || name == L"..") return false;
    if (name.back() == L' ' || name.back() == L'.') return false;
    for (wchar_t c : name)
        if (c < 0x20 || std::wcschr(L"\\/:*?\"<>|", c)) return false;
    std::wstring stem = name.substr(0, name.find(L'.'));
    for (auto& c : stem) c = static_cast<wchar_t>(towupper(c));
    while (!stem.empty() && stem.back() == L' ') stem.pop_back();
    for (const wchar_t* reserved : {L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$"})
        if (stem == reserved) return false;
    if (stem.size() == 4 && (stem.starts_with(L"COM") || stem.starts_with(L"LPT"))) {
        const wchar_t digit = stem[3];
        if ((digit >= L'1' && digit <= L'9') || digit == L'\u00B9' || digit == L'\u00B2' || digit == L'\u00B3') return false;
    }
    return true;
}
// The name shown on the desktop (a person reads it): up to 64 units.
inline bool valid_name(const std::wstring& name) { return valid_component(name, 64); }
// The real name of a file in the share (it is whatever the person's file is called): up to 255 units.
inline bool valid_file(const std::wstring& name) { return valid_component(name, 255); }

inline std::wstring share_path(std::string_view id) { return kSharePrefix + std::wstring(id.begin(), id.end()); }

inline std::string to_utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size > 0 ? size : 0), '\0');
    if (size > 0) WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

// The device a drive letter of ours names (DefineDosDeviceW with DDD_RAW_TARGET_PATH stores it as given).
inline std::wstring share_device(std::string_view id) { return std::wstring(kStoredPrefix) + std::wstring(id.begin(), id.end()); }

// True when the first 36 characters of `text` are a canonical share id.
inline bool id_at(std::wstring_view text) {
    if (text.size() < 36) return false;
    std::string id;
    for (wchar_t c : text.substr(0, 36)) {
        if (c > 0x7f) return false;
        id.push_back(static_cast<char>(c));
    }
    return valid_share_id(id);
}
// True when a drive letter's target is the dbi- share of a canonical id, nothing more.
inline bool our_device(std::wstring_view device) {
    if (!device.starts_with(kStoredPrefix)) return false;
    const auto rest = device.substr(kStoredPrefix.size());
    return rest.size() == 36 && id_at(rest);
}

// Drive letters, looked up and defined. Replaceable so that a test on a host never defines one there.
struct DriveTarget {
    bool defined{};       // the letter names something (a volume, a mapped drive, one of ours)
    std::wstring target;  // what it names now (the first entry of QueryDosDeviceW's list)
    DWORD error{};        // a history lookup failure is not an absent history entry
};
struct Drives {
    std::function<DriveTarget(wchar_t)> query;
    std::function<DWORD(wchar_t, const std::wstring&)> define;  // ERROR_SUCCESS or why not
    std::function<DWORD(wchar_t, const std::wstring&)> remove;  // takes back exactly that definition
    std::function<DriveTarget(wchar_t)> recorded;  // guest-owned history; only used when the live letter is absent
    std::function<DWORD(wchar_t, const std::wstring&)> remember;
};
inline constexpr wchar_t kDriveHistoryKey[] = L"SOFTWARE\\DBI\\WorkspaceRuntime\\MountDrives";
inline DriveTarget recorded_drive(wchar_t letter) {
    if (letter < L'D' || letter > L'Z') return {};
    const wchar_t name[2]{letter, L'\0'};
    wchar_t buffer[256]{};
    DWORD bytes = sizeof(buffer);
    const LSTATUS read = RegGetValueW(HKEY_LOCAL_MACHINE, kDriveHistoryKey, name, RRF_RT_REG_SZ, nullptr, buffer, &bytes);
    if (read == ERROR_FILE_NOT_FOUND || read == ERROR_PATH_NOT_FOUND) return {};
    if (read != ERROR_SUCCESS) return {false, {}, static_cast<DWORD>(read)};
    buffer[std::size(buffer) - 1] = L'\0';
    const std::wstring target(buffer);
    return our_device(target) ? DriveTarget{true, target} : DriveTarget{false, {}, ERROR_INVALID_DATA};
}
inline DWORD remember_drive(wchar_t letter, const std::wstring& target) {
    if (letter < L'D' || letter > L'Z' || !our_device(target)) return ERROR_INVALID_PARAMETER;
    HKEY key = nullptr;
    const LSTATUS opened = RegCreateKeyExW(HKEY_LOCAL_MACHINE, kDriveHistoryKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
    if (opened != ERROR_SUCCESS) return static_cast<DWORD>(opened);
    const wchar_t name[2]{letter, L'\0'};
    const LSTATUS written = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(target.c_str()),
                                          static_cast<DWORD>((target.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return static_cast<DWORD>(written);
}
inline Drives system_drives() {
    return {
        [](wchar_t letter) -> DriveTarget {
            const wchar_t device[3]{letter, L':', L'\0'};
            std::vector<wchar_t> buffer(1024);
            if (QueryDosDeviceW(device, buffer.data(), static_cast<DWORD>(buffer.size())) == 0)
                return {GetLastError() != ERROR_FILE_NOT_FOUND, {}};  // anything but "no such name" counts as taken
            buffer.back() = L'\0';
            return {true, std::wstring(buffer.data())};
        },
        [](wchar_t letter, const std::wstring& target) -> DWORD {
            const wchar_t device[3]{letter, L':', L'\0'};
            // No broadcast: the agent must not wait for the session's windows to answer WM_DEVICECHANGE.
            return DefineDosDeviceW(DDD_RAW_TARGET_PATH | DDD_NO_BROADCAST_SYSTEM, device, target.c_str()) ? ERROR_SUCCESS : GetLastError();
        },
        [](wchar_t letter, const std::wstring& target) -> DWORD {
            const wchar_t device[3]{letter, L':', L'\0'};
            return DefineDosDeviceW(DDD_REMOVE_DEFINITION | DDD_EXACT_MATCH_ON_REMOVE | DDD_RAW_TARGET_PATH | DDD_NO_BROADCAST_SYSTEM,
                                    device, target.c_str()) ? ERROR_SUCCESS : GetLastError();
        },
        recorded_drive, remember_drive};
}

// The letter for a share: the one that names it already (mounted before), else the first free one from Z: down to
// D: (A: to C: are left to the system), defined now. letter 0 when there is none, and `error` says why.
struct Drive {
    wchar_t letter{};
    bool reused{};
    const char* error{};
    DWORD win32{};
    bool win32_known = true;  // false: no Windows call failed (all letters taken)
    bool rollback_attempted{};
    DWORD rollback_win32{};
};
inline Drive drive_for(std::string_view id, const Drives& drives) {
    const auto device = share_device(id);
    wchar_t free_letter = 0;
    for (wchar_t letter = L'Z'; letter >= L'D'; --letter) {
        const auto now = drives.query(letter);
        if (now.defined && now.target == device) return {letter, true};
        if (!now.defined && !free_letter) free_letter = letter;
    }
    if (!free_letter) return {0, false, "no_free_drive_letter", 0, false};
    const DWORD error = drives.define(free_letter, device);
    if (error != ERROR_SUCCESS) return {0, false, "drive_define_failed", error};
    if (drives.remember) {
        const DWORD saved = drives.remember(free_letter, device);
        if (saved != ERROR_SUCCESS) {
            const DWORD removed = drives.remove(free_letter, device);
            return {0, false, "drive_record_failed", saved, true, true, removed};
        }
    }
    return {free_letter, false};
}

// True when a symbolic link's stored target is one of ours: the dbi- share of a canonical id, alone or followed by
// exactly one file name of it ("\<file>", what link_in makes for a file); or the same through a drive letter
// ("\??\Z:\" or "\??\Z:\<file>") that names such a share now.
inline bool our_target(std::wstring_view substitute, const Drives& drives, DWORD* history_error = nullptr) {
    if (substitute.starts_with(kStoredPrefix)) {
        const auto rest = substitute.substr(kStoredPrefix.size());
        if (!id_at(rest)) return false;
        if (rest.size() == 36) return true;
        return rest[36] == L'\\' && valid_file(std::wstring(rest.substr(37)));  // one component: no further '\'
    }
    constexpr std::wstring_view nt = L"\\??\\";
    if (!substitute.starts_with(nt) || substitute.size() < nt.size() + 3) return false;
    const wchar_t letter = substitute[nt.size()];
    if (letter < L'A' || letter > L'Z' || substitute.substr(nt.size() + 1, 2) != L":\\") return false;
    const auto file = substitute.substr(nt.size() + 3);
    if (!file.empty() && !valid_file(std::wstring(file))) return false;
    auto now = drives.query(letter);
    if (!now.defined && drives.recorded) now = drives.recorded(letter);
    if (now.error != ERROR_SUCCESS) {
        if (history_error) *history_error = now.error;
        return false;
    }
    return now.defined && our_device(now.target);
}

// The layout FSCTL_GET_REPARSE_POINT returns for a symbolic link (ntifs.h is a kernel header).
struct SymlinkReparse {
    ULONG tag;
    USHORT data_length, reserved;
    USHORT substitute_offset, substitute_length, print_offset, print_length;
    ULONG flags;
    WCHAR path[1];
};

struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle(HANDLE h) : value(h) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    explicit operator bool() const { return value != INVALID_HANDLE_VALUE; }
};

// True when the entry `handle` was opened on (opened as itself, FILE_FLAG_OPEN_REPARSE_POINT) is a symbolic link
// this agent made.
inline bool our_link(HANDLE handle, const Drives& drives, DWORD* history_error = nullptr) {
    std::vector<BYTE> buffer(MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
    DWORD got = 0;
    if (!DeviceIoControl(handle, FSCTL_GET_REPARSE_POINT, nullptr, 0, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr) ||
        got < offsetof(SymlinkReparse, path))
        return false;
    const auto* data = reinterpret_cast<const SymlinkReparse*>(buffer.data());
    if (data->tag != IO_REPARSE_TAG_SYMLINK) return false;
    if (data->flags & 1) return false;  // SYMLINK_FLAG_RELATIVE: this agent makes absolute links only
    const std::size_t begin = offsetof(SymlinkReparse, path) + data->substitute_offset;
    if (begin + data->substitute_length > got) return false;
    return our_target(std::wstring_view(reinterpret_cast<const wchar_t*>(buffer.data() + begin), data->substitute_length / sizeof(wchar_t)), drives, history_error);
}
inline bool our_link(const std::wstring& path, const Drives& drives, DWORD* history_error = nullptr) {
    Handle entry(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    return entry && our_link(entry.value, drives, history_error);
}

// Deletes the entry the handle is open on (it needs DELETE access). POSIX semantics take the name away at once
// even while another program still has the link open; a file system without them gets the classic delete.
inline bool delete_by_handle(HANDLE handle) {
    FILE_DISPOSITION_INFO_EX posix{FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS};
    if (SetFileInformationByHandle(handle, FileDispositionInfoEx, &posix, sizeof(posix))) return true;
    FILE_DISPOSITION_INFO classic{TRUE};
    return SetFileInformationByHandle(handle, FileDispositionInfo, &classic, sizeof(classic)) != FALSE;
}

// The link in `folder` (the Public Desktop in the guest; a test folder in tests), with `drives` (the system's in the
// guest; a fake in tests).
inline nlohmann::json link_in(const std::wstring& folder, std::string_view id, const std::wstring& name, const std::wstring& file,
                              const Drives& drives) {
    const std::wstring path = folder + L"\\" + name;
    nlohmann::json result{{"link", to_utf8(path)}, {"kind", file.empty() ? "folder" : "file"}};
    {
        // The entry itself, once: checked and (when ours) deleted through this handle.
        Handle entry(CreateFileW(path.c_str(), DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        const DWORD open_error = entry ? ERROR_SUCCESS : GetLastError();
        DWORD history_error = ERROR_SUCCESS;
        if (entry) {
            if (!our_link(entry.value, drives, &history_error)) {
                result["ok"] = false;
                result["error"] = history_error ? "mount_history_failed" : "name_taken";
                if (history_error) result["win32"] = history_error;
                return result;
            }
            // An earlier link of ours (this or another share): removing a link never touches its target.
            if (!delete_by_handle(entry.value)) {
                result["ok"] = false;
                result["error"] = "replace_failed";
                result["win32"] = GetLastError();
                return result;
            }
            result["replaced"] = true;
        } else if (open_error != ERROR_FILE_NOT_FOUND && open_error != ERROR_PATH_NOT_FOUND) {
            // Something of that name that cannot be opened for deleting (in use without delete sharing, or not ours
            // to open): left alone, and named for what it is.
            result["ok"] = false;
            result["error"] = our_link(path, drives, &history_error) ? "replace_failed" : "name_taken";
            if (history_error) result["error"] = "mount_history_failed";
            result["win32"] = history_error ? history_error : open_error;
            return result;
        }
    }
    // The drive letter once the name is free for the link (a refused name defines none; a letter defined for a link
    // that then fails is taken back).
    const auto drive = drive_for(id, drives);
    std::wstring target;
    if (drive.letter) {
        target = std::wstring{drive.letter, L':', L'\\'} + file;
        result["drive"] = to_utf8(std::wstring{drive.letter, L':'});
        if (drive.reused) result["drive_reused"] = true;
    } else {
        target = file.empty() ? share_path(id) : share_path(id) + L"\\" + file;
        result["drive"] = nullptr;
        result["drive_error"] = drive.error;
        result["drive_win32"] = drive.win32;
        if (!drive.win32_known) result["drive_win32_known"] = false;
        if (drive.rollback_attempted) {
            result["drive_rollback_win32"] = drive.rollback_win32;
            result["drive_definition_left"] = drive.rollback_win32 != ERROR_SUCCESS;
        }
    }
    result["target"] = to_utf8(target);
    if (!CreateSymbolicLinkW(path.c_str(), target.c_str(), file.empty() ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0)) {
        const DWORD error = GetLastError();
        result["ok"] = false;
        result["error"] = "link_failed";
        result["win32"] = error;
        if (drive.letter && !drive.reused) {
            const DWORD removed = drives.remove(drive.letter, share_device(id));
            result["drive_removed"] = removed == ERROR_SUCCESS;
            if (removed != ERROR_SUCCESS) result["drive_remove_win32"] = removed;
        }
        return result;
    }
    // Reachable: through the link (following it), the share answers.
    if (!file.empty()) {
        Handle followed(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, 0, nullptr));
        const DWORD error = followed ? ERROR_SUCCESS : GetLastError();
        result["ok"] = true;
        result["reachable"] = error == ERROR_SUCCESS;
        result["list_win32"] = error;
        return result;
    }
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((path + L"\\*").c_str(), &data);  // an empty folder still lists "." and ".."
    const DWORD error = find == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    if (find != INVALID_HANDLE_VALUE) FindClose(find);
    result["ok"] = true;
    result["reachable"] = error == ERROR_SUCCESS;
    result["list_win32"] = error;
    return result;
}

inline nlohmann::json link(std::string_view id, const std::wstring& name, const std::wstring& file = {}) {
    PWSTR raw = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(FOLDERID_PublicDesktop, 0, nullptr, &raw);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> desktop(raw, &CoTaskMemFree);  // freed on every path
    if (FAILED(hr) || !desktop) return {{"ok", false}, {"error", "public_desktop_unknown"}};
    return link_in(desktop.get(), id, name, file, system_drives());
}

}  // namespace dbi::agent::mount
