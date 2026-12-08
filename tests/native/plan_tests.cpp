#include "image/image_plan.hpp"
#include <iostream>
#include <functional>

using dbi::Json;
namespace fs = dbi::fs;
namespace {
void expect(bool value, const char* description) { if (!value) throw std::runtime_error(description); }
bool blocked_by(const Json& plan, const char* code) {
    for (const auto& item : plan.at("blockers")) if (item.at("code") == code) return true;
    return false;
}
Json file(char marker) {
    return {{"status", "ok"}, {"path", "C:/Windows/example"}, {"bytes", uint64_t{123}}, {"sha256", std::string(64, marker)}, {"file_version", "10.0.1.2"}};
}
struct Fixture {
    Json snapshot, profile;
    Fixture() {
        const Json records = Json::array({{{"identity", "package-a"}, {"current_state", 112}}, {{"identity", "package-b"}, {"current_state", 112}}});
        snapshot = {
            {"kind", "dbi.host-inspection"}, {"schema_version", 1}, {"tool_version", "0.1.0"}, {"read_only", true},
            {"capture", {{"started_at", "2026-09-24T00:00:00Z"}, {"finished_at", "2026-09-24T00:00:01Z"}, {"process_id", 123}}},
            {"os", {{"status", "ok"}, {"build", 26200}, {"ubr", 9457}, {"edition", "Professional"}, {"architecture", "x64"}}},
            {"token", {{"status", "ok"}, {"elevated", true}, {"administrator_enabled", true}, {"integrity_rid", 12288}}},
            {"languages", {{"status", "ok"}, {"installed", {"en-US", "ko-KR"}}, {"system_ui_language", 1042}}},
            {"packages", {{"status", "ok"}, {"records", records}, {"fingerprint", dbi::sha256(records.dump())}}},
            {"features", {{"status", "ok"}, {"records", Json::array({
                {{"name", "Containers"}, {"install_state", 2}},
                {{"name", "Containers-DisposableClientVM"}, {"install_state", 1}},
                {{"name", "Microsoft-Hyper-V-Hypervisor"}, {"install_state", 1}}})}}},
            {"servicing", {{"status", "ok"}, {"cbs_reboot_pending", false}}},
            {"binaries", {{"cmservice.dll", file('a')}}},
            {"recipes", {{"status", "ok"}, {"candidates", Json::array({{{"component", "recipe-9457"}, {"files", {{"Professional.xml", file('b')}}}}})}}},
            {"servicing_stacks", {{"status", "ok"}, {"candidates", Json::array({{{"component", "stack-9441"}, {"files", {{"wcp.dll", file('c')}}}}})}}},
            {"hcs", {{"status", "ok"}, {"systems", Json::array({{{"Id", "external-vm"}, {"State", "Running"}}})}}},
            {"consistency", {{"status", "ok"}}}
        };
        profile = {
            {"kind", "dbi.observation-profile"}, {"schema_version", 1}, {"id", "fixture-observation"}, {"execution_contract", "unverified"},
            {"os", {{"build", 26200}, {"ubr", 9457}, {"edition", "Professional"}, {"architecture", "x64"}}},
            {"binaries", {{"cmservice.dll", std::string(64, 'a')}}},
            {"recipe", {{"component", "recipe-9457"}, {"files", {{"Professional.xml", std::string(64, 'b')}}}}},
            {"servicing_stack", {{"component", "stack-9441"}, {"files", {{"wcp.dll", std::string(64, 'c')}}}}},
            {"environment", {{"packages_fingerprint", dbi::sha256(records.dump())}, {"installed_languages", {"en-US", "ko-KR"}}, {"system_ui_language", 1042}}}
        };
    }
    Json plan(bool offline = false) const { return dbi::plan_image(snapshot, {profile}, offline); }
};
Json scope_assets() {
    return {{"kind", "dbi.automation-assets"}, {"version", 1}, {"viewer_listener", true}, {"viewer_listener_contract", 7},
        {"state_sha256", std::string(64, 'c')}, {"answer_sha256", std::string(64, 'd')},
        {"uses_existing_sandbox", false}, {"credentials", false},
        {"inputs", Json::array({{{"relative", "Windows\\System32\\WorkspaceAgent.exe"}, {"source", "C:/package/WorkspaceAgent.exe"}, {"sha256", std::string(64, 'a')}},
                               {{"relative", "Windows\\System32\\WorkspaceSession.exe"}, {"source", "C:/package/WorkspaceSession.exe"}, {"sha256", std::string(64, 'b')}}})}};
}
Json contract(const std::string& id, const std::string& profile_id, const std::string& status, bool execution_supported = false) {
    Json record = {{"kind", "dbi.contract-draft"}, {"schema_version", 1}, {"profile_id", profile_id}, {"execution_supported", execution_supported}};
    for (const auto* part : {"build_contract", "boot_contract", "guest_session_contract"}) record[part] = {{"status", status}};
    if (execution_supported) record["execution_scope"] = {{"version", 2}, {"viewer_listener", true}, {"host_execution_context", "administrator_high"},
        {"automation_inputs_sha256", dbi::automation_scope_fingerprint(scope_assets())}};
    return {{"id", id}, {"record", record}};
}
// Replaces recipe candidates with WinSxS-style names; an empty winner means no CBS winner was observed.
void with_components(Json& snapshot, const std::vector<std::string>& versions, const std::string& winner) {
    Json candidates = Json::array();
    for (const auto& version : versions)
        candidates.push_back({{"component", "amd64_microsoft-windows-professional-config_31bf3856ad364e35_" + version + "_none_0123456789abcdef"}, {"files", {{"Professional.xml", file('b')}}}});
    snapshot["recipes"]["candidates"] = candidates;
    if (winner.empty()) snapshot["recipes"]["winner"] = {{"status", "error"}};
    else snapshot["recipes"]["winner"] = {{"status", "ok"}, {"key", "family"}, {"versions", Json::array({winner})}, {"source", "fixture"}};
}
}

