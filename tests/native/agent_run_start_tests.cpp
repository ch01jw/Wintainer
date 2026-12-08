// The guest agent's program start (guest/WorkspaceAgent/run_start.hpp) with a fake start in place of CreateProcessW:
// a quick start answers with its pid; a failed one with create_process and the code; a start that does not finish
// within the wait answers pending (no pid, outcome unknown), refuses another run meanwhile, and its outcome is read
// back with last() once it finished; then the next run goes through. Nothing is started on this host.
#include <Windows.h>
#include "WorkspaceAgent/run_start.hpp"
#include <atomic>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace dbi::guest::workspace;
int checks = 0;
void expect(bool condition, const std::string& what) {
    ++checks;
    if (!condition) throw std::runtime_error(what);
}
// Waits up to 5 s for the last start to finish.
nlohmann::json settled(const run_start::Starter& starter) {
    for (int k = 0; k < 250; ++k) {
        auto last = starter.last();
        if (last.is_object() && last.value("pending", true) == false) return last;
        Sleep(20);
    }
    return starter.last();
}
}

int main() {
    try {
        // What the fake does next: 0 answer at once, 1 fail, 2 wait for `release`, 3 throw.
        std::atomic<int> mode{0};
        std::atomic<int> calls{0};
        std::wstring seen;
        const HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        expect(release != nullptr, "test event");
        run_start::Starter starter([&](std::wstring& line) -> run_start::Outcome {
            ++calls;
            seen = line;
            switch (mode.load()) {
            case 1: return {0, ERROR_FILE_NOT_FOUND};
            case 2: WaitForSingleObject(release, 10000); return {77, 0};
            case 3: throw std::runtime_error("start failed");
            default: return {1234, 0};
            }
        }, 200);

        expect(starter.last().is_null(), "no start yet: last is null");
        const auto quick = starter.run(L"C:\\Windows\\notepad.exe a.txt");
        expect(quick.value("ok", false) && quick.value("started", false) && quick.value("pid", 0) == 1234 && quick.value("run_id", 0) == 1 &&
                   !quick.contains("pending") && seen == L"C:\\Windows\\notepad.exe a.txt", "a quick start answers with its pid: " + quick.dump());
        auto last = starter.last();
        expect(last.value("run_id", 0) == 1 && last.value("pending", true) == false && last.value("pid", 0) == 1234, "last() names it: " + last.dump());

        mode = 1;
        const auto failed = starter.run(L"missing.exe");
        expect(!failed.value("ok", true) && failed.value("error", "") == "create_process" && failed.value("win32", 0) == ERROR_FILE_NOT_FOUND &&
                   failed.value("run_id", 0) == 2, "a failed start says create_process and the code: " + failed.dump());
        last = starter.last();
        expect(last.value("error", "") == "create_process" && last.value("win32", 0) == ERROR_FILE_NOT_FOUND && !last.contains("pid"),
               "last() keeps the failure: " + last.dump());

        mode = 3;
        const auto thrown = starter.run(L"x.exe");
        expect(!thrown.value("ok", true) && thrown.value("error", "") == "create_process" && thrown.value("win32", 0) == ERROR_INTERNAL_ERROR,
               "a start that throws is a failure, not a crash: " + thrown.dump());

        // A start that does not finish within the wait.
        mode = 2;
        const auto before = calls.load();
        const auto t0 = GetTickCount64();
        const auto pending = starter.run(L"V:\\Code.exe");
        const auto waited = GetTickCount64() - t0;
        expect(pending.value("ok", false) && pending.value("pending", false) && pending.value("outcome_unknown", false) &&
                   !pending.contains("started") && !pending.contains("pid") && pending.value("run_id", 0) == 4 &&
                   pending.value("agent_pid", 0u) == GetCurrentProcessId() &&
                   pending.value("wait_ms", 0) == 200, "a slow start answers pending: " + pending.dump());
        expect(waited >= 150 && waited < 3000, "the answer came after about the wait, not after the start: " + std::to_string(waited) + " ms");
        last = starter.last();
        expect(last.value("run_id", 0) == 4 && last.value("pending", false) && last.contains("pending_ms") && !last.contains("pid"),
               "last() says it is still under way: " + last.dump());
        mode = 0;
        const auto refused = starter.run(L"C:\\Windows\\notepad.exe");
        expect(!refused.value("ok", true) && refused.value("error", "") == "run_in_progress" && refused.value("win32", 0) == ERROR_BUSY &&
                   refused.value("run_id", 0) == 4 && refused.contains("pending_ms") && calls.load() == before + 1,
               "another run meanwhile is refused and names the one under way: " + refused.dump());
        expect(starter.last().value("run_id", 0) == 4, "the refused run did not replace the last start");
        SetEvent(release);
        last = settled(starter);
        expect(last.value("run_id", 0) == 4 && last.value("pending", true) == false && last.value("pid", 0) == 77 && last.contains("elapsed_ms"),
               "once it finished, last() gives its pid: " + last.dump());
        for (int k = 0; k < 100 && starter.busy(); ++k) Sleep(20);
        const auto next = starter.run(L"C:\\Windows\\notepad.exe");
        expect(next.value("ok", false) && next.value("pid", 0) == 1234 && next.value("run_id", 0) == 5, "then the next run goes through: " + next.dump());
        // runs(): the last starts, newest first, each finished one with its outcome; at most kRecent kept.
        auto runs = starter.runs();
        expect(runs.is_array() && runs.size() == 5 && runs[0].value("run_id", 0) == 5 && runs[1].value("run_id", 0) == 4 &&
                   runs[1].value("pid", 0) == 77 && runs[3].value("error", "") == "create_process" && runs[4].value("run_id", 0) == 1,
               "runs() lists the starts newest first: " + runs.dump());
        for (int k = 0; k < 5; ++k) starter.run(L"C:\\Windows\\notepad.exe");
        runs = starter.runs();
        expect(runs.size() == run_start::kRecent && runs[0].value("run_id", 0) == 10 && runs[runs.size() - 1].value("run_id", 0) == 3,
               "only the last kRecent are kept: " + runs.dump());
        CloseHandle(release);
        std::cout << "run start checks passed: " << checks << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED after " << checks << " checks: " << error.what() << "\n";
        return 1;
    }
}
