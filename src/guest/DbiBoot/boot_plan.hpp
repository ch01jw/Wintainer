#pragma once
// Pure rules of the guest payload hand-off (D-20261028-04): the layer carries only DbiBoot;
// the host attaches the agent binaries as a read-only share at start (like a Docker volume or a
// Windows Sandbox mapped folder) with a manifest naming each file and its SHA-256.
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace dbi::guest::boot {
// Guest path of the payload share the host adds under this fixed name.
inline constexpr wchar_t share_root[] = LR"(\\?\VMSMB\VSMB-{dcc079ae-60ba-4d07-847c-3493609c0870}\dbi-payload)";
inline constexpr char manifest_kind[] = "dbi.guest-payload";
inline constexpr size_t max_files = 16;
inline constexpr size_t max_manifest_bytes = 64 * 1024;
inline constexpr unsigned long long max_file_bytes = 64ull * 1024 * 1024;

struct PayloadFile {
    std::string name;    // plain file name, copied into the guest's DBI bin directory
    std::string sha256;  // lowercase hex
};

// A plain .exe/.dll name: no path, no leading dot, only [A-Za-z0-9._-], at most 64 characters.
inline bool safe_name(std::string_view name) {
    if (name.empty() || name.size() > 64 || name.front() == '.') return false;
    for (const char c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
            return false;
    const auto lower = [](std::string_view text) {
        std::string out(text);
        for (auto& c : out) c = static_cast<char>((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
        return out;
    };
    const auto value = lower(name);
    return value.size() > 4 && (value.ends_with(".exe") || value.ends_with(".dll"));
}
inline bool hex_digest(std::string_view text) {
    return text.size() == 64 && text.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}
// Parses and validates the manifest; throws std::runtime_error naming the first problem.
// WorkspaceSession.exe and WorkspaceAgent.exe must be present: DbiBoot starts the former.
inline std::vector<PayloadFile> parse_manifest(std::string_view text) {
    if (text.empty() || text.size() > max_manifest_bytes) throw std::runtime_error("manifest_size");
    const auto json = nlohmann::json::parse(text, nullptr, false);
    if (json.is_discarded() || !json.is_object()) throw std::runtime_error("manifest_json");
    if (json.value("kind", "") != manifest_kind || json.value("version", 0) != 1) throw std::runtime_error("manifest_kind");
    if (!json.contains("files") || !json.at("files").is_array()) throw std::runtime_error("manifest_files");
    const auto& files = json.at("files");
    if (files.empty() || files.size() > max_files) throw std::runtime_error("manifest_files");
    std::vector<PayloadFile> result;
    std::set<std::string> seen;
    for (const auto& file : files) {
        if (!file.is_object() || !file.contains("name") || !file.at("name").is_string() ||
            !file.contains("sha256") || !file.at("sha256").is_string())
            throw std::runtime_error("manifest_entry");
        PayloadFile entry{file.at("name").get<std::string>(), file.at("sha256").get<std::string>()};
        std::string key = entry.name;
        for (auto& c : key) c = static_cast<char>((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
        if (!safe_name(entry.name) || !hex_digest(entry.sha256) || !seen.insert(key).second)
            throw std::runtime_error("manifest_entry");
        result.push_back(std::move(entry));
    }
    if (!seen.contains("workspacesession.exe") || !seen.contains("workspaceagent.exe"))
        throw std::runtime_error("manifest_incomplete");
    return result;
}
}
