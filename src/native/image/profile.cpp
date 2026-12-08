#include "image/profile.hpp"
#include "image/image_plan.hpp"
#include <algorithm>
#include <cctype>
#include <functional>
#include <set>

namespace dbi {
namespace {
bool uint32(const Json& value) { return value.is_number_integer() && value >= 0 && value <= UINT32_MAX; }
std::vector<std::string> split(const std::string& text, char separator) {
    std::vector<std::string> parts;
    size_t start = 0;
    for (size_t end; (end = text.find(separator, start)) != std::string::npos; start = end + 1) parts.push_back(text.substr(start, end - start));
    parts.push_back(text.substr(start));
    return parts;
}
bool utc_timestamp(const std::string& text) {
    if ((text.size() != 20 && (text.size() < 22 || text.size() > 24)) || text.back() != 'Z') return false;
    const auto digits = [&](size_t start, size_t count) {
        return std::all_of(text.begin() + static_cast<ptrdiff_t>(start), text.begin() + static_cast<ptrdiff_t>(start + count), [](char c) { return c >= '0' && c <= '9'; });
    };
    const auto number = [&](size_t start, size_t count) { return std::stoi(text.substr(start, count)); };
    if (!digits(0, 4) || text[4] != '-' || !digits(5, 2) || text[7] != '-' || !digits(8, 2) || text[10] != 'T' ||
        !digits(11, 2) || text[13] != ':' || !digits(14, 2) || text[16] != ':' || !digits(17, 2)) return false;
    if (text.size() > 20 && (text[19] != '.' || !digits(20, text.size() - 21))) return false;
    return number(5, 2) >= 1 && number(5, 2) <= 12 && number(8, 2) >= 1 && number(8, 2) <= 31 && number(11, 2) <= 23 && number(14, 2) <= 59 && number(17, 2) <= 60;
}
std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}
Json pins(const Json& files) {
    Json result = Json::object();
    for (const auto& [name, identity] : files.items()) {
        if (!section_ok(identity)) throw Error("profile_inputs_incomplete", "File identity unavailable: " + name);
        result[name] = identity.at("sha256");
    }
    return result;
}
// Explicit name, else the CBS SideBySide winner, else the only candidate. Never the highest version.
std::pair<Json, std::string> select(const Json& section, const std::string& explicit_name, const char* label) {
    const auto& candidates = section.at("candidates");
    if (!explicit_name.empty()) {
        for (const auto& candidate : candidates) if (candidate.at("component") == explicit_name) return {candidate, "explicit selection"};
        throw Error("component_not_found", std::string(label) + " candidate not found: " + explicit_name);
    }
    if (section.contains("winner") && section_ok(section.at("winner"))) {
        const auto& versions = section.at("winner").at("versions");
        std::vector<const Json*> matches;
        for (const auto& candidate : candidates)
            if (std::find(versions.begin(), versions.end(), component_version(candidate.at("component").get<std::string>())) != versions.end()) matches.push_back(&candidate);
        if (matches.size() == 1) return {*matches.front(), "CBS SideBySide winner " + component_version(matches.front()->at("component").get<std::string>())};
        throw Error("component_selection_required", std::string(label) + ": CBS winner does not identify exactly one candidate; pass an explicit component");
    }
    if (candidates.size() == 1) return {candidates.front(), "only candidate"};
    std::string names;
    for (const auto& candidate : candidates) names += (names.empty() ? "" : ", ") + candidate.at("component").get<std::string>();
    throw Error("component_selection_required", std::string(label) + ": no CBS winner and " + std::to_string(candidates.size()) + " candidates (" + names + ")");
}
}

