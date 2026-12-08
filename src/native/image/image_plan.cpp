#include "image/image_plan.hpp"
#include <algorithm>
#include <set>

namespace dbi {
namespace {
void require(bool condition, std::string message) { if (!condition) throw Error("invalid_snapshot", std::move(message)); }
bool ok(const Json& value) { return section_ok(value); }
bool uint32(const Json& value) { return value.is_number_integer() && value >= 0 && value <= UINT32_MAX; }
bool digest(const Json& value) { return is_sha256(value); }
constexpr const char* kContractParts[] = {"build_contract", "boot_contract", "guest_session_contract"};
// Version 2 pins one fingerprint for the layer and the agent baked into it. Version 3
// (D-20261028-04) pins the layer (automation_inputs_sha256: DbiBoot + generated setup) and the
// run-time agent payload (payload_sha256: digest of its manifest) separately. Version 4
// (D-20261103-01) pins no product version at all: the record approves its Windows build, any
// package's agent payload and layer inputs run on it, and the layer is still keyed by the inputs'
// contents (key_scope), so a changed DbiBoot gets its own layer.
bool valid_execution_scope(const Json& scope) {
    if (!scope.is_object() || !scope.contains("version") || !scope.at("version").is_number_integer()) return false;
    // Compared as JSON numbers: a huge value must not truncate into a known version.
    const auto& raw = scope.at("version");
    if (raw != 2 && raw != 3 && raw != 4) return false;
    const auto version = raw.get<int>();
    const bool context = scope.contains("host_execution_context") && scope.at("host_execution_context") == "administrator_high" &&
        scope.contains("viewer_listener") && scope.at("viewer_listener") == true;
    if (version == 4) return context && scope.size() == 3;
    const bool common = context && scope.contains("automation_inputs_sha256") && digest(scope.at("automation_inputs_sha256"));
    if (version == 2) return common && scope.size() == 4;
    if (version == 3) return common && scope.size() == 5 && scope.contains("payload_sha256") && digest(scope.at("payload_sha256"));
    return false;
}
void validate_file(const Json& file) {
    require(file.is_object() && file.contains("status") && file.at("status").is_string(), "Invalid file status");
    if (ok(file)) require(file.contains("sha256") && digest(file.at("sha256")) && file.contains("bytes") && file.at("bytes").is_number_unsigned() &&
        file.contains("file_version") && file.at("file_version").is_string(), "Invalid file identity");
}
Json identity_inputs(const Json& identities) {
    Json result = Json::object();
    for (const auto& [name, identity] : identities.items()) {
        result[name] = {{"status", identity.at("status")}};
        if (ok(identity)) for (const auto* key : {"sha256", "bytes", "file_version"}) result[name][key] = identity.at(key);
    }
    return result;
}
Json component_inputs(const Json& section) {
    if (!ok(section)) return {{"status", section.at("status")}};
    Json candidates = Json::array();
    for (const auto& candidate : section.at("candidates")) candidates.push_back({{"component", candidate.at("component")}, {"files", identity_inputs(candidate.at("files"))}});
    std::sort(candidates.begin(), candidates.end(), [](const Json& a, const Json& b) { return a.at("component") < b.at("component"); });
    return {{"status", "ok"}, {"candidates", candidates}};
}
Json select_component(const Json& section, const std::string& component) {
    if (!ok(section)) return nullptr;
    for (const auto& candidate : section.at("candidates")) if (candidate.at("component") == component) return candidate;
    return nullptr;
}
}

void validate_snapshot(const Json& snapshot) {
    require(snapshot.is_object() && snapshot.value("schema_version", 0) == 1 && snapshot.value("kind", "") == "dbi.host-inspection", "Expected a version 1 host inspection");
    for (const auto* name : {"os", "token", "languages", "packages", "features", "servicing", "recipes", "servicing_stacks", "hcs", "consistency"})
        require(snapshot.contains(name) && snapshot.at(name).is_object() && snapshot.at(name).contains("status") && snapshot.at(name).at("status").is_string(), std::string("Missing section/status: ") + name);
    if (ok(snapshot.at("os"))) {
        for (const auto* key : {"build", "ubr"}) require(snapshot.at("os").contains(key) && uint32(snapshot.at("os").at(key)), "Invalid OS version");
        for (const auto* key : {"edition", "architecture"}) require(snapshot.at("os").contains(key) && snapshot.at("os").at(key).is_string(), "Invalid OS identity");
        require(known_architecture(snapshot.at("os").at("architecture")) || snapshot.at("os").at("architecture") == "unknown", "Invalid OS architecture");
    }
    if (ok(snapshot.at("token"))) {
        const auto& token = snapshot.at("token");
        require(token.contains("elevated") && token.at("elevated").is_boolean() && token.contains("administrator_enabled") && token.at("administrator_enabled").is_boolean(), "Invalid token flags");
    }
    if (ok(snapshot.at("languages"))) {
        const auto& languages = snapshot.at("languages");
        require(languages.contains("installed") && languages.at("installed").is_array(), "Invalid languages");
        for (const auto& language : languages.at("installed")) require(language.is_string(), "Invalid language identity");
        require(languages.contains("system_ui_language") && uint32(languages.at("system_ui_language")), "Invalid system UI language");
    }
    if (ok(snapshot.at("packages"))) {
        const auto& packages = snapshot.at("packages");
        require(packages.contains("records") && packages.at("records").is_array() && packages.contains("fingerprint") && digest(packages.at("fingerprint")), "Invalid package inventory");
        std::set<std::string> seen;
        for (const auto& package : packages.at("records")) {
            require(package.is_object() && package.contains("identity") && package.at("identity").is_string() && package.contains("current_state") && uint32(package.at("current_state")), "Invalid package record");
            require(seen.insert(package.at("identity").get<std::string>()).second, "Duplicate package identity");
        }
        require(packages.at("fingerprint") == sha256(packages.at("records").dump()), "Package fingerprint does not match records");
    }
    if (ok(snapshot.at("features"))) {
        const auto& records = snapshot.at("features").at("records");
        require(records.is_array(), "Invalid features");
        std::set<std::string> seen;
        for (const auto& feature : records) {
            require(feature.is_object() && feature.contains("name") && feature.at("name").is_string() && feature.contains("install_state") && uint32(feature.at("install_state")), "Invalid feature record");
            require(seen.insert(feature.at("name").get<std::string>()).second, "Duplicate feature identity");
        }
    }
    require(snapshot.contains("binaries") && snapshot.at("binaries").is_object(), "Missing binaries");
    for (const auto& file : snapshot.at("binaries")) validate_file(file);
    for (const auto* name : {"recipes", "servicing_stacks"}) if (ok(snapshot.at(name))) {
        require(snapshot.at(name).contains("candidates") && snapshot.at(name).at("candidates").is_array(), "Invalid component candidates");
        std::set<std::string> seen;
        for (const auto& candidate : snapshot.at(name).at("candidates")) {
            require(candidate.is_object() && candidate.contains("component") && candidate.at("component").is_string() && candidate.contains("files") && candidate.at("files").is_object(), "Invalid component");
            require(seen.insert(candidate.at("component").get<std::string>()).second, "Duplicate component identity");
            for (const auto& file : candidate.at("files")) validate_file(file);
        }
        if (snapshot.at(name).contains("winner")) {
            const auto& winner = snapshot.at(name).at("winner");
            require(winner.is_object() && winner.contains("status") && winner.at("status").is_string(), "Invalid component winner");
            if (ok(winner)) {
                require(winner.contains("versions") && winner.at("versions").is_array(), "Invalid component winner versions");
                for (const auto& version : winner.at("versions")) require(version.is_string(), "Invalid component winner version");
            }
        }
    }
    if (ok(snapshot.at("servicing"))) require(snapshot.at("servicing").contains("cbs_reboot_pending") && snapshot.at("servicing").at("cbs_reboot_pending").is_boolean(), "Invalid servicing state");
    if (ok(snapshot.at("hcs"))) require(snapshot.at("hcs").contains("systems") && snapshot.at("hcs").at("systems").is_array(), "Invalid HCS systems");
}

Json stable_inputs(const Json& snapshot) {
    validate_snapshot(snapshot);
    Json result = {{"fingerprint_version", 1}, {"os", {{"status", snapshot.at("os").at("status")}}}};
    if (ok(snapshot.at("os"))) for (const auto* key : {"build", "ubr", "edition", "architecture"}) result["os"][key] = snapshot.at("os").at(key);
    for (const auto* name : {"languages", "features"}) {
        result[name] = {{"status", snapshot.at(name).at("status")}};
        if (ok(snapshot.at(name))) {
            const auto* field = std::string_view(name) == "languages" ? "installed" : "records";
            auto values = snapshot.at(name).at(field);
            std::sort(values.begin(), values.end()); result[name][field] = values;
            if (std::string_view(name) == "languages") result[name]["system_ui_language"] = snapshot.at(name).at("system_ui_language");
        }
    }
    result["packages"] = {{"status", snapshot.at("packages").at("status")}};
    if (ok(snapshot.at("packages"))) {
        auto records = snapshot.at("packages").at("records");
        std::sort(records.begin(), records.end(), [](const Json& a, const Json& b) { return a.at("identity") < b.at("identity"); });
        result["packages"]["fingerprint"] = sha256(records.dump());
    }
    result["binaries"] = identity_inputs(snapshot.at("binaries"));
    result["recipes"] = component_inputs(snapshot.at("recipes"));
    result["servicing_stacks"] = component_inputs(snapshot.at("servicing_stacks"));
    return result;
}

std::vector<Json> load_contracts(const fs::path& directory, bool required) {
    if (!fs::exists(directory)) {
        if (required) throw Error("contracts_missing", "Contract directory not found: " + path_utf8(directory));
        return {};
    }
    if (!fs::is_directory(directory)) throw Error("contracts_missing", "Contract path is not a directory: " + path_utf8(directory));
    std::vector<fs::path> paths;
    for (const auto& item : fs::directory_iterator(directory)) if (item.is_regular_file() && item.path().extension() == L".json") paths.push_back(item.path());
    std::sort(paths.begin(), paths.end());
    if (paths.size() > 64) throw Error("contracts_limit", "More than 64 contract records");
    std::vector<Json> result;
    for (const auto& path : paths) {
        auto record = read_json(path);
        bool valid = record.is_object() && record.value("schema_version", 0) == 1 && record.value("kind", "").starts_with("dbi.contract") &&
            record.contains("profile_id") && record.at("profile_id").is_string();
        for (const auto* key : kContractParts) valid = valid && record.contains(key) && record.at(key).is_object() && record.at(key).contains("status") && record.at(key).at("status").is_string();
        valid = valid && (!record.contains("execution_supported") || record.at("execution_supported").is_boolean());
        if (!valid) throw Error("invalid_contract", "Expected a version 1 contract record with profile_id and contract statuses: " + path_utf8(path.filename()));
        result.push_back({{"id", path_utf8(path.stem())}, {"record", std::move(record)}});
    }
    return result;
}

namespace {
// A record that calls itself local must be a trial with a named decision, wherever it was read from.
bool trial_record(const Json& record) {
    bool trial = record.contains("trial") && record.at("trial").is_object() && record.at("trial").contains("decision") &&
                 record.at("trial").at("decision").is_string() && !record.at("trial").at("decision").get_ref<const std::string&>().empty();
    for (const auto* key : kContractParts) trial = trial && record.at(key).at("status") == "trial";
    return trial;
}
bool marked_local(const Json& record) { return record.contains("local") && record.at("local").is_boolean() && record.at("local").get<bool>(); }

void require_local_trials(const std::vector<Json>& local) {
    for (const auto& entry : local)
        if (!marked_local(entry.at("record")) || !trial_record(entry.at("record")))
            throw Error("invalid_local_contract", "A local contract record must say \"local\": true and be a trial with a named decision: " +
                        entry.at("id").get<std::string>());
}
}

std::vector<Json> merge_contracts(std::vector<Json> shipped, std::vector<Json> local) {
    require_local_trials(local);
    for (auto& entry : local) {
        entry["source"] = "local";
        if (std::any_of(shipped.begin(), shipped.end(), [&](const Json& theirs) { return theirs.at("id") == entry.at("id"); }))
            entry["shadowed_shipped"] = true;  // a shipped record for this build exists and is not used here
    }
    std::vector<Json> result;
    for (auto& entry : shipped) {
        if (std::any_of(local.begin(), local.end(), [&](const Json& mine) { return mine.at("id") == entry.at("id"); })) continue;
        entry["source"] = "shipped";
        result.push_back(std::move(entry));
    }
    for (auto& entry : local) result.push_back(std::move(entry));
    return result;
}

std::vector<Json> load_contract_set(const fs::path& directory) {
    return merge_contracts(load_contracts(directory / L"contracts"),
                           load_local_records(directory / L"contracts.local", [](const fs::path& folder) {
                               auto records = load_contracts(folder);
                               require_local_trials(records);  // inside the load, so the error names the folder
                               return records;
                           }));
}

namespace {
// The automation inputs without where they were read from, in a fixed order: what the scope pins and
// what the image key hashes. Relocating an identical package does not change its approved contents.
Json canonical_assets(const Json& assets) {
    // Fields compared as JSON values, so a manifest of the wrong shape (a damaged record) is refused here
    // instead of escaping as a JSON type error.
    if (!assets.is_object() || !assets.contains("kind") || assets.at("kind") != "dbi.automation-assets" ||
        !assets.contains("version") || assets.at("version") != 1 || !assets.contains("inputs") || !assets.at("inputs").is_array())
        throw Error("invalid_execution_inputs", "Expected an automation asset manifest");
    auto canonical = assets;
    std::set<std::string> destinations;
    for (auto& input : canonical["inputs"]) {
        if (!input.is_object() || !input.contains("relative") || !input.at("relative").is_string() ||
            !input.contains("sha256") || !digest(input.at("sha256")) ||
            !destinations.insert(input.at("relative").get<std::string>()).second)
            throw Error("invalid_execution_inputs", "Invalid or duplicate automation asset identity");
        input.erase("source");
    }
    std::sort(canonical["inputs"].begin(), canonical["inputs"].end(), [](const Json& a, const Json& b) {
        return a.at("relative") < b.at("relative");
    });
    return canonical;
}
}

std::string automation_scope_fingerprint(const Json& assets) { return sha256(canonical_assets(assets).dump()); }

void require_execution_scope(const Json& plan, const Json& assets, bool viewer, const std::string& payload_sha256) {
    const auto scope = plan.at("contract").value("execution_scope", Json());
    const int version = valid_execution_scope(scope) ? scope.at("version").get<int>() : 0;
    // Validates the inputs (an asset manifest, well formed, no duplicates) whatever the version pins.
    const auto inputs = automation_scope_fingerprint(assets);
    // Asset fields are compared as JSON values: a wrong type is a mismatch, not a type error.
    const auto field = [&](const char* name) { return assets.contains(name) ? assets.at(name) : Json(); };
    const bool boot_layout = field("layout") == "boot-payload-1";
    // v4: the boot layout and some run-time payload, of any version. v3: the boot layout and the
    // exact payload. v2: only the legacy layer that carried its agent, and no separate payload.
    const bool payload_ok = version == 4 ? boot_layout && digest(Json(payload_sha256))
        : version == 3 ? boot_layout && scope.at("payload_sha256") == payload_sha256
        : version == 2 ? !boot_layout && payload_sha256.empty() : false;
    // v2 and v3 approve exactly these layer inputs; v4 approves the build and lets the inputs key the
    // layer, but still requires what no product version may change: the inputs never use the user's
    // existing Sandbox and never carry credentials (what the v2/v3 pin covered implicitly).
    const bool inputs_ok = version == 4
        ? field("uses_existing_sandbox") == false && field("credentials") == false
        : version != 0 && inputs == scope.at("automation_inputs_sha256").get<std::string>();
    // A manifest without the field is an image without the viewer listener.
    const auto listener = assets.contains("viewer_listener") ? assets.at("viewer_listener") : Json(false);
    if (!plan_permits(plan) || version == 0 || !payload_ok || !inputs_ok ||
        scope.at("viewer_listener") != viewer || listener != viewer)
        throw Error("execution_scope_mismatch", "Request or automation payload is outside the verified execution scope");
}

namespace {
Json key_scope(const Json& plan, const Json& assets) {
    auto scope = plan.at("contract").at("execution_scope");
    // A v4 scope pins no product version, but it keys the same layer as the v3 record it replaces: the
    // automation inputs as v3 pinned them. An image prepared under a v3 record stays this build's layer.
    if (scope.value("version", 0) == 4)
        return Json{{"version", 3}, {"viewer_listener", scope.at("viewer_listener")},
                    {"automation_inputs_sha256", automation_scope_fingerprint(assets)},
                    {"host_execution_context", scope.at("host_execution_context")}};
    // The run-time payload is not part of the layer, so it is not part of the image key: a new
    // agent build reuses the same layer (one per Windows build).
    scope.erase("payload_sha256");
    return scope;
}
}

std::string execution_image_key(const Json& plan, const Json& assets, bool viewer, const std::string& payload_sha256) {
    require_execution_scope(plan, assets, viewer, payload_sha256);
    // The layer is made from the inputs' contents, not from where the package sits: the same package
    // unpacked in another folder reuses the same layer (2026-10-30, I-105).
    return sha256(Json{{"version", 3}, {"host_image_key", plan.at("image_key")},
        {"automation_inputs", canonical_assets(assets)}, {"execution_scope", key_scope(plan, assets)}}.dump());
}

std::string legacy_execution_image_key(const Json& plan, const Json& assets, bool viewer, const std::string& payload_sha256) {
    require_execution_scope(plan, assets, viewer, payload_sha256);
    return sha256(Json{{"version", 2}, {"host_image_key", plan.at("image_key")},
        {"automation_inputs", assets}, {"execution_scope", key_scope(plan, assets)}}.dump());
}

Json plan_image(const Json& snapshot, const std::vector<Json>& profiles, bool offline, const std::vector<Json>& contracts) {
    const auto inputs = stable_inputs(snapshot);
    Json plan = {{"kind", "dbi.image-plan"}, {"schema_version", 1}, {"tool_version", tool_version}, {"created_at", utc_now()},
        {"source", offline ? "offline_snapshot" : "live_inspection"}, {"status", "blocked"}, {"can_execute", false},
        {"host_fingerprint", "sha256:" + sha256(inputs.dump())}, {"image_key", nullptr},
        {"profile", {{"status", "unmatched"}, {"id", nullptr}, {"inputs_match", false}, {"execution_contract", "unverified"}}},
        {"contract", {{"status", "missing"}, {"id", nullptr}, {"applies", false}, {"execution_supported", false}, {"parts", Json::object()}}},
        {"blockers", Json::array()}, {"file_checks", Json::array()},
        {"resource_policy", {{"adopt_existing_resources", false}, {"host_resource_changes_performed", false},
            {"planned_new_types", {"Layer", "InstanceStorage", "ComputeSystem", "GuestSession"}}}}};
    auto block = [&](std::string code, std::string detail) { plan["blockers"].push_back({{"code", std::move(code)}, {"detail", std::move(detail)}}); };
    for (const auto* name : {"os", "languages", "packages", "features", "servicing", "recipes", "servicing_stacks", "consistency"})
        if (!ok(snapshot.at(name))) block("inspection_incomplete", std::string("Section unavailable or changed: ") + name);
    if (!ok(snapshot.at("token")) || !snapshot.at("token").value("elevated", false) || !snapshot.at("token").value("administrator_enabled", false)) block("administrator_required", "Current observation is not an enabled administrator token");
    if (!ok(snapshot.at("hcs"))) block("hcs_query_failed", "Public HCS enumeration did not complete successfully");
    if (ok(snapshot.at("servicing")) && snapshot.at("servicing").at("cbs_reboot_pending") == true) block("servicing_reboot_pending", "CBS reports a pending reboot; image input stability is not established");
    // Sandbox supplies the platform used here; the separate Hyper-V role can be
    // disabled on a working Sandbox host. Its inventory still participates in
    // the fingerprint. HCS access and the exact execution contract are separate
    // prerequisites, and successful enumeration is not proof that a VM can boot.
    if (ok(snapshot.at("features"))) for (const auto* required : {"Containers-DisposableClientVM"}) {
        bool enabled = false;
        for (const auto& feature : snapshot.at("features").at("records")) if (feature.at("name") == required && feature.at("install_state") == 1) enabled = true;
        if (!enabled) block("required_feature_unavailable", required);
    }
    std::vector<const Json*> matches;
    const Json* older = nullptr;
    const auto version = [](const Json& os) { return std::pair(os.at("build").get<uint32_t>(), os.at("ubr").get<uint32_t>()); };
    for (const auto& profile : profiles) {
        validate_profile(profile);
        const auto& os = snapshot.at("os");
        if (!ok(os) || os.at("edition") != profile.at("os").at("edition") || os.at("architecture") != profile.at("os").at("architecture")) continue;
        if (version(os) == version(profile.at("os"))) matches.push_back(&profile);
        else if (version(profile.at("os")) < version(os) && (!older || version(older->at("os")) < version(profile.at("os")))) older = &profile;
    }
    const auto os_text = [](const Json& os) { return std::to_string(os.at("build").get<uint32_t>()) + "." + std::to_string(os.at("ubr").get<uint32_t>()); };
    if (matches.empty() && older) {
        plan["profile"]["status"] = "stale";
        plan["profile"]["id"] = older->at("id");
        block("profile_stale", "Host " + os_text(snapshot.at("os")) + " is newer than profile " + older->at("id").get<std::string>() + " (" +
            os_text(older->at("os")) + "); run dbictl profile refresh");
    }
    else if (matches.empty()) block("unsupported_host_profile", "No observation profile matches this build, UBR, edition and architecture");
    else if (matches.size() != 1) block("ambiguous_profile", "More than one observation profile matches this OS identity");
    else {
        const auto& profile = *matches.front();
        plan["profile"]["id"] = profile.at("id");
        plan["profile"]["source"] = profile.value("record_source", "unspecified");
        if (profile.value("shadowed_shipped", false)) plan["profile"]["shadowed_shipped"] = true;
        bool pins_match = true;
        const auto check = [&](const Json& actual, const Json& expected, const std::string& group) {
            for (const auto& [name, digest_value] : expected.items()) {
                const bool matches_digest = actual.is_object() && actual.contains(name) && ok(actual.at(name)) && actual.at(name).at("sha256") == digest_value;
                plan["file_checks"].push_back({{"group", group}, {"name", name}, {"matches", matches_digest}});
                if (!matches_digest) { pins_match = false; block("file_identity_mismatch", group + "/" + name); }
            }
        };
        check(snapshot.at("binaries"), profile.at("binaries"), "system");
        const auto recipe = select_component(snapshot.at("recipes"), profile.at("recipe").at("component"));
        const auto stack = select_component(snapshot.at("servicing_stacks"), profile.at("servicing_stack").at("component"));
        check(recipe.is_null() ? Json() : recipe.at("files"), profile.at("recipe").at("files"), "recipe");
        check(stack.is_null() ? Json() : stack.at("files"), profile.at("servicing_stack").at("files"), "servicing_stack");
        bool environment_match = ok(snapshot.at("packages")) && ok(snapshot.at("languages"));
        if (environment_match) {
            auto expected_languages = profile.at("environment").at("installed_languages");
            std::sort(expected_languages.begin(), expected_languages.end());
            environment_match = inputs.at("packages").at("fingerprint") == profile.at("environment").at("packages_fingerprint") &&
                inputs.at("languages").at("installed") == expected_languages &&
                inputs.at("languages").at("system_ui_language") == profile.at("environment").at("system_ui_language");
        }
        if (!environment_match) block("environment_drift", "Package states, installed languages or system UI language differ from the observed baseline");
        plan["profile"]["inputs_match"] = pins_match && environment_match;
        plan["profile"]["status"] = pins_match && environment_match ? "observation_match" : "drifted";
        if (pins_match && environment_match && ok(snapshot.at("features")) && ok(snapshot.at("consistency"))) {
            auto image_inputs = inputs;
            image_inputs["profile_id"] = profile.at("id");
            image_inputs["recipes"] = {{"component", recipe.at("component")}, {"files", identity_inputs(recipe.at("files"))}};
            image_inputs["servicing_stacks"] = {{"component", stack.at("component")}, {"files", identity_inputs(stack.at("files"))}};
            plan["image_key"] = "sha256:" + sha256(image_inputs.dump());
        }
    }
    // A contract record applies only to the exact host build with an unchanged, matching observation profile.
    if (ok(snapshot.at("os"))) {
        const auto record_id = os_record_id(snapshot.at("os"));
        for (const auto& entry : contracts) if (entry.at("id") == record_id) {
            const auto& record = entry.at("record");
            auto& contract = plan["contract"];
            contract["status"] = "recorded"; contract["id"] = record_id;
            // Where records came from is set by their loaders only (shipped, local, named); records handed in
            // without one (tests, direct callers) are "unspecified".
            const auto source = entry.value("source", "unspecified");
            const auto profile_source = plan["profile"].value("source", "unspecified");
            contract["source"] = source;
            if (entry.value("shadowed_shipped", false)) contract["shadowed_shipped"] = true;
            // A record applies to records of its own kind. A PC's own trial record may also run on a shipped
            // observation that matches it; a shipped record never runs on a PC's own observation, which it was
            // not checked against (D-20261030-02). A record calling itself local is a trial, however it was read.
            const bool same_kind = source == profile_source || (source == "local" && profile_source == "shipped");
            const bool honest = marked_local(record) ? trial_record(record) : (!record.contains("local") || record.at("local").is_boolean());
            if (plan["profile"]["inputs_match"] != true) contract["not_applied_reason"] = "profile_not_matched";
            else if (record.at("profile_id") != plan["profile"]["id"]) contract["not_applied_reason"] = "profile_id_differs";
            else if (!same_kind) contract["not_applied_reason"] = "record_source_mismatch";
            else if (!honest) contract["not_applied_reason"] = "local_record_not_trial";
            contract["applies"] = !contract.contains("not_applied_reason");
            for (const auto* key : kContractParts) contract["parts"][key] = record.at(key).at("status");
            contract["execution_supported"] = record.value("execution_supported", false);
            contract["execution_scope"] = record.value("execution_scope", Json());
            if (record.contains("trial") && record.at("trial").is_object() && record.at("trial").contains("decision") &&
                record.at("trial").at("decision").is_string())
                contract["trial_decision"] = record.at("trial").at("decision");
        }
    }
    const auto verified = [&](const char* part) {
        const auto& contract = plan["contract"];
        return contract["applies"] == true && contract["parts"].value(part, "") == "verified";
    };
    if (!verified("build_contract")) block("generation_contract_unverified", "Exact servicing ABI, transaction ownership and rollback remain unverified");
    if (!verified("boot_contract")) block("independent_boot_unverified", "Own Layer boot configuration and VM/storage attachment have not been validated");
    if (!verified("guest_session_contract")) block("background_gui_unverified", "Viewer-free capture/input and simultaneous independent GUI sessions have not been validated");
    const bool all_verified = std::all_of(std::begin(kContractParts), std::end(kContractParts), verified);
    if (all_verified && plan["contract"]["execution_supported"] != true) block("execution_not_supported", "Contract record parts are verified but the record does not declare execution_supported");
    const bool scope_verified = valid_execution_scope(plan["contract"].value("execution_scope", Json()));
    if (scope_verified && (!ok(snapshot.at("token")) || !snapshot.at("token").contains("integrity_rid") ||
        snapshot.at("token").at("integrity_rid") != SECURITY_MANDATORY_HIGH_RID))
        block("execution_identity_mismatch", "This execution scope requires an elevated High administrator, not SYSTEM or an unknown integrity level");
    // A verified record still pins the product version it verified (v2/v3): until there are criteria for
    // verifying a build independently of the product version, a v4 scope runs only as a trial
    // (D-20261103-01), so a verified v4 record cannot let every later package run without the trial flag.
    const bool version_pinned = scope_verified && plan["contract"]["execution_scope"].at("version") != 4;
    if (all_verified && plan["contract"]["execution_supported"] == true && !version_pinned)
        block("execution_scope_unverified", "A verified contract needs a scope that pins the product version (v2/v3) and the viewer configuration; a version-free v4 scope runs only as a trial");
    // Verified parts remove their blockers; the whole record must also declare execution_supported (contracts.md).
    plan["profile"]["execution_contract"] = all_verified && plan["contract"]["execution_supported"] == true && version_pinned ? "verified_candidate" : "unverified";
    plan["executor"] = {{"implemented", true}, {"entrypoint", "dbictl workspace start"},
                        {"requires_live_verified_contract", true}};
    if (offline) block("offline_snapshot", "Saved observations are not a current pre-execution inspection");
    plan["stages"] = Json::array({
        {{"id", "create_layer"}, {"requires", "generation_contract"}, {"output", "new owned Layer"}},
        {{"id", "prepare_servicing_view"}, {"requires", "layer and servicing transaction"}, {"output", "host-backed Wcifs view"}},
        {{"id", "install_guest_packages"}, {"requires", "validated recipe and host CBS inputs"}, {"output", "clean guest base state"}},
        {{"id", "adjust_and_persist"}, {"requires", "validated guest adjustments"}, {"output", "Materialized image record"}},
        {{"id", "prepare_storage_and_boot"}, {"requires", "boot contract"}, {"output", "owned storage and new HCS execution"}},
        {{"id", "validate_gui"}, {"requires", "guest session contract"}, {"output", "verified background capture and input"}}
    });
    plan["can_execute"] = plan["blockers"].empty();
    plan["status"] = plan["blockers"].empty() ? "ready_for_explicit_start" : "blocked";
    // Trial (D-20261028-01): only the three contract blockers may remain, every part
    // must be "trial" or "verified" (at least one "trial"), and the record must still
    // declare execution_supported with an enforceable scope and name its decision.
    {
        const auto& contract = plan["contract"];
        bool parts_ok = contract["applies"] == true, any_trial = false;
        for (const auto* part : kContractParts) {
            const auto status = contract["parts"].value(part, std::string());
            parts_ok = parts_ok && (status == "trial" || status == "verified");
            any_trial = any_trial || status == "trial";
        }
        bool only_contract_blockers = true;
        for (const auto& blocker : plan["blockers"]) {
            const auto code = blocker.value("code", std::string());
            if (code != "generation_contract_unverified" && code != "independent_boot_unverified" && code != "background_gui_unverified")
                only_contract_blockers = false;
        }
        const auto decision = contract.value("trial_decision", std::string());
        const bool eligible = !plan["can_execute"].get<bool>() && parts_ok && any_trial && contract["execution_supported"] == true &&
                              scope_verified && only_contract_blockers && !decision.empty();
        plan["trial"] = {{"eligible", eligible}, {"accepted", false}, {"decision", decision.empty() ? Json(nullptr) : Json(decision)},
                         {"requires", "explicit --trial-unverified-build on workspace start"}};
    }
    return plan;
}

Json accept_trial(Json plan, bool requested) {
    if (!requested || plan.value("can_execute", false)) return plan;
    if (!plan.contains("trial") || !plan.at("trial").is_object() || !plan.at("trial").value("eligible", false)) return plan;
    plan["trial"]["accepted"] = true;
    return plan;
}

bool plan_permits(const Json& plan) {
    if (plan.value("can_execute", false)) return true;
    return plan.contains("trial") && plan.at("trial").is_object() &&
           plan.at("trial").value("eligible", false) && plan.at("trial").value("accepted", false);
}
}
