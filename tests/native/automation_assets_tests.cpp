#include "image/automation_assets.hpp"
#include "image/build_runner.hpp"
#include "image/image_plan.hpp"
#include "runtime/workspace.hpp"
#include <fstream>
#include <iostream>

namespace {
int passed{};
void check(bool condition, const char* label) {
    if (!condition) throw std::runtime_error(label);
    ++passed;
    std::cout << "ok " << label << "\n";
}
template<class F> void rejects(F action, const char* label) {
    bool rejected{};
    try { action(); } catch (const dbi::Error&) { rejected = true; }
    check(rejected, label);
}
void make(const dbi::fs::path& path, const std::string& contents) {
    dbi::fs::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary);
    stream << contents;
    stream.close();
    if (!stream) throw std::runtime_error("fixture_write");
}
}
int main() {
    try {
        using namespace dbi;
        {
            // I-85: a block naming a module the layer lacks is removed; everything else is byte-identical.
            const std::string text = "<sysprepInformation><imaging exclude=\"\"><assemblyIdentity name=\"Keep\" version=\"1\"></assemblyIdentity>\r\n"
                "<sysprepModule methodName=\"A\" moduleName=\"$(runtime.system32)\\present.dll\"></sysprepModule></imaging>"
                "<imaging exclude=\"\"><assemblyIdentity name=\"Microsoft-Windows-Hyper-V\" version=\"1\"></assemblyIdentity>\r\n"
                "<sysprepModule methodName=\"B\" moduleName=\"$(runtime.system32)\\HyperVSysprepProvider.dll\"></sysprepModule></imaging>"
                "<imaging exclude=\"\"><assemblyIdentity name=\"Registry\" version=\"1\"></assemblyIdentity><registryActions/></imaging>"
                "</sysprepInformation>\r\n";
            const auto present = [](const std::string& module) { return module.find("HyperV") == std::string::npos; };
            Json removed;
            const auto filtered = image::filter_sysprep_actions(text, present, removed);
            check(filtered.find("HyperVSysprepProvider") == std::string::npos && filtered.find("present.dll") != std::string::npos &&
                  filtered.find("name=\"Registry\"") != std::string::npos, "missing-module block removed, others kept");
            check(removed.size() == 1 && removed[0].at("assembly") == "Microsoft-Windows-Hyper-V" &&
                  removed[0].at("modules").size() == 1, "removed block reported with its assembly and module");
            Json none;
            check(image::filter_sysprep_actions(text, [](const std::string&) { return true; }, none) == text && none.empty(),
                  "all modules present leaves the file byte-identical");
            check(image::filter_sysprep_actions("<action/>\n", present, none) == "<action/>\n", "file without blocks unchanged");
            rejects([&] { (void)image::filter_sysprep_actions("<imaging><imaging></imaging>", present, none); }, "nested/unbalanced blocks refused");
            rejects([&] { (void)image::filter_sysprep_actions("<imaging>", present, none); }, "unterminated block refused");
            rejects([&] { (void)image::filter_sysprep_actions("</imaging><imaging></imaging>", present, none); }, "stray closing tag before a block refused");
        }
        const auto root = executable_directory() / L"automation-tests" / wide(workspace::new_id());
        const auto windows = root / L"Windows", tools = root / L"tools";
        for (const auto* file : {L"Cleanup.xml", L"Generalize.xml", L"Respecialize.xml", L"Specialize.xml"})
            make(windows / L"System32\\Sysprep\\ActionFiles" / file, "<action/>\n");
        make(windows / L"System32\\Pbr\\ActionFiles\\Plugins.xml", "<plugins/>\n");
        // Decoy host files must not be copied.
        make(windows / L"Panther\\unattend.xml", "HOST-PRIVATE-ANSWER");
        make(windows / L"Panther\\setupact.log", "HOST-PRIVATE-LOG");
        make(windows / L"Setup\\State\\State.ini", "HOST-COMPLETE-STATE");
        for (const auto* file : {L"DbiBoot.exe", L"WorkspaceSession.exe", L"WorkspaceAgent.exe", L"GuiProbe.exe"})
            make(tools / file, "test fixture, not executable");
        const auto inputs = image::automation_inputs(windows, tools);
        check(inputs.at("inputs").size() == 6, "only five OS action files and the bootstrap are layer inputs");
        check(inputs.value("layout", "") == "boot-payload-1", "layer layout names the run-time payload hand-off");
        for (const auto& item : inputs.at("inputs"))
            check(item.at("relative").get<std::string>().find("Workspace") == std::string::npos &&
                  item.at("relative").get<std::string>().find("GuiProbe") == std::string::npos,
                  "agent binaries are run-time payload, never layer inputs");
        check(!inputs.at("uses_existing_sandbox").get<bool>(), "no Sandbox resource is an input");
        check(!inputs.at("credentials").get<bool>(), "no host credential is an input");
        check(!inputs.contains("viewer_listener"), "plain image identity carries no viewer flag (cache keys unchanged)");
        const auto viewer = image::automation_inputs(windows, tools, true);
        check(viewer.value("viewer_listener", false) && viewer != inputs && viewer.at("inputs") == inputs.at("inputs"),
              "viewer listener is recorded and separates the image identity, same input files");
        check(viewer.value("viewer_listener_contract", 0) == 7 && !inputs.contains("viewer_listener_contract"),
              "viewer contract version recorded only for viewer images");
        const auto observed_windows = root / L"WINDOWS";
        const auto observed = image::automation_inputs(observed_windows, tools, true);
        check(observed != viewer && automation_scope_fingerprint(observed) == automation_scope_fingerprint(viewer),
              "same files with observed WINDOWS spelling retain distinct source provenance");
        image::BuildRequest build;
        build.automation = true;
        build.host_root = root;
        build.work_directory = root / L"build-path-regression";
        build.automation_expected_inputs = observed;
        build.automation_viewer_listener = true;
        rejects([&] { image::prepare_build_automation_assets(build, tools); },
                "reconstructing Windows loses the observed source spelling and is refused");
        check(!fs::exists(build.work_directory / L"automation-assets"),
              "source provenance mismatch stops before staging");
        build.automation_windows_directory = observed_windows;
        check(image::prepare_build_automation_assets(build, tools) == observed,
              "builder stages the exact observed path without weakening manifest equality");
        check(image::stage_automation_assets(windows, tools, root / L"viewer-assets", Json(), true) == viewer,
              "viewer flag survives staging");
        rejects([&] { image::stage_automation_assets(windows, tools, root / L"viewer-mismatch", inputs, true); },
                "a plain cache key cannot stage a viewer image");
        rejects([&] { image::stage_automation_assets(windows, tools, root / L"plain-mismatch", viewer, false); },
                "a viewer cache key cannot stage a plain image");
        check(!fs::exists(root / L"viewer-mismatch") && !fs::exists(root / L"plain-mismatch"),
              "a mismatched viewer option creates no asset directory");
        const auto staged = root / L"assets";
        check(image::stage_automation_assets(windows, tools, staged) == inputs, "staged identity matches input identity");
        check(fs::is_regular_file(staged / L"manifest.json"), "source identities recorded");
        image::verify_automation_assets(staged, inputs);
        check(true, "staged assets verify against original manifest");
        check(!fs::exists(staged / L"Windows\\Panther\\setupact.log"), "host setup log excluded");
        check(file_identity(staged / L"Windows\\Panther\\unattend.xml").at("sha256") == inputs.at("answer_sha256"),
              "answer file generated, not copied");
        check(file_identity(staged / L"Windows\\Setup\\State\\State.ini").at("sha256") == inputs.at("state_sha256"),
              "setup state generated, not copied");
        rejects([&] { image::stage_automation_assets(windows, tools, staged); }, "existing asset directory refused");
        rejects([&] { image::automation_inputs(windows, root / L"missing-tools"); }, "missing agent package refused");
        const auto old = inputs.dump();
        make(tools / L"WorkspaceAgent.exe", "changed test fixture");
        check(image::automation_inputs(windows, tools).dump() == old, "agent update keeps the layer identity (one layer per build)");
        make(tools / L"DbiBoot.exe", "changed bootstrap fixture");
        check(image::automation_inputs(windows, tools).dump() != old, "bootstrap update invalidates the layer identity");
        rejects([&] { image::stage_automation_assets(windows, tools, root / L"stale-key-assets", inputs); },
                "cache-key to staging input drift rejected");
        check(!fs::exists(root / L"stale-key-assets"), "stale cache inputs create no asset directory");
        make(staged / L"Windows\\System32\\DbiBoot.exe", "tampered staged fixture");
        rejects([&] { image::verify_automation_assets(staged, inputs); },
                "tampered staged binary refused before any hive operation");
        std::cout << passed << " asset preparation invariants passed; no hive or VM calls\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << "\n";
        return 1;
    }
}
