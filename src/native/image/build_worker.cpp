#include "image/build_worker.hpp"
#include <algorithm>

namespace dbi::image {
namespace {
struct Attributes {
    std::vector<unsigned char> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST value{};
    ~Attributes() { if (value) DeleteProcThreadAttributeList(value); }
};
struct JobProcesses {
    struct Entry { DWORD pid; Handle process; uint64_t creation; };
    DWORD primary_pid{}, observation_error{};
    std::vector<Entry> descendants;
    std::vector<ULONG_PTR> storage = std::vector<ULONG_PTR>(4098);  // one buffer for every observation (many in the first 100 ms)
    void observe(HANDLE job) {
        // Holding each handle prevents PID reuse. Membership is checked on that
        // handle; enumeration never authorizes killing a process by PID.
        auto* list = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(storage.data());
        if (!QueryInformationJobObject(job, JobObjectBasicProcessIdList, list,
                static_cast<DWORD>(storage.size() * sizeof(ULONG_PTR)), nullptr)) {
            if (!observation_error) observation_error = GetLastError();
            return;
        }
        for (DWORD i = 0; i < list->NumberOfProcessIdsInList; ++i) {
            const auto pid = static_cast<DWORD>(list->ProcessIdList[i]);
            if (pid == primary_pid || std::any_of(descendants.begin(), descendants.end(),
                [&](const Entry& entry) { return entry.pid == pid; })) continue;
            Handle process(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
            BOOL member = FALSE;
            FILETIME creation{}, exit{}, kernel{}, user{};
            if (!process || !IsProcessInJob(process.get(), job, &member) || !member ||
                !GetProcessTimes(process.get(), &creation, &exit, &kernel, &user)) {
                // Even a short-lived process that vanished between enumeration
                // and OpenProcess leaves coverage unknown, never a false success.
                if (!observation_error) observation_error = ERROR_CANNOT_MAKE;
                continue;
            }
            descendants.push_back({pid, std::move(process),
                (static_cast<uint64_t>(creation.dwHighDateTime) << 32) | creation.dwLowDateTime});
        }
    }
    DWORD finish(HANDLE job, HANDLE primary, Json& detail) {
        observe(job);
        DWORD error = observation_error;
        const auto note_error = [&](DWORD value) { if (!error) error = value; };
        // Termination is asynchronous. ActiveProcesses==0 alone did not imply
        // signaled descendant handles in the 26200.9711 owned-leaf experiment.
        if (!TerminateJobObject(job, ERROR_PROCESS_ABORTED)) note_error(GetLastError());
        const auto deadline = GetTickCount64() + 5000;
        const auto wait = [&](HANDLE process) {
            const auto now = GetTickCount64();
            const auto result = WaitForSingleObject(process, now < deadline ? static_cast<DWORD>(deadline - now) : 0);
            if (result != WAIT_OBJECT_0) note_error(result == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError());
        };
        wait(primary);
        Json observed = Json::array();
        for (const auto& entry : descendants) {
            wait(entry.process.get());
            observed.push_back({{"pid", entry.pid}, {"creation_time_100ns", entry.creation},
                {"terminated", WaitForSingleObject(entry.process.get(), 0) == WAIT_OBJECT_0}});
        }
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
        if (!QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &accounting, sizeof(accounting), nullptr))
            note_error(GetLastError());
        else {
            detail["job_total_processes"] = accounting.TotalProcesses;
            detail["job_active_processes"] = accounting.ActiveProcesses;
            // A descendant missed while it ran cannot be inferred terminated
            // from the job count. Refuse success if the handle set was incomplete.
            if (accounting.TotalProcesses != descendants.size() + 1 || accounting.ActiveProcesses)
                note_error(ERROR_CANNOT_MAKE);
        }
        detail["observed_descendants"] = observed;
        detail["process_observation_error"] = observation_error;
        return error;
    }
};
}
Json run_build_worker(const fs::path& program, const std::wstring& arguments,
                      HANDLE primary_token, DWORD timeout_ms, const BuildWorkerObserver& record_worker) {
    Json out{{"program", path_utf8(program)}, {"arguments", utf8(arguments)}, {"as_token", primary_token != nullptr},
        {"started", false}, {"resumed", false}, {"timed_out", false}, {"successful", false},
        {"cleanup_confirmed", true}, {"stage", "prepare"}};
    if (!program.is_absolute() || !timeout_ms || !record_worker || arguments.find(L'\0') != std::wstring::npos)
        throw Error("invalid_build_worker", "Absolute program, deadline and durable worker observer are required");
    const auto began = GetTickCount64();
    const auto deadline = began + timeout_ms;
    const auto refuse = [&](const char* stage, DWORD error) {
        out["stage"] = stage; out["last_error"] = error; return out;
    };
    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        return refuse("job", GetLastError());
    SIZE_T bytes{};
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    if (!bytes) return refuse("attribute_size", GetLastError());
    Attributes attributes;
    attributes.storage.resize(bytes);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.storage.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes)) return refuse("attributes", GetLastError());
    attributes.value = list;
    HANDLE job_handle = job.get();
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
            &job_handle, sizeof(job_handle), nullptr, nullptr)) return refuse("job_attribute", GetLastError());
    auto line = L"\"" + program.native() + L"\" " + arguments;
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = list;
    PROCESS_INFORMATION info{};
    constexpr DWORD flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_NO_WINDOW;
    const BOOL created = primary_token
        ? CreateProcessAsUserW(primary_token, program.c_str(), line.data(), nullptr, nullptr, FALSE,
                               flags, nullptr, nullptr, &startup.StartupInfo, &info)
        : CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, FALSE,
                         flags, nullptr, nullptr, &startup.StartupInfo, &info);
    if (!created) return refuse("create", GetLastError());
    Handle process(info.hProcess), thread(info.hThread);
    // The child enters the unnamed non-inheritable job as part of creation.
    // Parent death cannot strand a suspended process before a later assignment.
    out["started"] = true;
    out["cleanup_confirmed"] = false;
    out["pid"] = info.dwProcessId;
    out["parent_pid"] = GetCurrentProcessId();
    out["job_assigned_at_creation"] = true;
    out["stage"] = "created_suspended";
    JobProcesses processes;
    processes.primary_pid = info.dwProcessId;
    bool completed = false;
    try {
        FILETIME creation{}, exit{}, kernel{}, user{};
        if (!GetProcessTimes(process.get(), &creation, &exit, &kernel, &user))
            throw Error("build_worker_identity_failed", hex_code(GetLastError()));
        out["creation_time_100ns"] = (static_cast<uint64_t>(creation.dwHighDateTime) << 32) | creation.dwLowDateTime;
        record_worker(out); // must commit exact identity BEFORE ResumeThread
        if (GetTickCount64() >= deadline) {
            out["timed_out"] = true;
        } else if (ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
            out["last_error"] = GetLastError();
            out["stage"] = "resume_failed";
        } else {
            out["resumed"] = true;
            out["stage"] = "running";
            record_worker(out); // distinguish a running worker from a suspended-child test
            DWORD waited{};
            bool deadline_exceeded = GetTickCount64() >= deadline;
            // The worker's console host joins the job a moment after the resume and leaves with the worker. A worker
            // that ended inside the first 50 ms wait took it along unobserved, and the count check in finish() then
            // refused the run (the owned-identity test right after a build, 2026-11-30 and 2026-12-03). The first
            // 100 ms are therefore observed without a wait in between; the rules of observe() and finish() are as before.
            const auto eager_until = GetTickCount64() + 100;
            for (;;) {
                processes.observe(job.get());
                const auto now = GetTickCount64();
                deadline_exceeded = deadline_exceeded || now >= deadline;
                const ULONGLONG slice = now < eager_until ? 0 : 50;
                waited = WaitForSingleObject(process.get(), now < deadline ?
                    static_cast<DWORD>(std::min<ULONGLONG>(slice, deadline - now)) : 0);
                if (waited == WAIT_TIMEOUT && !slice) SwitchToThread();
                deadline_exceeded = deadline_exceeded || GetTickCount64() >= deadline;
                if (waited != WAIT_TIMEOUT || deadline_exceeded) break;
            }
            out["wait_result"] = waited;
            out["timed_out"] = waited == WAIT_TIMEOUT || deadline_exceeded;
            if (waited == WAIT_FAILED) out["last_error"] = GetLastError();
            DWORD code{};
            if (waited == WAIT_OBJECT_0) {
                if (GetExitCodeProcess(process.get(), &code)) {
                    out["exit_code"] = hex_code(code);
                    completed = true;
                } else out["last_error"] = GetLastError();
            }
        }
    } catch (const Error& error) {
        out["error"] = {{"code", error.code()}, {"message", error.what()}};
    } catch (const std::exception& error) {
        out["error"] = {{"code", "build_worker_observer_failed"}, {"message", error.what()}};
    }
    const DWORD cleanup_error = processes.finish(job.get(), process.get(), out);
    out["cleanup_error"] = cleanup_error;
    out["cleanup_confirmed"] = cleanup_error == ERROR_SUCCESS;
    out["elapsed_ms"] = GetTickCount64() - began;
    out["successful"] = completed && out.value("resumed", false) && !out.value("timed_out", false) &&
        !out.contains("error") && !out.contains("last_error") && cleanup_error == ERROR_SUCCESS &&
        out.value("exit_code", std::string()) == "0x00000000";
    return out;
}
}
