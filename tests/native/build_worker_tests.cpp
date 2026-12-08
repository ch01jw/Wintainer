// Only owned copies of this test executable run. No servicing/VM/Windows worker is called.
#include "image/build_worker.hpp"
#include "runtime/workspace.hpp"
#include <iostream>

using namespace dbi;
namespace {
void expect(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); }
fs::path self() {
    std::wstring path(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    expect(size && size < path.size(), "test executable identity");
    path.resize(size); return path;
}
std::wstring quoted(const fs::path& path) { return L"\"" + path.native() + L"\""; }
Json identity(HANDLE process, DWORD pid) {
    FILETIME creation{}, exit{}, kernel{}, user{};
    expect(GetProcessTimes(process, &creation, &exit, &kernel, &user) != 0, "owned process time");
    return {{"pid", pid}, {"creation_time_100ns", (static_cast<uint64_t>(creation.dwHighDateTime) << 32) | creation.dwLowDateTime}};
}
void wait_file(const fs::path& path) {
    const auto deadline = GetTickCount64() + 5000;
    while (!fs::exists(path)) {
        expect(GetTickCount64() < deadline, "owned helper file deadline"); Sleep(10);
    }
}
void atomic_note(const fs::path& path, const Json& value) {
    auto pending = path; pending += L".pending";
    write_new_json(pending, value);
    expect(MoveFileExW(pending.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH) != 0, "owned helper note publication");
}
struct Child {
    Handle process, thread;
    DWORD pid{};
    explicit Child(const std::wstring& arguments) {
        const auto exe = self(); auto command = quoted(exe) + L" " + arguments;
        STARTUPINFOW startup{}; startup.cb = sizeof(startup);
        PROCESS_INFORMATION info{};
        expect(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
            nullptr, nullptr, &startup, &info) != 0, "owned test child launch");
        process = Handle(info.hProcess); thread = Handle(info.hThread); pid = info.dwProcessId;
    }
    ~Child() {
        if (process && WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT) {
            TerminateProcess(process.get(), ERROR_PROCESS_ABORTED);
            WaitForSingleObject(process.get(), 5000);
        }
    }
};
Handle bound_process(const Json& record) {
    Handle process(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, record.at("pid").get<DWORD>()));
    expect(static_cast<bool>(process), "owned child identity handle");
    expect(identity(process.get(), record.at("pid").get<DWORD>()).at("creation_time_100ns") == record.at("creation_time_100ns"),
        "owned child identity reused");
    std::wstring path(32768, L'\0'); DWORD size = static_cast<DWORD>(path.size());
    expect(QueryFullProcessImageNameW(process.get(), 0, path.data(), &size) != 0, "owned child executable query");
    path.resize(size);
    expect(_wcsicmp(path.c_str(), self().c_str()) == 0, "owned child executable mismatch");
    return process;
}
}
int wmain(int argc, wchar_t** argv) {
    try {
        if (argc >= 3 && std::wstring_view(argv[1]) == L"--leaf") {
            atomic_note(argv[2], identity(GetCurrentProcess(), GetCurrentProcessId())); Sleep(INFINITE); return 0;
        }
        if (argc >= 4 && std::wstring_view(argv[1]) == L"--child") {
            atomic_note(argv[3], identity(GetCurrentProcess(), GetCurrentProcessId()));
            if (std::wstring_view(argv[2]) == L"hang") { Sleep(INFINITE); return 0; }
            return std::stoi(argv[2]);
        }
        if (argc >= 3 && std::wstring_view(argv[1]) == L"--spawn-leaf") {
            // Return without terminating the descendant; the tested worker job must clean it up.
            const auto exe = self(); auto command = quoted(exe) + L" --leaf " + quoted(argv[2]);
            STARTUPINFOW startup{}; startup.cb = sizeof(startup); PROCESS_INFORMATION info{};
            expect(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                nullptr, nullptr, &startup, &info) != 0, "owned leaf launch");
            Handle process(info.hProcess), thread(info.hThread);
            wait_file(argv[2]); return 0;
        }
        if (argc >= 3 && std::wstring_view(argv[1]) == L"--short-child") {
            Child child(L"--child 0 " + quoted(argv[2]));
            expect(WaitForSingleObject(child.process.get(), 5000) == WAIT_OBJECT_0, "short descendant deadline");
            return 0;
        }
        if (argc >= 4 && std::wstring_view(argv[1]) == L"--parent") {
            const fs::path root = argv[3]; const std::wstring stage = argv[2];
            (void)image::run_build_worker(self(), L"--child hang " + quoted(root / L"child.json"), nullptr, 30000,
                [&](const Json& record) {
                    const bool suspended = record.at("resumed") == false;
                    atomic_note(root / (suspended ? L"suspended.json" : L"running.json"), record);
                    if ((stage == L"suspended") == suspended) Sleep(INFINITE);
                });
            return 1;
        }
        const auto root = self().parent_path() / L"build-worker-tests" / wide(workspace::new_id());
        fs::create_directories(root);
        const auto noop = [](const Json&) {};
        auto marker = root / L"exit0.json";
        std::vector<Json> observed;
        const auto good = image::run_build_worker(self(), L"--child 0 " + quoted(marker), nullptr, 5000,
            [&](const Json& record) {
                if (!record.at("resumed").get<bool>()) expect(!fs::exists(marker), "worker ran before durable identity callback");
                observed.push_back(record);
            });
        write_new_json(root / L"normal-worker-result.json", good);
        if (!good.value("successful", false)) std::cerr << good.dump(2) << '\n';
        expect(good.at("successful") == true && good.at("cleanup_confirmed") == true && observed.size() == 2 &&
            observed[0]["stage"] == "created_suspended" && observed[1]["stage"] == "running" && fs::exists(marker), "normal owned worker");
        std::cout << "PASS zero exit, durable identity before execution and cleanup\n";
        const auto failed = image::run_build_worker(self(), L"--child 7 " + quoted(root / L"exit7.json"), nullptr, 5000, noop);
        expect(failed.at("successful") == false && failed.at("exit_code") == "0x00000007" && failed.at("cleanup_confirmed") == true,
            "original nonzero worker result lost");
        std::cout << "PASS original nonzero exit preserved\n";
        marker = root / L"must-not-run.json";
        const auto refused = image::run_build_worker(self(), L"--child 0 " + quoted(marker), nullptr, 5000,
            [](const Json&) { throw Error("fixture_journal_denied", "deliberate pre-resume record failure"); });
        expect(refused.at("started") == true && refused.at("resumed") == false && refused.at("cleanup_confirmed") == true &&
            refused.at("error").at("code") == "fixture_journal_denied" && !fs::exists(marker), "journal failure resumed child");
        std::cout << "PASS journal refusal leaves child unexecuted and terminated\n";
        const auto timed = image::run_build_worker(self(), L"--child hang " + quoted(root / L"timeout.json"), nullptr, 1000, noop);
        expect(timed.at("timed_out") == true && timed.at("successful") == false && timed.at("cleanup_confirmed") == true,
            "timeout cleanup not confirmed");
        std::cout << "PASS bounded worker timeout and cleanup\n";
        marker = root / L"late-journal.json";
        Handle late_primary;
        const auto late = image::run_build_worker(self(), L"--child 0 " + quoted(marker), nullptr, 100,
            [&](const Json& record) {
                if (record.at("resumed") == true) { late_primary = bound_process(record); wait_file(marker); Sleep(200); }
            });
        write_new_json(root / L"late-journal-result.json", late);
        expect(late.at("timed_out") == true && late.at("successful") == false && late_primary &&
            WaitForSingleObject(late_primary.get(), 0) == WAIT_OBJECT_0 && late.at("exit_code") == "0x00000000",
            "late journal callback escaped absolute worker deadline");
        // The callback deliberately leaves job observation idle. If an additional
        // process existed briefly, its coverage must remain unknown (the separate
        // missed-descendant test checks that refusal); it is not evidence of a
        // deadline failure or permission to weaken production cleanup checks.
        std::cout << "PASS journal callback crossing deadline cannot turn exit zero into success\n";
        Handle leaf;
        marker = root / L"descendant.json";
        const auto descendant = image::run_build_worker(self(), L"--spawn-leaf " + quoted(marker), nullptr, 5000,
            [&](const Json& record) {
                if (record.at("resumed") == true) { wait_file(marker); leaf = bound_process(read_json(marker)); }
            });
        write_new_json(root / L"descendant-result.json", descendant);
        if (descendant.at("successful") != true || descendant.at("cleanup_confirmed") != true || !leaf ||
            WaitForSingleObject(leaf.get(), 0) != WAIT_OBJECT_0)
            std::cerr << descendant.dump(2) << "\nleaf_wait=" << (leaf ? WaitForSingleObject(leaf.get(), 0) : WAIT_FAILED) << '\n';
        expect(descendant.at("successful") == true && descendant.at("cleanup_confirmed") == true && leaf &&
            WaitForSingleObject(leaf.get(), 0) == WAIT_OBJECT_0, "worker descendants outlived job cleanup");
        std::cout << "PASS normal worker exit also terminates its owned descendants\n";
        const auto missed = image::run_build_worker(self(), L"--short-child " + quoted(root / L"short.json"), nullptr, 5000,
            [&](const Json& record) {
                if (record.at("resumed") == true) {
                    auto process = bound_process(record);
                    expect(WaitForSingleObject(process.get(), 5000) == WAIT_OBJECT_0, "short process tree deadline");
                }
            });
        write_new_json(root / L"missed-result.json", missed);
        expect(missed.at("exit_code") == "0x00000000" && missed.at("successful") == false &&
            missed.at("cleanup_confirmed") == false &&
            missed.at("job_total_processes").get<size_t>() > 1 + missed.at("observed_descendants").size(),
            "unobserved descendant lifetime was incorrectly called confirmed");
        std::cout << "PASS missed descendant identity prevents false cleanup success\n";
        for (const auto* stage : {L"suspended", L"running"}) {
            const auto trial = root / stage; fs::create_directory(trial);
            Child parent(L"--parent " + std::wstring(stage) + L" " + quoted(trial));
            const auto note = trial / (std::wstring(stage) + L".json"); wait_file(note);
            const auto record = read_json(note); auto child = bound_process(record);
            expect(record.at("job_assigned_at_creation") == true, "atomic job assignment absent");
            if (std::wstring_view(stage) == L"running") wait_file(trial / L"child.json");
            else expect(!fs::exists(trial / L"child.json"), "suspended child unexpectedly ran");
            expect(TerminateProcess(parent.process.get(), ERROR_PROCESS_ABORTED) != 0 &&
                WaitForSingleObject(parent.process.get(), 5000) == WAIT_OBJECT_0, "owned parent did not exit");
            expect(WaitForSingleObject(child.get(), 5000) == WAIT_OBJECT_0, "parent death stranded owned worker");
        }
        std::cout << "PASS parent death before and after resume terminates only its owned worker\n";
        std::cout << "9 owned build worker invariants passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; return 1; }
}
