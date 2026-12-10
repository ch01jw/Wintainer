#include "inspect/host_inspector.hpp"
#include "inspect/query_worker.hpp"
#include "image/image_plan.hpp"
#include "image/automation_assets.hpp"
#include "image/build_runner.hpp"
#include <objbase.h>
#include "image/builder.hpp"
#include "image/verify.hpp"
#include "image/recipe.hpp"
#include "runtime/instance.hpp"
#include "runtime/cms_storage.hpp"
#include "runtime/cms_container.hpp"
#include "runtime/instance_storage.hpp"  // current_user_sid() for --rdp-access-sid me
#include "orchestrator/orchestrator.hpp"
#include "runtime/workspace_broker.hpp"
#include "runtime/guest_payload.hpp"
#include "runtime/sandbox_presence.hpp"
#include "runtime/layer_census.hpp"
#include <exception>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <algorithm>
#include <cwctype>
#include <map>
#include <set>

namespace {
void help() {
    std::cout << "dbictl " << dbi::tool_version << " - DBI inspection, image building and instances\n"
        "  dbictl inspect [--json] [--out NEW.json]\n"
        "  dbictl sandbox status [--out NEW.json]   read-only: is the user's Windows Sandbox running (processes + HCS)\n"
        "  dbictl profile generate [--snapshot INSPECT.json] [--recipe COMPONENT]\n"
        "                          [--servicing-stack COMPONENT] [--out NEW.json]\n"
        "  dbictl profile refresh [--snapshot INSPECT.json] [--profiles DIR]   (default: profiles.local next to dbictl)\n"
        "                         [--recipe COMPONENT] [--servicing-stack COMPONENT]\n"
        "  dbictl image plan [--json] [--snapshot INSPECT.json] [--profiles DIR]\n"
        "                    [--contracts DIR] [--out NEW.json] [--require-ready]\n"
        "  dbictl image recipe | build-plan | build | verify | reconcile   (see docs/dbictl.md)\n"
        "  dbictl image build --automation --work DIR --servicing-stack DIR --confirm-create-layer\n"
        "    Experimental own-image preparation from this OS; never a contract bypass for workspace start.\n"
        "    --viewer-listener (experimental, with --automation) also sets the guest's enhanced-session\n"
        "    accept and HvSocket listener values for a WindowsSandboxClient viewer. After first-boot\n"
        "    setup the guest session service writes Setup\\Upgrade=1 (an OS-wide upgrade marker) and\n"
        "    starts or restarts TermService. Recorded in the asset manifest (gate P2-GUI-06).\n"
        "  dbictl instance create --layer-files DIR [--layer-id GUID] [--image-id GUID]\n"
        "                         [--storage-root DIR] [--records DIR] [--parent-disk VHDX]\n"
        "                         --confirm-create-instance\n"
        "  dbictl instance start --record FILE [--memory-mb N] [--processors N] --confirm-start\n"
        "  dbictl instance stop  --record FILE [--graceful] --confirm-stop\n"
        "  dbictl instance list  [--records DIR]\n"
        "  dbictl storage create-cms --layer-id GUID [--parent-folder DIR] [--client-id N]\n"
        "                            [--encrypt] [--keep] --confirm-create-storage\n"
        "  dbictl container create-cms --layer-id GUID [--memory-mb N] [--friendly-name NAME]\n"
        "                              [--client-id N] [--keep] [--stream-events] --confirm-create-container\n"
        "  dbictl orchestrate --plan PLAN.json [--out NEW.json]\n"
        "  dbictl workspace start --root DIR [--memory-mb 512..131072] [--viewer] [--trial-unverified-build] [--allow-extra-image] --confirm-start\n"
        "    (--allow-extra-image: prepare this root's image although other work folders already hold two or more\n"
        "     layers for this Windows build)\n"
        "    (--trial-unverified-build: run on a build whose contract is only a trial record, D-20261028-01)\n"
        "    [--startup-timeout-ms N] (1000..600000, default 600000: VM start once the image is ready)\n"
        "    [--preparation-timeout-ms N] (60000..7200000, default 3600000: waiting for another start's preparation,\n"
        "     host inspection and a first-time image build)\n"
        "    [--keep-as NAME | --resume NAME]  (a kept VM: --keep-as keeps this VM's disk under NAME when it ends,\n"
        "     --resume starts the kept VM NAME on its disk again; NAME is 1..32 of a-z, 0-9, '-' and '_')\n"
        "  dbictl workspace kept --root DIR  (the kept VMs of this root)\n"
        "  dbictl workspace kept-remove --root DIR --name NAME (--dry-run | --confirm-delete-kept) [--trial-unverified-build]\n"
        "    (deletes a kept VM's disk and its record)\n"
        "  dbictl workspace reconcile --root DIR --dry-run | --confirm-delete-storage --expect-storages GUID,...|none\n"
        "    [--trial-unverified-build]  (settle workspaces a restart or broker crash ended; deletes their storage,\n"
        "     except a kept VM's disk)\n"
        "  dbictl workspace list | status --id GUID | stop --id GUID --confirm-stop  --root DIR\n"
        "  dbictl workspace shutdown --root DIR --confirm-stop  (idle broker only)\n"
        "  dbictl workspace control --root DIR --id GUID --action ACTION.json\n"
        "  dbictl workspace share --root DIR --id GUID --path DIR [--writable] --confirm-share\n"
        "  dbictl workspace shares --root DIR --id GUID\n"
        "  dbictl workspace unshare --root DIR --id GUID --share-id GUID --confirm-unshare\n"
        "  dbictl image layers [--root DIR]   (read-only: this PC's container base layers and whose they are: the\n"
        "    Windows Sandbox base, this root's own, or others. A Windows cumulative update fails while more than one exists)\n"
        "  dbictl workspace image-cleanup-plan --root DIR --image-key HEX64\n"
        "  dbictl workspace image-retire --root DIR --image-key HEX64 (--dry-run | --reconcile | --expect-layer GUID [--expect-rebuilt GUID,...|none] --confirm-delete-image) [--trial-unverified-build]\n"
        "    Requires a running broker; reports claims and uncertainty only. No deletion is performed.\n"
        "    Folder operations return pending; inspect shares for Attached/Detached or an error.\n"
        "    Unshare removes the shared path. Existing handles may retain access; stop the workspace to end it.\n"
        "  dbictl workspace view --root DIR --id GUID [--port N]   (local browser viewer: loopback + token)\n"
        "  dbictl workspace window --root DIR --id GUID [--report FILE]\n"
        "    (DbiView: the AI's desktop over the agent's live-view channel, no RDP; one window per workspace,\n"
        "    any number of workspaces at once; returns once the window is up; closing it changes nothing)\n"
        "  dbictl workspace viewer --root DIR --id GUID [--accept-audit] [--keep-session] [--console [--hidden [--resolution WxH]]]\n"
        "    (WindowsSandboxClient window; needs a --viewer-listener image; one-time guest account;\n"
        "    returns when the window closes and logs the guest viewer session off unless --keep-session;\n"
        "    --console signs in with the console account (as Windows Sandbox does); the AI moves to that\n"
        "    desktop, and closing the window only disconnects it (kept for this workspace's next viewer);\n"
        "    --hidden: the client runs on a private desktop and only signs the console account in; once its\n"
        "    shell runs the client is closed and the session moves to the console (the desktop DbiView shows);\n"
        "    --resolution WxH (with --console --hidden, after the hidden logon): a hidden client takes the\n"
        "    logged-on desktop over at WxH and stays, so the session keeps that screen while the workspace\n"
        "    runs (returns when it stops; 640x480..3840x2160, at most this host's screen);\n"
        "    exit 4 = window closed but the session was not released (see session_logoff), or in --console\n"
        "    mode the detach/keep was not confirmed (see session_detach, viewer_session_kept), or a --hidden\n"
        "    logon did not complete (see logon, client_end);\n"
        "    one viewer session per host: refused with viewer_busy while another workspace's is logged on;\n"
        "    --experimental-second-desktop (lab experiment, with --console --hidden): skip that rule to measure\n"
        "    whether a second workspace's first logon still stalls on this build)\n"
        "  dbictl workspace desktop-logon --root DIR --id GUID [--report FILE] [--accept-unverified-part]\n"
        "    (the logged-on desktop by the guest's own console logon, no WindowsSandboxClient and no password\n"
        "    outside the VM; claims this host's one desktop first - viewer_busy while another workspace has it;\n"
        "    exit 0 once it is the console desktop, 4 otherwise)\n"
        "  dbictl --version | --help\n"
        "--out and refresh never overwrite a file; directories must exist. refresh adds a\n"
        "profile only when none matches the host OS identity; it never replaces one.\n"
        "Output is JSON. Everything is read-only except the commands that say so in their\n"
        "name and refuse without their --confirm-... flag: image build, instance create, start,\n"
        "stop, and storage create-cms. image verify reads only unless --read-samples.\n"
        "Exit: 0=result produced, 1=I/O, inspection or platform error, 2=invalid input,\n"
        "      3=--require-ready and plan is blocked, refresh found a drifted profile,\n"
        "        verify found a problem, or instance list found something to reconcile.\n";
}
enum class Command { inspect, plan, generate, refresh, recipe, build_plan, build, verify, reconcile,
                     instance_create, instance_start, instance_stop, instance_list, instance_sweep,
                     storage_create_cms, container_create_cms, container_hold_existing, orchestrate, sandbox_status, layers };
}
int wmain(int argc, wchar_t** argv) {
    // Say something before aborting.
    //
    // `instance start --open-layer` exits 3 with no output, no Windows Error Reporting record and no
    // crash dump. 3 is what the CRT returns from abort(), which is where std::terminate() goes - so
    // this is an unhandled C++ exception escaping somewhere the catch blocks below cannot see (a
    // destructor during unwinding, or a noexcept function). The product has been calling that a
    // "corrupted stack or heap" in its own comments on no evidence. A terminate handler costs
    // nothing and turns a silent abort into a line someone can read.
    std::set_terminate([] {
        std::fputs("{\"error\":{\"code\":\"terminate\",\"message\":\"std::terminate was called - an "
                   "exception escaped where it could not be caught\"", stderr);
        if (auto current = std::current_exception()) {
            try {
                std::rethrow_exception(current);
            } catch (const std::exception& e) {
                std::fputs(",\"what\":\"", stderr);
                std::fputs(e.what(), stderr);
                std::fputs("\"", stderr);
            } catch (...) {
                std::fputs(",\"what\":\"(not a std::exception)\"", stderr);
            }
        } else {
            std::fputs(",\"what\":\"(no exception in flight)\"", stderr);
        }
        std::fputs("}}\n", stderr);
        std::fflush(stderr);
        std::_Exit(4);
    });

    // Internal fixed read-only query. Run before parent command COM setup; the
    // inspection caller owns this helper's job, time/output/memory limits.
    if (argc == 2 && std::wstring_view(argv[1]) == dbi::inspection::feature_worker_argument)
        return dbi::inspection::feature_worker_main();

    // The container client library binds RPC through COM, and a process that has not initialised it
    // faults inside the first call rather than returning an error (observed: instance start exited 3
    // with no output). The lab probe has always done this; the product now does too.
    struct Com {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ~Com() { if (SUCCEEDED(hr)) CoUninitialize(); }
    } com;
    try {
        if (argc > 1 && std::wstring_view(argv[1]) == L"workspace")
            return dbi::workspace::cli(argc - 1, argv + 1);
        if (argc == 1 || (argc == 2 && std::wstring_view(argv[1]) == L"--help")) { help(); return 0; }
        if (argc == 2 && std::wstring_view(argv[1]) == L"--version") { std::cout << "dbictl " << dbi::tool_version << "\n"; return 0; }
        Command command = Command::inspect;
        int offset = 3;
        const auto word = [&](int index, const wchar_t* text) { return argc > index && std::wstring_view(argv[index]) == text; };
        if (word(1, L"inspect")) { command = Command::inspect; offset = 2; }
        else if (word(1, L"image") && word(2, L"plan")) command = Command::plan;
        else if (word(1, L"image") && word(2, L"recipe")) command = Command::recipe;
        else if (word(1, L"image") && word(2, L"reconcile")) command = Command::reconcile;
        else if (word(1, L"image") && word(2, L"build-plan")) command = Command::build_plan;
        else if (word(1, L"image") && word(2, L"build")) command = Command::build;
        else if (word(1, L"image") && word(2, L"verify")) command = Command::verify;
        else if (word(1, L"image") && word(2, L"layers")) command = Command::layers;
        else if (word(1, L"instance") && word(2, L"create")) command = Command::instance_create;
        else if (word(1, L"instance") && word(2, L"start")) command = Command::instance_start;
        else if (word(1, L"instance") && word(2, L"stop")) command = Command::instance_stop;
        else if (word(1, L"instance") && word(2, L"list")) command = Command::instance_list;
        else if (word(1, L"instance") && word(2, L"sweep")) command = Command::instance_sweep;
        else if (word(1, L"storage") && word(2, L"create-cms")) command = Command::storage_create_cms;
        else if (word(1, L"container") && word(2, L"create-cms")) command = Command::container_create_cms;
        else if (word(1, L"container") && word(2, L"hold-existing")) command = Command::container_hold_existing;
        else if (word(1, L"profile") && word(2, L"generate")) command = Command::generate;
        else if (word(1, L"profile") && word(2, L"refresh")) command = Command::refresh;
        else if (word(1, L"orchestrate")) { command = Command::orchestrate; offset = 2; }
        else if (word(1, L"sandbox") && word(2, L"status")) command = Command::sandbox_status;
        else throw dbi::Error("invalid_arguments", "Unsupported command; use --help");
        const std::map<Command, std::set<std::wstring>> allowed = {
            {Command::inspect, {L"--out"}},
            {Command::plan, {L"--out", L"--snapshot", L"--profiles", L"--contracts"}},
            {Command::generate, {L"--out", L"--snapshot", L"--recipe", L"--servicing-stack"}},
            {Command::refresh, {L"--snapshot", L"--profiles", L"--recipe", L"--servicing-stack"}},
            {Command::recipe, {L"--out", L"--snapshot", L"--windows", L"--edition"}},
            {Command::build_plan, {L"--out", L"--snapshot", L"--windows", L"--edition", L"--layer-id",
                                   L"--work", L"--servicing-stack", L"--recipe-dir"}},
            {Command::build, {L"--out", L"--snapshot", L"--windows", L"--edition", L"--layer-id",
                              L"--work", L"--servicing-stack", L"--recipe-dir", L"--generalize-scaffold"}},
            {Command::verify, {L"--out", L"--layer-files", L"--windows", L"--recipe-dir", L"--edition"}},
            {Command::reconcile, {L"--out", L"--records", L"--layer-store"}},
            {Command::instance_create, {L"--out", L"--layer-files", L"--layer-id", L"--image-id",
                                        L"--storage-root", L"--records", L"--parent-disk"}},
            {Command::instance_start, {L"--out", L"--record", L"--memory-mb", L"--processors", L"--console-pipe", L"--hosting-suffix", L"--secure-boot", L"--owner", L"--uefi-console", L"--memory-backing", L"--impersonate-service", L"--restore-template", L"--restore-runtime-state"}},
            {Command::instance_stop, {L"--out", L"--record"}},
            {Command::instance_list, {L"--out", L"--records"}},
            {Command::instance_sweep, {L"--out", L"--records", L"--owner"}},
            {Command::storage_create_cms, {L"--out", L"--layer-id", L"--parent-folder", L"--client-id"}},
            {Command::container_create_cms, {L"--out", L"--layer-id", L"--memory-mb", L"--friendly-name", L"--client-id", L"--start-activity", L"--hold-seconds", L"--rdp-access-sid", L"--deployment-guid"}},
            {Command::container_hold_existing, {L"--out", L"--container-id", L"--client-id", L"--hold-seconds"}},
            {Command::orchestrate, {L"--out", L"--plan"}},
            {Command::sandbox_status, {L"--out"}},
            {Command::layers, {L"--out", L"--root"}}};
        std::map<std::wstring, std::wstring> values;
        bool require_ready = false;
        bool confirmed = false;
        bool automation = false;
        bool viewer_listener = false;
        bool read_samples = false;
        bool graceful = false;
        bool no_memory_sharing = false;
        bool stop_on_reset = false;
        bool bare_guest = false;
        bool transient_state = false;
        bool no_suffix = false;
        bool attach_filter = false;
        bool terminate_on_close = false;
        bool uefi_debugger = false;
        bool crash_reporting = false;
        bool no_boot_entry = false;
        bool open_layer = false;
        bool match_platform = false;
        bool format_disk = false;
        bool encrypt_storage = false;
        bool keep_storage = false;
        bool start_activity = false;
        bool stream_events = false;
        bool restore_template = false;
        bool mirror_networks = false;
        std::set<std::wstring> seen;
        for (int i = offset; i < argc; ++i) {
            const std::wstring option = argv[i];
            if (!seen.insert(option).second) throw dbi::Error("invalid_arguments", "Repeated option");
            if (option == L"--json" &&
                (command == Command::inspect || command == Command::plan || command == Command::recipe ||
                 command == Command::build_plan || command == Command::verify)) continue;
            if (option == L"--require-ready" && (command == Command::plan || command == Command::build_plan)) {
                require_ready = true;
                continue;
            }
            if (option == L"--confirm-create-layer" && command == Command::build) { confirmed = true; continue; }
            if (option == L"--automation" && command == Command::build) { automation = true; continue; }
            if (option == L"--viewer-listener" && command == Command::build) { viewer_listener = true; continue; }
            if (option == L"--read-samples" && command == Command::verify) { read_samples = true; continue; }
            if (option == L"--confirm-create-instance" && command == Command::instance_create) { confirmed = true; continue; }
            if (option == L"--confirm-start" && command == Command::instance_start) { confirmed = true; continue; }
            if (option == L"--confirm-stop" && command == Command::instance_stop) { confirmed = true; continue; }
            if (option == L"--graceful" && command == Command::instance_stop) { graceful = true; continue; }
            if (option == L"--confirm-sweep" && command == Command::instance_sweep) { confirmed = true; continue; }
            if (option == L"--no-memory-sharing" && command == Command::instance_start) { no_memory_sharing = true; continue; }
            if (option == L"--stop-on-reset" && command == Command::instance_start) { stop_on_reset = true; continue; }
            if (option == L"--bare-guest" && command == Command::instance_start) { bare_guest = true; continue; }
            if (option == L"--transient-guest-state" && command == Command::instance_start) { transient_state = true; continue; }
            if (option == L"--no-hosting-suffix" && command == Command::instance_start) { no_suffix = true; continue; }
            if (option == L"--attach-layer-filter" && command == Command::instance_start) { attach_filter = true; continue; }
            if (option == L"--terminate-on-last-handle" && command == Command::instance_start) { terminate_on_close = true; continue; }
            if (option == L"--uefi-debugger" && command == Command::instance_start) { uefi_debugger = true; continue; }
            if (option == L"--crash-reporting" && command == Command::instance_start) { crash_reporting = true; continue; }
            if (option == L"--no-boot-entry" && command == Command::instance_start) { no_boot_entry = true; continue; }
            if (option == L"--open-layer" && command == Command::instance_start) { open_layer = true; continue; }
            if (option == L"--match-platform-document" && command == Command::instance_start) { match_platform = true; continue; }
            if (option == L"--format-disk" && command == Command::instance_create) { format_disk = true; continue; }
            if (option == L"--confirm-create-storage" && command == Command::storage_create_cms) { confirmed = true; continue; }
            if (option == L"--encrypt" && command == Command::storage_create_cms) { encrypt_storage = true; continue; }
            if (option == L"--keep" && command == Command::storage_create_cms) { keep_storage = true; continue; }
            if (option == L"--confirm-create-container" && (command == Command::container_create_cms || command == Command::container_hold_existing)) { confirmed = true; continue; }
            if (option == L"--keep" && command == Command::container_create_cms) { keep_storage = true; continue; }
            if (option == L"--start-activity" && command == Command::container_create_cms) { start_activity = true; continue; }
            if (option == L"--stream-events" && command == Command::container_create_cms) { stream_events = true; continue; }
            if (option == L"--restore" && command == Command::container_create_cms) { restore_template = true; continue; }
            if (option == L"--mirror-networks" && command == Command::container_create_cms) { mirror_networks = true; continue; }
            if (!allowed.at(command).contains(option)) throw dbi::Error("invalid_arguments", "Unknown option: " + dbi::utf8(option));
            if (++i >= argc || std::wstring_view(argv[i]).starts_with(L"--") || std::wstring_view(argv[i]).empty()) throw dbi::Error("invalid_arguments", "Missing option value");
            values[option] = argv[i];
        }
        // Refuse before any inspection or record write (the plan blocker stays as a guard for other callers).
        if (viewer_listener && !automation)
            throw dbi::Error("invalid_arguments", "--viewer-listener needs --automation");
        const auto value = [&](const wchar_t* option) { return values.contains(option) ? values.at(option) : std::wstring(); };
        // --recipe-dir names a recipe outright; without it the host's own WinSxS is searched. The
        // explicit form is what lets a build be made to fail on purpose (P3-03).
        const auto recipe_for = [&](const dbi::fs::path& windows, const std::string& edition) {
            return values.contains(L"--recipe-dir")
                       ? dbi::image::read_recipe(dbi::image::recipe_at(values.at(L"--recipe-dir"), edition))
                       : dbi::image::read_recipe(dbi::image::find_recipe(windows, edition));
        };
        const dbi::fs::path output = value(L"--out"), snapshot_path = value(L"--snapshot");
        const dbi::fs::path profiles = values.contains(L"--profiles") ? dbi::fs::path(values.at(L"--profiles")) : dbi::executable_directory() / L"profiles";
        const dbi::fs::path contracts = values.contains(L"--contracts") ? dbi::fs::path(values.at(L"--contracts")) : dbi::executable_directory() / L"contracts";
        const dbi::ComponentSelection selection{dbi::utf8(value(L"--recipe")), dbi::utf8(value(L"--servicing-stack"))};
        const auto observe = [&] { return snapshot_path.empty() ? dbi::inspect_host() : dbi::read_json(snapshot_path); };
        dbi::Json result;
        int exit_code = 0;
        if (command == Command::plan) {
            // By default the shipped records and this PC's qualification records (profiles.local,
            // contracts.local) are read together. A named directory is read alone and marked "named"; a
            // PC's own record folders are only read through the default set, which applies their rules.
            const auto refuse_local = [](const dbi::fs::path& folder) {
                const auto normal = folder.lexically_normal();
                auto name = normal.filename();
                if (name.empty() || name == L".") name = normal.parent_path().filename();  // a trailing backslash or dot
                auto extension = name.extension().wstring();
                std::transform(extension.begin(), extension.end(), extension.begin(), ::towlower);
                bool local = extension == L".local";
                for (const auto* own : {L"profiles.local", L"contracts.local"}) {
                    std::error_code error;
                    local = local || dbi::fs::equivalent(folder, dbi::executable_directory() / own, error);
                }
                if (local)
                    throw dbi::Error("invalid_arguments", "This PC's record folders are read by default, not as --profiles/--contracts");
            };
            auto profile_set = values.contains(L"--profiles") ? (refuse_local(profiles), dbi::load_profiles(profiles))
                                                               : dbi::load_profile_set(dbi::executable_directory());
            auto contract_set = values.contains(L"--contracts") ? (refuse_local(contracts), dbi::load_contracts(contracts, true))
                                                                 : dbi::load_contract_set(dbi::executable_directory());
            if (values.contains(L"--profiles")) for (auto& profile : profile_set) profile["record_source"] = "named";
            if (values.contains(L"--contracts")) for (auto& entry : contract_set) entry["source"] = "named";
            const auto observed = observe();
            result = dbi::plan_image(observed, profile_set, !snapshot_path.empty(), contract_set);
            // The payload a viewer workspace would stage from this dbictl's directory; a v2/v3
            // contract's execution_scope pins its fingerprint, a v4 one only checks it is there
            // (read-only computation).
            if (snapshot_path.empty() && observed.contains("windows_directory") && observed.at("windows_directory").is_string()) {
                try {
                    const auto assets = dbi::image::automation_inputs(dbi::wide(observed.at("windows_directory").get<std::string>()),
                                                                      dbi::executable_directory(), true);
                    result["automation_scope_viewer_sha256"] = dbi::automation_scope_fingerprint(assets);
                    // Scope v3 pins the run-time agent payload separately from the layer; v4 does not pin it.
                    try { result["payload_sha256"] = dbi::workspace::payload_manifest(dbi::executable_directory()).at("sha256"); }
                    catch (const dbi::Error& error) { result["payload_error"] = error.code(); }
                    // The image keys a viewer start of this package would use (location-independent, then the
                    // legacy one it falls back to): cleanup keeps exactly that image of this build.
                    if (result.value("can_execute", false) || (result.contains("trial") && result["trial"].value("eligible", false))) {
                        try {
                            const auto permitted = dbi::accept_trial(result, true);
                            const auto payload = result.value("payload_sha256", std::string());
                            result["execution_image_keys"] = {{"current", dbi::execution_image_key(permitted, assets, true, payload)},
                                                              {"legacy", dbi::legacy_execution_image_key(permitted, assets, true, payload)}};
                        } catch (const dbi::Error& error) { result["execution_image_keys_error"] = error.code(); }
                    }
                    // The builder only makes the boot/payload layout now; a v2 scope pins the old one.
                    // No contract record (an unknown build) leaves no scope to compare.
                    const auto scope = result.contains("contract") ? result["contract"].value("execution_scope", dbi::Json()) : dbi::Json();
                    // Compared as JSON: a scope not validated yet may hold any type or size there.
                    if (scope.is_object() && scope.contains("version") && scope.at("version") == 2)
                        result["execution_scope_note"] = "v2 scope pins the old in-layer agent layout; this build needs a v3 or v4 scope";
                } catch (const dbi::Error& error) {
                    result["automation_scope_viewer_error"] = error.code();
                }
            }
            if (require_ready && !result.at("can_execute").get<bool>()) exit_code = 3;
        } else if (command == Command::sandbox_status) {
            // Read-only (process list + HcsEnumerateComputeSystems): what the launcher asks before a delete,
            // a qualify or a desktop logon, so the user's own Windows Sandbox is never touched (rule 3).
            result = dbi::runtime::sandbox_presence();
        } else if (command == Command::layers) {
            // Read-only (the CmService registry, the root's image records, the host recipe's Metadata.json): how
            // many container base layers this PC holds for this Windows build and whose. The launcher shows it,
            // and a new preparation is refused beside too many layers of other work folders (layer_census.hpp).
            const dbi::fs::path census_root = value(L"--root");
            if (!census_root.empty() && !census_root.is_absolute())
                throw dbi::Error("invalid_arguments", "--root must be an absolute path");
            result = dbi::workspace::host_layer_census(census_root.lexically_normal());
        } else if (command == Command::orchestrate) {
            // Validate + route a decomposed task plan: decide host vs disposable sandbox per unit and emit the
            // isolated-run requests. Read-only (produces routing JSON); it does not execute anything itself.
            const dbi::fs::path plan_path = value(L"--plan");
            if (plan_path.empty()) throw dbi::Error("invalid_arguments", "orchestrate requires --plan FILE");
            result = dbi::orchestrator::route(dbi::read_json(plan_path));
        } else if (command == Command::recipe) {
            // Read-only: this resolves which recipe component this host would build from and what it
            // says to install. Nothing is created, so it is safe to run anywhere, including L0.
            const dbi::fs::path windows =
                values.contains(L"--windows") ? dbi::fs::path(values.at(L"--windows")) : dbi::fs::path(LR"(C:\Windows)");
            std::string edition = dbi::utf8(value(L"--edition"));
            if (edition.empty()) {
                const auto snapshot = observe();
                if (dbi::section_ok(snapshot.at("os"))) edition = snapshot.at("os").value("edition", std::string());
            }
            if (edition.empty()) throw dbi::Error("invalid_arguments", "Cannot tell the edition; pass --edition");
            const auto where = dbi::image::find_recipe(windows, edition);
            const auto recipe = dbi::image::read_recipe(where);
            result = dbi::Json{{"kind", "dbi.recipe"},
                               {"schema_version", 1},
                               {"tool_version", dbi::tool_version},
                               {"edition", edition},
                               {"component", where.component},
                               {"version", where.version},
                               {"directory", dbi::path_utf8(where.directory)},
                               {"config", dbi::path_utf8(where.config)},
                               {"metadata", dbi::path_utf8(where.metadata)},
                               {"adjustments", dbi::path_utf8(where.adjustments)},
                               {"packages", recipe.packages},
                               {"package_list_argument", dbi::image::package_list_argument(recipe.packages)}};
        } else if (command == Command::build_plan) {
            // Read-only: this says what a build would do and what stops it. It creates nothing, so the
            // answer is useful on a host where the build itself must never run.
            const dbi::fs::path windows =
                values.contains(L"--windows") ? dbi::fs::path(values.at(L"--windows")) : dbi::fs::path(LR"(C:\Windows)");
            std::string edition = dbi::utf8(value(L"--edition"));
            std::string build_id;
            if (edition.empty() || true) {
                const auto snapshot = observe();
                if (dbi::section_ok(snapshot.at("os"))) {
                    if (edition.empty()) edition = snapshot.at("os").value("edition", std::string());
                    build_id = std::to_string(snapshot.at("os").value("build", 0)) + "." +
                               std::to_string(snapshot.at("os").value("ubr", 0));
                }
            }
            if (edition.empty()) throw dbi::Error("invalid_arguments", "Cannot tell the edition; pass --edition");
            dbi::image::BuildRequest request;
            request.recipe = recipe_for(windows, edition);
            request.layer_id = dbi::utf8(value(L"--layer-id"));
            request.work_directory = value(L"--work");
            request.servicing_stack = value(L"--servicing-stack");
            request.host_build = build_id;
            request.host_edition = edition;
            result = dbi::image::to_json(dbi::image::plan_build(request));
            result["edition"] = edition;
            result["recipe_component"] = request.recipe.where.component;
            result["packages"] = request.recipe.packages;
            if (!result.at("can_execute").get<bool>() && require_ready) exit_code = 3;
        } else if (command == Command::reconcile) {
            // Read-only. What our records claim against what the machine has, after a crash or a
            // run of failure injections. It deletes nothing - see reconcile_images.
            const dbi::fs::path records =
                values.contains(L"--records") ? dbi::fs::path(values.at(L"--records")) : dbi::fs::current_path();
            result = dbi::image::reconcile_images(records, value(L"--layer-store"));
            if (result.value("verdict", std::string()) != "consistent") exit_code = 3;
        } else if (command == Command::build) {
            // This one creates state on the machine. It refuses without --confirm-create-layer, and the
            // plan's own refusals (a foreign wcifs descriptor id, a missing servicing stack, a layer id
            // that is not a fresh GUID) stop it before anything is created.
            const dbi::fs::path windows =
                values.contains(L"--windows") ? dbi::fs::path(values.at(L"--windows")) : dbi::fs::path(LR"(C:\Windows)");
            std::string edition = dbi::utf8(value(L"--edition"));
            std::string build_id;
            {
                const auto snapshot = observe();
                if (dbi::section_ok(snapshot.at("os"))) {
                    if (edition.empty()) edition = snapshot.at("os").value("edition", std::string());
                    build_id = std::to_string(snapshot.at("os").value("build", 0)) + "." +
                               std::to_string(snapshot.at("os").value("ubr", 0));
                }
            }
            if (edition.empty()) throw dbi::Error("invalid_arguments", "Cannot tell the edition; pass --edition");
            dbi::image::BuildRequest request;
            request.recipe = recipe_for(windows, edition);
            request.layer_id = dbi::utf8(value(L"--layer-id"));
            if (request.layer_id.empty()) {
                GUID fresh{};
                CoCreateGuid(&fresh);
                wchar_t text[40]{};
                StringFromGUID2(fresh, text, 40);
                std::wstring braced(text);
                request.layer_id = dbi::utf8(braced.substr(1, braced.size() - 2));
            }
            request.work_directory = value(L"--work");
            request.servicing_stack = value(L"--servicing-stack");
            request.generalize_scaffold = value(L"--generalize-scaffold");  // H-147: empty = inject nothing
            request.automation = automation;
            request.automation_viewer_listener = viewer_listener;
            request.host_build = build_id;
            request.host_edition = edition;
            const auto plan = dbi::image::plan_build(request);
            const dbi::fs::path record = request.work_directory.empty()
                                             ? dbi::fs::path()
                                             : request.work_directory / (request.layer_id + ".imagerecord.json");
            const auto done = dbi::image::execute_build(request, plan, confirmed, record);
            result = dbi::image::to_json(done.record);
            result["plan"] = dbi::image::to_json(plan);
            result["record_path"] = dbi::path_utf8(record);
            result["persisted"] = done.persisted;
            result["platform_ready"] = done.platform_ready;
            result["failed_step"] = done.failed_step;
            result["host_changes"] = done.host_changes;
            result["host_unchanged"] = done.host_changes.empty();
            if (!done.failed_step.empty()) exit_code = 1;
        } else if (command == Command::verify) {
            // Read-only unless --read-samples, which hydrates the sampled files on purpose and says so
            // in the report.
            dbi::image::VerifyOptions options;
            options.layer_files = value(L"--layer-files");
            if (options.layer_files.empty()) {
                throw dbi::Error("invalid_arguments", "--layer-files is required for image verify");
            }
            if (values.contains(L"--windows")) {
                // parent_path() on "C:\Windows\" gives "C:\Windows", which would make every host
                // path C:\Windows\Windows\...; on "C:" it gives "", which resolves against the
                // process's current directory. Either way the host comparison silently stops
                // happening and the report still looks clean, so refuse instead of guessing.
                const dbi::fs::path windows = dbi::fs::path(values.at(L"--windows")).lexically_normal();
                dbi::fs::path root = windows.parent_path();
                if (root.empty() || !root.has_root_path()) {
                    throw dbi::Error("invalid_arguments",
                                     "--windows must be an absolute path to a Windows directory, "
                                     "without a trailing separator");
                }
                std::error_code ec;
                if (!dbi::fs::is_directory(root, ec)) {
                    throw dbi::Error("invalid_arguments",
                                     "--windows: the parent of that path is not a directory");
                }
                options.host_root = std::move(root);
            }
            // With a recipe, verify can also answer "did the packages it asked for actually go
            // in" - which nothing asked before H-83, and which containerworker will not tell us.
            if (values.contains(L"--recipe-dir")) {
                std::string recipe_edition = dbi::utf8(value(L"--edition"));
                if (recipe_edition.empty()) {
                    const auto snapshot = observe();
                    if (dbi::section_ok(snapshot.at("os"))) {
                        recipe_edition = snapshot.at("os").value("edition", std::string());
                    }
                }
                if (recipe_edition.empty()) {
                    throw dbi::Error("invalid_arguments",
                                     "--recipe-dir needs --edition when the edition cannot be read");
                }
                options.expected_packages =
                    dbi::image::read_recipe(dbi::image::recipe_at(values.at(L"--recipe-dir"),
                                                                  recipe_edition))
                        .packages;
            }
            options.read_samples = read_samples;
            const auto verified = dbi::image::verify_layer(options);
            result = verified.report;
            if (!verified.ok) exit_code = 3;
        } else if (command == Command::instance_create) {
            // Creates a disk on this machine and nothing in the platform: no compute system exists
            // after this, so an instance that is never started costs one directory.
            dbi::runtime::CreateInstanceRequest request;
            request.layer_files = value(L"--layer-files");
            if (request.layer_files.empty()) {
                throw dbi::Error("invalid_arguments", "--layer-files is required for instance create");
            }
            request.layer_id = dbi::utf8(value(L"--layer-id"));
            if (request.layer_id.empty()) {
                // The layer's own directory is named for it; taking the id from the path beats asking
                // for it twice and getting the two out of step.
                request.layer_id = dbi::path_utf8(request.layer_files.parent_path().filename());
            }
            request.image_id = dbi::utf8(value(L"--image-id"));
            request.storage_root = values.contains(L"--storage-root")
                                       ? dbi::fs::path(values.at(L"--storage-root"))
                                       : dbi::fs::path(LR"(C:\ProgramData\dbi\InstanceStorages)");
            request.record_directory = values.contains(L"--records")
                                           ? dbi::fs::path(values.at(L"--records"))
                                           : dbi::fs::path(LR"(C:\ProgramData\dbi\Instances)");
            request.parent_disk = value(L"--parent-disk");
            request.format_disk = format_disk;
            {
                const auto snapshot = observe();
                if (dbi::section_ok(snapshot.at("os"))) {
                    request.host_build = std::to_string(snapshot.at("os").value("build", 0)) + "." +
                                         std::to_string(snapshot.at("os").value("ubr", 0));
                }
            }
            dbi::fs::path record_path;
            const auto record = dbi::runtime::create_instance(request, confirmed, record_path);
            result = dbi::runtime::to_json(record);
            result["record_path"] = dbi::path_utf8(record_path);
        } else if (command == Command::instance_start) {
            const dbi::fs::path record = value(L"--record");
            if (record.empty()) throw dbi::Error("invalid_arguments", "--record is required for instance start");
            dbi::runtime::StartOptions options;
            if (values.contains(L"--memory-mb")) options.memory_mb = static_cast<unsigned>(std::stoul(values.at(L"--memory-mb")));
            if (values.contains(L"--processors")) options.processor_count = static_cast<unsigned>(std::stoul(values.at(L"--processors")));
            options.memory_sharing = !no_memory_sharing;
            options.stop_on_reset = stop_on_reset;
            options.match_platform_document = match_platform;
            options.configure_guest = !bare_guest;
            options.transient_guest_state = transient_state;
            if (values.contains(L"--hosting-suffix")) options.hosting_process_suffix = dbi::utf8(values.at(L"--hosting-suffix"));
            if (no_suffix) options.hosting_process_suffix.clear();
            options.attach_layer_filter = attach_filter;
            if (values.contains(L"--secure-boot")) options.secure_boot_template = dbi::utf8(values.at(L"--secure-boot"));
            if (values.contains(L"--owner")) options.owner = dbi::utf8(values.at(L"--owner"));
            if (values.contains(L"--uefi-console")) options.uefi_console = dbi::utf8(values.at(L"--uefi-console"));
            options.uefi_debugger = uefi_debugger;
            options.crash_reporting = crash_reporting;
            options.no_boot_entry = no_boot_entry;
            options.open_layer = open_layer;
            if (values.contains(L"--impersonate-service")) options.impersonate_service = dbi::utf8(values.at(L"--impersonate-service"));
            if (values.contains(L"--memory-backing")) options.memory_backing = dbi::utf8(values.at(L"--memory-backing"));
            if (values.contains(L"--restore-template")) options.restore_template_id = dbi::utf8(values.at(L"--restore-template"));
            if (values.contains(L"--restore-runtime-state")) options.restore_runtime_state = dbi::utf8(values.at(L"--restore-runtime-state"));
            options.terminate_on_last_handle_closed = terminate_on_close;
            if (values.contains(L"--console-pipe")) options.firmware_console_pipe = dbi::utf8(values.at(L"--console-pipe"));
            const auto started = dbi::runtime::start_instance(record, options, confirmed);
            result = started.report;
            if (!started.running && result.value("status", std::string()) != "would_start") exit_code = 1;
        } else if (command == Command::instance_stop) {
            const dbi::fs::path record = value(L"--record");
            if (record.empty()) throw dbi::Error("invalid_arguments", "--record is required for instance stop");
            result = dbi::runtime::stop_instance(record, graceful, confirmed);
            const auto status = result.value("status", std::string());
            if (status == "stop_failed") exit_code = 1;
        } else if (command == Command::instance_list) {
            // Read-only: compares what our records claim with what the platform has.
            const dbi::fs::path records = values.contains(L"--records")
                                              ? dbi::fs::path(values.at(L"--records"))
                                              : dbi::fs::path(LR"(C:\ProgramData\dbi\Instances)");
            result = dbi::runtime::reconcile_instances(records);
            for (const auto& row : result.at("instances")) {
                if (row.value("verdict", std::string()).starts_with("needs_reconcile")) exit_code = 3;
            }
        } else if (command == Command::instance_sweep) {
            // Terminates compute systems that claim our owner name and that no record accounts for.
            const dbi::fs::path records = values.contains(L"--records")
                                              ? dbi::fs::path(values.at(L"--records"))
                                              : dbi::fs::path(LR"(C:\ProgramData\dbi\Instances)");
            const std::string owner = values.contains(L"--owner") ? dbi::utf8(values.at(L"--owner")) : "dbictl";
            result = dbi::runtime::sweep_orphans(records, owner, confirmed);
        } else if (command == Command::storage_create_cms) {
            // Asks CmService to create a storage (an RPC that also persists it), so it refuses without
            // its confirm flag like the other state-changing commands.
            if (!confirmed) {
                throw dbi::Error("invalid_arguments",
                                 "storage create-cms asks CmService to make and persist a storage - a state "
                                 "change that belongs in the lab VM (L1), after a checkpoint, with a layer you "
                                 "built yourself (never a platform or user layer). Pass --confirm-create-storage.");
            }
            const std::string layer_id = dbi::utf8(value(L"--layer-id"));
            if (layer_id.empty()) throw dbi::Error("invalid_arguments", "--layer-id is required for storage create-cms");
            int client_id = 2;  // what cmdiag uses; valid 1..32
            if (values.contains(L"--client-id")) {
                const std::wstring& raw = values.at(L"--client-id");
                try {
                    size_t pos = 0;
                    client_id = std::stoi(raw, &pos);
                    if (pos != raw.size()) throw std::invalid_argument("trailing characters");
                } catch (const std::exception&) {
                    throw dbi::Error("invalid_arguments", "--client-id must be an integer in 1..32");
                }
            }
            const std::wstring parent_folder = value(L"--parent-folder");
            result = dbi::runtime::probe_cms_create_storage(layer_id, client_id, parent_folder,
                                                            encrypt_storage, keep_storage);
        } else if (command == Command::container_create_cms) {
            // Creates a CmService container (a VM) and maps a layered storage into it - the platform's
            // own VM-creation path (H-121/H-126/H-127). Reversible by default, so it refuses without
            // its confirm flag and belongs in the lab (L1) after a checkpoint.
            if (!confirmed) {
                throw dbi::Error("invalid_arguments",
                                 "container create-cms makes a service-owned VM (CmsCreateContainer) and persists a "
                                 "storage - a state change for the lab VM (L1), after a checkpoint, on a layer you "
                                 "built. Pass --confirm-create-container.");
            }
            const std::string layer_id = dbi::utf8(value(L"--layer-id"));
            if (layer_id.empty()) throw dbi::Error("invalid_arguments", "--layer-id is required for container create-cms");
            int client_id = 32;  // what ManagedWindowsVM uses for a Sandbox VM (H-126)
            if (values.contains(L"--client-id")) {
                const std::wstring& raw = values.at(L"--client-id");
                try { size_t pos = 0; client_id = std::stoi(raw, &pos); if (pos != raw.size()) throw std::invalid_argument("x"); }
                catch (const std::exception&) { throw dbi::Error("invalid_arguments", "--client-id must be an integer in 1..32"); }
            }
            unsigned long long memory_mb = 2048;
            if (values.contains(L"--memory-mb")) memory_mb = std::stoull(values.at(L"--memory-mb"));
            std::wstring friendly = values.contains(L"--friendly-name") ? values.at(L"--friendly-name") : L"dbi-vm";
            unsigned hold_seconds = 45;
            if (values.contains(L"--hold-seconds")) hold_seconds = static_cast<unsigned>(std::stoul(values.at(L"--hold-seconds")));
            // --rdp-access-sid: comma-separated string SIDs that may open the screen pipe (a viewer runs as
            // one of them). "me" resolves to the current user's SID. Empty = no viewer access (default).
            std::vector<std::wstring> rdp_sids;
            if (values.contains(L"--rdp-access-sid")) {
                const std::wstring raw = values.at(L"--rdp-access-sid");
                for (size_t start = 0; start <= raw.size();) {
                    const size_t comma = raw.find(L',', start);
                    std::wstring one = raw.substr(start, comma == std::wstring::npos ? std::wstring::npos : comma - start);
                    if (one == L"me") one = dbi::wide(dbi::runtime::current_user_sid());
                    if (!one.empty()) rdp_sids.push_back(one);
                    if (comma == std::wstring::npos) break;
                    start = comma + 1;
                }
            }
            const std::string deployment_guid = values.contains(L"--deployment-guid") ? dbi::utf8(values.at(L"--deployment-guid")) : std::string{};
            std::function<void(const dbi::Json&)> on_status;
            if (stream_events) on_status = [](const dbi::Json& event) {
                std::cout << event.dump(-1, ' ', true) << '\n' << std::flush;
                if (!std::cout) throw dbi::Error("output_write_failed", "Could not write container event");
            };
            result = dbi::runtime::probe_cms_create_container(layer_id, client_id, memory_mb, friendly, keep_storage, start_activity, hold_seconds, rdp_sids, restore_template, deployment_guid, mirror_networks, on_status);
        } else if (command == Command::container_hold_existing) {
            // Takes a reference on an already-running CmService container so it is not torn down when the
            // platform's first-boot activity releases its own reference (P4-01 Option A). A state change in
            // the lab (L1), so it refuses without the confirm flag like container create-cms.
            if (!confirmed) {
                throw dbi::Error("invalid_arguments",
                                 "container hold-existing takes an activity reference on a running CmService VM "
                                 "to keep it alive - a state change for the lab VM (L1), after a checkpoint. "
                                 "Pass --confirm-create-container.");
            }
            const std::string cid = dbi::utf8(value(L"--container-id"));
            if (cid.empty()) throw dbi::Error("invalid_arguments", "--container-id is required for container hold-existing");
            int client_id = 32;
            if (values.contains(L"--client-id")) {
                const std::wstring& raw = values.at(L"--client-id");
                client_id = std::stoi(raw);
            }
            unsigned hold_seconds = 120;
            if (values.contains(L"--hold-seconds")) hold_seconds = static_cast<unsigned>(std::stoul(values.at(L"--hold-seconds")));
            result = dbi::runtime::hold_existing_container(cid, client_id, hold_seconds);
        } else if (command == Command::generate) {
            result = dbi::generate_profile(observe(), selection);
        } else if (command == Command::refresh) {
            // Without --profiles a refresh records this PC's own observation (profiles.local, D-20261030-02);
            // the shipped profiles folder is written only when named.
            // A PC whose shipped profile already matches is reported (current/drifted), never shadowed: only a
            // build with no profile at all gets a new local one. Qualification names --profiles explicitly.
            const auto target = values.contains(L"--profiles") ? profiles : dbi::executable_directory() / L"profiles.local";
            if (!values.contains(L"--profiles")) dbi::fs::create_directories(target);
            const auto existing = values.contains(L"--profiles") ? dbi::load_profiles(target) : dbi::load_profile_set(dbi::executable_directory());
            const auto snapshot = observe();
            dbi::validate_snapshot(snapshot);
            const dbi::Json* matched = nullptr;
            if (dbi::section_ok(snapshot.at("os"))) for (const auto& candidate : existing) if (dbi::same_os(candidate.at("os"), snapshot.at("os"))) {
                if (matched) throw dbi::Error("ambiguous_profile", "More than one profile matches this OS identity");
                matched = &candidate;
            }
            // An existing profile keeps its own components so refresh reports file drift, not a different selection rule.
            auto chosen = selection;
            const auto available = [&](const char* section, const dbi::Json& name) {
                if (!dbi::section_ok(snapshot.at(section))) return false;
                for (const auto& candidate : snapshot.at(section).at("candidates")) if (candidate.at("component") == name) return true;
                return false;
            };
            if (matched && chosen.recipe.empty() && available("recipes", matched->at("recipe").at("component"))) chosen.recipe = matched->at("recipe").at("component");
            if (matched && chosen.servicing_stack.empty() && available("servicing_stacks", matched->at("servicing_stack").at("component")))
                chosen.servicing_stack = matched->at("servicing_stack").at("component");
            const auto profile = dbi::generate_profile(snapshot, chosen);
            result = {{"kind", "dbi.profile-refresh"}, {"schema_version", 1}, {"tool_version", dbi::tool_version}, {"created_at", dbi::utc_now()},
                {"source", snapshot_path.empty() ? "live_inspection" : "offline_snapshot"}, {"status", "created"}, {"path", nullptr},
                {"matched_profile_id", nullptr}, {"differences", dbi::Json::array()}, {"selection_rule_differs", nullptr}, {"profile", profile}};
            if (matched) {
                result["matched_profile_id"] = matched->at("id");
                result["differences"] = dbi::profile_differences(*matched, profile);
                result["status"] = result["differences"].empty() ? "current" : "drifted";
                try {
                    const auto by_rule = dbi::generate_profile(snapshot, selection);
                    result["selection_rule_differs"] = dbi::Json::array();
                    for (const auto* part : {"recipe", "servicing_stack"})
                        if (by_rule.at(part).at("component") != profile.at(part).at("component")) result["selection_rule_differs"].push_back(part);
                } catch (const dbi::Error&) { /* the rule cannot choose; the kept components still decide the status */ }
            } else {
                const auto path = target / dbi::wide(dbi::os_record_id(profile.at("os")) + ".json");
                if (path.parent_path() != (target / L"x").parent_path()) throw dbi::Error("invalid_profile", "Profile file name escapes the profile directory");
                if (dbi::fs::exists(path)) throw dbi::Error("profile_path_occupied", "Another profile already uses " + dbi::path_utf8(path.filename()));
                dbi::write_new_json(path, profile);
                result["path"] = dbi::path_utf8(path);
            }
            if (result["status"] == "drifted") exit_code = 3;
        } else {
            result = dbi::inspect_host(); dbi::validate_snapshot(result);
        }
        if (!output.empty()) dbi::write_new_json(output, result);
        // With --stream-events every stdout record is one JSON line, including the
        // final report; normal invocations retain their existing pretty JSON format.
        std::cout << result.dump(stream_events ? -1 : 2, ' ', true) << '\n';
        // Flushed here rather than at exit: this program calls undocumented exports, and a result that
        // was produced should survive a process that dies on its way out.
        std::cout.flush();
        return exit_code;
    } catch (const dbi::Error& error) {
        std::cerr << dbi::Json({{"error", {{"code", error.code()}, {"message", error.what()}}}}).dump(-1, ' ', true, dbi::Json::error_handler_t::replace) << '\n';
        static const std::set<std::string> invalid_input = {"invalid_arguments", "invalid_snapshot", "invalid_profile", "invalid_contract", "json_depth_limit",
            "component_selection_required", "component_not_found", "ambiguous_profile", "duplicate_profile", "contracts_missing", "invalid_utf8", "invalid_utf16", "invalid_plan",
            "invalid_local_contract", "local_records_invalid", "memory_exceeds_host"};
        return invalid_input.contains(error.code()) ? 2 : 1;
    } catch (const nlohmann::json::exception& error) {
        std::cerr << dbi::Json({{"error", {{"code", "invalid_json"}, {"message", error.what()}}}}).dump(-1, ' ', true, dbi::Json::error_handler_t::replace) << '\n'; return 2;
    } catch (const std::exception& error) {
        std::cerr << dbi::Json({{"error", {{"code", "operation_failed"}, {"message", error.what()}}}}).dump(-1, ' ', true, dbi::Json::error_handler_t::replace) << '\n'; return 1;
    }
}