int main() {
    int passed = 0;
    auto test = [&](const char* name, const std::function<void()>& body) {
        try { body(); ++passed; std::cout << "PASS " << name << '\n'; }
        catch (const std::exception& e) { std::cerr << "FAIL " << name << ": " << e.what() << '\n'; throw; }
    };
    try {
        test("observation does not authorize generation", [] {
            Fixture f; const auto p = f.plan();
            expect(p.at("profile").at("status") == "observation_match", "baseline should match");
            expect(p.at("image_key").is_string(), "candidate key required");
            expect(p.at("can_execute") == false && blocked_by(p, "generation_contract_unverified") &&
                p.at("executor").at("requires_live_verified_contract") == true, "Unverified hosts must remain non-executable");
            expect(p.at("resource_policy").at("adopt_existing_resources") == false, "foreign resources must not be adopted");
        });
        test("runtime identifiers and paths do not change image key", [] {
            Fixture f; const auto before = f.plan();
            f.snapshot["capture"] = {{"process_id", 999}, {"started_at", "later"}};
            f.snapshot["windows_directory"] = "D:/Windows";
            f.snapshot["binaries"]["cmservice.dll"]["path"] = "D:/Windows/cmservice.dll";
            f.snapshot["hcs"]["systems"][0]["Id"] = "different-external-vm";
            expect(before.at("image_key") == f.plan().at("image_key"), "volatile values polluted image key");
        });
        test("newer host build reports a stale profile", [] {
            Fixture f; f.snapshot["os"]["ubr"] = 9458; const auto p = f.plan();
            expect(p.at("profile").at("status") == "stale" && p.at("profile").at("id") == "fixture-observation" && blocked_by(p, "profile_stale") &&
                !blocked_by(p, "unsupported_host_profile") && p.at("image_key").is_null(), "newer build not reported as stale");
        });
        test("newer major build is also stale", [] { Fixture f; f.snapshot["os"]["build"] = 26300; f.snapshot["os"]["ubr"] = 1; expect(blocked_by(f.plan(), "profile_stale"), "newer build not stale"); });
        test("stale picks the newest older profile", [] {
            Fixture f; auto newer = f.profile; newer["id"] = "fixture-9450"; newer["os"]["ubr"] = 9450;
            auto oldest = f.profile; oldest["id"] = "fixture-9000"; oldest["os"]["ubr"] = 9000;
            f.snapshot["os"]["ubr"] = 9460;
            for (const auto& order : {std::vector<Json>{oldest, f.profile, newer}, std::vector<Json>{f.profile, newer, oldest}, std::vector<Json>{newer, oldest, f.profile}})
                expect(dbi::plan_image(f.snapshot, order, false).at("profile").at("id") == "fixture-observation", "stale did not choose the closest older profile");
        });
        test("older host build is unsupported", [] {
            Fixture f; f.snapshot["os"]["ubr"] = 9456; const auto p = f.plan();
            expect(blocked_by(p, "unsupported_host_profile") && !blocked_by(p, "profile_stale") && p.at("profile").at("status") == "unmatched" && p.at("image_key").is_null(), "older build accepted");
        });
        test("different edition is never stale", [] { Fixture f; f.snapshot["os"]["edition"] = "Enterprise"; f.snapshot["os"]["ubr"] = 9458; expect(blocked_by(f.plan(), "unsupported_host_profile"), "edition drift treated as stale"); });
        test("binary drift rejects reuse", [] { Fixture f; f.snapshot["binaries"]["cmservice.dll"]["sha256"] = std::string(64, 'd'); const auto p = f.plan(); expect(blocked_by(p, "file_identity_mismatch") && p.at("image_key").is_null(), "binary drift accepted"); });
        test("missing recipe rejects reuse", [] { Fixture f; f.snapshot["recipes"]["candidates"] = Json::array(); const auto p = f.plan(); expect(blocked_by(p, "file_identity_mismatch") && p.at("image_key").is_null(), "missing recipe accepted"); });
        test("package changes invalidate baseline", [] {
            Fixture f; const auto before = f.plan();
            f.snapshot["packages"]["records"][0]["current_state"] = 96;
            f.snapshot["packages"]["fingerprint"] = dbi::sha256(f.snapshot["packages"]["records"].dump());
            const auto p = f.plan(); expect(blocked_by(p, "environment_drift") && p.at("image_key").is_null() && before.at("host_fingerprint") != p.at("host_fingerprint"), "package drift ignored");
        });
        test("language changes invalidate baseline", [] { Fixture f; f.snapshot["languages"]["installed"].push_back("ja-JP"); expect(blocked_by(f.plan(), "environment_drift"), "language drift ignored"); });
        test("system UI language changes invalidate baseline", [] { Fixture f; f.snapshot["languages"]["system_ui_language"] = 1033; expect(blocked_by(f.plan(), "environment_drift") && f.plan().at("image_key").is_null(), "default UI language drift ignored"); });
        test("unavailable feature inventory prevents key publication", [] { Fixture f; f.snapshot["features"] = {{"status", "error"}}; const auto p = f.plan(); expect(blocked_by(p, "inspection_incomplete") && p.at("image_key").is_null(), "incomplete image inputs accepted"); });
        test("disabled unrelated Containers feature is allowed", [] { Fixture f; expect(!blocked_by(f.plan(), "required_feature_unavailable"), "incorrectly requires full Containers feature"); });
        test("Sandbox execution does not require the separate Hyper-V role", [] {
            Fixture f;
            const auto enabled = f.plan();
            f.snapshot["features"]["records"][2]["install_state"] = 2;
            const auto disabled = f.plan();
            expect(enabled.at("host_fingerprint") != disabled.at("host_fingerprint") &&
                enabled.at("image_key") != disabled.at("image_key"), "Hyper-V inventory drift reused the previous image key");
            const auto records = std::vector<Json>{contract("windows-26200.9457-x64", "fixture-observation", "verified", true)};
            expect(dbi::plan_image(f.snapshot, {f.profile}, false, records).at("can_execute") == true,
                "disabled Hyper-V role incorrectly blocks a verified Sandbox host");
            expect(f.plan().at("can_execute") == false && blocked_by(f.plan(), "generation_contract_unverified"),
                "Sandbox feature substituted for execution evidence");
            f.snapshot["hcs"] = {{"status", "error"}, {"result_hresult", "0x80070005"}};
            const auto unavailable = dbi::plan_image(f.snapshot, {f.profile}, false, records);
            expect(unavailable.at("can_execute") == false && blocked_by(unavailable, "hcs_query_failed"),
                "verified contract bypassed HCS access failure");
        });
        test("Sandbox must be explicitly enabled even with verified contracts", [] {
            const auto records = std::vector<Json>{contract("windows-26200.9457-x64", "fixture-observation", "verified", true)};
            for (const auto state : {2, 3, 4}) {
                Fixture f; f.snapshot["features"]["records"][1]["install_state"] = state;
                const auto plan = dbi::plan_image(f.snapshot, {f.profile}, false, records);
                expect(plan.at("can_execute") == false && blocked_by(plan, "required_feature_unavailable"),
                    "non-enabled Sandbox accepted");
            }
            Fixture f; f.snapshot["features"]["records"].erase(1);
            const auto missing = dbi::plan_image(f.snapshot, {f.profile}, false, records);
            expect(missing.at("can_execute") == false && blocked_by(missing, "required_feature_unavailable"),
                "missing Sandbox inventory accepted");
        });
        test("required feature is distinguished", [] { Fixture f; f.snapshot["features"]["records"][1]["install_state"] = 2; expect(blocked_by(f.plan(), "required_feature_unavailable"), "missing Sandbox feature ignored"); });
        test("HCS access failure is preserved", [] { Fixture f; f.snapshot["hcs"] = {{"status", "error"}, {"result_hresult", "0x80070005"}}; expect(blocked_by(f.plan(), "hcs_query_failed"), "HCS failure ignored"); });
        test("non-admin is a blocker", [] { Fixture f; f.snapshot["token"]["elevated"] = false; expect(blocked_by(f.plan(), "administrator_required"), "non-admin accepted"); });
        test("servicing change prevents key publication", [] { Fixture f; f.snapshot["consistency"]["status"] = "changed"; const auto p = f.plan(); expect(blocked_by(p, "inspection_incomplete") && p.at("image_key").is_null(), "inconsistent capture accepted"); });
        test("pending reboot blocks generation", [] { Fixture f; f.snapshot["servicing"]["cbs_reboot_pending"] = true; expect(blocked_by(f.plan(), "servicing_reboot_pending"), "pending servicing ignored"); });
        test("offline snapshot never becomes live authorization", [] { Fixture f; const auto p = f.plan(true); expect(p.at("source") == "offline_snapshot" && blocked_by(p, "offline_snapshot") && p.at("can_execute") == false, "offline snapshot accepted as live"); });
        test("ambiguous profiles are rejected", [] { Fixture f; auto other = f.profile; other["id"] = "other"; const auto p = dbi::plan_image(f.snapshot, {f.profile, other}, false); expect(blocked_by(p, "ambiguous_profile") && p.at("image_key").is_null(), "ambiguous profile selected"); });
        test("package order does not affect canonical identity", [] {
            Fixture f; const auto before = f.plan();
            std::reverse(f.snapshot["packages"]["records"].begin(), f.snapshot["packages"]["records"].end());
            f.snapshot["packages"]["fingerprint"] = dbi::sha256(f.snapshot["packages"]["records"].dump());
            expect(before.at("image_key") == f.plan().at("image_key"), "package order affected identity");
        });
        test("inconsistent fingerprint is invalid input", [] {
            Fixture f; f.snapshot["packages"]["fingerprint"] = std::string(64, 'f');
            bool rejected = false; try { (void)f.plan(); } catch (const dbi::Error& e) { rejected = e.code() == "invalid_snapshot"; }
            expect(rejected, "forged package digest accepted");
        });
        test("malformed snapshot is rejected", [] {
            Fixture f; f.snapshot["os"].erase("build");
            bool rejected = false; try { (void)f.plan(); } catch (const dbi::Error& e) { rejected = e.code() == "invalid_snapshot"; }
            expect(rejected, "missing version accepted");
        });
        test("observation cannot claim a verified executable ABI", [] {
            Fixture f; f.profile["execution_contract"] = "verified";
            bool rejected = false; try { (void)f.plan(); } catch (const dbi::Error& e) { rejected = e.code() == "invalid_profile"; }
            expect(rejected, "verified execution claim accepted");
        });
        test("missing contract record keeps execution unverified", [] {
            Fixture f; const auto p = f.plan();
            expect(p.at("contract").at("status") == "missing" && p.at("profile").at("execution_contract") == "unverified", "missing contract accepted");
        });
        test("unverified contract record stays unverified", [] {
            Fixture f; const auto p = dbi::plan_image(f.snapshot, {f.profile}, false, {contract("windows-26200.9457-x64", "fixture-observation", "unverified")});
            expect(p.at("contract").at("status") == "recorded" && p.at("contract").at("applies") == true && p.at("profile").at("execution_contract") == "unverified" &&
                blocked_by(p, "generation_contract_unverified"), "unverified record promoted");
        });
        test("live exact verified contract permits explicit workspace start", [] {
            Fixture f; const auto p = dbi::plan_image(f.snapshot, {f.profile}, false, {contract("windows-26200.9457-x64", "fixture-observation", "verified", true)});
            expect(p.at("profile").at("execution_contract") == "verified_candidate" && p.at("can_execute") == true &&
                !blocked_by(p, "generation_contract_unverified") && !blocked_by(p, "independent_boot_unverified") && !blocked_by(p, "background_gui_unverified"), "verified record handling");
        });
        test("verified parts without execution_supported stay unverified", [] {
            Fixture f; const auto p = dbi::plan_image(f.snapshot, {f.profile}, false, {contract("windows-26200.9457-x64", "fixture-observation", "verified")});
            expect(p.at("profile").at("execution_contract") == "unverified" && !blocked_by(p, "generation_contract_unverified") && blocked_by(p, "execution_not_supported"), "execution_supported ignored");
        });
        test("trial contract is eligible but never executable without explicit consent", [] {
            Fixture f; auto record = contract("windows-26200.9457-x64", "fixture-observation", "trial", true);
            record["record"]["trial"] = {{"decision", "D-20261028-01"}};
            const auto p = dbi::plan_image(f.snapshot, {f.profile}, false, {record});
            expect(p.at("can_execute") == false && blocked_by(p, "generation_contract_unverified") &&
                p.at("trial").at("eligible") == true && p.at("trial").at("accepted") == false &&
                p.at("profile").at("execution_contract") == "unverified", "trial record treated as verified");
            expect(dbi::accept_trial(p, false) == p && !dbi::plan_permits(p), "trial accepted without consent");
            const auto accepted = dbi::accept_trial(p, true);
            expect(accepted.at("can_execute") == false && accepted.at("status") == "blocked" &&
                accepted.at("trial").at("accepted") == true && dbi::plan_permits(accepted) &&
                blocked_by(accepted, "generation_contract_unverified"), "explicit trial consent not honoured or plan rewritten");
            auto no_scope = record; no_scope["record"].erase("execution_scope");
            expect(dbi::plan_image(f.snapshot, {f.profile}, false, {no_scope}).at("trial").at("eligible") == false,
                "trial without an execution scope accepted");
            expect(dbi::plan_image(f.snapshot, {f.profile}, true, {record}).at("trial").at("eligible") == false,
                "trial accepted from an offline snapshot");
            auto no_decision = contract("windows-26200.9457-x64", "fixture-observation", "trial", true);
            const auto q = dbi::plan_image(f.snapshot, {f.profile}, false, {no_decision});
            expect(q.at("trial").at("eligible") == false && dbi::accept_trial(q, true).at("can_execute") == false,
                "trial without a named decision accepted");
            auto unsupported = contract("windows-26200.9457-x64", "fixture-observation", "trial", false);
            unsupported["record"]["trial"] = {{"decision", "D-20261028-01"}};
            expect(dbi::plan_image(f.snapshot, {f.profile}, false, {unsupported}).at("trial").at("eligible") == false,
                "trial without execution_supported accepted");
            auto mixed = contract("windows-26200.9457-x64", "fixture-observation", "unverified", true);
            mixed["record"]["trial"] = {{"decision", "D-20261028-01"}};
            expect(dbi::plan_image(f.snapshot, {f.profile}, false, {mixed}).at("trial").at("eligible") == false,
                "unverified parts accepted as trial");
            Fixture g; g.snapshot["token"]["elevated"] = false;
            expect(dbi::plan_image(g.snapshot, {g.profile}, false, {record}).at("trial").at("eligible") == false,
                "trial bypassed a non-contract blocker");
        });
        test("supported contract without an enforceable scope remains blocked", [] {
            Fixture f; auto record = contract("windows-26200.9457-x64", "fixture-observation", "verified", true);
            for (const auto& bad : {Json(), Json{{"version", 1}, {"viewer_listener", true}},
                                   Json{{"version", 1}, {"viewer_listener", false}, {"automation_inputs_sha256", std::string(64, 'a')}}}) {
                record["record"]["execution_scope"] = bad;
                const auto plan = dbi::plan_image(f.snapshot, {f.profile}, false, {record});
                expect(plan.at("can_execute") == false && blocked_by(plan, "execution_scope_unverified"), "unsupported execution scope accepted");
            }
        });
        test("execution scope binds payload, settings and viewer mode", [] {
            Fixture f;
            const auto plan = dbi::plan_image(f.snapshot, {f.profile}, false,
                {contract("windows-26200.9457-x64", "fixture-observation", "verified", true)});
            const auto assets = scope_assets();
            dbi::require_execution_scope(plan, assets, true);
            expect(dbi::execution_image_key(plan, assets, true) !=
                dbi::sha256(plan.at("image_key").get<std::string>() + assets.dump()), "old context-free cache key reused");
            auto relocated = assets;
            for (auto& item : relocated["inputs"]) item["source"] = "D:/relocated/package.exe";
            std::reverse(relocated["inputs"].begin(), relocated["inputs"].end());
            dbi::require_execution_scope(plan, relocated, true);
            // The package's folder is not part of the image: unpacking it elsewhere reuses the layer.
            expect(dbi::execution_image_key(plan, relocated, true) == dbi::execution_image_key(plan, assets, true),
                   "moving the package changed the image key (a new layer per folder)");
            // The legacy formula must not drift: images prepared before 2026-10-30 are found by it (L0 b256283a).
            expect(dbi::legacy_execution_image_key(plan, assets, true) == "ec6eafb312446bac470a78c15c36be07c606c0cdbcf27c4545f4a71d567e047c",
                   "legacy image key formula changed (images prepared before 2026-10-30 would no longer be found)");
            expect(dbi::legacy_execution_image_key(plan, relocated, true) != dbi::legacy_execution_image_key(plan, assets, true) &&
                   dbi::legacy_execution_image_key(plan, assets, true) != dbi::execution_image_key(plan, assets, true),
                   "the legacy key is the location-dependent one");
            auto other_contents = assets;
            other_contents["inputs"][0]["sha256"] = std::string(64, '9');
            expect([&] { try { dbi::require_execution_scope(plan, other_contents, true); return false; } catch (const dbi::Error&) { return true; } }(),
                   "different input contents shared an image key");
            const auto rejected = [&](const Json& candidate, bool viewer) {
                try { dbi::require_execution_scope(plan, candidate, viewer); }
                catch (const dbi::Error&) { return true; }
                return false;
            };
            auto changed = assets; changed["inputs"][0]["sha256"] = std::string(64, 'e');
            expect(rejected(changed, true), "changed executable reused approval");
            changed = assets; changed["viewer_listener_contract"] = 8;
            expect(rejected(changed, true), "changed guest contract reused approval");
            changed = assets; changed["answer_sha256"] = std::string(64, 'e');
            expect(rejected(changed, true), "changed setup instructions reused approval");
            changed = assets; changed["inputs"].erase(0);
            expect(rejected(changed, true), "missing payload reused approval");
            changed = assets; changed["inputs"].push_back(changed["inputs"][0]);
            expect(rejected(changed, true), "duplicate payload accepted");
            expect(rejected(assets, false), "unvalidated viewer-disabled mode accepted");
            bool refused = false;
            try { dbi::require_execution_scope(f.plan(), assets, true); } catch (const dbi::Error&) { refused = true; }
            expect(refused, "payload scope bypassed the host contract");
        });
        test("scope v3 pins the run-time payload apart from the layer", [] {
            Fixture f; auto record = contract("windows-26200.9457-x64", "fixture-observation", "verified", true);
            auto assets = scope_assets(); assets["layout"] = "boot-payload-1";
            const std::string payload(64, '7');
            record["record"]["execution_scope"] = {{"version", 3}, {"viewer_listener", true}, {"host_execution_context", "administrator_high"},
                {"automation_inputs_sha256", dbi::automation_scope_fingerprint(assets)}, {"payload_sha256", payload}};
            const auto plan = dbi::plan_image(f.snapshot, {f.profile}, false, {record});
            expect(plan.at("can_execute") == true, "valid v3 scope blocked");
            dbi::require_execution_scope(plan, assets, true, payload);
            const auto rejected = [&](const Json& candidate, const std::string& digest) {
                try { dbi::require_execution_scope(plan, candidate, true, digest); } catch (const dbi::Error&) { return true; }
                return false;
            };
            expect(rejected(assets, std::string(64, '8')) && rejected(assets, ""), "other or missing payload accepted");
            expect(rejected(scope_assets(), payload), "legacy in-layer agent accepted under v3");
            // The image key ignores the payload digest: a new agent reuses the layer.
            auto other = record; other["record"]["execution_scope"]["payload_sha256"] = std::string(64, '8');
            const auto other_plan = dbi::plan_image(f.snapshot, {f.profile}, false, {other});
            expect(dbi::execution_image_key(plan, assets, true, payload) ==
                   dbi::execution_image_key(other_plan, assets, true, std::string(64, '8')), "payload changed the image key");
            auto legacy = contract("windows-26200.9457-x64", "fixture-observation", "verified", true);
            const auto legacy_plan = dbi::plan_image(f.snapshot, {f.profile}, false, {legacy});
            bool refused = false;
            try { dbi::require_execution_scope(legacy_plan, assets, true, payload); } catch (const dbi::Error&) { refused = true; }
            expect(refused, "v2 scope accepted a boot-layout layer");
            auto bad = record; bad["record"]["execution_scope"].erase("payload_sha256");
            expect(blocked_by(dbi::plan_image(f.snapshot, {f.profile}, false, {bad}), "execution_scope_unverified"), "v3 without payload accepted");
        });
        test("scope v4 runs any product version as a trial and keeps the v3 layer key", [] {
            Fixture f;
            auto assets = scope_assets(); assets["layout"] = "boot-payload-1";
            const std::string payload(64, '7');
            const Json v4_scope = {{"version", 4}, {"viewer_listener", true}, {"host_execution_context", "administrator_high"}};
            const auto trial = [&](const Json& scope, const char* decision) {
                auto record = contract("windows-26200.9457-x64", "fixture-observation", "trial", true);
                record["record"]["trial"] = {{"decision", decision}};
                record["record"]["execution_scope"] = scope;
                return record;
            };
            // The shipped 26200.9711 shape: every part a trial, a named decision, scope v4.
            const auto eligible = dbi::plan_image(f.snapshot, {f.profile}, false, {trial(v4_scope, "D-20261103-01")});
            expect(eligible.at("can_execute") == false && eligible.at("trial").at("eligible") == true &&
                   eligible.at("profile").at("execution_contract") == "unverified", "a v4 trial record is not a plain trial");
            expect(!dbi::plan_permits(eligible), "a v4 trial ran without consent");
            const auto v4_plan = dbi::accept_trial(eligible, true);
            expect(dbi::plan_permits(v4_plan), "a v4 trial was not permitted with consent");
            const auto v3_plan = dbi::accept_trial(dbi::plan_image(f.snapshot, {f.profile}, false, {trial(
                {{"version", 3}, {"viewer_listener", true}, {"host_execution_context", "administrator_high"},
                 {"automation_inputs_sha256", dbi::automation_scope_fingerprint(assets)}, {"payload_sha256", payload}}, "D-20261028-04")}), true);
            const auto accepted = [&](const Json& candidate, const std::string& digest, bool viewer = true) {
                try { dbi::require_execution_scope(v4_plan, candidate, viewer, digest); return true; } catch (const dbi::Error&) { return false; }
            };
            // Any payload digest and any layer inputs: the record pins no product version.
            expect(accepted(assets, payload) && accepted(assets, std::string(64, '8')), "v4 refused another agent payload");
            auto newer = assets; newer["inputs"][0]["sha256"] = std::string(64, 'e');
            expect(accepted(newer, payload), "v4 refused changed layer inputs");
            // Still: a payload must be there, the boot layout, the viewer mode, and well-formed inputs.
            expect(!accepted(assets, "") && !accepted(assets, "not-a-digest"), "v4 ran without a payload");
            expect(!accepted(scope_assets(), payload), "v4 accepted the legacy in-layer agent");
            expect(!accepted(assets, payload, false), "v4 accepted the unvalidated viewer-disabled mode");
            auto duplicated = assets; duplicated["inputs"].push_back(duplicated["inputs"][0]);
            expect(!accepted(duplicated, payload), "v4 accepted duplicate inputs");
            // What no product version may change: never the user's existing Sandbox, never credentials.
            auto sandbox = assets; sandbox["uses_existing_sandbox"] = true;
            auto credentials = assets; credentials["credentials"] = true;
            auto undeclared = assets; undeclared.erase("credentials");
            expect(!accepted(sandbox, payload) && !accepted(credentials, payload) && !accepted(undeclared, payload),
                   "v4 accepted inputs that use the existing Sandbox or carry credentials");
            // A manifest of the wrong shape (a damaged record) is refused by code, never as a JSON type error.
            const auto refusal = [&](const Json& candidate) -> std::string {
                try { dbi::require_execution_scope(v4_plan, candidate, true, payload); return "accepted"; }
                catch (const dbi::Error& error) { return error.code(); }
                catch (const std::exception&) { return "json_type_error"; }
            };
            for (const auto& [name, value] : {std::pair<const char*, Json>{"layout", 1}, {"uses_existing_sandbox", "false"},
                                              {"credentials", 0}, {"viewer_listener", "true"}}) {
                auto bad = assets; bad[name] = value;
                expect(refusal(bad) == "execution_scope_mismatch", "a wrong-typed asset field was not refused as a scope mismatch");
            }
            for (const auto& [name, value] : {std::pair<const char*, Json>{"kind", 5}, {"version", "1"}}) {
                auto bad = assets; bad[name] = value;
                expect(refusal(bad) == "invalid_execution_inputs", "a wrong-typed asset manifest was not refused as invalid inputs");
            }
            // The same layer as under the v3 record it replaces (no new layer for an existing image), for both keys.
            const auto key = dbi::execution_image_key(v4_plan, assets, true, std::string(64, '8'));
            expect(key == dbi::execution_image_key(v3_plan, assets, true, payload), "v4 keyed a different layer than v3 for the same inputs");
            expect(dbi::legacy_execution_image_key(v4_plan, assets, true, std::string(64, '8')) == dbi::legacy_execution_image_key(v3_plan, assets, true, payload),
                   "v4 changed the legacy (pre-2026-10-30) image key");
            // The current formula must not drift either: every PC's layer is found by it (pinned like the legacy one above).
            const std::string drift = "current image key formula changed (every prepared layer would be rebuilt): " + key;
            expect(key == "c57739781f311899835fba2e1634f15123c9a3e5e3984fb0890a157e42a3428c", drift.c_str());
            // Changed layer inputs key a layer of their own.
            expect(dbi::execution_image_key(v4_plan, newer, true, payload) != key, "changed layer inputs reused the old layer");
            // A v4 record carries nothing else: a stray pin makes it an invalid scope, not a half-pinned one.
            for (const auto& [field, value] : {std::pair<const char*, Json>{"payload_sha256", payload},
                                               {"automation_inputs_sha256", dbi::automation_scope_fingerprint(assets)},
                                               {"viewer_listener", false}, {"version", 4294967300ULL}}) {
                auto bad = v4_scope; bad[field] = value;
                expect(dbi::plan_image(f.snapshot, {f.profile}, false, {trial(bad, "D-20261103-01")}).at("trial").at("eligible") == false,
                       "an invalid v4 scope ran as a trial");
            }
            // Verification still pins the product version: a verified v4 record runs nothing (not even as a trial).
            auto verified = contract("windows-26200.9457-x64", "fixture-observation", "verified", true);
            verified["record"]["execution_scope"] = v4_scope;
            const auto verified_plan = dbi::plan_image(f.snapshot, {f.profile}, false, {verified});
            expect(verified_plan.at("can_execute") == false && blocked_by(verified_plan, "execution_scope_unverified") &&
                   verified_plan.at("trial").at("eligible") == false && verified_plan.at("profile").at("execution_contract") == "unverified",
                   "a verified v4 record let every package run without the trial");
            bool refused = false;
            try { dbi::require_execution_scope(f.plan(), assets, true, payload); } catch (const dbi::Error&) { refused = true; }
            expect(refused, "v4 scope bypassed the host contract");
        });
        test("High execution scope refuses SYSTEM, Medium and unknown token level", [] {
            const auto record = contract("windows-26200.9457-x64", "fixture-observation", "verified", true);
            for (const auto level : {8192, 16384, 20480}) {
                Fixture f; f.snapshot["token"]["integrity_rid"] = level;
                const auto plan = dbi::plan_image(f.snapshot, {f.profile}, false, {record});
                expect(!plan.at("can_execute").get<bool>() && blocked_by(plan, "execution_identity_mismatch"), "caller outside High context admitted");
            }
            Fixture f; f.snapshot["token"].erase("integrity_rid");
            expect(blocked_by(dbi::plan_image(f.snapshot, {f.profile}, false, {record}), "execution_identity_mismatch"), "unknown integrity admitted");
        });
        test("partial verification removes only its own blocker", [] {
            Fixture f; auto record = contract("windows-26200.9457-x64", "fixture-observation", "unverified", true);
            record["record"]["build_contract"]["status"] = "verified";
            const auto p = dbi::plan_image(f.snapshot, {f.profile}, false, {record});
            expect(!blocked_by(p, "generation_contract_unverified") && blocked_by(p, "independent_boot_unverified") && blocked_by(p, "background_gui_unverified") &&
                p.at("profile").at("execution_contract") == "unverified", "partial contract handling");
        });
        test("winner prefix parsing handles boundary names", [] {
            expect(dbi::winner_prefix("amd64_microsoft-windows-servicingstack_31bf3856ad364e35_10.0.26100.9441_none_a5253a19774da03c") ==
                "amd64_microsoft-windows-servicingstack_31bf3856ad364e35_none_", "normal name");
            expect(dbi::winner_prefix("x86_name_pkt_1.0.0.0_en-us_hash") == "x86_name_pkt_en-us_", "culture name");
            expect(dbi::winner_prefix("amd64_a_b_pkt_1.0.0.0_none_hash") == "amd64_a_b_pkt_none_", "underscore in name");
            for (const auto* bad : {"x_y_z_w", "a_b_c_d_e", "_a_b_c_d_e", "a_b_c_d_e_", "a__c_d_e_f", ""})
                expect(dbi::winner_prefix(bad).empty() && dbi::component_version(bad).empty(), bad);
        });
        test("observed_at is copied only from valid UTC timestamps", [] {
            for (const auto* good : {"2026-09-24T00:00:01Z", "2026-09-24T00:00:01.5Z", "2026-09-24T00:00:01.123Z"}) {
                Fixture f; f.snapshot["capture"]["finished_at"] = good; expect(dbi::generate_profile(f.snapshot).value("observed_at", "") == good, good);
            }
            for (const auto* bad : {"2026-09-24T00:00:01.Z", "2026-09-24T00:00:01.1234Z", "2026-99-99T00:00:01Z", "2026-09-24 00:00:01Z", "later"}) {
                Fixture f; f.snapshot["capture"]["finished_at"] = bad; expect(!dbi::generate_profile(f.snapshot).contains("observed_at"), bad);
            }
        });
        test("unknown architectures cannot become profiles", [] {
            Fixture f; f.snapshot["os"]["architecture"] = "x64\\..\\..\\x";
            bool rejected = false; try { (void)f.plan(); } catch (const dbi::Error& e) { rejected = e.code() == "invalid_snapshot"; }
            expect(rejected, "path-like architecture accepted");
            Fixture g; g.snapshot["os"]["architecture"] = "unknown";
            rejected = false; try { (void)dbi::generate_profile(g.snapshot); } catch (const dbi::Error& e) { rejected = e.code() == "invalid_profile"; }
            expect(rejected, "unknown architecture profiled");
            Fixture h; h.profile["environment"]["installed_languages"] = {"ko-KR", "ko-KR"};
            rejected = false; try { (void)h.plan(); } catch (const dbi::Error& e) { rejected = e.code() == "invalid_profile"; }
            expect(rejected, "duplicate profile language accepted");
        });
        test("contract record for another build does not apply", [] {
            Fixture f; const auto p = dbi::plan_image(f.snapshot, {f.profile}, false, {contract("windows-26200.9456-x64", "fixture-observation", "verified")});
            expect(p.at("contract").at("status") == "missing" && p.at("profile").at("execution_contract") == "unverified", "other build contract applied");
        });
        test("contract record needs the matched profile and unchanged inputs", [] {
            Fixture f; auto p = dbi::plan_image(f.snapshot, {f.profile}, false, {contract("windows-26200.9457-x64", "other-profile", "verified")});
            expect(p.at("contract").at("applies") == false && p.at("profile").at("execution_contract") == "unverified", "foreign profile contract applied");
            f.snapshot["languages"]["system_ui_language"] = 1033;
            p = dbi::plan_image(f.snapshot, {f.profile}, false, {contract("windows-26200.9457-x64", "fixture-observation", "verified")});
            expect(p.at("contract").at("applies") == false && p.at("profile").at("execution_contract") == "unverified", "drifted host used verified contract");
        });
        test("generated profile matches its own snapshot", [] {
            Fixture f; const auto generated = dbi::generate_profile(f.snapshot);
            const auto p = dbi::plan_image(f.snapshot, {generated}, false);
            expect(p.at("profile").at("status") == "observation_match" && p.at("image_key").is_string() && generated.at("execution_contract") == "unverified", "generated profile does not match");
            expect(generated.at("id") == "windows-26200.9457-professional-x64-en-US+ko-KR", "unexpected generated id");
            expect(dbi::profile_differences(f.profile, generated).empty(), "fixture and generated pins differ");
        });
        test("generation selects the CBS winner, not the highest version", [] {
            Fixture f; with_components(f.snapshot, {"10.0.26100.9445", "10.0.26100.9457", "10.0.26100.9999"}, "10.0.26100.9457");
            const auto generated = dbi::generate_profile(f.snapshot);
            expect(dbi::component_version(generated.at("recipe").at("component")) == "10.0.26100.9457", "winner not selected");
        });
        test("multiple candidates without a winner need an explicit choice", [] {
            Fixture f; with_components(f.snapshot, {"10.0.26100.9445", "10.0.26100.9457"}, "");
            bool rejected = false; try { (void)dbi::generate_profile(f.snapshot); } catch (const dbi::Error& e) { rejected = e.code() == "component_selection_required"; }
            expect(rejected, "ambiguous recipe selected implicitly");
            const auto name = f.snapshot["recipes"]["candidates"][0]["component"].get<std::string>();
            expect(dbi::generate_profile(f.snapshot, {name, ""}).at("recipe").at("component") == name, "explicit recipe ignored");
        });
        test("winner matching no candidate is rejected", [] {
            Fixture f; with_components(f.snapshot, {"10.0.26100.9445"}, "10.0.26100.9457");
            bool rejected = false; try { (void)dbi::generate_profile(f.snapshot); } catch (const dbi::Error& e) { rejected = e.code() == "component_selection_required"; }
            expect(rejected, "non-winning candidate selected");
        });
        test("generation requires complete inputs", [] {
            Fixture f; f.snapshot["binaries"]["cmservice.dll"] = {{"status", "unavailable"}, {"path", "C:/Windows/example"}};
            bool rejected = false; try { (void)dbi::generate_profile(f.snapshot); } catch (const dbi::Error& e) { rejected = e.code() == "profile_inputs_incomplete"; }
            expect(rejected, "incomplete binary identity pinned");
            Fixture g; g.snapshot["consistency"]["status"] = "changed";
            rejected = false; try { (void)dbi::generate_profile(g.snapshot); } catch (const dbi::Error& e) { rejected = e.code() == "profile_inputs_incomplete"; }
            expect(rejected, "changing host pinned");
        });
        test("profile differences name the drifted groups", [] {
            Fixture f; auto other = f.profile; other["binaries"]["cmservice.dll"] = std::string(64, 'e');
            std::reverse(other["environment"]["installed_languages"].begin(), other["environment"]["installed_languages"].end());
            expect(dbi::profile_differences(f.profile, other) == Json::array({"binaries"}), "unexpected difference set");
        });
        test("a local profile replaces the shipped one for its OS (D-20261030-02)", [] {
            Fixture f; auto shipped = f.profile; shipped["environment"]["installed_languages"] = Json::array({"en-US"});  // another PC's baseline
            const auto drifted = dbi::plan_image(f.snapshot, dbi::merge_profiles({shipped}, {}), false);
            expect(blocked_by(drifted, "environment_drift") && drifted.at("profile").at("source") == "shipped", "another PC's baseline should drift");
            auto local = f.profile; local["id"] = "fixture-local";
            const auto merged = dbi::merge_profiles({shipped}, {local});
            expect(merged.size() == 1 && merged[0].at("record_source") == "local", "local profile did not replace the shipped one");
            const auto p = dbi::plan_image(f.snapshot, merged, false);
            expect(p.at("profile").at("status") == "observation_match" && p.at("profile").at("source") == "local" &&
                   p.at("profile").at("id") == "fixture-local", "local observation not used");
            auto other_build = shipped; other_build["os"]["ubr"] = 1; other_build["id"] = "other";
            expect(dbi::merge_profiles({other_build}, {local}).size() == 2, "a profile for another build was dropped");
        });
        test("local contracts are trials only and replace the shipped record", [] {
            auto local = contract("windows-26200.9457-x64", "fixture-observation", "trial", true);
            local["record"]["local"] = true;
            local["record"]["trial"] = {{"decision", "D-20261030-02"}};
            const auto shipped = contract("windows-26200.9457-x64", "fixture-observation", "verified", true);
            const auto merged = dbi::merge_contracts({shipped}, {local});
            expect(merged.size() == 1 && merged[0].at("source") == "local", "local record did not replace the shipped one");
            Fixture f;
            const auto p = dbi::plan_image(f.snapshot, dbi::merge_profiles({f.profile}, {}), false, merged);
            expect(p.at("contract").at("source") == "local" && p.at("contract").at("applies") == true &&
                   p.at("contract").value("shadowed_shipped", false), "local record not applied on the shipped observation");
            expect(p.at("can_execute") == false && blocked_by(p, "generation_contract_unverified"), "a local trial record made the build verified");
            const auto rejected = [](Json entry) {
                try { (void)dbi::merge_contracts({}, {entry}); } catch (const dbi::Error& e) { return e.code() == "invalid_local_contract"; }
                return false;
            };
            auto verified = local; verified["record"]["boot_contract"]["status"] = "verified";
            expect(rejected(verified), "a local record claimed a verified part");
            auto unnamed = local; unnamed["record"]["trial"] = {{"decision", ""}};
            expect(rejected(unnamed), "a local record without a decision accepted");
            auto unmarked = local; unmarked["record"].erase("local");
            expect(rejected(unmarked), "a record without local:true accepted as local");
            auto stringly = local; stringly["record"]["local"] = "true";
            expect(rejected(stringly), "a non-boolean local accepted (or threw a JSON type error)");
            expect(dbi::merge_contracts({shipped}, {}).at(0).at("source") == "shipped", "shipped source not marked");
        });
        test("a local observation runs only on a local record", [] {
            Fixture f; auto local = f.profile; local["record_source"] = "local";
            const auto shipped = dbi::merge_contracts({contract("windows-26200.9457-x64", "fixture-observation", "verified", true)}, {});
            const auto p = dbi::plan_image(f.snapshot, {local}, false, shipped);
            expect(p.at("profile").at("source") == "local" && p.at("contract").at("applies") == false && p.at("can_execute") == false,
                   "a shipped record applied to a PC's own observation");
        });

        test("a local trial still needs the per-request consent", [] {
            Fixture f;
            auto record = contract("windows-26200.9457-x64", "fixture-observation", "trial", true);
            record["record"]["local"] = true;
            record["record"]["trial"] = {{"decision", "D-20261030-02"}};
            const auto p = dbi::plan_image(f.snapshot, dbi::merge_profiles({}, {f.profile}), false, dbi::merge_contracts({}, {record}));
            expect(p.at("contract").at("applies") == true && p.at("can_execute") == false && p.at("trial").at("eligible") == true,
                   "a qualified local trial should be eligible and never executable on its own");
            expect(!dbi::plan_permits(dbi::accept_trial(p, false)), "a local trial ran without consent");
            expect(dbi::plan_permits(dbi::accept_trial(p, true)), "a consented local trial was refused");
        });
        test("the source of a profile never changes the image key", [] {
            Fixture f;
            const auto plain = dbi::plan_image(f.snapshot, {f.profile}, false).at("image_key");
            const auto shipped = dbi::plan_image(f.snapshot, dbi::merge_profiles({f.profile}, {}), false).at("image_key");
            const auto local = dbi::plan_image(f.snapshot, dbi::merge_profiles({f.profile}, {f.profile}), false).at("image_key");
            expect(plain.is_string() && plain == shipped && plain == local, "re-observing the same PC would prepare a new layer");
        });
        test("record sources: shipped records never run on a PC's own observation", [] {
            Fixture f;
            const auto shipped_contract = dbi::merge_contracts({contract("windows-26200.9457-x64", "fixture-observation", "verified", true)}, {});
            const auto p = dbi::plan_image(f.snapshot, dbi::merge_profiles({}, {f.profile}), false, shipped_contract);
            expect(p.at("contract").at("applies") == false && p.at("contract").at("not_applied_reason") == "record_source_mismatch" &&
                   p.at("can_execute") == false, "a shipped verified record ran on a PC's own observation");
            // A record that calls itself local is a trial wherever it was read from (here: no loader source).
            auto claimed = contract("windows-26200.9457-x64", "fixture-observation", "verified", true);
            claimed["record"]["local"] = true;
            const auto q = dbi::plan_image(f.snapshot, {f.profile}, false, {claimed});
            expect(q.at("contract").at("applies") == false && q.at("contract").at("not_applied_reason") == "local_record_not_trial" &&
                   q.at("can_execute") == false, "a local record claiming verified parts applied");
            auto explicit_no = contract("windows-26200.9457-x64", "fixture-observation", "verified", true);
            explicit_no["record"]["local"] = false;
            expect(dbi::plan_image(f.snapshot, {f.profile}, false, {explicit_no}).at("contract").at("applies") == true, "local:false refused");
        });
        test("local profiles replace by OS or id, and say what they hide", [] {
            Fixture f;
            auto same_id = f.profile; same_id["os"]["ubr"] = 1;  // another build, same id
            auto twin = f.profile; twin["id"] = "twin";          // same OS, another id
            const auto merged = dbi::merge_profiles({same_id, twin}, {f.profile});
            expect(merged.size() == 1 && merged[0].at("record_source") == "local" && merged[0].value("shadowed_shipped", false),
                   "shipped profiles with the same id or OS survived");
            expect(!dbi::merge_profiles({}, {f.profile})[0].contains("shadowed_shipped"), "a local profile hiding nothing said it did");
        });
        test("record folders on disk", [] {
            Fixture f;
            const auto root = fs::current_path() / (L"plan-records-" + std::to_wstring(GetCurrentProcessId()));
            fs::remove_all(root);
            struct Cleanup { fs::path p; ~Cleanup() { std::error_code e; fs::remove_all(p, e); } } cleanup{root};
            fs::create_directories(root / L"profiles");
            fs::create_directories(root / L"contracts");
            dbi::write_new_json(root / L"profiles" / L"windows-26200.9457-x64.json", f.profile);
            dbi::write_new_json(root / L"contracts" / L"windows-26200.9457-x64.json",
                                contract("windows-26200.9457-x64", "fixture-observation", "verified", true).at("record"));
            const auto none = dbi::load_profile_set(root);
            expect(none.size() == 1 && none[0].at("record_source") == "shipped" && dbi::load_contract_set(root).at(0).at("source") == "shipped",
                   "a missing local folder changed the shipped set");
            fs::create_directories(root / L"profiles.local");
            expect(dbi::load_profile_set(root).size() == 1, "an empty local folder changed the shipped set");
            const auto code_of = [](const std::function<void()>& body) {
                try { body(); } catch (const dbi::Error& e) { return std::string(e.code()) + "|" + e.what(); }
                return std::string();
            };
            auto declared = f.profile; declared["record_source"] = "shipped";
            dbi::write_new_json(root / L"profiles.local" / L"windows-26200.9457-x64.json", declared);
            const auto self_declared = code_of([&] { (void)dbi::load_profile_set(root); });
            expect(self_declared.starts_with("invalid_profile|") && self_declared.find("profiles.local") != std::string::npos,
                   "a profile file declared its own source, or the error does not name the local folder");
            fs::remove_all(root / L"profiles.local");
            dbi::write_new_json(root / L"profiles.local", Json::object());  // a file where the folder belongs
            expect(code_of([&] { (void)dbi::load_profile_set(root); }).starts_with("local_records_invalid|"), "a local file instead of a folder was ignored");
            fs::create_directories(root / L"contracts.local");
            dbi::write_new_json(root / L"contracts.local" / L"windows-26200.9457-x64.json",
                                contract("windows-26200.9457-x64", "fixture-observation", "verified", true).at("record"));
            const auto claimed = code_of([&] { (void)dbi::load_contract_set(root); });
            expect(claimed.starts_with("invalid_local_contract|") && claimed.find("contracts.local") != std::string::npos,
                   "a local record claiming verified parts was loaded");
        });
    } catch (...) { return 1; }
    std::cout << passed << " planner invariants passed\n"; return 0;
}