bool is_sha256(const Json& value) {
    if (!value.is_string()) return false;
    const auto& text = value.get_ref<const std::string&>();
    return text.size() == 64 && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string os_record_id(const Json& os) {
    return "windows-" + std::to_string(os.at("build").get<uint32_t>()) + "." + std::to_string(os.at("ubr").get<uint32_t>()) + "-" + os.at("architecture").get<std::string>();
}

std::string component_version(const std::string& component) {
    const auto parts = split(component, '_');
    if (parts.size() < 6 || std::any_of(parts.begin(), parts.end(), [](const std::string& part) { return part.empty(); })) return {};
    return parts[parts.size() - 3];
}

std::string winner_prefix(const std::string& component) {
    if (component_version(component).empty()) return {};
    const auto parts = split(component, '_');
    std::string prefix;
    for (size_t i = 0; i + 3 < parts.size(); ++i) prefix += parts[i] + "_";
    return prefix + parts[parts.size() - 2] + "_";
}

bool known_architecture(const Json& value) { return value == "x64" || value == "arm64" || value == "x86"; }

bool same_os(const Json& left, const Json& right) {
    for (const auto* key : {"build", "ubr", "edition", "architecture"})
        if (!left.contains(key) || !right.contains(key) || left.at(key) != right.at(key)) return false;
    return true;
}

void validate_profile(const Json& profile) {
    const auto fail = [] { throw Error("invalid_profile", "Expected a version 1 observation profile with pinned OS, files and environment"); };
    if (!profile.is_object() || profile.value("schema_version", 0) != 1 || profile.value("kind", "") != "dbi.observation-profile" ||
        !profile.contains("id") || !profile.at("id").is_string() || profile.at("id").get_ref<const std::string&>().empty()) fail();
    if (!profile.contains("os") || !profile.at("os").is_object()) fail();
    for (const auto* key : {"build", "ubr"}) if (!profile.at("os").contains(key) || !uint32(profile.at("os").at(key))) fail();
    for (const auto* key : {"architecture", "edition"}) if (!profile.at("os").contains(key) || !profile.at("os").at(key).is_string()) fail();
    if (!known_architecture(profile.at("os").at("architecture"))) fail();
    if (!profile.contains("binaries") || !profile.at("binaries").is_object() || profile.at("binaries").empty()) fail();
    for (const auto& value : profile.at("binaries")) if (!is_sha256(value)) fail();
    for (const auto* key : {"recipe", "servicing_stack"}) {
        if (!profile.contains(key) || !profile.at(key).is_object()) fail();
        const auto& component = profile.at(key);
        if (!component.contains("component") || !component.at("component").is_string() || !component.contains("files") || !component.at("files").is_object() || component.at("files").empty()) fail();
        for (const auto& value : component.at("files")) if (!is_sha256(value)) fail();
    }
    if (!profile.contains("environment") || !profile.at("environment").is_object()) fail();
    const auto& env = profile.at("environment");
    if (!env.contains("packages_fingerprint") || !is_sha256(env.at("packages_fingerprint")) || !env.contains("installed_languages") || !env.at("installed_languages").is_array()) fail();
    std::set<std::string> languages;
    for (const auto& language : env.at("installed_languages")) if (!language.is_string() || !languages.insert(language.get<std::string>()).second) fail();
    if (!env.contains("system_ui_language") || !uint32(env.at("system_ui_language"))) fail();
    if (profile.value("execution_contract", "") != "unverified") fail();
}

std::vector<Json> load_profiles(const fs::path& directory) {
    if (!fs::is_directory(directory)) throw Error("profiles_missing", "Profile directory not found: " + path_utf8(directory));
    std::vector<fs::path> paths;
    for (const auto& item : fs::directory_iterator(directory)) if (item.is_regular_file() && item.path().extension() == L".json") paths.push_back(item.path());
    std::sort(paths.begin(), paths.end());
    if (paths.size() > 64) throw Error("profiles_limit", "More than 64 profiles");
    std::set<std::string> ids; std::vector<Json> result;
    for (const auto& path : paths) {
        auto value = read_json(path); validate_profile(value);
        // Where a profile came from is decided by the loader that read it, never by the file itself.
        if (value.contains("record_source") || value.contains("shadowed_shipped"))
            throw Error("invalid_profile", "A profile file cannot declare its own source: " + path_utf8(path.filename()));
        if (!ids.insert(value.at("id").get<std::string>()).second) throw Error("duplicate_profile", "Duplicate profile id");
        result.push_back(std::move(value));
    }
    return result;
}

std::vector<Json> merge_profiles(std::vector<Json> shipped, std::vector<Json> local) {
    const auto covers = [](const Json& mine, const Json& theirs) {
        return same_os(mine.at("os"), theirs.at("os")) || mine.at("id") == theirs.at("id");
    };
    // A local profile that hides a shipped one keeps saying so: a shipped record added later for the
    // same build is not used on this PC until the local one is removed.
    for (auto& profile : local) {
        profile["record_source"] = "local";
        if (std::any_of(shipped.begin(), shipped.end(), [&](const Json& theirs) { return covers(profile, theirs); }))
            profile["shadowed_shipped"] = true;
    }
    std::vector<Json> result;
    for (auto& profile : shipped) {
        if (std::any_of(local.begin(), local.end(), [&](const Json& mine) { return covers(mine, profile); })) continue;
        profile["record_source"] = "shipped";
        result.push_back(std::move(profile));
    }
    for (auto& profile : local) result.push_back(std::move(profile));
    return result;
}

std::vector<Json> load_local_records(const fs::path& folder, const std::function<std::vector<Json>(const fs::path&)>& load) {
    std::error_code error;
    const auto status = fs::status(folder, error);
    if (status.type() == fs::file_type::not_found) return {};
    if (error) throw Error("local_records_unreadable", "This PC's records cannot be read: " + path_utf8(folder));
    if (status.type() != fs::file_type::directory) throw Error("local_records_invalid", "This PC's records must be a folder: " + path_utf8(folder));
    try { return load(folder); }
    catch (const Error& failure) { throw Error(failure.code(), "This PC's records (" + path_utf8(folder) + "): " + failure.what()); }
    catch (const fs::filesystem_error&) { throw Error("local_records_unreadable", "This PC's records cannot be read: " + path_utf8(folder)); }
    catch (const nlohmann::json::exception& failure) {
        throw Error("local_records_invalid", "This PC's records (" + path_utf8(folder) + ") hold a file that is not a valid record: " + failure.what());
    }
}

std::vector<Json> load_profile_set(const fs::path& directory) {
    return merge_profiles(load_profiles(directory / L"profiles"), load_local_records(directory / L"profiles.local", load_profiles));
}

Json generate_profile(const Json& snapshot, const ComponentSelection& selection) {
    const auto inputs = stable_inputs(snapshot);
    for (const auto* name : {"os", "languages", "packages", "recipes", "servicing_stacks", "consistency"})
        if (!section_ok(snapshot.at(name))) throw Error("profile_inputs_incomplete", std::string("Section unavailable or changed: ") + name);
    if (snapshot.at("binaries").empty()) throw Error("profile_inputs_incomplete", "No system binaries observed");
    const auto [recipe, recipe_basis] = select(snapshot.at("recipes"), selection.recipe, "recipe");
    const auto [stack, stack_basis] = select(snapshot.at("servicing_stacks"), selection.servicing_stack, "servicing_stack");
    const auto& os = snapshot.at("os");
    const auto& languages = inputs.at("languages").at("installed");
    std::string language_tag;
    for (const auto& language : languages) language_tag += (language_tag.empty() ? "" : "+") + language.get<std::string>();
    Json profile = {{"kind", "dbi.observation-profile"}, {"schema_version", 1},
        {"id", "windows-" + std::to_string(os.at("build").get<uint32_t>()) + "." + std::to_string(os.at("ubr").get<uint32_t>()) + "-" +
            lower(os.at("edition").get<std::string>()) + "-" + os.at("architecture").get<std::string>() + (language_tag.empty() ? "" : "-" + language_tag)},
        {"os", {{"build", os.at("build")}, {"ubr", os.at("ubr")}, {"edition", os.at("edition")}, {"architecture", os.at("architecture")}}},
        {"binaries", pins(snapshot.at("binaries"))},
        {"recipe", {{"component", recipe.at("component")}, {"files", pins(recipe.at("files"))}}},
        {"servicing_stack", {{"component", stack.at("component")}, {"files", pins(stack.at("files"))}}},
        {"environment", {{"packages_fingerprint", inputs.at("packages").at("fingerprint")}, {"installed_languages", languages},
            {"system_ui_language", inputs.at("languages").at("system_ui_language")}}},
        {"execution_contract", "unverified"},
        {"selection_basis", "recipe: " + recipe_basis + "; servicing_stack: " + stack_basis + "; not a highest-version rule"},
        {"generated", {{"tool_version", tool_version}, {"host_fingerprint", "sha256:" + sha256(inputs.dump())}}}};
    // Copied only in the UTC form dbictl writes (YYYY-MM-DDTHH:MM:SS[.f{1,3}]Z) so the profile stays schema-valid.
    if (snapshot.contains("capture") && snapshot.at("capture").contains("finished_at") && snapshot.at("capture").at("finished_at").is_string()) {
        const auto& text = snapshot.at("capture").at("finished_at").get_ref<const std::string&>();
        if (utc_timestamp(text)) profile["observed_at"] = text;
    }
    validate_profile(profile);
    return profile;
}

Json profile_differences(const Json& expected, const Json& actual) {
    Json result = Json::array();
    if (!same_os(expected.at("os"), actual.at("os"))) result.push_back("os");
    for (const auto* key : {"binaries", "recipe", "servicing_stack", "environment"}) {
        auto left = expected.at(key), right = actual.at(key);
        if (std::string_view(key) == "environment") {
            std::sort(left["installed_languages"].begin(), left["installed_languages"].end());
            std::sort(right["installed_languages"].begin(), right["installed_languages"].end());
        }
        if (left != right) result.push_back(key);
    }
    return result;
}
}
