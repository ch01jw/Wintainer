// Invariants for the instance runtime: the boot contract, the instance record, and the one rule the
// gate names explicitly - that the product's instance id and the platform's compute system id are
// different things.
//
// Nothing here touches HCS or creates a disk. These are the checks that must hold before a call is
// made, which is the only moment they still cost nothing.
#include "runtime/boot_contract.hpp"
#include "runtime/instance.hpp"
#include "runtime/sandbox_presence.hpp"

#include <algorithm>
#include <vector>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <string>

namespace {
int failures = 0;

void check(bool condition, const std::string& what) {
    std::printf("%s %s\n", condition ? "ok  " : "FAIL", what.c_str());
    // Unbuffered on purpose: with stdout redirected these lines are held until exit, so a test that
    // hangs prints nothing at all and the hang looks like it could be anywhere.
    std::fflush(stdout);
    if (!condition) ++failures;
}

template <typename F>
void refuses(F&& action, const std::string& what) {
    bool threw = false;
    try {
        action();
    } catch (const dbi::Error&) {
        threw = true;
    }
    check(threw, what);
}

bool has_problem(const std::vector<dbi::runtime::ContractProblem>& problems, const std::string& field) {
    for (const auto& p : problems) if (p.field == field) return true;
    return false;
}

dbi::runtime::BootContract sample() {
    dbi::runtime::BootContract contract;
    contract.instance_id = "11111111-2222-3333-4444-555555555555";
    contract.system_id = "66666666-7777-8888-9999-aaaaaaaaaaaa";
    contract.layer_files = LR"(C:\nowhere\Layers\x\Files)";
    contract.instance_disk = LR"(C:\nowhere\Storages\x\sandbox.vhdx)";
    contract.guest_state = LR"(C:\nowhere\Storages\x\sandbox.vmgs)";
    return contract;
}
}

// --match-platform-document sends exactly what the platform's creation document sends.
//
// A mechanical diff (H-104, H-105) found we add four registry values and one HvSocket service that
// the platform does not send at create. The gate had recorded that "every document field was
// eliminated", but that meant varying fields we emit - never removing fields the platform omits.
// This is the switch that makes that testable, so what it drops has to stay pinned.
void match_platform_document_drops_exactly_the_extras() {
    // Real paths: boot_document() runs check_boot_contract() first and THROWS when the layer or the
    // disk is not there. The first version of this test used made-up paths, so it threw, and an
    // uncaught exception took the whole suite down - which on Windows looks like a hang, because
    // Error Reporting sits waiting. The lesson is the same one verify_tests already learned.
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() /
                          ("dbi-boot-" + std::to_string(std::chrono::steady_clock::now()
                                                            .time_since_epoch().count()));
    const fs::path files = root / "Files";
    fs::create_directories(files / L"Windows\\System32\\config");
    { std::ofstream(files / L"Windows\\System32\\config\\SYSTEM") << "regf"; }
    { std::ofstream(root / "sandbox.vhdx") << ""; }
    { std::ofstream(root / "sandbox.vmgs") << ""; }

    dbi::runtime::BootContract base;
    base.instance_id = "11111111-1111-1111-1111-111111111111";
    base.system_id = "22222222-2222-2222-2222-222222222222";
    base.layer_files = files;
    base.instance_disk = root / "sandbox.vhdx";
    base.guest_state = root / "sandbox.vmgs";

    dbi::runtime::BootContract matched = base;
    matched.match_platform_document = true;

    const auto reg_names = [](const dbi::Json& doc) {
        std::vector<std::string> out;
        for (const auto& v : doc.at("VirtualMachine").at("RegistryChanges").at("AddValues")) {
            out.push_back(v.at("Key").value("Name", std::string()) + "\\" + v.value("Name", std::string()));
        }
        return out;
    };
    const auto services = [](const dbi::Json& doc) {
        return doc.at("VirtualMachine").at("Devices").at("HvSocket").at("HvSocketConfig")
            .at("ServiceTable").size();
    };
    const auto has = [](const std::vector<std::string>& v, const std::string& needle) {
        return std::any_of(v.begin(), v.end(), [&](const std::string& s) {
            return s.find(needle) != std::string::npos;
        });
    };

    const dbi::Json a = dbi::runtime::boot_document(base);
    const dbi::Json b = dbi::runtime::boot_document(matched);
    const auto ra = reg_names(a), rb = reg_names(b);

    check(ra.size() == rb.size() + 4, "it drops exactly four registry values");
    check(has(ra, "FirstBootExperienceEnabled") && !has(rb, "FirstBootExperienceEnabled"),
          "FirstBootExperienceEnabled is one of them");
    check(has(ra, "CmAgent") && !has(rb, "CmAgent"),
          "and the three CmAgent values are the others");
    check(has(rb, "ContainerType") && has(rb, "ForceImcUpdate") && has(rb, "NV HostName"),
          "while the values the platform does send are kept");
    check(services(a) == 5 && services(b) == 4,
          "and the fifth HvSocket service - the one only a running Sandbox shows - is dropped");
    check(dbi::runtime::BootContract{}.match_platform_document == false,
          "a default contract still sends our own extras, so this changes nothing unasked");
    fs::remove_all(root);
}

