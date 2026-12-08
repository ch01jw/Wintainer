#pragma once
#include "common/platform.hpp"
#include <functional>
namespace dbi {
inline bool section_ok(const Json& value) { return value.is_object() && value.value("status", "") == "ok"; }
bool is_sha256(const Json& value);
// "windows-<build>.<ubr>-<arch>" for an ok OS section; the file stem of profiles and contract records.
std::string os_record_id(const Json& os);
// Version token of a WinSxS directory name (arch_name_pkt_version_culture_hash), or empty.
std::string component_version(const std::string& component);
// SideBySide Winners family prefix (arch_name_pkt_culture_) of a WinSxS directory name, or empty.
std::string winner_prefix(const std::string& component);
bool known_architecture(const Json& value);
// Same build, UBR, edition and architecture; other os fields are ignored.
bool same_os(const Json& left, const Json& right);

void validate_profile(const Json& profile);
std::vector<Json> load_profiles(const fs::path& directory);
// Shipped profiles plus this PC's own (D-20261030-02). A local profile replaces every shipped one for
// the same OS identity or id, so one profile matches; each result carries record_source shipped|local.
std::vector<Json> merge_profiles(std::vector<Json> shipped, std::vector<Json> local);
// One of this PC's record folders (profiles.local, contracts.local) read with `load`: none when it does
// not exist; local_records_invalid when it is not a folder; errors from `load` name the folder.
std::vector<Json> load_local_records(const fs::path& folder, const std::function<std::vector<Json>(const fs::path&)>& load);
// <directory>\profiles and, when present, <directory>\profiles.local (written by `profile refresh
// --profiles` during qualification).
std::vector<Json> load_profile_set(const fs::path& directory);

struct ComponentSelection { std::string recipe, servicing_stack; };
// Builds an observation profile from a validated host inspection. Never claims an execution contract.
Json generate_profile(const Json& snapshot, const ComponentSelection& selection = {});
// Top-level profile fields whose pinned values differ (os, binaries, recipe, servicing_stack, environment).
Json profile_differences(const Json& expected, const Json& actual);
}
