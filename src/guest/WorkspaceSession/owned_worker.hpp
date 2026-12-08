#pragma once
#include "common/workspace_bootstrap.hpp"
#include <vector>

namespace dbi::guest::workspace::owned_worker {
struct Outcome {
    DWORD error{};
    DWORD cleanup_error{};
    DWORD exit_code = STILL_ACTIVE;
    DWORD pid{};
};
// Test-only observation points for parent-death and cleanup cancellation races.
// Production does not supply callbacks or expose these through the command line.
struct Hooks {
    void (*created)(DWORD, void*){};
    void (*before_cleanup)(void*){};
    void* context{};
};
inline DWORD budget_error(HANDLE cancel, ULONGLONG deadline) {
    const auto state = WaitForSingleObject(cancel, 0);
    if (state != WAIT_TIMEOUT) return state == WAIT_OBJECT_0 ? ERROR_CANCELLED : GetLastError();
    return GetTickCount64() >= deadline ? ERROR_TIMEOUT : ERROR_SUCCESS;
}
inline DWORD stop(HANDLE job, HANDLE process) {
    if (!(job ? TerminateJobObject(job, ERROR_PROCESS_ABORTED) : TerminateProcess(process, ERROR_PROCESS_ABORTED)))
        return GetLastError();
    const auto waited = WaitForSingleObject(process, 5000);
    if (waited != WAIT_OBJECT_0) return waited == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
    if (job) {
        const auto deadline = GetTickCount64() + 5000;
        for (;;) {
            JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
            if (!QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &accounting, sizeof(accounting), nullptr))
                return GetLastError();
            if (!accounting.ActiveProcesses) return ERROR_SUCCESS;
            if (GetTickCount64() >= deadline) return ERROR_TIMEOUT;
            Sleep(20);
        }
    }
    return ERROR_SUCCESS;
}
// No shell, inherited handles, named job, or process-name based cleanup.
// A timeout/cancel kills only the retained child job. Allow up to10s for cleanup.
inline Outcome run(const std::wstring& executable, const std::wstring& arguments, HANDLE cancel, DWORD timeout,
                   const Hooks* hooks = nullptr) {
    Outcome out;
    const auto deadline = GetTickCount64() + timeout;
    if ((out.error = budget_error(cancel, deadline))) return out;
    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        out.error = GetLastError(); return out;
    }
    auto command = L"\"" + executable + L"\" " + arguments;
    SIZE_T bytes{};
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    if (!bytes) { out.error = GetLastError(); return out; }
    std::vector<BYTE> storage(bytes);
    struct Attributes {
        LPPROC_THREAD_ATTRIBUTE_LIST value{};
        ~Attributes() { if (value) DeleteProcThreadAttributeList(value); }
    } attributes;
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes)) { out.error = GetLastError(); return out; }
    attributes.value = list;
    HANDLE job_handle = job.get();
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                                    &job_handle, sizeof(job_handle), nullptr, nullptr)) {
        out.error = GetLastError(); return out;
    }
    STARTUPINFOEXW startup{}; startup.StartupInfo.cb = sizeof(startup); startup.lpAttributeList = list;
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_NO_WINDOW,
                        nullptr, nullptr, &startup.StartupInfo, &info)) {
        out.error = GetLastError(); return out;
    }
    Handle process(info.hProcess), thread(info.hThread);
    out.pid = info.dwProcessId;
    // Creation assigned the job atomically; even parent death here cannot leave
    // the suspended child outside the job. The job handle is never inherited.
    if (hooks && hooks->created) hooks->created(out.pid, hooks->context);
    if ((out.error = budget_error(cancel, deadline))) {
        out.cleanup_error = stop(job.get(), process.get()); return out;
    }
    if (ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
        out.error = GetLastError(); out.cleanup_error = stop(job.get(), process.get()); return out;
    }
    const HANDLE waits[]{cancel, process.get()};
    const auto now = GetTickCount64();
    const auto remaining = now < deadline ? static_cast<DWORD>(deadline - now) : DWORD{0};
    const auto waited = WaitForMultipleObjects(2, waits, FALSE, remaining);
    if (waited == WAIT_OBJECT_0 + 1) {
        if (!GetExitCodeProcess(process.get(), &out.exit_code)) out.error = GetLastError();
    } else {
        out.error = waited == WAIT_OBJECT_0 ? ERROR_CANCELLED :
                    waited == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
    }
    if (!out.error) out.error = budget_error(cancel, deadline);
    if (hooks && hooks->before_cleanup) hooks->before_cleanup(hooks->context);
    out.cleanup_error = stop(job.get(), process.get());
    const auto stopped = WaitForSingleObject(cancel, 0);
    if (!out.error && stopped != WAIT_TIMEOUT)
        out.error = stopped == WAIT_OBJECT_0 ? ERROR_CANCELLED : GetLastError();
    return out;
}
}