// RestoreState is the template-restore boot path (H-16). It must be absent by default (a cold boot stays
// a cold boot) and present only when asked for, under VirtualMachine where the platform puts it.
void restore_state_is_opt_in_and_placed_under_virtual_machine() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() /
                          ("dbi-restore-" + std::to_string(std::chrono::steady_clock::now()
                                                              .time_since_epoch().count()));
    const fs::path files = root / "Files";
    fs::create_directories(files / L"Windows\\System32\\config");
    { std::ofstream(files / L"Windows\\System32\\config\\SYSTEM") << "regf"; }
    { std::ofstream(root / "sandbox.vhdx") << ""; }
    { std::ofstream(root / "sandbox.vmgs") << ""; }
    { std::ofstream(root / "saved.vmrs") << ""; }

    dbi::runtime::BootContract base;
    base.instance_id = "11111111-1111-1111-1111-111111111111";
    base.system_id = "22222222-2222-2222-2222-222222222222";
    base.layer_files = files;
    base.instance_disk = root / "sandbox.vhdx";
    base.guest_state = root / "sandbox.vmgs";

    // (a) both empty -> no RestoreState at all (cold-boot document unchanged).
    const dbi::Json cold = dbi::runtime::boot_document(base);
    check(!cold.at("VirtualMachine").contains("RestoreState"), "a default contract has no RestoreState");

    // (b) template id only -> RestoreState.TemplateSystemId, no RuntimeStateFilePath.
    dbi::runtime::BootContract tmpl = base;
    tmpl.restore_template_id = "33333333-4444-5555-6666-777777777777";
    const dbi::Json t = dbi::runtime::boot_document(tmpl);
    check(t.at("VirtualMachine").at("RestoreState").value("TemplateSystemId", std::string()) ==
              "33333333-4444-5555-6666-777777777777",
          "a template id lands at VirtualMachine.RestoreState.TemplateSystemId");
    check(!t.at("VirtualMachine").at("RestoreState").contains("RuntimeStateFilePath"),
          "and RuntimeStateFilePath is not invented");

    // (c) runtime-state path only -> RestoreState.RuntimeStateFilePath, no TemplateSystemId.
    dbi::runtime::BootContract vmrs = base;
    vmrs.restore_runtime_state = dbi::path_utf8(root / "saved.vmrs");
    const dbi::Json r = dbi::runtime::boot_document(vmrs);
    check(r.at("VirtualMachine").at("RestoreState").contains("RuntimeStateFilePath") &&
              !r.at("VirtualMachine").at("RestoreState").contains("TemplateSystemId"),
          "a saved-state path lands at RuntimeStateFilePath alone");

    // validation: a non-GUID template id is refused before anything is created.
    dbi::runtime::BootContract bad = base;
    bad.restore_template_id = "not-a-guid";
    check(has_problem(check_boot_contract(bad), "restore_template_id"), "a non-GUID restore template id is refused");

    fs::remove_all(root);
}

