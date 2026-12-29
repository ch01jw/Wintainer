// The guest agent's share mounts (guest/WorkspaceAgent/share_mount.hpp): the display-name and file-name rules,
// the drive letter a share gets, which stored link targets count as ours, and what link_in() does with an existing
// entry of the same name (only its own links are replaced). Drive letters are a fake here (FakeDrives): this test
// never defines one on the host. Everything is made in a fresh folder under the build directory (../tmp): links
// point only at a VMSMB path or a drive letter the host does not have, or at a folder inside that test folder, and
// every entry is removed by itself on the way out (never a recursive delete over a link). link() (the Public
// Desktop, the system's drive letters) is not called here.
// Exit 77 (ctest SKIP_RETURN_CODE) when this shell cannot create symbolic links: the link checks did not run.
#include <Windows.h>
#include <winioctl.h>
#include "WorkspaceAgent/share_mount.hpp"
#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace dbi::agent::mount;
int checks = 0;
void expect(bool condition, const std::string& what) {
    ++checks;
    if (!condition) throw std::runtime_error(what);
}
constexpr char kId[] = "97c8a427-0bdc-42d0-9c31-71d0dee98d86";
// The flags link_in uses (no unprivileged create): the probe below must fail exactly where link_in would.
constexpr DWORD kDirectoryLink = SYMBOLIC_LINK_FLAG_DIRECTORY;

// A junction (mount point) at `link` to `target`, the way the share tests make one.
bool junction(const std::wstring& link, const std::wstring& target) {
    if (!CreateDirectoryW(link.c_str(), nullptr)) return false;
    const std::wstring substitute = L"\\??\\" + target, print = target;
    struct Header { DWORD tag; WORD length, reserved, sub_offset, sub_length, print_offset, print_length; };
    std::vector<unsigned char> bytes(sizeof(Header) + (substitute.size() + print.size() + 2) * sizeof(wchar_t));
    auto* header = reinterpret_cast<Header*>(bytes.data());
    *header = {IO_REPARSE_TAG_MOUNT_POINT, static_cast<WORD>(bytes.size() - 8), 0, 0, static_cast<WORD>(substitute.size() * 2),
               static_cast<WORD>((substitute.size() + 1) * 2), static_cast<WORD>(print.size() * 2)};
    auto* text = bytes.data() + sizeof(Header);
    std::memcpy(text, substitute.c_str(), (substitute.size() + 1) * 2);
    std::memcpy(text + header->print_offset, print.c_str(), (print.size() + 1) * 2);
    Handle handle(CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    DWORD written{};
    return handle && DeviceIoControl(handle.value, FSCTL_SET_REPARSE_POINT, bytes.data(), static_cast<DWORD>(bytes.size()), nullptr, 0, &written, nullptr);
}

// A symbolic link written as raw reparse data (substitute and flags exactly as given), the way a program other than
// this agent could make one.
bool raw_symlink(const std::wstring& link, const std::wstring& substitute, ULONG flags) {
    // Raw symbolic-link data needs SeCreateSymbolicLinkPrivilege enabled (CreateSymbolicLinkW enables it by itself);
    // this changes only this test process's own token.
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        TOKEN_PRIVILEGES privilege{1, {{{}, SE_PRIVILEGE_ENABLED}}};
        if (LookupPrivilegeValueW(nullptr, SE_CREATE_SYMBOLIC_LINK_NAME, &privilege.Privileges[0].Luid))
            AdjustTokenPrivileges(token, FALSE, &privilege, 0, nullptr, nullptr);
        CloseHandle(token);
    }
    if (!CreateDirectoryW(link.c_str(), nullptr)) return false;
    struct Header { DWORD tag; WORD length, reserved, sub_offset, sub_length, print_offset, print_length; ULONG flags; };
    std::vector<unsigned char> bytes(sizeof(Header) + (substitute.size() * 2 + 2) * sizeof(wchar_t));
    auto* header = reinterpret_cast<Header*>(bytes.data());
    *header = {IO_REPARSE_TAG_SYMLINK, static_cast<WORD>(bytes.size() - 8), 0, 0, static_cast<WORD>(substitute.size() * 2),
               static_cast<WORD>((substitute.size() + 1) * 2), static_cast<WORD>(substitute.size() * 2), flags};
    auto* text = bytes.data() + sizeof(Header);
    std::memcpy(text, substitute.c_str(), (substitute.size() + 1) * 2);
    std::memcpy(text + header->print_offset, substitute.c_str(), (substitute.size() + 1) * 2);
    Handle handle(CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    DWORD written{};
    return handle && DeviceIoControl(handle.value, FSCTL_SET_REPARSE_POINT, bytes.data(), static_cast<DWORD>(bytes.size()), nullptr, 0, &written, nullptr);
}

// Drive letters as a map (letter -> target); define() and remove() record each call, and define() may be told to fail.
struct FakeDrives {
    std::map<wchar_t, std::wstring> letters;
    std::map<wchar_t, std::wstring> history;
    std::vector<std::pair<wchar_t, std::wstring>> defined, removed;
    DWORD fail = ERROR_SUCCESS;
    DWORD history_error = ERROR_SUCCESS, remember_error = ERROR_SUCCESS, remove_error = ERROR_SUCCESS;
    Drives drives() {
        return {[this](wchar_t letter) -> DriveTarget {
                    const auto found = letters.find(letter);
                    return found == letters.end() ? DriveTarget{} : DriveTarget{true, found->second};
                },
                [this](wchar_t letter, const std::wstring& target) -> DWORD {
                    defined.emplace_back(letter, target);
                    if (fail != ERROR_SUCCESS) return fail;
                    letters[letter] = target;
                    return ERROR_SUCCESS;
                },
                [this](wchar_t letter, const std::wstring& target) -> DWORD {
                    removed.emplace_back(letter, target);
                    if (remove_error != ERROR_SUCCESS) return remove_error;
                    const auto found = letters.find(letter);
                    if (found == letters.end() || found->second != target) return ERROR_FILE_NOT_FOUND;
                    letters.erase(found);
                    return ERROR_SUCCESS;
                },
                [this](wchar_t letter) -> DriveTarget {
                    if (history_error != ERROR_SUCCESS) return {false, {}, history_error};
                    const auto found = history.find(letter);
                    return found == history.end() ? DriveTarget{} : DriveTarget{true, found->second};
                },
                [this](wchar_t letter, const std::wstring& target) -> DWORD {
                    if (remember_error != ERROR_SUCCESS) return remember_error;
                    history[letter] = target;
                    return ERROR_SUCCESS;
                }};
    }
    // Every letter D:..Z: taken by a volume except `spare`.
    void all_taken_but(wchar_t spare) {
        for (wchar_t letter = L'D'; letter <= L'Z'; ++letter)
            if (letter != spare) letters[letter] = L"\\Device\\HarddiskVolume" + std::to_wstring(letter - L'A');
    }
};

// Removes each entry by itself (a link or junction as itself, never what it points to), deepest first.
struct Cleanup {
    std::vector<std::wstring> directories, files;
    ~Cleanup() {
        for (const auto& f : files) DeleteFileW(f.c_str());
        for (auto it = directories.rbegin(); it != directories.rend(); ++it) RemoveDirectoryW(it->c_str());
    }
};
}

