#include "runtime/sandbox_presence.hpp"
#include "runtime/hcs_runtime.hpp"
#include <windows.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cctype>
#include <map>
#include <set>

namespace dbi::runtime {
namespace {
// The read-only query's wait, as the host inspector's (15 s): a launcher check should not stall for the
// lifecycle wait.
constexpr unsigned long kQueryTimeoutMs = 15000;

bool same_text(const std::string& a, const char* b) {
    const std::string other(b);
    return a.size() == other.size() && std::equal(a.begin(), a.end(), other.begin(), [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
    });
}
bool starts_with_text(const std::string& value, const char* prefix) {
    const std::string start(prefix);
    return value.size() >= start.size() && same_text(value.substr(0, start.size()), prefix);
}
std::string text_field(const Json& row, const char* name) {
    return row.contains(name) && row.at(name).is_string() ? row.at(name).get<std::string>() : std::string();
}
std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}
// The Sandbox process names running now, in kSandboxProcessNames order, each once.
Json sandbox_processes() {
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snapshot) throw Error("process_query_failed", "Cannot list processes: " + hex_code(GetLastError()));
    std::array<bool, kSandboxProcessNames.size()> seen{};
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    BOOL more = Process32FirstW(snapshot.get(), &entry);
    for (; more; more = Process32NextW(snapshot.get(), &entry))
        for (size_t i = 0; i < kSandboxProcessNames.size(); ++i)
            if (_wcsicmp(entry.szExeFile, kSandboxProcessNames[i]) == 0) seen[i] = true;
    if (GetLastError() != ERROR_NO_MORE_FILES) throw Error("process_query_failed", "Process list ended early: " + hex_code(GetLastError()));
    Json found = Json::array();
    for (size_t i = 0; i < kSandboxProcessNames.size(); ++i)
        if (seen[i]) found.push_back(utf8(kSandboxProcessNames[i]));
    return found;
}
}

Json classify_sandbox_systems(const Json& systems) {
    Json rows = Json::array();
    if (!systems.is_array()) return rows;
    // Who owns each listed system, so a clone says whose template it came from (the user's Sandbox VM came
    // from a CmService template, research/raw/2026-09-24-dbi-p1-212909).
    std::map<std::string, std::string> owners;
    for (const auto& row : systems)
        if (row.is_object()) owners[lower(text_field(row, "Id"))] = text_field(row, "Owner");
    for (const auto& row : systems) {
        if (!row.is_object()) continue;
        const auto owner = text_field(row, "Owner"), state = text_field(row, "State"), from_template = text_field(row, "RuntimeTemplateId");
        if (same_text(state, "SavedAsTemplate") || starts_with_text(owner, "dbi-workspace-")) continue;
        // By owner: the Sandbox app's VM, or CmService's own. Otherwise a VM restored from a saved template that
        // is not this product's is counted as the user's Sandbox whatever its owner is called (host-safety review
        // 2026-11-03: an update could rename the owner together with the processes; Hyper-V and WSL VMs carry
        // no RuntimeTemplateId, observed on L0 in research/raw/2026-09-24-dbi-p1-212909).
        const char* kind = nullptr;
        const char* basis = "owner";
        if (same_text(owner, "WindowsSandbox")) kind = "user_sandbox";
        else if (same_text(owner, "CmService")) kind = "platform_busy";
        else if (!from_template.empty()) { kind = "user_sandbox"; basis = "template_clone"; }
        if (!kind) continue;
        const auto template_entry = from_template.empty() ? owners.end() : owners.find(lower(from_template));
        rows.push_back({{"id", lower(text_field(row, "Id"))}, {"owner", owner}, {"state", state},
                        {"runtime_template_id", lower(from_template)}, {"kind", kind}, {"basis", basis},
                        {"template_owner", template_entry == owners.end() ? std::string() : template_entry->second}});
    }
    std::sort(rows.begin(), rows.end(), [](const Json& a, const Json& b) { return a.at("id") < b.at("id"); });
    return rows;
}

Json unrecognized_owners(const Json& systems) {
    std::set<std::string> owners;
    if (systems.is_array())
        for (const auto& row : systems) {
            if (!row.is_object()) continue;
            const auto owner = text_field(row, "Owner");
            if (owner.empty()) continue;
            bool known = starts_with_text(owner, "dbi-workspace-");
            for (const auto* name : {"WindowsSandbox", "CmService", "VMMS", "WSL"}) known = known || same_text(owner, name);
            if (!known) owners.insert(owner);
        }
    Json list = Json::array();
    for (const auto& owner : owners) list.push_back(owner);
    return list;
}

Json sandbox_presence() {
    Json result{{"kind", "dbi.sandbox-status"}, {"schema_version", 1}, {"read_only", true}, {"checked_at", utc_now()},
                {"processes", sandbox_processes()}, {"systems", Json::array()}, {"other_owners", Json::array()},
                {"hcs", {{"status", "unavailable"}, {"hresult", nullptr}}}};
    try {
        Hcs hcs;
        Json systems;
        const auto hr = hcs.enumerate(systems, kQueryTimeoutMs);
        result["hcs"]["hresult"] = hex_code(static_cast<unsigned long>(hr));
        if (SUCCEEDED(hr) && systems.is_array()) {
            result["systems"] = classify_sandbox_systems(systems);
            result["other_owners"] = unrecognized_owners(systems);
            result["hcs"]["status"] = "ok";
        }
    } catch (const Error& error) {
        // HCS off or its exports missing: the process names still decide, and the caller sees why.
        result["hcs"]["error"] = error.code() + ": " + error.what();
    } catch (const std::exception& error) {
        result["hcs"]["error"] = error.what();
    }
    bool user_sandbox = false, platform_busy = false;
    for (const auto& row : result.at("systems")) {
        user_sandbox = user_sandbox || row.at("kind") == "user_sandbox";
        platform_busy = platform_busy || row.at("kind") == "platform_busy";
    }
    result["running"] = !result.at("processes").empty() || user_sandbox;
    result["platform_busy"] = platform_busy;
    return result;
}

std::string sandbox_wait_reason() {
    const auto presence = sandbox_presence();
    if (presence.at("hcs").at("status") != "ok")
        throw Error("sandbox_presence_unknown", "Cannot list compute systems to rule out the user's Windows Sandbox");
    if (presence.at("running").get<bool>()) return "windows_sandbox_running";
    if (presence.at("platform_busy").get<bool>()) return "sandbox_platform_busy";
    return {};
}
}
