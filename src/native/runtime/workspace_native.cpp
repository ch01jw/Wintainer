#include "runtime/workspace.hpp"
#include "runtime/workspace_image.hpp"
#include "runtime/workspace_reconcile.hpp"
#include "runtime/layer_census.hpp"
#include "runtime/cms_container.hpp"
#include "runtime/cms_lifetime.hpp"
#include "runtime/hcs_runtime.hpp"
#include "inspect/host_inspector.hpp"
#include "image/build_runner.hpp"
#include "image/image_plan.hpp"
#include "image/automation_assets.hpp"
#include "common/execution_identity.hpp"
#include "runtime/instance_storage.hpp"  // current_user_sid(): the viewer runs as the broker identity
#include "runtime/guest_payload.hpp"
#include <objbase.h>
#include <aclapi.h>
#include <sddl.h>
#include <algorithm>
#include <cctype>

namespace dbi::workspace {
void require_inspection_cleanup(const inspection::QueryResult& query, const Events& events) {
    if (!query.cleanup_confirmed) {
        events({{"phase", "inspection_cleanup_unconfirmed"}, {"query_worker", inspection::query_metadata(query)}});
        throw Error("inspection_worker_cleanup_unconfirmed",
                    "Read-only query child termination is unconfirmed; retain its observation for reconciliation");
    }
}
namespace {
std::string canonical_guid(std::string value) {
    if (value.size() == 38 && value.front() == '{' && value.back() == '}') value = value.substr(1, 36);
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!valid_id(value)) throw Error("invalid_resource_identity", "Platform did not return a canonical GUID");
    return value;
}
struct Preparation {
    std::timed_mutex mutex;
};
// One image preparation at a time on this PC (native review 2026-11-15): the layer census and the layer a build
// creates must not interleave with another work folder's, or two preparations both see room for one more image.
// A named mutex, made for Administrators and SYSTEM only and owned by Administrators: a process without the
// administrator token can neither hold it nor, by creating the name first, pass for its maker (a mutex under
// that name that is not an administrator's is never waited on). The limit it serves keeps layers from piling
// up and nothing else depends on it, so whatever goes wrong here the preparation goes on without the gate.
class HostImageGate {
public:
    HostImageGate() = default;
    HostImageGate(const HostImageGate&) = delete;
    HostImageGate& operator=(const HostImageGate&) = delete;
    ~HostImageGate() {
        if (mutex_ && owned_) ReleaseMutex(mutex_);
        if (mutex_) CloseHandle(mutex_);
    }
    bool open() {
        constexpr const wchar_t* name = L"Global\\Wintainer-image-preparation";
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:BAG:BAD:P(A;;GA;;;BA)(A;;GA;;;SY)", SDDL_REVISION_1,
                                                                 &descriptor, nullptr)) {
            SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
            mutex_ = CreateMutexW(&attributes, FALSE, name);
            LocalFree(descriptor);
        }
        if (!mutex_) mutex_ = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE | READ_CONTROL, FALSE, name);
        if (mutex_ && !administrators_own(mutex_)) { CloseHandle(mutex_); mutex_ = nullptr; }
        return mutex_ != nullptr;
    }
    // Waits in 200 ms steps until the mutex is this thread's (an abandoned one counts) or `limit_ms` passed;
    // `between` runs after each step that timed out and may throw (the caller's budget).
    template <class Between> void wait(ULONGLONG limit_ms, Between&& between) {
        const auto started = GetTickCount64();
        while (mutex_ && !owned_ && GetTickCount64() - started < limit_ms) {
            const auto waited = WaitForSingleObject(mutex_, 200);
            if (waited == WAIT_OBJECT_0 || waited == WAIT_ABANDONED) owned_ = true;
            else if (waited != WAIT_TIMEOUT) return;
            else between();
        }
    }
    bool owned() const { return owned_; }
