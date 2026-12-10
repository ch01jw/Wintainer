#include "runtime/cms_lifetime.hpp"
#include <algorithm>
#include <cctype>

namespace dbi::runtime {
namespace {
// Cleanup does not allocate JSON, and every output slot is owned from the moment
// the API writes it, including API failure with a partially created handle.
class Resources {
public:
    explicit Resources(CmsCalls& calls) : api(calls) {}
    ~Resources() { cleanup(); }
    void cleanup() noexcept {
        if (finished) return;
        finished = true;
        storage_created = storage_created || storage != nullptr;
        container_maybe_created = container_maybe_created || container != nullptr;
        const auto safely = [](auto&& call) noexcept -> long {
            try { return call(); } catch (...) { return E_FAIL; }
        };
        if (container) terminate_hr = safely([&] { return api.terminate(container); });
        if (activity) activity_hr = safely([&] { return api.close_activity(&activity); });
        if (container) container_hr = safely([&] { return api.close_container(&container); });
        if (storage) {
            // A successful create with no usable handle is uncertain, not proof
            // that it is safe to delete storage from under a possible VM.
            const bool deletable = !container_maybe_created || SUCCEEDED(terminate_hr);
            if (debug_requested && api.disable_debug && deletable) {
                // The service refuses while the closed VM still holds the debug state (in use, or the
                // storage not yet back to its idle state); give the teardown a bounded moment.
                for (debug_off_attempts = 1;; ++debug_off_attempts) {
                    debug_off_hr = safely([&] { return api.disable_debug(storage); });
                    if (SUCCEEDED(debug_off_hr) || debug_off_attempts >= kDebugOffAttempts ||
                        (debug_off_hr != HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION) &&
                         debug_off_hr != HRESULT_FROM_WIN32(ERROR_INVALID_STATE))) break;
                    try { api.pause(); } catch (...) {}
                }
            }
            // A storage whose debug configuration is still on is kept (the record then needs reconcile, which
            // retries the disable): deleting it would leave the host-wide timeout overrides behind with
            // nothing left to turn them off.
            const bool debug_off = !debug_requested || (debug_off_attempts > 0 && SUCCEEDED(debug_off_hr));
            // A kept VM's storage stays: one that was there before this run always, one this run created once
            // its VM has run. Nothing is decided for a VM that may still run (not deletable): clean() is false
            // then, as before.
            kept = api.reopened_storage || (api.keep_storage && ever_running);
            if (deletable && debug_off && !kept)
                delete_hr = safely([&] { return api.delete_storage(storage); });
            storage_hr = safely([&] { return api.close_storage(&storage); });
        }
    }
    bool clean() const {
        return (!container_maybe_created || SUCCEEDED(terminate_hr)) &&
               SUCCEEDED(activity_hr) && SUCCEEDED(container_hr) &&
               (!storage_created || kept || SUCCEEDED(delete_hr)) && SUCCEEDED(storage_hr);
    }
    CmsCalls& api;
    void* storage = nullptr;
    void* container = nullptr;
    void* activity = nullptr;
    bool container_maybe_created = false, storage_created = false, finished = false, debug_requested = false;
    bool ever_running = false, kept = false;
    long terminate_hr = E_FAIL, activity_hr = S_OK, container_hr = S_OK, delete_hr = E_FAIL, storage_hr = S_OK;
    long debug_off_hr = E_FAIL;
    unsigned debug_off_attempts = 0;
    static constexpr unsigned kDebugOffAttempts = 100;  // x api.pause (100 ms in the product) = about 10 s
};
}
Json run_cms_lifetime(CmsCalls& api, const CmsLifetime& lifetime,
                     const std::string& container_id, const std::string& layer_id,
                     const std::function<void(const Json&)>& events) {
    Resources resources(api);
    Json result{{"kind", "dbi.cms-managed-lifetime"}, {"container_guid", container_id},
                {"layer_id", layer_id}, {"container_created", false}, {"container_started", false}};
    const auto deadline = lifetime.startup_deadline_tick ? lifetime.startup_deadline_tick : api.now() + lifetime.startup_timeout_ms;
    const auto check_start = [&] {
        if (lifetime.stop.stop_requested()) throw Error("start_cancelled", "Workspace start was cancelled");
        if (api.now() >= deadline) throw Error("startup_timeout", "Workspace startup deadline elapsed");
    };
    const auto success = [](long hr, const char* step) {
        if (FAILED(hr)) throw Error(step, "CmService call failed: " + hex_code(static_cast<unsigned long>(hr)));
    };
    try {
        check_start();
        auto hr = api.create_storage(&resources.storage);
        resources.storage_created = resources.storage != nullptr || SUCCEEDED(hr);
        success(hr, "create_storage_failed");
        if (!resources.storage) throw Error("storage_handle_missing", "Service returned no storage handle");
        const auto storage_id = api.storage_id(resources.storage);
        result["storage_id"] = storage_id;
        // The container's id goes with the storage's: it is on record before the VM is asked for, so a record
        // without one never had a VM (the reconcile of a start that was cut off relies on that).
        events({{"phase", "storage_created"}, {"storage_id", storage_id}, {"layer_id", layer_id},
                {"container_id", container_id}});
        check_start();
        if (api.enable_debug) {
            // Marked before the call: a failed enable may still have left a partial configuration,
            // and the disable in cleanup is a no-op on a storage without one.
            resources.debug_requested = true;
            hr = api.enable_debug(resources.storage);
            result["kernel_debug"] = {{"enable_hresult", hex_code(static_cast<unsigned long>(hr))}};
            success(hr, "kernel_debug_failed");
            check_start();
        }
        hr = api.create_container(resources.storage, &resources.container);
        resources.container_maybe_created = resources.container != nullptr || SUCCEEDED(hr);
        result["container_created"] = SUCCEEDED(hr);
        success(hr, "create_container_failed");
        if (!resources.container) throw Error("container_handle_missing", "Service returned no container handle");
        // No disk I/O or retry/cycling between create and activity acquisition.
        success(api.register_notifications(resources.container), "register_notifications_failed");
        success(api.create_activity(resources.container, &resources.activity), "create_activity_failed");
        if (!resources.activity) throw Error("activity_handle_missing", "Service returned no activity handle");
        success(api.start_activity(resources.activity), "start_activity_failed");
        check_start();
        const auto emit = [&](const char* phase) {
            events({{"phase", phase}, {"container_id", container_id}, {"layer_id", layer_id}});
        };
        emit("created");
        bool& ever_running = resources.ever_running;
        unsigned since_listed = 0, gone_answers = 0;
        ULONGLONG gone_since = 0;
        bool listed_once = false;
        for (;;) {
            if (lifetime.stop.stop_requested()) break;
            if (!ever_running) check_start();
            int running = 0;
            success(api.has_started(resources.container, &running), "query_started_failed");
            // A synchronous query can return AFTER the deadline. Recheck before
            // publishing Running, and never let a late result waive the limit.
            if (lifetime.stop.stop_requested()) break;
            if (!ever_running) check_start();
            if (running) {
                if (!ever_running) emit("running");
                ever_running = true;
                result["container_started"] = true;
            } else if (ever_running) throw Error("guest_stopped", "Guest stopped while its activity was held");
            // A shutdown from inside the guest: the service still says "started", the platform no longer lists
            // the VM. Only an unbroken run of "not listed" counts; an unknown answer starts the count again.
            if (ever_running && api.vm_listed && ++since_listed >= CmsCalls::kListedEvery) {
                since_listed = 0;
                int listed = -1;
                try { listed = api.vm_listed(); } catch (...) { listed = -1; }
                // Counted: a platform that keeps answering this way hides a guest's shutdown, and the result says so.
                if (listed != 0 && listed != 1) result["vm_listing_unknown"] = result.value("vm_listing_unknown", 0u) + 1u;
                // Armed by the first "listed": a VM the platform never listed under this id is not taken for one
                // that ended.
                if (listed == 1) listed_once = true;
                // Said in the result too: a platform that never lists the VM under this id hides a guest's shutdown
                // as well, and without this nothing would show it.
                result["vm_listed_once"] = listed_once;
                if (listed == 0 && listed_once) { if (!gone_answers++) gone_since = api.now(); }
                else gone_answers = 0;
                // Gone for good: several answers in a row, over a time no restart from inside takes.
                if (gone_answers >= CmsCalls::kGoneAnswers && api.now() - gone_since >= CmsCalls::kGoneMs) {
                    result["guest_ended"] = true;
                    emit("guest_ended");
                    break;
                }
            }
            api.pause();
        }
        emit("releasing");
    } catch (const Error& error) {
        if (error.code() != "start_cancelled")
            result["error"] = {{"code", error.code()}, {"message", error.what()}};
    } catch (const std::exception&) {
        result["error"] = {{"code", "lifetime_failed"}, {"message", "Exception during owned lifetime; cleanup attempted"}};
    }
    resources.cleanup();
    if (resources.debug_requested) {
        result["kernel_debug"]["disable_hresult"] = resources.debug_off_attempts
            ? Json(hex_code(static_cast<unsigned long>(resources.debug_off_hr))) : Json("not_attempted");
        result["kernel_debug"]["disable_attempts"] = resources.debug_off_attempts;
        result["kernel_debug"]["disabled"] = resources.debug_off_attempts > 0 && SUCCEEDED(resources.debug_off_hr);
    }
    result["storage_created"] = resources.storage_created;
    // True only when a storage is held back on purpose; a storage left because its VM may still run is not "kept".
    result["storage_kept"] = resources.kept && resources.storage_created;
    if (api.reopened_storage) result["storage_reopened"] = true;
    result["container_maybe_created"] = resources.container_maybe_created;
    result["cleaned_up"] = resources.clean();
    result["cleanup"] = {{"terminate", hex_code(static_cast<unsigned long>(resources.terminate_hr))},
                         {"close_activity", hex_code(static_cast<unsigned long>(resources.activity_hr))},
                         {"close_container", hex_code(static_cast<unsigned long>(resources.container_hr))},
                         {"delete_storage", resources.kept ? std::string("kept")
                                                           : hex_code(static_cast<unsigned long>(resources.delete_hr))},
                         {"close_storage", hex_code(static_cast<unsigned long>(resources.storage_hr))}};
    return result;
}
void confirm_cms_cleanup(Json& result, const std::function<long(Json&)>& enumerate,
                         unsigned attempts, const std::function<void()>& pause) {
    if (!result.value("cleaned_up", false) ||
        !(result.value("container_created", false) || result.value("container_maybe_created", false))) return;
    // Clear the successful API-only assessment BEFORE any query/allocation.
    result["cleaned_up"] = false;
    result["compute_absence_verified"] = false;
    const auto normalize = [](std::string value) {
        if (value.size() == 38 && value.front() == '{' && value.back() == '}') value = value.substr(1, 36);
        std::transform(value.begin(), value.end(), value.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return value;
    };
    const auto own_id = normalize(result.at("container_guid").get<std::string>());
    for (unsigned i = 0; i < attempts; ++i) {
        Json systems;
        if (FAILED(enumerate(systems)) || !systems.is_array()) return;
        bool present = false;
        for (const auto& system : systems) {
            if (!system.is_object() || !system.contains("Id") || !system["Id"].is_string() ||
                system["Id"].get_ref<const std::string&>().empty()) return;
            if (normalize(system["Id"].get<std::string>()) == own_id) present = true;
        }
        if (!present) {
            result["compute_absence_verified"] = true;
            result["cleaned_up"] = true;
            return;
        }
        if (i + 1 < attempts) pause();
    }
}
}
