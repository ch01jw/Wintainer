#include "inspect/query_worker.hpp"
#include "image/image_plan.hpp"
#include <array>
#include <future>
#include <iostream>
#include <thread>

using namespace dbi;
using namespace dbi::inspection;
namespace {
Json fixture() {
    return {{"status", "ok"}, {"records", {{{"name", "Containers-DisposableClientVM"}, {"install_state", 1}},
                                          {{"name", "Microsoft-Hyper-V-Hypervisor"}, {"install_state", 1}}}}};
}
bool write_bytes(std::string_view value) {
    DWORD written{};
    return WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), value.data(), static_cast<DWORD>(value.size()),
                     &written, nullptr) && written == value.size();
}
int worker(std::wstring_view mode) {
    if (mode == L"--worker-hang") { Sleep(INFINITE); return 0; }
    if (mode == L"--worker-partial") {
        if (!write_bytes("{\"status\":\"ok\",\"records\":[")) return 1;
        Sleep(INFINITE);
        return 0;
    }
    if (mode == L"--worker-memory") {
        std::array<void*, 256> blocks{};
        size_t allocated{};
        for (; allocated < blocks.size(); ++allocated) {
            blocks[allocated] = VirtualAlloc(nullptr, 1024 * 1024, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (!blocks[allocated]) break;
        }
        for (size_t i = 0; i < allocated; ++i) VirtualFree(blocks[i], 0, MEM_RELEASE);
        // The job caps process commit at128MiB, so this must fail well before
        // 256MiB without applying pressure to an unbounded host process.
        return allocated < 128 && write_bytes("bounded_commit_allocation_denied") ? 0 : 3;
    }
    if (mode == L"--worker-flood") {
        const std::string bytes(4096, 'x');
        for (unsigned i = 0; i < 256; ++i) if (!write_bytes(bytes)) return 1;
        return 0;
    }
    if (mode == L"--worker-error") return 7;
    if (mode == L"--worker-invalid") return write_bytes("{not-json") ? 0 : 1;
    if (mode == L"--worker-delayed") Sleep(400);
    if (mode == L"--worker-ok" || mode == L"--worker-delayed")
        return write_bytes(fixture().dump()) ? 0 : 1;
    return 2;
}
}
int wmain(int argc, wchar_t** argv) {
    if (argc == 2) return worker(argv[1]);
    unsigned checks{};
    try {
        const auto check = [&](bool condition, const char* label) {
            if (!condition) throw std::runtime_error(label);
            ++checks;
        };
        const auto executable = executable_directory() / L"dbi_inspection_worker_tests.exe";
        QueryOptions normal;
        normal.timeout_ms = 5000;
        auto result = run_query_worker(executable, L"--worker-ok", normal);
        check(result.outcome == "completed" && result.exit_code_known && result.exit_code == 0 &&
              result.cleanup_confirmed && result.pid != 0, "real fixed child completes and is reaped");
        auto observed = interpret_feature_query(result);
        check(observed.at("status") == "ok" && observed.at("records").size() == 2,
              "valid feature result accepted");
        QueryOptions brief = normal;
        brief.timeout_ms = 250;
        auto timeout = run_query_worker(executable, L"--worker-hang", brief);
        check(timeout.outcome == "timeout" && timeout.cleanup_confirmed && timeout.elapsed_ms < 4000,
              "unresponsive owned child terminated and observed exited");
        check(interpret_feature_query(timeout).at("status") == "error",
              "timeout never invents a feature state");
        const auto timeout_metadata = interpret_feature_query(timeout).at("query_worker");
        check(timeout_metadata.at("initial_outcome") == "timeout" &&
              timeout_metadata.at("cleanup_stage") == "wait_after_terminate" &&
              timeout_metadata.at("cleanup_wait_result") == WAIT_OBJECT_0 &&
              timeout_metadata.at("terminate_error") == 0,
              "initial failure and cleanup observation are both retained");
        auto partial = run_query_worker(executable, L"--worker-partial", brief);
        check(partial.outcome == "timeout" && partial.cleanup_confirmed &&
              !partial.output.empty() && interpret_feature_query(partial).at("status") == "error",
              "partial output then stall is not a completed query");
        auto memory = run_query_worker(executable, L"--worker-memory", normal);
        check(memory.outcome == "completed" && memory.cleanup_confirmed && memory.exit_code == 0 &&
              memory.output == "bounded_commit_allocation_denied", "real child process commit is capped");
        auto flood = run_query_worker(executable, L"--worker-flood", normal);
        check(flood.outcome == "output_limit" && flood.cleanup_confirmed &&
              flood.output.size() <= query_output_limit, "output bytes bounded while collecting");
        auto error = run_query_worker(executable, L"--worker-error", normal);
        check(error.outcome == "completed" && error.exit_code == 7 && error.cleanup_confirmed &&
              interpret_feature_query(error).at("status") == "error", "nonzero exit is not success");
        auto invalid = run_query_worker(executable, L"--worker-invalid", normal);
        check(interpret_feature_query(invalid).at("status") == "error" && invalid.cleanup_confirmed,
              "malformed child JSON rejected");
        std::stop_source already_stopped;
        already_stopped.request_stop();
        auto cancelled_options = normal;
        cancelled_options.stop = already_stopped.get_token();
        const auto before = run_query_worker(executable, L"--worker-ok", cancelled_options);
        check(before.outcome == "cancelled_before_start" && !before.pid && before.cleanup_confirmed,
              "pre-cancel creates no process");
        bool notified = false, observer_error_propagated = false;
        try {
            (void)inspect_features(already_stopped.get_token(), 0, [&](const QueryResult& query) {
                notified = query.outcome == "cancelled_before_start" && query.pid == 0;
                throw Error("synthetic_observer_abort", "Stop before further inspection");
            });
        } catch (const Error& error) {
            observer_error_propagated = error.code() == "synthetic_observer_abort";
        }
        check(notified, "typed query observation delivered without calling WMI");
        check(observer_error_propagated, "query observer exception is not swallowed by feature interpretation");
        auto past = normal;
        past.deadline_tick = GetTickCount64() - 1;
        const auto late = run_query_worker(executable, L"--worker-ok", past);
        check(late.outcome == "deadline_before_start" && !late.pid, "expired startup creates no process");
        past.deadline_tick = GetTickCount64() + 100;
        const auto too_short = run_query_worker(executable, L"--worker-ok", past);
        check(too_short.outcome == "deadline_before_start" && !too_short.pid,
              "startup budget reserves cleanup before creating a child");
        std::stop_source during;
        auto during_options = normal;
        during_options.stop = during.get_token();
        auto pending = std::async(std::launch::async, [&] {
            return run_query_worker(executable, L"--worker-hang", during_options);
        });
        // A different query's job must not be stopped with the cancelled one.
        auto independent = std::async(std::launch::async, [&] {
            return run_query_worker(executable, L"--worker-delayed", normal);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        during.request_stop();
        auto stopped = pending.get();
        check(stopped.outcome == "cancelled" && stopped.cleanup_confirmed &&
              stopped.elapsed_ms < 4000, "in-flight query cancellation reaps only its own child");
        auto survivor = independent.get();
        check(survivor.outcome == "completed" && survivor.exit_code == 0 &&
              interpret_feature_query(survivor).at("status") == "ok", "independent query is unaffected");
        const auto missing = run_query_worker(executable_directory() / L"no-such-dbi-query-worker.exe",
                                              L"--worker-ok", normal);
        check(missing.outcome == "worker_unavailable" && !missing.pid, "missing helper has no fallback");
        const auto relative = run_query_worker(L"dbictl.exe", L"--worker-ok", normal);
        check(relative.outcome == "invalid_options" && !relative.pid, "no PATH or working-directory resolution");
        auto bad_argument = run_query_worker(executable, L"--worker-ok --extra", normal);
        check(bad_argument.outcome == "invalid_options" && !bad_argument.pid, "only one fixed worker argument");
        for (const auto& malformed : {
            Json{{"status", true}}, Json{{"status", "unknown"}},
            Json{{"status", "ok"}, {"records", {{{"name", "unexpected"}, {"install_state", 1}}}}},
            Json{{"status", "ok"}, {"records", {{{"name", std::string("Containers\0extra", 16)}, {"install_state", 1}}}}},
            Json{{"status", "ok"}, {"records", {{{"name", "Containers"}, {"install_state", true}}}}},
            Json{{"status", "ok"}, {"records", {{{"name", "Containers"}, {"install_state", 0}}}}},
            Json{{"status", "ok"}, {"records", {{{"name", "Containers"}, {"install_state", 5}}}}},
            Json{{"status", "ok"}, {"records", {{{"name", "Containers"}, {"install_state", 1}},
                                               {{"name", "Containers"}, {"install_state", 1}}}}},
            Json{{"status", "error"}, {"error", {{"code", 123}, {"message", "invalid"}}}}
        }) {
            auto fake = result;
            fake.output = malformed.dump();
            check(interpret_feature_query(fake).at("status") == "error", "malformed feature envelope rejected");
        }
        auto failed_query = result;
        failed_query.output = Json{{"status", "error"}, {"error", {{"code", "wmi_access_denied"},
            {"message", "0x80070005"}}}}.dump();
        check(interpret_feature_query(failed_query).at("error").at("code") == "wmi_access_denied",
              "query failure remains an error");
        auto uncertain = result;
        uncertain.cleanup_confirmed = false;
        check(interpret_feature_query(uncertain).at("status") == "error",
              "valid bytes do not override uncertain cleanup");
        std::cout << checks << " inspection invariants passed; real owned synthetic child processes, no WMI/VM calls\n";
        std::cout << Json{{"timeout_pid", timeout.pid}, {"timeout_ms", timeout.elapsed_ms},
            {"timeout_cleanup_confirmed", timeout.cleanup_confirmed},
            {"cancel_pid", stopped.pid}, {"cancel_ms", stopped.elapsed_ms},
            {"cancel_cleanup_confirmed", stopped.cleanup_confirmed},
            {"independent_pid", survivor.pid}, {"independent_cleanup_confirmed", survivor.cleanup_confirmed}}.dump() << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
}
