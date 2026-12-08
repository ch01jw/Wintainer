#include "runtime/cms_lifetime.hpp"
#include "runtime/hcs_runtime.hpp"
#include <iostream>
#include <map>

namespace {
using dbi::Json;
using namespace dbi::runtime;
int passed = 0;
void check(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
    ++passed;
    std::cout << "ok " << what << "\n";
}
struct Fixture {
    int storage_object{}, container_object{}, activity_object{};
    std::stop_source stop;
    ULONGLONG ticks = 100;
    std::string failure, throw_event;
    bool late_query = false, throwing_storage = false;
    std::map<std::string, int> calls;
    std::vector<std::string> events;
    CmsCalls api;
    CmsLifetime lifetime;
    Fixture() {
        lifetime.stop = stop.get_token();
        lifetime.startup_deadline_tick = 1000;
        api.now = [&] { return ticks; };
        api.pause = [&] { ++ticks; stop.request_stop(); };
        api.create_storage = [&](void** out) -> long {
            ++calls["create_storage"]; *out = &storage_object;
            if (throwing_storage) throw std::runtime_error("after storage assignment");
            return result("create_storage");
        };
        api.storage_id = [&](void*) { return std::string("11111111-1111-1111-1111-111111111111"); };
        api.create_container = [&](void*, void** out) {
            ++calls["create_container"]; *out = &container_object; return result("create_container");
        };
        api.register_notifications = [&](void*) { ++calls["register"]; return result("register"); };
        api.create_activity = [&](void*, void** out) {
            ++calls["create_activity"]; *out = &activity_object; return result("create_activity");
        };
        api.start_activity = [&](void*) { ++calls["start"]; return result("start"); };
        api.has_started = [&](void*, int* running) {
            ++calls["query"]; *running = 1;
            if (late_query) ticks += 2000;
            return result("query");
        };
        api.terminate = [&](void*) { ++calls["terminate"]; return result("terminate"); };
        api.close_activity = [&](void** out) { ++calls["close_activity"]; *out = nullptr; return result("close_activity"); };
        api.close_container = [&](void** out) { ++calls["close_container"]; *out = nullptr; return result("close_container"); };
        api.delete_storage = [&](void*) { ++calls["delete_storage"]; return result("delete_storage"); };
        api.close_storage = [&](void** out) { ++calls["close_storage"]; *out = nullptr; return result("close_storage"); };
    }
    long result(const std::string& step) const { return failure == step ? E_FAIL : S_OK; }
    Json run() {
        return run_cms_lifetime(api, lifetime, "22222222-2222-2222-2222-222222222222", "33333333-3333-3333-3333-333333333333",
            [&](const Json& event) {
                const auto phase = event.at("phase").get<std::string>();
                if (phase == throw_event) throw std::runtime_error("observer failure");
                events.push_back(phase);
            });
    }
};
}
int main() {
    try {
        {
            Fixture f; const auto r = f.run();
            check(r["cleaned_up"] == true && r["container_started"] == true, "explicit cancellation releases managed lifetime");
            check(f.calls["terminate"] == 1 && f.calls["close_activity"] == 1 && f.calls["close_container"] == 1 &&
                  f.calls["delete_storage"] == 1 && f.calls["close_storage"] == 1, "every resource closed exactly once");
        }
        for (const auto* step : {"create_storage", "create_container", "register", "create_activity", "start", "query"}) {
            Fixture f; f.failure = step; const auto r = f.run();
            check(r.contains("error") && r["container_started"] == false, "API failure cannot publish running");
            check(f.calls["close_storage"] == 1, "partial acquisition failure still closes storage");
            if (std::string_view(step) == "start") check(f.calls["query"] == 0, "failed activity start skips polling");
        }
        for (const auto* step : {"terminate", "close_activity", "close_container", "delete_storage", "close_storage"}) {
            Fixture f; f.failure = step; const auto r = f.run();
            check(r["cleaned_up"] == false, "cleanup failure never becomes success");
            if (std::string_view(step) == "terminate")
                check(f.calls["delete_storage"] == 0, "failed termination retains VM storage");
        }
        for (const auto* event : {"storage_created", "created", "running"}) {
            Fixture f; f.throw_event = event; const auto r = f.run();
            check(r.contains("error") && f.calls["close_storage"] == 1, "observer exception still releases resources");
            check(f.calls["close_container"] <= 1 && f.calls["close_activity"] <= 1, "exception cleanup does not double close");
        }
        {
            Fixture f; f.throwing_storage = true; f.failure = "delete_storage"; const auto r = f.run();
            check(r["cleaned_up"] == false && f.calls["close_storage"] == 1, "throw after output-handle assignment is owned immediately");
        }
        {
            Fixture f; f.late_query = true; const auto r = f.run();
            check(r["container_started"] == false && r["error"]["code"] == "startup_timeout", "late query cannot waive startup deadline");
        }
        {
            Fixture f; f.stop.request_stop(); const auto r = f.run();
            check(f.calls["create_storage"] == 0 && r["cleaned_up"] == true, "pre-start cancellation creates nothing");
        }
        {
            Fixture f; f.ticks = 1001; const auto r = f.run();
            check(f.calls["create_storage"] == 0 && r["error"]["code"] == "startup_timeout", "expired absolute deadline creates nothing");
        }
        {
            Fixture f; f.failure = "create_container"; auto result = f.run();
            check(result["container_created"] == false && result["container_maybe_created"] == true,
                  "partial container assignment survives failed-create result");
            int queries = 0;
            confirm_cms_cleanup(result, [&](Json& systems) -> long {
                ++queries;
                systems = Json::array({Json{{"Id", "22222222-2222-2222-2222-222222222222"}}});
                return S_OK;
            }, 1, [] {});
            check(queries == 1 && result["cleaned_up"] == false, "partial create must verify exact VM absence");
            Fixture empty; auto cleaned = empty.run();
            confirm_cms_cleanup(cleaned, [](Json& systems) -> long { systems = Json::array(); return S_OK; }, 1, [] {});
            check(cleaned["cleaned_up"] == true && cleaned["compute_absence_verified"] == true, "valid empty query confirms API cleanup");
            Fixture malformed; auto unknown = malformed.run();
            confirm_cms_cleanup(unknown, [](Json& systems) -> long { systems = Json::object(); return S_OK; }, 1, [] {});
            check(unknown["cleaned_up"] == false, "malformed successful query cannot confirm cleanup");
        }
        {
            // Kernel debug (D-20261104-05): on the storage before the VM exists, off after the VM is
            // closed and before the storage is deleted; a busy state is retried.
            Fixture f; std::vector<std::string> order; int busy = 2;
            const auto wrap = [&order](auto& fn, const char* name) {
                auto inner = fn;
                fn = [&order, inner, name](auto... args) { order.push_back(name); return inner(args...); };
            };
            wrap(f.api.create_storage, "create_storage"); wrap(f.api.create_container, "create_container");
            wrap(f.api.terminate, "terminate"); wrap(f.api.close_activity, "close_activity");
            wrap(f.api.close_container, "close_container"); wrap(f.api.delete_storage, "delete_storage");
            f.api.enable_debug = [&](void* s) -> long {
                order.push_back("enable_debug"); return s == &f.storage_object ? S_OK : E_FAIL; };
            f.api.disable_debug = [&](void* s) -> long {
                order.push_back("disable_debug");
                return s != &f.storage_object ? E_FAIL : busy-- > 0 ? HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION) : S_OK; };
            const auto r = f.run();
            const std::vector<std::string> expected{"create_storage", "enable_debug", "create_container", "terminate", "close_activity",
                                                    "close_container", "disable_debug", "disable_debug", "disable_debug", "delete_storage"};
            check(order == expected, "kernel debug is set before the VM and cleared after it closes, before storage delete");
            check(r["cleaned_up"] == true && r["kernel_debug"]["disabled"] == true && r["kernel_debug"]["disable_attempts"] == 3,
                  "a busy debug state is retried, then reported cleared");
        }
        {
            Fixture f; int disabled = 0;
            f.api.enable_debug = [](void*) -> long { return HRESULT_FROM_WIN32(ERROR_INVALID_STATE); };
            f.api.disable_debug = [&](void*) -> long { ++disabled; return S_OK; };
            const auto r = f.run();
            check(r["error"]["code"] == "kernel_debug_failed" && f.calls["create_container"] == 0,
                  "a refused kernel debug setting creates no VM");
            check(disabled == 1 && f.calls["delete_storage"] == 1 && r["cleaned_up"] == true,
                  "a refused kernel debug setting still clears and deletes its storage");
        }
        {
            Fixture f; f.failure = "terminate"; int disabled = 0;
            f.api.enable_debug = [](void*) -> long { return S_OK; };
            f.api.disable_debug = [&](void*) -> long { ++disabled; return S_OK; };
            const auto r = f.run();
            check(disabled == 0 && f.calls["delete_storage"] == 0 && r["kernel_debug"]["disabled"] == false &&
                  r["kernel_debug"]["disable_hresult"] == "not_attempted", "a VM that may still run keeps its debug state and storage");
        }
        {
            Fixture f; int disabled = 0;
            f.api.enable_debug = [](void*) -> long { return S_OK; };
            f.api.disable_debug = [&](void*) -> long { ++disabled; return E_ACCESSDENIED; };
            const auto r = f.run();
            // Deleting it would strand the host-wide timeouts with nothing left to turn them off.
            check(disabled == 1 && f.calls["delete_storage"] == 0 && f.calls["close_storage"] == 1 && r["cleaned_up"] == false &&
                  r["kernel_debug"]["disabled"] == false, "a storage whose debug state cannot be cleared is kept, and cleanup is not reported");
        }
        {
            Fixture f; int disabled = 0;
            f.api.enable_debug = [](void*) -> long { return S_OK; };
            f.api.disable_debug = [&](void*) -> long { ++disabled; return HRESULT_FROM_WIN32(ERROR_INVALID_STATE); };
            const auto r = f.run();
            check(disabled == 100 && r["kernel_debug"]["disable_attempts"] == 100 && f.calls["delete_storage"] == 0 &&
                  r["cleaned_up"] == false, "a debug state that stays busy is tried exactly 100 times, then the storage is kept");
        }
        check(valid_kernel_debug_pipe(L"dbi-kd-0f8e7a52-1c2d-4e5f-8a9b-0c1d2e3f4a5b") && !valid_kernel_debug_pipe(L"") &&
              !valid_kernel_debug_pipe(L"a\\b") && !valid_kernel_debug_pipe(L"a b") && !valid_kernel_debug_pipe(L"..") &&
              !valid_kernel_debug_pipe(std::wstring(81, L'a')) && valid_kernel_debug_pipe(std::wstring(80, L'a')),
              "a kernel debug pipe name is 1..80 letters, digits or '-'");
        {
            // A layer id that is not a GUID: should this refusal regress, the probe still stops before any RPC.
            bool refused = false;
            try {
                (void)probe_cms_create_container("not-a-layer", 32, 2048, L"x", false, true, 0, {}, false, {},
                                                 false, {}, nullptr, false, L"dbi-kd-x");
            } catch (const dbi::Error& error) {
                refused = error.code() == "invalid_arguments" && std::string(error.what()).find("Kernel debugging") != std::string::npos;
            }
            check(refused, "kernel debugging belongs to managed workspaces only");
        }
        {
            Fixture f; const auto r = f.run();
            check(!r.contains("kernel_debug") && r["cleaned_up"] == true, "a workspace without kernel debug is unchanged");
        }
        {
            Json out;
            for (const auto* invalid : {L"", L"{", L"{}", L"[{}]", L"[{\"Id\":123}]", L"[{\"Id\":\"\"}]"}) {
                const auto hr = parse_compute_system_list(invalid, out);
                check(FAILED(hr) && out.is_null(), "malformed HCS response is unknown, not an empty list");
            }
            check(SUCCEEDED(parse_compute_system_list(L"[]", out)) && out.is_array() && out.empty(), "valid empty HCS list remains distinguishable");
            check(SUCCEEDED(parse_compute_system_list(L"[{\"Id\":\"non-guid-valid-hcs-id\"}]", out)), "valid foreign HCS ID need not be a GUID");
        }
        std::cout << passed << " CMS ownership/deadline invariants passed; API boundary substituted\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << "\n";
        return 1;
    }
}
