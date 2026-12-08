#include "runtime/guest_payload.hpp"
#include "runtime/workspace.hpp"
#include <sddl.h>
#include <algorithm>
#include <fstream>

namespace dbi::workspace {
namespace {
// The Hyper-V "Virtual Machines" group (NT VIRTUAL MACHINE\Virtual Machines): every VM worker
// account is a member. Read/execute only; the payload is not secret, only its integrity matters.
constexpr wchar_t kVmGroup[] = L"S-1-5-83-0";
struct LocalMemory {
    void* p{};
    ~LocalMemory() { if (p) LocalFree(p); }
};

std::string read_bytes(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw Error("payload_unreadable", "Cannot read " + path_utf8(path.filename()));
    return std::string(std::istreambuf_iterator<char>(stream), {});
}
void write_bytes(const fs::path& path, const std::string& text) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream || !stream.write(text.data(), static_cast<std::streamsize>(text.size())) || !stream.flush())
        throw Error("payload_stage_failed", "Cannot write " + path_utf8(path.filename()));
}
// The staged directory matches the manifest exactly: same manifest bytes, every file's digest.
bool staged_matches(const fs::path& directory, const Json& manifest) {
    const auto attributes = GetFileAttributesW(directory.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return false;
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw Error("unsafe_payload_cache", "A staged payload must be an ordinary directory");
    if (read_bytes(directory / L"manifest.json") != manifest.at("text").get<std::string>())
        return false;
    for (const auto& file : manifest.at("files"))
        if (file_identity(directory / wide(file.at("name").get<std::string>())).value("sha256", std::string()) !=
            file.at("sha256").get<std::string>())
            return false;
    return true;
}
}

std::vector<std::wstring> payload_names(const fs::path& tools) {
    std::vector<std::wstring> names(payload_files.begin(), payload_files.end());
    bool display = true;
    for (const auto* name : display_payload_files) {
        std::error_code error;
        const bool present = fs::is_regular_file(tools / name, error);
        // Absent is a build without the WDK; unreadable is a problem to report, not a silent "no display".
        if (error && error != std::errc::no_such_file_or_directory)
            throw Error("payload_unreadable", "Could not check " + utf8(name) + ": " + error.message());
        display = display && present;
    }
    if (display) names.insert(names.end(), display_payload_files.begin(), display_payload_files.end());
    return names;
}

Json payload_manifest(const fs::path& tools) {
    Json files = Json::array();
    for (const auto& name : payload_names(tools)) {
        const auto identity = file_identity(tools / name);
        if (!identity.contains("sha256")) throw Error("payload_missing", "Agent payload file is missing: " + utf8(name));
        files.push_back({{"name", utf8(name)}, {"sha256", identity.at("sha256")}});
    }
    std::sort(files.begin(), files.end(), [](const Json& a, const Json& b) { return a.at("name") < b.at("name"); });
    const auto text = Json{{"kind", "dbi.guest-payload"}, {"version", 1}, {"files", files}}.dump();
    return {{"text", text}, {"sha256", sha256(text)}, {"files", files}};
}

Json stage_payload(const fs::path& root, const fs::path& tools, const std::string& owner_sid) {
    if (owner_sid.empty()) throw Error("identity_failed", "The payload owner is unknown");
    const auto manifest = payload_manifest(tools);
    const auto digest = manifest.at("sha256").get<std::string>();
    const auto base = root / L"payload";
    const auto directory = base / wide(digest);
    if (!staged_matches(directory, manifest)) {
        if (fs::exists(directory)) throw Error("payload_cache_mismatch", "A staged payload no longer matches its manifest");
        LocalMemory sd;
        const auto sddl = L"D:P(A;OICI;FA;;;" + wide(owner_sid) + L")(A;OICI;FA;;;SY)(A;OICI;0x1200a9;;;" + kVmGroup + L")";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                reinterpret_cast<PSECURITY_DESCRIPTOR*>(&sd.p), nullptr))
            throw Error("payload_stage_failed", "Could not build the payload ACL");
        SECURITY_ATTRIBUTES sa{sizeof(sa), sd.p, FALSE};
        if (!CreateDirectoryW(base.c_str(), &sa) && GetLastError() != ERROR_ALREADY_EXISTS)
            throw Error("payload_stage_failed", "Could not create the payload directory: " + hex_code(GetLastError()));
        // Built under a unique name, then renamed into place, so a reader never sees half a payload.
        const auto staging = base / (wide(digest) + L"." + wide(new_id()) + L".staging");
        if (!CreateDirectoryW(staging.c_str(), &sa))
            throw Error("payload_stage_failed", "Could not create the payload staging directory: " + hex_code(GetLastError()));
        struct Cleanup { fs::path path; ~Cleanup() { std::error_code ignored; fs::remove_all(path, ignored); } } cleanup{staging};
        for (const auto& file : manifest.at("files")) {
            const auto name = wide(file.at("name").get<std::string>());
            if (!CopyFileW((tools / name).c_str(), (staging / name).c_str(), TRUE))
                throw Error("payload_stage_failed", "Could not copy " + utf8(name) + ": " + hex_code(GetLastError()));
        }
        write_bytes(staging / L"manifest.json", manifest.at("text").get<std::string>());
        if (!staged_matches(staging, manifest)) throw Error("payload_stage_failed", "Staged payload changed while it was copied");
        // Two starts of this broker can stage the same digest at once; the second rename fails
        // and finds the first one's identical directory.
        if (!MoveFileExW(staging.c_str(), directory.c_str(), MOVEFILE_WRITE_THROUGH)) {
            const DWORD error = GetLastError();
            if (!staged_matches(directory, manifest))
                throw Error("payload_stage_failed", "Could not publish the staged payload: " + hex_code(error));
        }
    }
    return {{"directory", path_utf8(directory)}, {"sha256", digest}};
}

Json payload_share_modification(const fs::path& directory, bool add) {
    Json settings{{"Name", payload_share_name}};
    if (add) {
        settings["Path"] = path_utf8(directory);
        settings["Options"] = {{"ReadOnly", true}, {"NoDirectmap", true}};
    }
    return {{"ResourcePath", "VirtualMachine/Devices/VirtualSmb/Shares"},
            {"RequestType", add ? "Add" : "Remove"}, {"Settings", settings}};
}
}