int main() {
    try {
        expect(valid_share_id(kId), "canonical share id");
        expect(!valid_share_id("97C8A427-0BDC-42D0-9C31-71D0DEE98D86"), "upper case refused");
        expect(!valid_share_id("{97c8a427-0bdc-42d0-9c31-71d0dee98d86}") && !valid_share_id("../x") && !valid_share_id(""), "braced, path or empty refused");
        expect(!valid_share_id("97c8a427-0bdc-42d0-9c31-71d0dee98d8g") && !valid_share_id("97c8a4270-bdc-42d0-9c31-71d0dee98d86"), "wrong digit or dash refused");

        expect(valid_name(L"data") && valid_name(L"\xBCF4\xACE0\xC11C.pdf") && valid_name(L"a b (2).txt"), "ordinary names");
        expect(!valid_name(L"") && !valid_name(L".") && !valid_name(L".."), "empty and dot names refused");
        for (const wchar_t* bad : {L"a/b", L"a\\b", L"a:b", L"a*b", L"a?b", L"a\"b", L"a<b", L"a>b", L"a|b", L"tab\tname"})
            expect(!valid_name(bad), "separator or control character refused");
        for (const wchar_t* reserved : {L"CON", L"con.txt", L"PRN", L"AUX", L"NUL", L"COM1", L"LPT9.log", L"nul .txt", L"CONIN$", L"conout$.txt",
                                        L"COM\u00B9", L"lpt\u00B2.txt", L"COM\u00B3"})
            expect(!valid_name(reserved), "reserved device name refused");
        expect(valid_name(L"COM10") && valid_name(L"CONSOLE") && valid_name(L"COM0") && valid_name(L"COM\u2074"), "names that only begin like a device are fine");
        expect(!valid_name(L"name.") && !valid_name(L"name "), "trailing dot or space refused");
        expect(valid_name(std::wstring(64, L'a')) && !valid_name(std::wstring(65, L'a')), "display names up to 64 units");
        expect(valid_file(std::wstring(255, L'a')) && !valid_file(std::wstring(256, L'a')), "file names up to 255 units");
        expect(valid_file(std::wstring(100, L'a') + L".pdf"), "a long real file name is a valid file");
        expect(!valid_file(L"a/b.txt") && !valid_file(L"..") && !valid_file(L"CON.txt"), "file names follow the same character rules");
        expect(share_path(kId) == L"\\\\?\\VMSMB\\VSMB-{dcc079ae-60ba-4d07-847c-3493609c0870}\\dbi-97c8a427-0bdc-42d0-9c31-71d0dee98d86",
               "the target is built from the share id only");

        const std::wstring device = share_device(kId);
        expect(device == L"\\??\\VMSMB\\VSMB-{dcc079ae-60ba-4d07-847c-3493609c0870}\\dbi-97c8a427-0bdc-42d0-9c31-71d0dee98d86",
               "a drive letter names the share's NT path, built from the id only");
        expect(our_device(device) && !our_device(device + L"\\x") && !our_device(device.substr(0, device.size() - 1)) &&
                   !our_device(std::wstring(kStoredPrefix) + L"97C8A427-0BDC-42D0-9C31-71D0DEE98D86") && !our_device(L"\\Device\\HarddiskVolume3"),
               "only a dbi- share of a canonical id, nothing after it, is our device");

        // drive_for: Z: downward; the same share keeps its letter; another share gets the next one.
        {
            FakeDrives fake;
            fake.letters[L'C'] = L"\\Device\\HarddiskVolume3";
            const auto first = drive_for(kId, fake.drives());
            expect(first.letter == L'Z' && !first.reused && !first.error && fake.defined.size() == 1 && fake.defined[0].second == device,
                   "the first share gets Z:, defined as its NT path");
            const auto again = drive_for(kId, fake.drives());
            expect(again.letter == L'Z' && again.reused && fake.defined.size() == 1, "the same share again reuses Z: without defining");
            const auto other = drive_for("0f2b6c1e-1111-4222-8333-944455556666", fake.drives());
            expect(other.letter == L'Y' && !other.reused && fake.defined.size() == 2, "another share gets Y:");
        }
        {
            FakeDrives fake;
            fake.letters[L'Z'] = L"\\Device\\HarddiskVolume9";       // a volume
            fake.letters[L'Y'] = std::wstring(kStoredPrefix) + L"0f2b6c1e-1111-4222-8333-944455556666";  // another share
            const auto got = drive_for(kId, fake.drives());
            expect(got.letter == L'X' && fake.defined.size() == 1 && fake.defined[0].first == L'X', "taken letters are skipped");
        }
        {
            FakeDrives fake;
            fake.all_taken_but(L'\0');
            const auto none = drive_for(kId, fake.drives());
            expect(!none.letter && std::string(none.error) == "no_free_drive_letter" && fake.defined.empty(), "no free letter: none is defined");
            FakeDrives failing;
            failing.fail = ERROR_ACCESS_DENIED;
            const auto refused = drive_for(kId, failing.drives());
            expect(!refused.letter && std::string(refused.error) == "drive_define_failed" && refused.win32 == ERROR_ACCESS_DENIED,
                   "a refused definition is named with its error");
            expect(!none.win32_known && refused.win32_known, "only a real Windows failure carries a known code");
        }
        {
            // Z: free but Y: already this share: Y: again, nothing defined.
            FakeDrives fake;
            fake.letters[L'Y'] = device;
            const auto got = drive_for(kId, fake.drives());
            expect(got.letter == L'Y' && got.reused && fake.defined.empty(), "the share's letter is found below a free one");
        }
        for (DWORD rollback_error : {static_cast<DWORD>(ERROR_SUCCESS), static_cast<DWORD>(ERROR_ACCESS_DENIED)}) {
            FakeDrives failed_record;
            failed_record.remember_error = ERROR_WRITE_FAULT;
            failed_record.remove_error = rollback_error;
            const auto got = drive_for(kId, failed_record.drives());
            expect(!got.letter && std::string(got.error) == "drive_record_failed" && got.win32 == ERROR_WRITE_FAULT &&
                       got.rollback_attempted && got.rollback_win32 == rollback_error && failed_record.removed.size() == 1 &&
                       failed_record.letters.empty() == (rollback_error == ERROR_SUCCESS),
                   "a history write failure retains its original error and the definition rollback outcome");
        }
        {
            // The system's letters on this host, read only (QueryDosDeviceW): the system drive names a device, and
            // a letter GetLogicalDrives does not list names nothing.
            const auto system = system_drives();
            wchar_t windows[MAX_PATH]{};
            GetSystemWindowsDirectoryW(windows, MAX_PATH);
            const auto home = system.query(static_cast<wchar_t>(towupper(windows[0])));
            expect(home.defined && home.target.starts_with(L"\\Device\\"), "the system drive names a device on this host");
            const DWORD listed = GetLogicalDrives();
            for (wchar_t letter = L'Z'; letter >= L'D'; --letter) {
                if (listed & (1u << (letter - L'A'))) continue;
                expect(!system.query(letter).defined, "a letter this host does not list names nothing");
                break;
            }
        }

        // Which stored targets are ours: the share of a canonical id exactly, then the end or one more path; or the
        // same through a drive letter that names such a share now.
        FakeDrives names;
        names.letters[L'Z'] = device;
        names.letters[L'C'] = L"\\Device\\HarddiskVolume3";
        names.letters[L'W'] = device + L"\\sub";  // not exactly a share
        const auto ours = [&](const std::wstring& target) { return our_target(target, names.drives()); };
        const std::wstring stored = std::wstring(kStoredPrefix) + L"97c8a427-0bdc-42d0-9c31-71d0dee98d86";
        expect(ours(stored) && ours(stored + L"\\note.txt"), "a share link and a file link in it are ours");
        expect(!ours(stored + L"x") && !ours(stored.substr(0, stored.size() - 1)), "a longer or shorter id is not ours");
        expect(!ours(L"\\??\\C:\\x\\VMSMB\\VSMB-{dcc079ae-60ba-4d07-847c-3493609c0870}\\dbi-97c8a427-0bdc-42d0-9c31-71d0dee98d86"),
               "the share path inside another path is not ours");
        expect(!ours(std::wstring(kStoredPrefix) + L"97C8A427-0BDC-42D0-9C31-71D0DEE98D86"), "a non-canonical id is not ours");
        expect(!ours(L"\\??\\C:\\Windows") && !ours(L"\\??\\C:\\"), "another target is not ours");
        expect(!ours(stored + L"\\..\\dbi-x") && !ours(stored + L"\\a\\b.txt") && !ours(stored + L"\\") &&
                   !ours(stored + L"\\CON"), "only one valid file name may follow the share");
        expect(ours(L"\\??\\Z:\\") && ours(L"\\??\\Z:\\note.txt"), "a link to our letter, or to one file there, is ours");
        expect(!ours(L"\\??\\Z:") && !ours(L"\\??\\Z:\\a\\b.txt") && !ours(L"\\??\\Z:\\..") && !ours(L"\\??\\z:\\") && !ours(L"\\??\\Z:\\CON"),
               "on a letter too: the root or one valid file name only");
        expect(!ours(L"\\??\\Q:\\") && !ours(L"\\??\\W:\\"), "a letter naming nothing, or not exactly a share, is not ours");
        expect(!ours(L"Z:\\") && !ours(L"\\\\?\\Z:\\"), "only the stored NT form counts");

        // Links: a fresh folder under the build directory.
        wchar_t module[MAX_PATH]{};
        GetModuleFileNameW(nullptr, module, MAX_PATH);
        const auto base = std::filesystem::path(module).parent_path() / L"test-output";
        std::filesystem::create_directories(base);
        const std::wstring folder = (base / (L"mount-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()))).wstring();
        if (!CreateDirectoryW(folder.c_str(), nullptr)) throw std::runtime_error("the fresh test folder could not be made");
        Cleanup cleanup;
        cleanup.directories.push_back(folder);
        const std::wstring target = folder + L"\\target", plain = folder + L"\\plain", taken = folder + L"\\taken.txt";
        CreateDirectoryW(target.c_str(), nullptr);
        cleanup.directories.push_back(target);
        CreateDirectoryW(plain.c_str(), nullptr);
        cleanup.directories.push_back(plain);
        { Handle f(CreateFileW(taken.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)); }
        cleanup.files.push_back(taken);
        const std::wstring probe = folder + L"\\probe";
        if (!CreateSymbolicLinkW(probe.c_str(), target.c_str(), kDirectoryLink)) {
            std::cout << "symbolic links cannot be created in this shell (error " << GetLastError() << "): " << checks
                      << " rule checks passed, the link checks were skipped\n";
            return 77;
        }
        RemoveDirectoryW(probe.c_str());

        const std::wstring foreign = folder + L"\\foreign", junction_path = folder + L"\\junction";
        expect(CreateSymbolicLinkW(foreign.c_str(), target.c_str(), kDirectoryLink) != FALSE, "a foreign link was made");
        cleanup.directories.push_back(foreign);
        const bool junction_made = junction(junction_path, target);
        if (junction_made) cleanup.directories.push_back(junction_path);
        expect(junction_made, "a junction was made");

        // The fake's only free letter is one this host does not have (read-only GetLogicalDrives), so a link to it
        // leads nowhere here, like the VMSMB share.
        const DWORD host_letters = GetLogicalDrives();
        wchar_t spare = 0;
        for (wchar_t letter = L'Z'; letter >= L'D' && !spare; --letter)
            if (!(host_letters & (1u << (letter - L'A')))) spare = letter;
        if (!spare) throw std::runtime_error("every drive letter D: to Z: is in use on this host");
        const std::string spare_drive{static_cast<char>(spare), ':'};
        FakeDrives fake;
        fake.all_taken_but(spare);
        const auto drives = fake.drives();

        // link_in: a new name makes our link (to the share's letter); the same name again replaces it; anything else
        // is left alone.
        auto made = link_in(folder, kId, L"data", {}, drives);
        cleanup.directories.push_back(folder + L"\\data");
        expect(made.value("ok", false) && !made.contains("replaced") && made.value("kind", "") == "folder", "a new name makes a folder link: " + made.dump());
        expect(made.value("drive", "") == spare_drive && made.value("target", "") == spare_drive + "\\" && !made.contains("drive_reused") &&
                   fake.defined.size() == 1 && fake.defined[0] == std::pair{spare, device},
               "the folder link points at the share's new drive letter: " + made.dump());
        expect(made.value("reachable", true) == false, "the share's letter is not reachable on a host (the link is only made)");
        expect(our_link(folder + L"\\data", drives), "the folder link made is ours");
        auto again = link_in(folder, kId, L"data", {}, drives);
        expect(again.value("ok", false) && again.value("replaced", false) && again.value("drive_reused", false) && fake.defined.size() == 1,
               "the same name again replaces our own link and keeps the letter: " + again.dump());
        auto file_link = link_in(folder, kId, L"note.txt", L"note.txt", drives);
        cleanup.files.push_back(folder + L"\\note.txt");
        expect(file_link.value("ok", false) && file_link.value("kind", "") == "file" && file_link.value("target", "") == spare_drive + "\\note.txt" &&
                   our_link(folder + L"\\note.txt", drives), "a file link is made on the letter and ours: " + file_link.dump());
        auto over_file = link_in(folder, kId, L"note.txt", {}, drives);  // our file link replaced by a folder link of the same name
        cleanup.directories.push_back(folder + L"\\note.txt");
        expect(over_file.value("ok", false) && over_file.value("replaced", false), "our file link can be replaced: " + over_file.dump());
        for (const auto& [name, what] : {std::pair{L"taken.txt", "a real file"}, std::pair{L"plain", "a real folder"},
                                         std::pair{L"foreign", "another link"}, std::pair{L"junction", "a junction"}}) {
            const auto before = fake.defined.size();
            const auto refused = link_in(folder, kId, name, {}, drives);
            expect(!refused.value("ok", true) && refused.value("error", "") == "name_taken" && fake.defined.size() == before,
                   std::string(what) + " of that name is left alone (no letter defined for it): " + refused.dump());
        }
        expect(GetFileAttributesW(taken.c_str()) != INVALID_FILE_ATTRIBUTES && GetFileAttributesW(plain.c_str()) != INVALID_FILE_ATTRIBUTES &&
                   !our_link(foreign, drives) && !our_link(junction_path, drives), "the entries left alone are still there and not ours");
        expect(!our_link(folder + L"\\missing", drives), "a missing entry is not ours");
        {
            // Our link held open by another program without delete sharing: left as it is, named replace_failed.
            Handle holder(CreateFileW((folder + L"\\data").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
            expect(static_cast<bool>(holder), "our link can be held open");
            const auto held = link_in(folder, kId, L"data", {}, drives);
            expect(!held.value("ok", true) && held.value("error", "") == "replace_failed" && held.value("win32", 0) == ERROR_SHARING_VIOLATION,
                   "a link in use is not replaced: " + held.dump());
        }
        expect(our_link(folder + L"\\data", drives), "the link in use is still there afterwards");
        {
            // The guest kept its desktop and mount history, but reboot discarded the DOS device definitions.
            FakeDrives resumed;
            resumed.all_taken_but(spare);
            resumed.history = fake.history;
            expect(our_link(folder + L"\\data", resumed.drives()), "a recorded mount is recognized after its drive definition is lost");
            const auto restored = link_in(folder, "0f2b6c1e-1111-4222-8333-944455556666", L"data", {}, resumed.drives());
            expect(restored.value("ok", false) && restored.value("replaced", false) && restored.value("drive", "") == spare_drive &&
                       resumed.defined.size() == 1 && resumed.history.at(spare) == share_device("0f2b6c1e-1111-4222-8333-944455556666"),
                   "resume replaces the owned link and reuses the free letter for the new share: " + restored.dump());
            resumed.letters[spare] = L"\\Device\\HarddiskVolume42";
            expect(!our_link(folder + L"\\data", resumed.drives()), "a current volume takes precedence over an old mount record");
            const auto preserved = link_in(folder, kId, L"data", {}, resumed.drives());
            expect(preserved.value("error", "") == "name_taken" && resumed.defined.size() == 1,
                   "a redefined letter is left alone even when mount history exists");
            resumed.letters.erase(spare);
            resumed.history[spare] = L"\\Device\\HarddiskVolume42";
            expect(!our_link(folder + L"\\data", resumed.drives()), "history that is not a canonical Wintainer share is ignored");
            resumed.history_error = ERROR_ACCESS_DENIED;
            const auto unreadable = link_in(folder, kId, L"data", {}, resumed.drives());
            expect(unreadable.value("error", "") == "mount_history_failed" && unreadable.value("win32", 0) == ERROR_ACCESS_DENIED &&
                       resumed.defined.size() == 1 && !unreadable.contains("replaced"),
                   "unreadable history is reported with its Windows error without replacing the link");
        }
        {
            // The letter no longer names the share (the VM restarted, or someone redefined it): the link is not
            // ours any more, and the name is left alone.
            FakeDrives gone;
            gone.all_taken_but(spare);
            expect(!our_link(folder + L"\\data", gone.drives()), "a link to a letter that names nothing now is not ours");
            const auto kept = link_in(folder, kId, L"data", {}, gone.drives());
            expect(!kept.value("ok", true) && kept.value("error", "") == "name_taken" && gone.defined.empty(), "such a link is left alone: " + kept.dump());
        }
        {
            // No free letter: the link points at the share's own path, as before letters; it is still ours.
            FakeDrives full;
            full.all_taken_but(L'\0');
            const auto plain_link = link_in(folder, kId, L"raw", {}, full.drives());
            cleanup.directories.push_back(folder + L"\\raw");
            expect(plain_link.value("ok", false) && plain_link.at("drive").is_null() && plain_link.value("drive_error", "") == "no_free_drive_letter" &&
                       plain_link.value("drive_win32_known", true) == false &&
                       plain_link.value("target", "") == "\\\\?\\VMSMB\\VSMB-{dcc079ae-60ba-4d07-847c-3493609c0870}\\dbi-97c8a427-0bdc-42d0-9c31-71d0dee98d86",
                   "without a free letter the link points at the share's path: " + plain_link.dump());
            expect(our_link(folder + L"\\raw", full.drives()), "that link is ours too");
            const auto lettered = link_in(folder, kId, L"raw", {}, drives);
            expect(lettered.value("ok", false) && lettered.value("replaced", false) && lettered.value("drive", "") == spare_drive,
                   "it is replaced by a lettered link once a letter is free: " + lettered.dump());
        }
        {
            // Defining the letter fails: the link points at the share's path, and says why.
            FakeDrives failing;
            failing.fail = ERROR_ACCESS_DENIED;
            const auto fallback = link_in(folder, kId, L"fallback", {}, failing.drives());
            cleanup.directories.push_back(folder + L"\\fallback");
            expect(fallback.value("ok", false) && fallback.at("drive").is_null() && fallback.value("drive_error", "") == "drive_define_failed" &&
                       fallback.value("drive_win32", 0) == ERROR_ACCESS_DENIED && !fallback.contains("drive_win32_known") &&
                       fallback.value("target", "").starts_with("\\\\?\\VMSMB\\"),
                   "a refused letter leaves a link to the share's path: " + fallback.dump());
        }
        {
            // A link to a letter that names another dbi- share now is ours as well (any dbi- share, like the
            // share-path links): it is replaced, and this share gets a letter of its own.
            const wchar_t own = spare == L'D' ? L'E' : L'D';  // the one free letter in this fake
            FakeDrives other;
            other.all_taken_but(L'\0');
            other.letters.erase(own);
            other.letters[spare] = std::wstring(kStoredPrefix) + L"0f2b6c1e-1111-4222-8333-944455556666";
            expect(our_link(folder + L"\\data", other.drives()), "a link to a letter naming another share is ours");
            const auto crossed = link_in(folder, kId, L"data", {}, other.drives());
            expect(crossed.value("ok", false) && crossed.value("replaced", false) && crossed.value("drive", "") == std::string{static_cast<char>(own), ':'} &&
                       other.defined.size() == 1 && other.defined[0] == std::pair{own, device},
                   "it is replaced by a link to this share's own letter: " + crossed.dump());
            // Back on the spare letter for the checks below (the main fake briefly names `own` as this share too).
            const auto kept_volume = fake.letters[own];
            fake.letters[own] = device;
            const auto back = link_in(folder, kId, L"data", {}, drives);
            fake.letters[own] = kept_volume;
            expect(back.value("ok", false) && back.value("drive", "") == spare_drive && back.value("drive_reused", false),
                   "and back on the spare letter: " + back.dump());
        }
        {
            // A relative link whose text reads like ours is not ours (this agent makes absolute links only).
            const std::wstring relative = folder + L"\\relative";
            const bool made_relative = raw_symlink(relative, std::wstring(L"\\??\\") + spare + L":\\", 1);
            const DWORD relative_error = made_relative ? ERROR_SUCCESS : GetLastError();
            if (GetFileAttributesW(relative.c_str()) != INVALID_FILE_ATTRIBUTES) cleanup.directories.push_back(relative);
            expect(made_relative, "a relative link was made (error " + std::to_string(relative_error) + ")");
            expect(!our_link(relative, drives), "a relative link is not ours even with our letter as its text");
            const std::wstring absolute = folder + L"\\absolute";
            const bool made_absolute = raw_symlink(absolute, std::wstring(L"\\??\\") + spare + L":\\", 0);
            if (GetFileAttributesW(absolute.c_str()) != INVALID_FILE_ATTRIBUTES) cleanup.directories.push_back(absolute);
            expect(made_absolute && our_link(absolute, drives), "the same text as an absolute link is ours (the check is the flag)");
        }
        {
            // The link cannot be made (its folder is missing): a letter defined for it is taken back.
            FakeDrives fresh;
            fresh.all_taken_but(spare);
            const auto failed = link_in(folder + L"\\no-such-folder", kId, L"x", {}, fresh.drives());
            expect(!failed.value("ok", true) && failed.value("error", "") == "link_failed" && failed.value("drive_removed", false) &&
                       fresh.defined.size() == 1 && fresh.removed.size() == 1 && fresh.removed[0] == std::pair{spare, device} &&
                       !fresh.letters.contains(spare),
                   "a failed link takes its new letter back: " + failed.dump());
            const auto again_failed = link_in(folder + L"\\no-such-folder", kId, L"x", {}, drives);
            expect(!again_failed.value("ok", true) && again_failed.value("error", "") == "link_failed" && !again_failed.contains("drive_removed") &&
                       fake.letters.contains(spare), "a letter the share had before is kept: " + again_failed.dump());
        }
        std::cout << "share mount checks passed: " << checks << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED after " << checks << " checks: " << error.what() << "\n";
        return 1;
    }
}