private:
    static bool administrators_own(HANDLE object) {
        PSID owner = nullptr;
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (GetSecurityInfo(object, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr, nullptr, &descriptor) != ERROR_SUCCESS)
            return false;
        const bool ours = owner && (IsWellKnownSid(owner, WinBuiltinAdministratorsSid) || IsWellKnownSid(owner, WinLocalSystemSid));
        LocalFree(descriptor);
        return ours;
    }
    HANDLE mutex_ = nullptr;
    bool owned_ = false;
};
// How long a preparation waits for another work folder's: longer than a build takes here (5 to 10 minutes), short
// enough that one that hangs in the service does not cost every other work folder its whole hour.
constexpr ULONGLONG kImageGateWaitMs = 20 * 60 * 1000;
struct PreparedImage {
    image::ImageRecord record;
    std::string key;
    std::string host_key;
    bool trial = false;  // the plan that admitted this preparation was an accepted trial
};
PreparedImage prepare_image(const fs::path& root, std::stop_token stop, ULONGLONG deadline, const std::string& timeout_code,
                            const Events& events, bool viewer, bool trial, bool allow_extra_image) {
    require_process_execution_context();
    const auto check_budget = [&] {
        if (stop.stop_requested()) throw Error("start_cancelled", "Image preparation was cancelled before its next step");
        if (GetTickCount64() >= deadline) throw Error(timeout_code, "Image preparation deadline elapsed before its next step");
    };
    check_budget();
    const auto snapshot = inspect_host(stop, deadline, [&](const inspection::QueryResult& query) {
        require_inspection_cleanup(query, events);
    });
    check_budget();
    // Shipped records plus this PC's qualification records (profiles.local, contracts.local).
    const auto profiles = load_profile_set(executable_directory());
    const auto plan = accept_trial(plan_image(snapshot, profiles, false, load_contract_set(executable_directory())), trial);
    if (!plan_permits(plan)) {
        // A host update cannot inherit a previous build's execution permission.
        events({{"phase", "blocked"}, {"preparation", plan}});
        throw Error("host_contract_unverified", "Automatic preparation is blocked by the current host profile/contract; inspect preparation.blockers");
    }
    check_budget();
    const fs::path windows = wide(snapshot.at("windows_directory").get<std::string>());
    const auto host_key = plan.at("image_key").get<std::string>();
    const auto assets = image::automation_inputs(windows, executable_directory(), viewer);
    const auto payload = payload_manifest(executable_directory()).at("sha256").get<std::string>();
    require_execution_scope(plan, assets, viewer, payload);
    const auto identity = prepare_high_execution_context();
    events({{"phase", "execution_context_ready"}, {"identity", identity}});
    // An image prepared under the earlier, location-dependent key is reused where it is ready, so a PC
    // keeps one layer per build; new images use the location-independent key.
    auto image_key = execution_image_key(plan, assets, viewer, payload);
    const auto legacy_key = legacy_execution_image_key(plan, assets, viewer, payload);
    std::string key_kind = "v3";
    if (!image_ready(root / L"images" / wide(image_key)) && image_ready(root / L"images" / wide(legacy_key))) {
        image_key = legacy_key;
        key_kind = "legacy";
    }
    const auto directory = root / L"images" / wide(image_key);
    // A completed retirement of this key left only its record; it is set aside and the image prepared again.
    if (set_aside_retired_image(directory)) events({{"phase", "image_retired_set_aside"}, {"image_key", image_key}});
    const auto attributes = GetFileAttributesW(directory.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw Error("unsafe_image_cache", "Image cache cannot be a reparse point");
    require_image_not_retiring(directory); // refuse before recording a new preparation intent
    // An earlier build of this key that its broker or the PC cut off: set aside once nothing it made
    // exists any more, otherwise refused until cleanup retires it (workspace_reconcile.hpp).
    const auto interrupted = set_aside_interrupted_image(directory);
    if (interrupted.value("set_aside", false))
        events({{"phase", "image_interrupted_set_aside"}, {"image_key", image_key}, {"interrupted", interrupted}});
    else if (interrupted.contains("build_may_be_running"))
        throw Error("image_build_may_be_running", "An earlier build of this image was cut off and may still be servicing; restart the PC, then start again");
    else if (interrupted.contains("claims"))
        throw Error("image_needs_reconcile", "An interrupted image build left service resources; retire it (cleanup) before preparing again");
    // A new layer is about to be made (this key has no ready image). Each one sits beside the Windows Sandbox
    // base, keeps a CmService template in memory and keeps Windows Update's cumulative updates from installing
    // (I-180), and a work folder cannot reuse another's image: refused beside kOtherImageLimit or more layers of
    // this build that are neither the Sandbox base nor this root's own, unless the request allows one more
    // (I-181: 15 layers for one build from a new work folder per run). Before the intent: nothing was made yet.
    //
    // From here to the end of this preparation no other work folder prepares an image on this PC (HostImageGate).
    HostImageGate gate;
    if (!image_ready(directory)) {
        if (gate.open()) {
            bool told = false;
            gate.wait(kImageGateWaitMs, [&] {
                if (!told) { events({{"phase", "image_gate"}, {"image_gate", "waiting"}}); told = true; }
                if (!stop.stop_requested() && GetTickCount64() >= deadline)
                    throw Error(timeout_code, "Another work folder's image preparation did not end within this start's time limit");
                check_budget();
            });
            // "passed": it waited its limit and goes on beside the other preparation (the count below may then be
            // one short).
            if (told) events({{"phase", "image_gate"}, {"image_gate", gate.owned() ? "held" : "passed"}});
        } else {
            // The gate cannot be used (the name belongs to another owner, or it cannot be made): said, since two
            // preparations may then both see room for one more image.
            events({{"phase", "image_gate"}, {"image_gate", "unavailable"}});
        }
        Json census;
        for (int attempt = 0; census.is_null(); ++attempt) {
            try {
                census = host_layer_census(root, windows, snapshot.at("os").at("edition").get<std::string>(),
                                           std::to_string(snapshot["os"].at("build").get<uint32_t>()) + "." +
                                           std::to_string(snapshot["os"].at("ubr").get<uint32_t>()));
            } catch (const Error& error) {
                // The entries kept changing while they were read (a delete, another program): read again within
                // the budget, and after three tries the preparation goes on without the count rather than fail a
                // start over a guard. Entries that cannot be read at all are no passing state: this PC's layers
                // cannot be counted, which is refused unless the request allows an extra image anyway.
                const bool unsteady = error.code() == "retire_service_unstable";
                if (unsteady && attempt < 2) { check_budget(); continue; }
                events({{"phase", "layer_census"}, {"layer_census", {{"unavailable", error.code()}}}});
                if (!unsteady && !allow_extra_image)
                    throw Error("layer_census_unavailable", "This PC's container layers could not be counted (" + error.code() +
                                "); --allow-extra-image prepares the image without the count");
                break;
            }
        }
        if (!census.is_null()) {
            events({{"phase", "layer_census"}, {"layer_census", census.at("this_build")}});
            require_image_room(census, allow_extra_image);
        }
        check_budget();
    }
    // Durable intent precedes cache/build mutation. An incomplete image is retained
    // for reconciliation even when no runtime VM has been attempted yet.
    events({{"phase", "image_preparation_pending"}, {"image_key", image_key}, {"image_key_kind", key_kind},
            {"image_cache_directory", path_utf8(directory)}});
    fs::create_directories(directory);
    const auto index_path = directory / L"ready.json";
    const bool trial_accepted = !plan.value("can_execute", false);  // plan_permits held above
    if (auto cached = read_image_cache(directory, image_key))
        return {std::move(*cached), image_key, host_key, trial_accepted};
    const auto matched = std::find_if(profiles.begin(), profiles.end(), [&](const Json& p) {
        return p.at("id") == plan.at("profile").at("id");
    });
    if (matched == profiles.end()) throw Error("profile_missing", "Matched profile disappeared");
    const auto component = [&](const char* key) {
        const auto value = wide(matched->at(key).at("component").get<std::string>());
        if (fs::path(value).filename() != value || value == L"." || value == L"..")
            throw Error("invalid_profile", "Component must be a single directory name");
        return value;
    };
    image::BuildRequest build;
    build.host_edition = snapshot.at("os").at("edition").get<std::string>();
    build.host_build = std::to_string(snapshot["os"].at("build").get<uint32_t>()) + "." +
                       std::to_string(snapshot["os"].at("ubr").get<uint32_t>());
    build.recipe = image::read_recipe(image::recipe_at(windows / L"WinSxS" / component("recipe"), build.host_edition));
    build.servicing_stack = windows / L"WinSxS" / component("servicing_stack");
    build.host_root = windows.parent_path();
    build.automation = true;
    build.automation_windows_directory = windows;
    build.automation_expected_inputs = assets;
    build.automation_viewer_listener = viewer;
    build.worker_as_trustedinstaller = false; // scope v2: explicit High caller; never TI acquisition/fallback
    build.layer_id = new_id();
    build.work_directory = directory;
    const auto record_path = directory / (wide(build.layer_id) + L".imagerecord.json");
    check_budget();
    const auto build_plan = image::plan_build(build);
    check_budget(); // do not start servicing after time spent in recipe/plan I/O
    const auto built = image::execute_build(build, build_plan, true, record_path);
    if (!built.platform_ready || !built.failed_step.empty() || !built.host_changes.empty()) {
        // Which step, so a person is not sent to the image record for it (user PC 2026-11-14: adjust_layer,
        // 0x800705b4 after exactly 60 s). The layer it made stays until the PC restarts (workspace_reconcile.hpp).
        const std::string step = !built.failed_step.empty() ? built.failed_step
                               : !built.host_changes.empty() ? "host_inputs_changed" : "wait_for_platform_ready";
        // The first closed entry of that step (a step that is refused is logged a second time); a build that
        // threw has no entry of its own, and what it threw is in the unhandled_error entry.
        std::string code, what;
        for (const auto& entry : built.record.log)
            if (entry.step == step && !entry.result.empty()) { code = entry.result; break; }
        if (code.empty())
            for (const auto& entry : built.record.log)
                if (entry.step == "unhandled_error" && entry.detail.is_object() && entry.detail.contains("what") &&
                    entry.detail["what"].is_string())
                    what = utf8_prefix(entry.detail["what"].get<std::string>(), 200);
        throw Error("image_preparation_failed", "Image build did not become ready with unchanged host inputs (step " + step +
                    (code.empty() ? "" : ", result " + code) + ")" + (what.empty() ? "" : ": " + what) +
                    "; retain its image record");
    }
    // prepared_under_trial marks an image built while the contract was only a trial
    // record; it stays reusable under the same execution key (readers ignore extra fields).
    write_new_json(index_path, {{"record_id", build.layer_id}, {"image_key", image_key},
                                {"record_sha256", file_identity(record_path).at("sha256")},
                                {"prepared_under_trial", trial_accepted}});
    return {built.record, image_key, host_key, trial_accepted};
}
// A kept VM starts on the image it was made on (D-20261209-03). That image must still be ready in this root,
// carry the layer the kept VM recorded, and be of this PC's Windows build and edition; the plan of the current
// host must permit execution, as for every start. Nothing is prepared or built here, and the image the current
// plan would use need not be this one (lab 2026-12-10, I-236: a VM reopened on its storage ran while the root's
// current image was another layer). What a Windows update does to a kept VM was not observed: the build check
// refuses the start then.
PreparedImage open_kept_image(const fs::path& root, std::stop_token stop, ULONGLONG deadline, const std::string& timeout_code,
                              const Events& events, bool viewer, bool trial, const std::string& image_key,
                              const std::string& layer_id) {
    require_process_execution_context();
    const auto check_budget = [&] {
        if (stop.stop_requested()) throw Error("start_cancelled", "The start was cancelled before its next step");
        if (GetTickCount64() >= deadline) throw Error(timeout_code, "The start's deadline elapsed before its next step");
    };
    check_budget();
    const auto snapshot = inspect_host(stop, deadline, [&](const inspection::QueryResult& query) {
        require_inspection_cleanup(query, events);
    });
    check_budget();
    const auto plan = accept_trial(plan_image(snapshot, load_profile_set(executable_directory()), false,
                                              load_contract_set(executable_directory())), trial);
    if (!plan_permits(plan)) {
        events({{"phase", "blocked"}, {"preparation", plan}});
        throw Error("host_contract_unverified", "Starting is blocked by the current host profile/contract; inspect preparation.blockers");
    }
    const fs::path windows = wide(snapshot.at("windows_directory").get<std::string>());
    const auto assets = image::automation_inputs(windows, executable_directory(), viewer);
    const auto payload = payload_manifest(executable_directory()).at("sha256").get<std::string>();
    require_execution_scope(plan, assets, viewer, payload);
    const auto identity = prepare_high_execution_context();
    events({{"phase", "execution_context_ready"}, {"identity", identity}});
    if (!valid_image_key(image_key) || !valid_id(layer_id))
        throw Error("kept_record_incomplete", "This kept VM's record does not name its image; remove the kept VM");
    const auto directory = root / L"images" / wide(image_key);
    const auto attributes = GetFileAttributesW(directory.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw Error("unsafe_image_cache", "Image cache cannot be a reparse point");
    if (attributes == INVALID_FILE_ATTRIBUTES)
        throw Error("kept_image_missing", "The image this kept VM was made on is no longer in this work folder; remove the kept VM");
    require_image_not_retiring(directory);
    auto cached = read_image_cache(directory, image_key);
    if (!cached)
        throw Error("kept_image_missing", "The image this kept VM was made on is not ready in this work folder; remove the kept VM");
    if (canonical_guid(cached->layer_id) != layer_id)
        throw Error("kept_image_changed", "The image this kept VM was made on now has another layer; remove the kept VM");
    const auto build = std::to_string(snapshot["os"].at("build").get<uint32_t>()) + "." +
                       std::to_string(snapshot["os"].at("ubr").get<uint32_t>());
    if (cached->host_build != build || cached->host_edition != snapshot.at("os").at("edition").get<std::string>())
        throw Error("kept_image_other_build", "This kept VM was made on Windows build " + cached->host_build +
                    " and this PC now runs " + build + "; it cannot be started (remove the kept VM)");
    check_budget();
    // The record gets its image key (reconcile binds a record to its image by it). Nothing is being prepared, so
    // this is not an open image preparation.
    events({{"phase", "kept_image_opened"}, {"image_key", image_key}, {"image_cache_directory", path_utf8(directory)}});
    return {std::move(*cached), image_key, plan.at("image_key").get<std::string>(), !plan.value("can_execute", false)};
}
}
Runner native_runner(const fs::path& root) {
    auto preparation = std::make_shared<Preparation>();
    return [root, preparation](const Json& request, std::stop_token stop, const Events& events) -> Json {
        struct Com {
            HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            ~Com() { if (SUCCEEDED(hr)) CoUninitialize(); }
        } com;
        // This boundary is local control flow, not inferred from missing IDs in
        // an old record. Set it before publishing the creation intent: any
        // failure after that point remains a reconciliation candidate.
        bool creation_entered = false;
        try {
        if (FAILED(com.hr)) throw Error("com_failed", "Could not initialize workspace worker COM");
        // With a preparation deadline from the manager, preparation and the VM start have separate
        // budgets: the start deadline is set when the image is ready. A request without one keeps
        // a single deadline for both.
        const bool separate_budgets = request.contains("preparation_deadline_tick");
        ULONGLONG deadline = request.at(separate_budgets ? "preparation_deadline_tick" : "startup_deadline_tick").get<ULONGLONG>();
        std::string timeout_code = separate_budgets ? "preparation_timeout" : "startup_timeout";
        const auto expired = [&] {
            if (GetTickCount64() >= deadline)
                throw Error(timeout_code, timeout_code == "preparation_timeout" ? "Image preparation exceeded its deadline"
                                                                                : "The workspace startup deadline elapsed");
        };
        // A kept VM (D-20261209-03). keep: the storage this start makes stays when its VM, having run, ends.
        // kept: {storage_id, layer_id, image_key} of a kept VM this start opens again (set by the manager from
        // its own record of that VM, never from a client's request).
        const bool keep = request.value("keep", false);
        const bool reopening = request.contains("kept") && request["kept"].is_object();
        const auto kept_field = [&](const char* key) {
            return reopening && request["kept"].contains(key) && request["kept"][key].is_string()
                ? request["kept"][key].get<std::string>() : std::string();
        };
        PreparedImage prepared;
        {
            std::unique_lock lock(preparation->mutex, std::defer_lock);
            while (!lock.try_lock_for(std::chrono::milliseconds(50))) {
                if (stop.stop_requested()) return {{"cleaned_up", true}, {"cancelled_before_create", true}, {"runtime_creation", "not_attempted"}};
                expired();
            }
            if (stop.stop_requested()) return {{"cleaned_up", true}, {"cancelled_before_create", true}, {"runtime_creation", "not_attempted"}};
            expired();
            try {
                prepared = reopening
                    ? open_kept_image(root, stop, deadline, timeout_code, events, request.value("viewer", false),
                                      request.value("trial_unverified_build", false), kept_field("image_key"),
                                      kept_field("layer_id"))
                    : prepare_image(root, stop, deadline, timeout_code, events, request.value("viewer", false),
                                    request.value("trial_unverified_build", false),
                                    request.value("allow_extra_image", false));
            }
            catch (const Error& error) {
                if (error.code() == "start_cancelled" && stop.stop_requested())
                    return {{"cleaned_up", true}, {"cancelled_before_create", true}, {"runtime_creation", "not_attempted"}};
                throw;
            }
        }
        const auto& image_record = prepared.record;
        if (separate_budgets) {
            deadline = GetTickCount64() + request.at("startup_timeout_ms").get<unsigned>();
            timeout_code = "startup_timeout";
        }
        events({{"phase", "prepared"}, {"image_id", image_record.image_id}, {"layer_id", image_record.layer_id},
                {"viewer", request.value("viewer", false)}, {"trial_accepted", prepared.trial},
                {"startup_deadline_tick", deadline}});
        if (stop.stop_requested()) return {{"cleaned_up", true}, {"cancelled_before_create", true}, {"runtime_creation", "not_attempted"}};
        expired();
        const auto current = inspect_host(stop, deadline, [&](const inspection::QueryResult& query) {
            require_inspection_cleanup(query, events);
        });
        if (stop.stop_requested()) return {{"cleaned_up", true}, {"cancelled_before_create", true}, {"runtime_creation", "not_attempted"}};
        expired();
        const auto pre_boot = accept_trial(plan_image(current, load_profile_set(executable_directory()), false,
                                                      load_contract_set(executable_directory())),
                                           request.value("trial_unverified_build", false));
        const auto build = std::to_string(current["os"].value("build", 0)) + "." +
                           std::to_string(current["os"].value("ubr", 0));
        const auto current_assets = image::automation_inputs(
            wide(current.at("windows_directory").get<std::string>()), executable_directory(), request.value("viewer", false));
        const auto current_payload = payload_manifest(executable_directory()).at("sha256").get<std::string>();
        // A kept VM's own image need not be the one the current plan would use (open_kept_image); the host, its
        // build and its edition must still be what that image was made for.
        const bool current_image =
            execution_image_key(pre_boot, current_assets, request.value("viewer", false), current_payload) == prepared.key ||
            legacy_execution_image_key(pre_boot, current_assets, request.value("viewer", false), current_payload) == prepared.key;
        if (!plan_permits(pre_boot) || pre_boot.at("image_key") != prepared.host_key ||
            (!reopening && !current_image) ||
            image_record.host_build != build ||
            image_record.host_edition != current["os"].value("edition", "")) {
            events({{"phase", "blocked"}, {"preparation", pre_boot}});
            throw Error("host_changed_before_boot", "Current host no longer permits this image's execution");
        }
        require_execution_scope(pre_boot, current_assets, request.value("viewer", false), current_payload);
        // The agent travels as a run-time payload (D-20261028-04): staged once per digest under
        // the root, attached read-only once the VM runs, installed by DbiBoot inside the guest.
        // A v2 scope has no separate payload (its layer carries the agent); v3 and v4 do.
        Json payload_stage;
        if (pre_boot.at("contract").at("execution_scope").value("version", 0) >= 3) {
            payload_stage = stage_payload(root, executable_directory(), runtime::current_user_sid());
            if (payload_stage.at("sha256") != current_payload)
                throw Error("payload_changed", "The agent payload changed while it was staged");
            events({{"phase", "payload_staged"}, {"payload", payload_stage}});
        }
        (void)prepare_high_execution_context(); // recheck the actual thread/process before creating runtime resources
        if (stop.stop_requested()) return {{"cleaned_up", true}, {"cancelled_before_create", true}, {"runtime_creation", "not_attempted"}};
        expired();
        // Network mode "proxy" (D-20261103-05) lists the egress relay in the viewer table; the broker binds
        // it for this VM once it runs. "none" keeps the four-entry table every workspace had before. Decided
        // before "creating", so a refusal leaves nothing to reconcile.
        const bool egress = request.value("network", std::string("none")) == "proxy";
        if (egress && !request.value("viewer", false))
            throw Error("network_needs_viewer", "Network mode proxy needs the viewer image");
        // Kernel debugging (D-20261104-05): the name and this build's support are checked here, before
        // "creating", so a refusal leaves nothing to reconcile.
        const std::wstring kernel_debug_pipe = wide(request.value("kernel_debug_pipe", std::string()));
        if (!kernel_debug_pipe.empty() && !runtime::valid_kernel_debug_pipe(kernel_debug_pipe))
            throw Error("invalid_request", "Invalid kernel debug pipe name");
        if (!kernel_debug_pipe.empty() && !runtime::kernel_debug_available())
            throw Error("kernel_debug_unavailable", "This Windows build has no per-VM kernel debug configuration");
        // A kept VM's storage, checked before "creating" so that a refusal leaves nothing to reconcile: it must be
        // registered, this product's own (client 32) on this image's layer, with nothing built on it.
        runtime::CmsStorageChoice storage_choice;
        storage_choice.keep = keep || reopening;
        if (storage_choice.keep && !kernel_debug_pipe.empty())
            throw Error("invalid_request", "A kept VM cannot be started with kernel debugging");
        if (reopening) {
            const auto kept_storage = kept_field("storage_id");
            if (!valid_id(kept_storage))
                throw Error("kept_record_incomplete", "This kept VM's record does not name its disk; remove the kept VM");
            const auto assessment = assess_stale_storage(read_service_state(), kept_storage, canonical_guid(image_record.layer_id));
            if (!assessment.value("present", false))
                throw Error("kept_storage_missing", "This kept VM's disk is no longer registered with Windows; remove the kept VM");
            if (!assessment.at("refusals").empty())
                throw Error("kept_storage_unusable", "This kept VM's disk is not in the state it was left in (" +
                            assessment["refusals"].front().get<std::string>() + ")");
            storage_choice.reopen_id = kept_storage;
            events({{"phase", "kept_storage_checked"}, {"kept_image_current", current_image}});
        }
        runtime::CmsLifetime lifetime;
        lifetime.stop = stop;
        lifetime.startup_timeout_ms = request.at("startup_timeout_ms").get<unsigned>();
        lifetime.startup_deadline_tick = deadline;
        creation_entered = true;
        events({{"phase", "creating"}});
        // Only events from this create enter this workspace's ownership record.
        // Match the observed ManagedWindowsVM pair: client 32 + activity 31000
        // (H-154/H-157). Image servicing separately uses client 31. This
        // combination still requires the current-build contract gate above.
        // Viewer workspaces admit exactly one identity to the enhanced-session pipe and
        // RDP HvSocket services: this broker's own user, the one that can reach the
        // broker pipe at all and that `dbictl workspace viewer` runs as. Plain
        // workspaces grant nobody (the default).
        std::vector<std::wstring> viewer_access;
        if (request.value("viewer", false)) {
            const auto sid = runtime::current_user_sid();  // empty when the token cannot be read
            if (sid.empty()) throw Error("identity_failed", "Could not determine the broker identity for viewer access");
            viewer_access.push_back(wide(sid));
        }
        auto result = runtime::probe_cms_create_container(image_record.layer_id, 32,
            request.at("memory_mb").get<unsigned>(), L"dbi-workspace-" + wide(request.at("id").get<std::string>()),
            false, true, 0, viewer_access, false, {}, false,
            [&](const Json& value) {
                auto event = value;
                if (value.contains("container_id"))
                    event["container_id"] = canonical_guid(value.at("container_id").get<std::string>());
                if (value.contains("storage_id"))
                    event["storage_id"] = canonical_guid(value.at("storage_id").get<std::string>());
                // With a run-time payload, "running" is reported only once the payload share is
                // attached (DbiBoot is already waiting for it). A few attempts within the start
                // deadline; if none succeeds the start fails and the lifetime cleans the VM up
                // (run_cms_lifetime handles an observer exception), never a Running VM without agent.
                if (!payload_stage.is_null() && value.value("phase", "") == "running" && event.contains("container_id")) {
                    Json attached{{"phase", "payload_attached"}, {"sha256", payload_stage.at("sha256")}, {"attempts", Json::array()}};
                    bool ok = false;
                    HRESULT last = E_FAIL;
                    for (int attempt = 0; attempt < 5 && !ok && GetTickCount64() < deadline && !stop.stop_requested(); ++attempt) {
                        if (attempt) Sleep(1000);
                        Json detail;
                        HRESULT hr = E_FAIL;
                        try {
                            runtime::Hcs hcs;
                            runtime::ComputeSystem system;
                            hr = hcs.open_existing(event.at("container_id").get<std::string>(), system, detail);
                            if (SUCCEEDED(hr))
                                hr = hcs.modify(system, payload_share_modification(wide(payload_stage.at("directory").get<std::string>()), true), detail);
                        } catch (const std::exception& error) {
                            detail["error"] = error.what();
                        }
                        attached["attempts"].push_back({{"hresult", hex_code(static_cast<unsigned long>(hr))}, {"detail", detail}});
                        last = hr;
                        // A retry after an attempt whose outcome was unclear may find the share in place.
                        ok = SUCCEEDED(hr) || (attempt > 0 && (hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS) ||
                                                                hr == HRESULT_FROM_WIN32(ERROR_FILE_EXISTS)));
                    }
                    attached["hresult"] = hex_code(static_cast<unsigned long>(last));
                    if (!ok && stop.stop_requested()) {
                        attached["phase"] = "payload_attach_cancelled";
                        events(attached);
                        throw Error("start_cancelled", "The start was cancelled while the agent payload was being attached");
                    }
                    if (!ok) {
                        attached["phase"] = "payload_attach_failed";
                        events(attached);
                        throw Error("payload_attach_failed", "The agent payload could not be attached to the VM: " + hex_code(static_cast<unsigned long>(last)));
                    }
                    events(attached);
                }
                events(event);
            }, &lifetime, egress, kernel_debug_pipe, storage_choice);
        if (result.value("cleaned_up", false) &&
            (result.value("container_created", false) || result.value("container_maybe_created", false))) {
            // The termination HRESULT is not the final observation. Verify only
            // our exact ID disappeared; failure to enumerate means unknown.
            runtime::Hcs hcs;
            runtime::confirm_cms_cleanup(result, [&](Json& systems) { return hcs.enumerate(systems); });
        }
        // The VM's identity also when a later step failed before "created" (reconcile needs it).
        if ((result.value("container_created", false) || result.value("container_maybe_created", false)) &&
            result.contains("container_guid") && result["container_guid"].is_string())
            result["container_id"] = canonical_guid(result.at("container_guid").get<std::string>());
        result["automation_ready"] = false; // VM running is not GUI acceptance.
        return result;
        } catch (const Error& error) {
            if (creation_entered) throw;
            // The manager separately preserves pending image work and query
            // child uncertainty. This says only that this request did not
            // enter the runtime creation path; no image resource was deleted.
            return {{"error", {{"code", error.code()}, {"message", error.what()}}},
                    {"runtime_creation", "not_attempted"}, {"cleanup_scope", "runtime_only"}, {"cleaned_up", true}};
        }
    };
}
}