int main() {
    match_platform_document_drops_exactly_the_extras();
    restore_state_is_opt_in_and_placed_under_virtual_machine();
    using namespace dbi::runtime;

    // The two ids are the whole point of P4-01's second criterion. A contract that collapses them is
    // refused before anything is created, because after creation the mistake is invisible.
    {
        auto contract = sample();
        contract.system_id = contract.instance_id;
        const auto problems = check_boot_contract(contract);
        check(has_problem(problems, "system_id"), "an instance id reused as the system id is refused");
    }
    {
        auto contract = sample();
        contract.instance_id = "not-a-guid";
        check(has_problem(check_boot_contract(contract), "instance_id"), "a non-GUID instance id is refused");
    }
    {
        auto contract = sample();
        contract.memory_mb = 128;
        check(has_problem(check_boot_contract(contract), "memory_mb"), "128 MB is refused for a GUI guest");
    }
    {
        auto contract = sample();
        contract.processor_count = 0;
        check(has_problem(check_boot_contract(contract), "processor_count"), "zero processors is refused");
    }
    {
        // The paths in `sample` do not exist, so the layer and disk checks must fire. That is the
        // check working, not the test cheating: a contract naming a layer that is not there would
        // otherwise reach HcsCreateComputeSystem and fail there instead.
        const auto problems = check_boot_contract(sample());
        check(has_problem(problems, "layer_files"), "a layer directory that is not there is refused");
        check(has_problem(problems, "instance_disk"), "a disk that does not exist yet is refused");
    }
    refuses([] { boot_document(sample()); }, "no document is built from a contract that did not pass");

    // The computer name the guest gets: derived from the system id and cut to what Windows accepts.
    {
        const auto name = guest_computer_name("29dfa7c1-6363-47d6-b2a5-09417c816a2c");
        check(name == "29DFA7C1-6363-4", "the guest computer name is the system id, uppercased, 15 chars");
        check(name.size() <= 15, "the guest computer name fits NetBIOS");
    }

    // The instance record round-trips, including the work log and the ownership list - the two things
    // a reconciliation after a crash reads.
    {
        InstanceRecord record;
        record.instance_id = "11111111-2222-3333-4444-555555555555";
        record.layer_id = "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee";
        record.disk = R"(C:\x\sandbox.vhdx)";
        record.state = "running";
        record.system_id = "66666666-7777-8888-9999-aaaaaaaaaaaa";
        dbi::image::note_owned(record.owns, dbi::image::ResourceKind::Directory, "a-storage", R"(C:\x)");
        const size_t step = dbi::image::begin_step(record.log, "hcs_create");
        dbi::image::end_step(record.log, step, "0x00000000");
        const auto back = instance_from_json(to_json(record));
        check(back.instance_id == record.instance_id, "the instance id round-trips");
        check(back.system_id == record.system_id, "the system id round-trips");
        check(back.owns.size() == 1 && back.owns[0].id == "a-storage", "the ownership list round-trips");
        check(back.log.size() == 1 && back.log[0].result == "0x00000000", "the work log round-trips");
    }
    refuses([] { instance_from_json(dbi::Json{{"kind", "dbi.image_record"}}); },
            "an image record is not read back as an instance record");

    // A step opened and never closed is what a crash leaves. It must survive the round trip as an
    // open step, because that is the signal that something may exist that nobody recorded the id of.
    {
        InstanceRecord record;
        record.instance_id = "11111111-2222-3333-4444-555555555555";
        dbi::image::begin_step(record.log, "hcs_create");
        const auto back = instance_from_json(to_json(record));
        check(back.log.size() == 1 && back.log[0].finished_at.empty(), "an unfinished step stays unfinished");
    }

    // What in an HCS list concerns the user's Windows Sandbox (sandbox_presence.hpp): its own VM (Owner
    // WindowsSandbox) and CmService preparing a template; never Hyper-V, WSL, this product's workspaces or
    // the saved templates. Rows shaped like the ones observed on L0 and in the lab.
    {
        using dbi::Json;
        const Json systems = Json::array({
            {{"Id", "154A73BB-C450-4D1E-881C-98C06750C673"}, {"Owner", "VMMS"}, {"Name", "dbi-lab"}, {"SystemType", "VirtualMachine"}},
            {{"Id", "9902f2ec-0fb3-428d-a79e-f2f921930324"}, {"Owner", "CmService"}, {"State", "SavedAsTemplate"}},
            {{"Id", "FD71A0A2-197A-439C-91D9-11D8EBD8AD25"}, {"Owner", "WSL"}, {"State", "Running"}},
            {{"Id", "60B8BD3C-0000-0000-0000-000000000001"}, {"Owner", "dbi-workspace-25328bfc-3583-475b-950f-6bf88e684704"}, {"State", "Running"}},
            {{"Id", "9B0425AA-63A6-4E6D-844F-3CE7E192AB66"}, {"Owner", "WindowsSandbox"}, {"State", "Running"},
             {"RuntimeTemplateId", "FC09AD13-9828-4162-82F8-7C2701B1D266"}},
            {{"Id", "7183ED3F-EDC8-412C-9F9A-BE858D2B8C2B"}, {"Owner", "CmService"}, {"State", "Running"}},
            {{"Id", "00000000-0000-0000-0000-00000000000a"}, {"State", "Running"}},
            "not a row",
            {{"Id", "00000000-0000-0000-0000-00000000000b"}, {"Owner", 5}, {"State", "Running"}},
        });
        const auto rows = dbi::runtime::classify_sandbox_systems(systems);
        check(rows.size() == 2, "only the Sandbox's VM and a CmService VM that is not a saved template concern the user's Sandbox");
        check(rows.size() == 2 && rows[0].at("id") == "7183ed3f-edc8-412c-9f9a-be858d2b8c2b" && rows[0].at("kind") == "platform_busy" &&
                  rows[1].at("id") == "9b0425aa-63a6-4e6d-844f-3ce7e192ab66" && rows[1].at("kind") == "user_sandbox" &&
                  rows[1].at("runtime_template_id") == "fc09ad13-9828-4162-82f8-7c2701b1d266",
              "rows are sorted by lower-case id and keep the template the Sandbox VM came from");
        const auto one = [](const Json& row) { return dbi::runtime::classify_sandbox_systems(Json::array({row})); };
        check(one({{"Id", "A"}, {"Owner", "windowssandbox"}, {"State", "Created"}}).size() == 1, "the owner is compared without case, in any state");
        check(one({{"Id", "A"}, {"Owner", "WindowsSandbox"}, {"State", "savedastemplate"}}).empty(), "a saved template is not a running Sandbox");
        check(one({{"Id", "A"}, {"Owner", "CmService"}}).size() == 1 && one({{"Id", "A"}, {"Owner", "CmService"}})[0].at("kind") == "platform_busy",
              "a CmService VM without a state counts as busy (a delete waits rather than guesses)");
        check(one({{"Id", "A"}, {"Owner", "dbi-workspace-x"}, {"State", "Running"}}).empty() && one({{"Id", "A"}, {"Owner", "VMMS"}, {"State", "Running"}}).empty(),
              "this product's workspaces and Hyper-V VMs are not the user's Sandbox");
        check(dbi::runtime::classify_sandbox_systems(Json::object()).empty() && dbi::runtime::classify_sandbox_systems(Json()).empty(),
              "a result that is not a list concerns nothing (sandbox_presence reports the HCS status instead)");
        check(rows.size() == 2 && rows[1].at("basis") == "owner" && rows[0].at("basis") == "owner", "rows matched by owner say so");
        // A VM restored from a saved template counts as the user's Sandbox whatever its owner is called (a
        // renamed owner), unless it is this product's workspace; CmService's own stay platform_busy.
        const auto renamed = one({{"Id", "A"}, {"Owner", "SandboxNext"}, {"State", "Running"}, {"RuntimeTemplateId", "T"}});
        check(renamed.size() == 1 && renamed[0].at("kind") == "user_sandbox" && renamed[0].at("basis") == "template_clone",
              "a template clone under another owner name is the user's Sandbox");
        const auto ownerless = one({{"Id", "A"}, {"State", "Running"}, {"RuntimeTemplateId", "T"}});
        check(ownerless.size() == 1 && ownerless[0].at("basis") == "template_clone", "a template clone without an owner is too");
        check(one({{"Id", "A"}, {"Owner", "dbi-workspace-x"}, {"State", "Running"}, {"RuntimeTemplateId", "T"}}).empty(),
              "this product's workspace stays out even when it was restored from a template");
        const auto cm_clone = one({{"Id", "A"}, {"Owner", "CmService"}, {"State", "Running"}, {"RuntimeTemplateId", "T"}});
        check(cm_clone.size() == 1 && cm_clone[0].at("kind") == "platform_busy", "CmService's own clone is busy, not a Sandbox");
        check(one({{"Id", "A"}, {"Owner", "WSL"}, {"State", "Running"}}).empty(), "a VM not restored from a template (WSL) is not the user's Sandbox");
        check(ownerless.size() == 1 && ownerless[0].at("owner") == "" && ownerless[0].at("template_owner") == "",
              "an ownerless clone keeps an empty owner, and an unlisted template has no owner");
        // The list hcsdiag -raw showed in L1 26300.9711 (Sandbox app 0.8.107.0) with the lab's Sandbox and one of
        // this product's workspaces running (research/raw 2026-11-03-l1-sandbox-presence).
        const Json observed = Json::array({
            {{"Id", "c10685fb-69ef-4ae1-b28d-0aff11fd9b4b"}, {"SystemType", "VirtualMachine"}, {"RuntimeOsType", "Windows"}, {"Owner", "WindowsSandbox"},
             {"RuntimeId", "c10685fb-69ef-4ae1-b28d-0aff11fd9b4b"}, {"RuntimeTemplateId", "cf7d44b9-5c4d-4370-a47e-4ccc17b14033"}, {"State", "Running"}},
            {{"Id", "cf7d44b9-5c4d-4370-a47e-4ccc17b14033"}, {"SystemType", "VirtualMachine"}, {"RuntimeOsType", "Windows"}, {"Owner", "CmService"},
             {"RuntimeId", "cf7d44b9-5c4d-4370-a47e-4ccc17b14033"}, {"State", "SavedAsTemplate"}},
            {{"Id", "e1838905-e564-4f74-8131-ef92857eda58"}, {"SystemType", "VirtualMachine"}, {"RuntimeOsType", "Windows"},
             {"Owner", "dbi-workspace-fdd4b5e4-55bd-446c-b475-19e812917008"}, {"RuntimeId", "e1838905-e564-4f74-8131-ef92857eda58"}, {"State", "Running"}}});
        const auto seen = dbi::runtime::classify_sandbox_systems(observed);
        check(seen.size() == 1 && seen[0].at("id") == "c10685fb-69ef-4ae1-b28d-0aff11fd9b4b" && seen[0].at("kind") == "user_sandbox" &&
                  seen[0].at("basis") == "owner" && seen[0].at("template_owner") == "CmService",
              "the observed lab list: the Sandbox VM (from a CmService template) counts, the workspace and the template do not");
        check(dbi::runtime::unrecognized_owners(observed).empty(), "the observed lab list has no unknown owner");
        // Owners nothing is decided on are listed, so a renamed Sandbox owner leaves a trace.
        const auto others = dbi::runtime::unrecognized_owners(Json::array({
            {{"Id", "1"}, {"Owner", "VMMS"}}, {{"Id", "2"}, {"Owner", "wsl"}}, {{"Id", "3"}, {"Owner", "DBI-Workspace-abc"}},
            {{"Id", "4"}, {"Owner", "SandboxNext"}}, {{"Id", "5"}, {"Owner", "SandboxNext"}}, {{"Id", "6"}, {"Owner", "other-vm-tool"}},
            {{"Id", "7"}, {"Owner", "CmService"}, {"State", "SavedAsTemplate"}}, {{"Id", "8"}}, {{"Id", "9"}, {"Owner", 1}}}));
        check(others == Json::array({"SandboxNext", "other-vm-tool"}), "other owners are listed once each, sorted, known ones left out");
        check(dbi::runtime::unrecognized_owners(Json()).empty(), "no list, no other owners");
    }

    std::printf("%s\n", failures == 0 ? "all runtime invariants hold" : "runtime invariants FAILED");
    return failures == 0 ? 0 : 1;
}
