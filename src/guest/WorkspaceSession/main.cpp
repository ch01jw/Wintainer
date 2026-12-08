#include "common/workspace_bootstrap.hpp"
#include "viewer_plan.hpp"
#include "viewer_lifetime.hpp"
#include "oobe_monitor.hpp"
#include "owned_worker.hpp"
#include "utility_account.hpp"
#include <thread>
#include <atomic>
#include <wtsapi32.h>
#include <userenv.h>
#include <string>
#include <vector>

namespace {
using namespace dbi::guest::workspace;
SERVICE_STATUS_HANDLE status_handle{};
SERVICE_STATUS status{};
HANDLE stop_event{};
HANDLE viewer_activation_event{};
bool monitor_attempted{};
DWORD listener_result = ERROR_NOT_READY;
viewer::Lifetime viewer_lifetime;
DWORD complete_runtime_viewer();
void publish(DWORD state, DWORD error = NO_ERROR) {
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = state;
    status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    status.dwWin32ExitCode = error;
    SetServiceStatus(status_handle, &status);
}
DWORD WINAPI control(DWORD code, DWORD, void*, void*) {
    if (code == SERVICE_CONTROL_STOP || code == SERVICE_CONTROL_SHUTDOWN) {
        // The main thread owns all process/job handles and publishes final stop.
        return viewer_lifetime.request_stop();
    }
    return code == SERVICE_CONTROL_INTERROGATE ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
}
bool privilege(const wchar_t* name) {
    HANDLE raw{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &raw)) return false;
    Handle token(raw);
    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount = 1;
    if (!LookupPrivilegeValueW(nullptr, name, &privileges.Privileges[0].Luid)) return false;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    SetLastError(ERROR_SUCCESS);
    return AdjustTokenPrivileges(token.get(), FALSE, &privileges, 0, nullptr, nullptr) &&
           GetLastError() == ERROR_SUCCESS;
}
DWORD console_session() {
    WTS_SESSION_INFOW* sessions{};
    DWORD count{};
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &sessions, &count)) return 0;
    DWORD found{};
    for (DWORD i = 0; i < count; ++i) {
        if (sessions[i].SessionId != 0 && sessions[i].pWinStationName &&
            _wcsicmp(sessions[i].pWinStationName, L"Console") == 0)
            found = sessions[i].SessionId;
    }
    WTSFreeMemory(sessions);
    return found;
}
// Where the agent runs: the console account's session once a console viewer has signed
// in with it - the desktop the user sees, kept logged on after the window closes
// (D-20261029-01) - else the console session. certain is false when a session could not
// be asked: the answer is then only good enough to start an agent, not to move one.
DWORD agent_session(bool& certain) {
    DWORD error{};
    const auto viewer = utility_account::logged_on_session(error);
    certain = viewer || !error;  // a found session is an answer even if another could not be asked
    return viewer ? viewer : console_session();
}
DWORD record(const wchar_t* name, DWORD value);
DWORD stop_child(HANDLE job, HANDLE child) {
    if (!(job ? TerminateJobObject(job, ERROR_PROCESS_ABORTED) : TerminateProcess(child, ERROR_PROCESS_ABORTED)))
        return GetLastError();
    const auto waited = WaitForSingleObject(child, 5000);
    if (waited != WAIT_OBJECT_0) return waited == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
    if (job) {
        const auto deadline = GetTickCount64() + 5000;
        for (;;) {
            JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
            if (!QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &accounting, sizeof(accounting), nullptr))
                return GetLastError();
            if (!accounting.ActiveProcesses) break;
            if (GetTickCount64() >= deadline) return ERROR_TIMEOUT;
            Sleep(20);
        }
    }
    return ERROR_SUCCESS;
}
DWORD run_agent(DWORD session) {
    HANDLE raw{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &raw)) return GetLastError();
    Handle self(raw);
    raw = nullptr;
    if (!DuplicateTokenEx(self.get(), TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation, TokenPrimary, &raw)) return GetLastError();
    Handle primary(raw);
    if (!SetTokenInformation(primary.get(), TokenSessionId, &session, sizeof(session))) return GetLastError();
    void* environment{};
    if (!CreateEnvironmentBlock(&environment, primary.get(), FALSE)) return GetLastError();
    struct Environment { void* p; ~Environment() { DestroyEnvironmentBlock(p); } } env{environment};
    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) return GetLastError();
    const auto executable = sibling(L"WorkspaceAgent.exe");
    auto command = L"\"" + executable + L"\" --workspace-agent";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.lpDesktop = const_cast<wchar_t*>(L"winsta0\\default");
    PROCESS_INFORMATION process{};
    if (!CreateProcessAsUserW(primary.get(), executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                              CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW,
                              env.p, nullptr, &startup, &process)) return GetLastError();
    Handle child(process.hProcess), thread(process.hThread);
    if (!AssignProcessToJobObject(job.get(), child.get())) {
        const auto start_error = GetLastError();
        const auto cleanup_error = stop_child(nullptr, child.get());
        if (cleanup_error) throw std::runtime_error("uncontained_child_cleanup_failed");
        return start_error;
    }
    if (ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
        const auto start_error = GetLastError();
        if (stop_child(job.get(), child.get())) throw std::runtime_error("suspended_child_cleanup_failed");
        return start_error;
    }
    const HANDLE waits[]{stop_event, child.get(), viewer_activation_event};
    DWORD waited{};
    bool moved = false;
    DWORD pending{};
    unsigned pending_seen{};
    for (;;) {
        const DWORD count = viewer_activation_event && !monitor_attempted ? 3 : 2;
        waited = WaitForMultipleObjects(count, waits, FALSE, 1000);
        if (waited == WAIT_TIMEOUT) {
            // A console viewer signed in: the agent moves to that session (agent_session),
            // once the same certain answer has been seen on two polls in a row. Moving ends
            // this agent's job, and with it every program the agent started in this session.
            bool certain{};
            const auto target = agent_session(certain);
            if (!certain || !target || target == session) { pending = 0; pending_seen = 0; continue; }
            pending_seen = target == pending ? pending_seen + 1 : 1;
            pending = target;
            if (pending_seen >= 2) { moved = true; break; }
            continue;
        }
        if (waited != WAIT_OBJECT_0 + 2) break;
        // A request from this VM's Agent, not template first-boot preparation.
        // Latch before the helper runs; repeated requests never launch duplicates.
        monitor_attempted = true;
        (void)complete_runtime_viewer();
    }
    DWORD wait_error = waited == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
    if (waited == WAIT_OBJECT_0 + 1 && !GetExitCodeProcess(child.get(), &wait_error))
        wait_error = GetLastError();
    if (moved) {
        // The session the agent left, and how many programs it had started there that the
        // move ends with its job (the console viewer's first logon resets the AI desktop).
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
        const DWORD live = QueryInformationJobObject(job.get(), JobObjectBasicAccountingInformation, &accounting, sizeof(accounting), nullptr)
            ? (accounting.ActiveProcesses ? accounting.ActiveProcesses - 1 : 0) : 0xFFFFFFFF;
        record(L"AgentSessionMoved", session);
        record(L"AgentSessionMovedProcesses", live);
    }
    // Only this service-created job and its descendants are terminated.
    const auto cleanup_error = stop_child(job.get(), child.get());
    if (cleanup_error) throw std::runtime_error("agent_job_cleanup_failed_or_timed_out");
    return wait_error;
}
// Opt-in viewer images (SOFTWARE\DBI\WorkspaceRuntime!ViewerListener == viewer::contract).
// termsrv creates its enhanced-session listeners only when OOBEComplete() is true or
// SYSTEM\Setup!Upgrade is a DWORD, and OOBEComplete() stays false in this guest. Present
// during first-boot setup, Upgrade left OOBEInProgress=1 and the connection manager never
// started (I-41; inferred cause). So this step waits for setup to finish, then writes it and
// starts or restarts TermService. Every wait is bounded and cancellable by service stop.
// Recorded under WorkspaceRuntime: ViewerListenerResult (Win32; 0 only when at least one
// listener session exists afterwards), ViewerListenerStep, ViewerListenerListeners.
// Runs at most once per boot (volatile marker), before the agent starts.
struct ServiceHandle {
    SC_HANDLE value{};
    explicit ServiceHandle(SC_HANDLE handle) : value(handle) {}
    ServiceHandle(const ServiceHandle&) = delete;
    ServiceHandle& operator=(const ServiceHandle&) = delete;
    ~ServiceHandle() { if (value) CloseServiceHandle(value); }
};
const wchar_t* runtime_key = LR"(SOFTWARE\DBI\WorkspaceRuntime)";
bool viewer_image() {
    DWORD value{}, bytes = sizeof(value);
    return RegGetValueW(HKEY_LOCAL_MACHINE, runtime_key, L"ViewerListener", RRF_RT_REG_DWORD,
                        nullptr, &value, &bytes) == ERROR_SUCCESS && value == viewer::contract;
}
DWORD record(const wchar_t* name, DWORD value) {
    return static_cast<DWORD>(RegSetKeyValueW(HKEY_LOCAL_MACHINE, runtime_key, name, REG_DWORD, &value, sizeof(value)));
}
DWORD record_control(const wchar_t* name, DWORD value) {
    const auto error = record(name, value);
    return error ? viewer_lifetime.fail(error) : ERROR_SUCCESS;
}
void record_step(const wchar_t* step) {
    RegSetKeyValueW(HKEY_LOCAL_MACHINE, runtime_key, L"ViewerListenerStep", REG_SZ, step,
                    static_cast<DWORD>((wcslen(step) + 1) * sizeof(wchar_t)));
}
bool done_this_boot() {
    HKEY key{};
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\DBI\WorkspaceRuntime\ThisBoot)", 0, KEY_READ, &key) != ERROR_SUCCESS)
        return false;
    RegCloseKey(key);
    return true;
}
DWORD mark_this_boot(bool ready) {
    const auto write = [ready] {
        HKEY key{};
        auto error = static_cast<DWORD>(RegCreateKeyExW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\DBI\WorkspaceRuntime\ThisBoot)", 0, nullptr,
                        REG_OPTION_VOLATILE, KEY_WRITE, nullptr, &key, nullptr));
        if (error == ERROR_SUCCESS) {
            if (ready) error = static_cast<DWORD>(RegSetValueExW(key, L"ViewerReady", 0, REG_DWORD,
                                      reinterpret_cast<const BYTE*>(&viewer::contract), sizeof(viewer::contract)));
            RegCloseKey(key);
        }
        return error;
    };
    // Publish the controlling result only after Ready, under the same stop lock.
    // A failed publication revokes Ready and signals stop; it cannot become a timeout-only failure.
    return ready ? viewer_lifetime.commit_ready(write, [] { return record(L"ViewerOobeMonitorResult", ERROR_SUCCESS); }) : write();
}
// Sleeps in steps on the service stop event: ERROR_CANCELLED on stop, the wait error on failure.
DWORD pause(DWORD milliseconds) {
    const auto waited = WaitForSingleObject(stop_event, milliseconds);
    if (waited == WAIT_TIMEOUT) return ERROR_SUCCESS;
    return waited == WAIT_OBJECT_0 ? ERROR_CANCELLED : GetLastError();
}
DWORD setup_value(const wchar_t* name, DWORD& value) {
    DWORD bytes = sizeof(value);
    const auto error = RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SYSTEM\Setup)", name, RRF_RT_REG_DWORD,
                                    nullptr, &value, &bytes);
    if (error == ERROR_FILE_NOT_FOUND) { value = 0; return ERROR_SUCCESS; }
    return static_cast<DWORD>(error);
}
DWORD wait_for_setup(DWORD milliseconds) {
    const auto deadline = GetTickCount64() + milliseconds;
    for (;;) {
        DWORD system{}, oobe{};
        if (const auto error = setup_value(L"SystemSetupInProgress", system)) return error;
        if (const auto error = setup_value(L"OOBEInProgress", oobe)) return error;
        if (viewer::setup_complete(system, oobe)) return ERROR_SUCCESS;
        if (GetTickCount64() >= deadline) return ERROR_TIMEOUT;
        if (const auto error = pause(1000)) return error;
    }
}
DWORD service_state(SC_HANDLE service, SERVICE_STATUS_PROCESS& current) {
    DWORD bytes{};
    return QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE*>(&current),
                                sizeof(current), &bytes) ? ERROR_SUCCESS : GetLastError();
}
// Waits for a steady state. When waiting for RUNNING after a start request, a drop
// to STOPPED returns the service's own exit code instead of a timeout.
DWORD wait_state(SC_HANDLE service, DWORD wanted, DWORD milliseconds, bool started) {
    const auto deadline = GetTickCount64() + milliseconds;
    for (;;) {
        SERVICE_STATUS_PROCESS current{};
        if (const auto error = service_state(service, current)) return error;
        if (current.dwCurrentState == wanted) return ERROR_SUCCESS;
        if (started && current.dwCurrentState == SERVICE_STOPPED) {
            if (current.dwWin32ExitCode == ERROR_SERVICE_SPECIFIC_ERROR) return current.dwServiceSpecificExitCode;
            return current.dwWin32ExitCode ? current.dwWin32ExitCode : ERROR_SERVICE_NOT_ACTIVE;
        }
        if (GetTickCount64() >= deadline) return ERROR_TIMEOUT;
        if (const auto error = pause(250)) return error;
    }
}
DWORD stop_service(SC_HANDLE service) {
    SERVICE_STATUS_PROCESS current{};
    if (const auto error = service_state(service, current)) return error;
    if (current.dwCurrentState == SERVICE_STOPPED) return ERROR_SUCCESS;
    if (current.dwCurrentState != SERVICE_RUNNING && current.dwCurrentState != SERVICE_STOP_PENDING)
        if (const auto error = wait_state(service, SERVICE_RUNNING, 30000, false)) return error;
    if (WaitForSingleObject(stop_event, 0) == WAIT_OBJECT_0) return ERROR_CANCELLED;
    SERVICE_STATUS ignored{};
    if (!ControlService(service, SERVICE_CONTROL_STOP, &ignored)) {
        const auto error = GetLastError();
        if (error != ERROR_SERVICE_NOT_ACTIVE) return error;
    }
    return wait_state(service, SERVICE_STOPPED, 30000, false);
}
DWORD start_service(SC_HANDLE service) {
    if (WaitForSingleObject(stop_event, 0) == WAIT_OBJECT_0) return ERROR_CANCELLED;
    if (!StartServiceW(service, 0, nullptr)) {
        const auto error = GetLastError();
        if (error != ERROR_SERVICE_ALREADY_RUNNING) return error;
    }
    return wait_state(service, SERVICE_RUNNING, 30000, true);
}
// Stops TermService's active dependents (restarted best-effort afterwards), then TermService.
DWORD stop_with_dependents(SC_HANDLE manager, SC_HANDLE service, std::vector<std::wstring>& stopped) {
    std::vector<BYTE> buffer;
    DWORD bytes{}, count{};
    for (unsigned attempt = 0;; ++attempt) {
        const BOOL listed = EnumDependentServicesW(service, SERVICE_ACTIVE,
            buffer.empty() ? nullptr : reinterpret_cast<ENUM_SERVICE_STATUSW*>(buffer.data()),
            static_cast<DWORD>(buffer.size()), &bytes, &count);
        if (listed) break;
        const auto error = GetLastError();
        if (error != ERROR_MORE_DATA || attempt >= 3) return error;
        buffer.resize(bytes);
    }
    const auto* dependents = buffer.empty() ? nullptr : reinterpret_cast<ENUM_SERVICE_STATUSW*>(buffer.data());
    for (DWORD i = 0; i < count; ++i) {
        ServiceHandle dependent{OpenServiceW(manager, dependents[i].lpServiceName,
                                             SERVICE_STOP | SERVICE_QUERY_STATUS | SERVICE_START)};
        if (!dependent.value) return GetLastError();
        if (const auto error = stop_service(dependent.value)) return error;
        stopped.emplace_back(dependents[i].lpServiceName);
    }
    return stop_service(service);
}
DWORD listener_sessions(DWORD& listeners) {
    WTS_SESSION_INFOW* sessions{};
    DWORD count{};
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &sessions, &count)) return GetLastError();
    listeners = 0;
    for (DWORD i = 0; i < count; ++i) if (sessions[i].State == WTSListen) ++listeners;
    WTSFreeMemory(sessions);
    return ERROR_SUCCESS;
}
// The image writes OOBE!LaunchUserOOBE=0 offline, but the guest reads 1 again once
// its first boot has run machine OOBE (observed on 29683, I-60). With it set, every
// viewer logon runs the first-sign-in experience, and on the 7th logon
// CloudExperienceHostBroker restarted the guest (System 1074, reason 0x20004; I-59).
// So the switch is written again at runtime, after setup, before any viewer logon:
// LaunchUserOOBE=0 plus the SkipUserOOBE/SkipMachineOOBE flags. Recorded under
// WorkspaceRuntime: ViewerUserOobeBefore (value read, 0xFFFFFFFF = absent) and
// ViewerUserOobeResult (Win32). Contract7 refuses viewer credentials if either
// this step or the independently checked monitor completion fails.
DWORD user_oobe_off() {
    const wchar_t* oobe_key = LR"(SOFTWARE\Microsoft\Windows\CurrentVersion\OOBE)";
    DWORD before{}, bytes = sizeof(before);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, oobe_key, L"LaunchUserOOBE", RRF_RT_REG_DWORD, nullptr, &before, &bytes) != ERROR_SUCCESS)
        before = 0xFFFFFFFF;
    record(L"ViewerUserOobeBefore", before);
    const DWORD zero = 0, one = 1;
    for (const auto& [name, value] : {std::pair{L"LaunchUserOOBE", &zero}, std::pair{L"SkipUserOOBE", &one}, std::pair{L"SkipMachineOOBE", &one}}) {
        if (const auto error = RegSetKeyValueW(HKEY_LOCAL_MACHINE, oobe_key, name, REG_DWORD, value, sizeof(DWORD)))
            return static_cast<DWORD>(error);
    }
    return ERROR_SUCCESS;
}
DWORD monitor_helper() {
    // Only the service launches this private mode in an explicitly prepared
    // SYSTEM guest. It records diagnostics but never grants ViewerReady.
    if (!enabled_image() || !viewer_image()) return ERROR_NOT_SUPPORTED;
    try { oobe_monitor::check_system(); } catch (...) { return ERROR_PRIVILEGE_NOT_HELD; }
    Handle cancel(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!cancel) return GetLastError();
    const auto monitor = oobe_monitor::complete(cancel.get());
    record(L"ViewerOobeMonitorDetail", static_cast<DWORD>(monitor.detail));
    record(L"ViewerOobeMonitorBeforeStamp", monitor.before_stamp);
    record(L"ViewerOobeMonitorBeforeSize", monitor.before_size);
    record(L"ViewerOobeMonitorBeforeValue", monitor.before_value);
    record(L"ViewerOobeMonitorPublishStamp", monitor.publish_stamp);
    record(L"ViewerOobeMonitorPublishSize", monitor.publish_size);
    record(L"ViewerOobeMonitorPublishValue", monitor.publish_value);
    record(L"ViewerOobeMonitorAfterStamp", monitor.after_stamp);
    record(L"ViewerOobeMonitorTaskDeleted", monitor.task_deleted ? 1 : 0);
    RegSetKeyValueW(HKEY_LOCAL_MACHINE, runtime_key, L"ViewerOobeMonitorStep", REG_SZ, monitor.step,
                    static_cast<DWORD>((wcslen(monitor.step) + 1) * sizeof(wchar_t)));
    // What the pin was checked against (D-20261102-03): the UBR is no longer part of the key, so
    // the host learns from here which guest build/UBR passed or failed, and which DLL it saw.
    const std::wstring build = monitor.build.substr(0, 32).c_str();  // up to the first NUL, bounded
    if (build.empty()) {
        RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, runtime_key, L"ViewerOobeMonitorBuild");  // not read: absent, not ""
    } else {
        RegSetKeyValueW(HKEY_LOCAL_MACHINE, runtime_key, L"ViewerOobeMonitorBuild", REG_SZ, build.c_str(),
                        static_cast<DWORD>((build.size() + 1) * sizeof(wchar_t)));
    }
    record(L"ViewerOobeMonitorUbr", monitor.ubr);
    if (monitor.dll_hashed) {
        static const wchar_t digits[] = L"0123456789ABCDEF";
        std::wstring hex;
        for (const auto b : monitor.dll) { hex += digits[b >> 4]; hex += digits[b & 15]; }
        RegSetKeyValueW(HKEY_LOCAL_MACHINE, runtime_key, L"ViewerOobeMonitorDll", REG_SZ, hex.c_str(),
                        static_cast<DWORD>((hex.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, runtime_key, L"ViewerOobeMonitorDll");  // no stale hash from another run
    }
    // Whether the pin table has a row for this build family and DLL (D-20261129-01). 0 with a successful
    // result means the desktop comes by the task-absent path on a Windows part this package never saw; the
    // host's qualify then holds it longer. Known only once the DLL was hashed.
    if (monitor.dll_hashed) record(L"ViewerOobeMonitorAnalyzed", monitor.analyzed ? 1 : 0);
    else RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, runtime_key, L"ViewerOobeMonitorAnalyzed");
    return monitor.error;
}
DWORD run_viewer_step() {
    record_step(L"wait_setup");
    if (const auto error = wait_for_setup(600000)) return error;
    record_step(L"user_oobe_off");
    const auto oobe_error = user_oobe_off();
    if (const auto error = record_control(L"ViewerUserOobeResult", oobe_error)) return error;
    if (oobe_error) return oobe_error;
    record_step(L"open_service");
    ServiceHandle manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (!manager.value) return GetLastError();
    ServiceHandle service{OpenServiceW(manager.value, L"TermService", SERVICE_QUERY_CONFIG | SERVICE_QUERY_STATUS |
                                       SERVICE_START | SERVICE_STOP | SERVICE_ENUMERATE_DEPENDENTS)};
    if (!service.value) return GetLastError();
    DWORD bytes{};
    QueryServiceConfigW(service.value, nullptr, 0, &bytes);
    std::vector<BYTE> config(bytes ? bytes : sizeof(QUERY_SERVICE_CONFIGW));
    if (!QueryServiceConfigW(service.value, reinterpret_cast<QUERY_SERVICE_CONFIGW*>(config.data()),
                             static_cast<DWORD>(config.size()), &bytes)) return GetLastError();
    const auto start_type = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(config.data())->dwStartType;
    SERVICE_STATUS_PROCESS current{};
    if (const auto error = service_state(service.value, current)) return error;
    // A pending start is given a moment to settle so its listeners can be counted
    // instead of being torn down by a restart (the race seen as LSM 17 at boot+8 s).
    if (current.dwCurrentState == SERVICE_START_PENDING) {
        record_step(L"wait_start_pending");
        if (const auto error = wait_state(service.value, SERVICE_RUNNING, 30000, true); error && error != ERROR_TIMEOUT) return error;
        if (const auto error = service_state(service.value, current)) return error;
        if (const auto error = pause(2000)) return error;
    }
    DWORD existing{};
    if (const auto error = listener_sessions(existing)) return error;
    record(L"ViewerListenerListeners", existing);
    DWORD upgrade{}, upgrade_bytes = sizeof(upgrade);
    const bool upgrade_present = RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SYSTEM\Setup)", L"Upgrade", RRF_RT_REG_DWORD,
                                              nullptr, &upgrade, &upgrade_bytes) == ERROR_SUCCESS;
    const auto decision = viewer::service_action(start_type, current.dwCurrentState, existing, upgrade_present);
    // Which branch ran, and when (ms since boot): the lab compares this with the
    // guest's termsrv/LSM timeline when a viewer session misbehaves (I-48/I-49).
    record(L"ViewerListenerTick", static_cast<DWORD>(GetTickCount64() & 0xFFFFFFFF));
    record(L"ViewerListenerServiceState", current.dwCurrentState);
    const wchar_t* action_name = decision.action == viewer::Action::none ? L"none" :
                                 decision.action == viewer::Action::start_only ? L"start_only" :
                                 decision.action == viewer::Action::wait ? L"wait" :
                                 decision.action == viewer::Action::restart ? L"restart" : L"refuse";
    RegSetKeyValueW(HKEY_LOCAL_MACHINE, runtime_key, L"ViewerListenerAction", REG_SZ, action_name,
                    static_cast<DWORD>((wcslen(action_name) + 1) * sizeof(wchar_t)));
    if (decision.action == viewer::Action::refuse) return decision.error;
    if (decision.action == viewer::Action::none) {
        record_step(L"already_listening");
        return ERROR_SUCCESS;
    }
    if (decision.action == viewer::Action::wait) {
        // termsrv is up and already has Setup\Upgrade: its listeners are on their way.
        record_step(L"wait_listeners");
        const auto wait_deadline = GetTickCount64() + 90000;
        for (;;) {
            DWORD listeners{};
            if (const auto error = listener_sessions(listeners)) return error;
            record(L"ViewerListenerListeners", listeners);
            if (listeners) { record_step(L"listening"); return ERROR_SUCCESS; }
            if (GetTickCount64() >= wait_deadline) return ERROR_NOT_READY;
            if (const auto error = pause(1000)) return error;
        }
    }
    record_step(L"write_upgrade");
    const DWORD one = 1;
    if (const auto error = RegSetKeyValueW(HKEY_LOCAL_MACHINE, LR"(SYSTEM\Setup)", L"Upgrade", REG_DWORD, &one, sizeof(one)))
        return static_cast<DWORD>(error);
    std::vector<std::wstring> stopped;
    if (decision.action == viewer::Action::restart) {
        record_step(L"stop_termservice");
        if (const auto error = stop_with_dependents(manager.value, service.value, stopped)) return error;
    }
    record_step(L"start_termservice");
    if (const auto error = start_service(service.value)) return error;
    for (const auto& name : stopped) {  // best effort; a dependent failing to return is not the result
        ServiceHandle dependent{OpenServiceW(manager.value, name.c_str(), SERVICE_START | SERVICE_QUERY_STATUS)};
        if (dependent.value) StartServiceW(dependent.value, 0, nullptr);
    }
    record_step(L"listeners");
    const auto deadline = GetTickCount64() + 15000;
    for (;;) {
        DWORD listeners{};
        if (const auto error = listener_sessions(listeners)) return error;
        record(L"ViewerListenerListeners", listeners);
        if (listeners) return ERROR_SUCCESS;
        if (GetTickCount64() >= deadline) return ERROR_NOT_READY;
        if (const auto error = pause(500)) return error;
    }
}
DWORD prepare_viewer_listener() {
    if (done_this_boot()) {
        DWORD value{}, bytes = sizeof(value);
        const auto error = RegGetValueW(HKEY_LOCAL_MACHINE, runtime_key, L"ViewerListenerResult", RRF_RT_REG_DWORD,
                                        nullptr, &value, &bytes);
        return error == ERROR_SUCCESS ? value : static_cast<DWORD>(error);
    }
    for (const auto* name : {L"ViewerListenerResult", L"ViewerUserOobeResult", L"ViewerOobeMonitorResult"})
        if (const auto error = record_control(name, ERROR_IO_PENDING)) return error;
    auto result = run_viewer_step();
    if (result == ERROR_SUCCESS) {
        const auto cancelled = WaitForSingleObject(stop_event, 0);
        if (cancelled != WAIT_TIMEOUT) result = cancelled == WAIT_OBJECT_0 ? ERROR_CANCELLED : GetLastError();
    }
    const auto marked = mark_this_boot(false);  // Listener attempt only; no viewer credential readiness yet.
    if (result == ERROR_SUCCESS && marked) result = marked;
    if (const auto error = record_control(L"ViewerListenerResult", result)) return error;
    if (result == ERROR_SUCCESS) record_step(L"await_viewer_request");
    else if (result == ERROR_CANCELLED) record_step(L"cancelled");
    return result;
}
// Waits (bounded, cancellable) for the utility account's logon, then rotates its
// password; past the bound it rotates without one (utility_account.hpp). Runs on its
// own thread so the agent loop is not held; nothing may escape it (std::terminate
// would take the service and its job-bound agent down).
void record_autologon(const wchar_t* admin_name, const wchar_t* count_name) {
    const auto state = utility_account::autologon();
    record(admin_name, state.admin);
    record(count_name, state.count);
}
void rotate_utility_account(const std::atomic<bool>* quit) {
    record(L"UtilityAccountSession", utility_account::session_unknown);
    record(L"UtilityAccountQueryError", ERROR_SUCCESS);
    record(L"UtilityAccountDecisionTick", 0);
    record(L"UtilityAccountStartTick", static_cast<DWORD>(GetTickCount64() & 0xFFFFFFFF));
    record(L"UtilityAccountRotation", ERROR_IO_PENDING);
    try {
        record_autologon(L"UtilityAccountAutoAdminLogonStart", L"UtilityAccountAutoLogonCountStart");
        const auto deadline = GetTickCount64() + utility_account::logon_wait_ms;
        DWORD reported = ERROR_SUCCESS;
        for (;;) {
            const auto lookup = utility_account::lookup();
            if (utility_account::lookup_final(lookup)) { record(L"UtilityAccountRotation", lookup); return; }
            DWORD error = lookup, session = 0;
            if (lookup == NERR_Success) session = utility_account::logged_on_session(error);
            if (error != reported) { record(L"UtilityAccountQueryError", error); reported = error; }
            if (lookup == NERR_Success && utility_account::rotate_now(session, GetTickCount64(), deadline)) {
                record(L"UtilityAccountDecisionTick", static_cast<DWORD>(GetTickCount64() & 0xFFFFFFFF));
                record_autologon(L"UtilityAccountAutoAdminLogonDecided", L"UtilityAccountAutoLogonCountDecided");
                record(L"UtilityAccountSession", session);
                // Deadline without a logon, but a console viewer has been given this account:
                // its own credential/detach steps own the password now (a rotation here could
                // land between the issue and the client's logon).
                if (!session && utility_account::console_viewer_issued()) {
                    record(L"UtilityAccountRotation", utility_account::superseded);
                    return;
                }
                record(L"UtilityAccountRotation", utility_account::rotate());
                return;
            }
            if (lookup != NERR_Success && GetTickCount64() >= deadline) { record(L"UtilityAccountRotation", lookup); return; }
            if (quit->load()) { record(L"UtilityAccountRotation", ERROR_CANCELLED); return; }
            const auto waited = WaitForSingleObject(stop_event, 2000);
            if (waited != WAIT_TIMEOUT) {
                record(L"UtilityAccountRotation", waited == WAIT_OBJECT_0 ? ERROR_CANCELLED : GetLastError());
                return;
            }
        }
    } catch (...) {
        record(L"UtilityAccountRotation", ERROR_UNHANDLED_EXCEPTION);
    }
}
DWORD complete_runtime_viewer() {
    record(L"ViewerOobeMonitorActivationTick", static_cast<DWORD>(GetTickCount64() & 0xFFFFFFFF));
    if (listener_result) {
        const auto error = record_control(L"ViewerOobeMonitorResult", listener_result);
        return error ? error : listener_result;
    }
    record_step(L"complete_oobe_monitor");
    const auto worker = owned_worker::run(sibling(L"WorkspaceSession.exe"), L"--complete-oobe-monitor", stop_event, 90000);
    record(L"ViewerOobeMonitorHelperPid", worker.pid);
    record(L"ViewerOobeMonitorHelperError", worker.error);
    record(L"ViewerOobeMonitorCleanupError", worker.cleanup_error);
    auto result = worker.cleanup_error ? worker.cleanup_error : worker.error ? worker.error : worker.exit_code;
    if (!result) result = mark_this_boot(true);
    else if (const auto error = record_control(L"ViewerOobeMonitorResult", result)) result = error;
    record_step(result == ERROR_SUCCESS ? L"done" : result == ERROR_CANCELLED ? L"cancelled" : L"monitor_failed");
    return result;
}
void WINAPI service_main(DWORD, wchar_t**) {
    status_handle = RegisterServiceCtrlHandlerExW(L"DbiWorkspaceSession", control, nullptr);
    if (!status_handle) return;
    publish(SERVICE_START_PENDING);
    DWORD result{};
    {
        Handle stop(CreateEventW(nullptr, TRUE, FALSE, viewer::stop_event_name));
        const auto event_error = GetLastError();
        if (!stop) result = event_error;
        else if (event_error == ERROR_ALREADY_EXISTS) result = event_error;
        else {
            stop_event = stop.get();
            const bool viewer_enabled = viewer_image();
            Handle activation(viewer_enabled ? CreateEventW(nullptr, TRUE, FALSE, viewer::activation_event_name) : nullptr);
            const auto activation_error = GetLastError();
            viewer_activation_event = activation.get();
            try {
                if (viewer_enabled && (!activation || activation_error == ERROR_ALREADY_EXISTS)) result = activation_error;
                else if (!enabled_image() || !privilege(SE_TCB_NAME) || !privilege(SE_ASSIGNPRIMARYTOKEN_NAME) ||
                    !privilege(SE_INCREASE_QUOTA_NAME)) result = ERROR_PRIVILEGE_NOT_HELD;
                else result = viewer_lifetime.begin(stop_event, [](void*) -> DWORD {
                    return static_cast<DWORD>(RegDeleteKeyValueW(HKEY_LOCAL_MACHINE,
                        LR"(SOFTWARE\DBI\WorkspaceRuntime\ThisBoot)", L"ViewerReady"));
                });
                if (!result) {
                    if (viewer_enabled) {
                        // Clear inherited status even if a same-boot listener attempt is reused.
                        result = record_control(L"ViewerOobeMonitorResult", ERROR_IO_PENDING);
                        record(L"ViewerOobeMonitorHelperError", ERROR_IO_PENDING);
                        record(L"ViewerOobeMonitorCleanupError", ERROR_IO_PENDING);
                        record(L"ViewerOobeMonitorHelperPid", 0);
                        record(L"ViewerOobeMonitorTaskDeleted", 0xFFFFFFFF);
                        record(L"ViewerOobeMonitorActivationTick", 0);
                        // What the pin was checked against belongs to one helper run (D-20261102-03).
                        for (const auto* name : {L"ViewerOobeMonitorStep", L"ViewerOobeMonitorDetail", L"ViewerOobeMonitorBuild",
                                                 L"ViewerOobeMonitorUbr", L"ViewerOobeMonitorDll", L"ViewerOobeMonitorAnalyzed"})
                            RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, runtime_key, name);
                    }
                }
                if (!result) {
                    publish(SERVICE_RUNNING);
                    // Joined (after asking it to quit) when this block ends, before the stop event is released.
                    std::atomic<bool> rotation_quit{false};
                    std::thread rotation(rotate_utility_account, &rotation_quit);
                    struct Join {
                        std::thread& t; std::atomic<bool>& q;
                        ~Join() { q = true; if (t.joinable()) t.join(); }
                    } join_rotation{rotation, rotation_quit};
                    if (viewer_enabled) listener_result = prepare_viewer_listener();
                    result = ERROR_NOT_READY;
                    DWORD waited{};
                    while ((waited = WaitForSingleObject(stop_event, 1000)) == WAIT_TIMEOUT) {
                        bool certain{};
                        const auto session = agent_session(certain);
                        if (session) result = run_agent(session);
                    }
                    if (waited == WAIT_FAILED) result = GetLastError();
                }
            } catch (...) { result = ERROR_UNHANDLED_EXCEPTION; }
            const auto revoke_error = viewer_lifetime.finish();
            record(L"ViewerReadyRevokeError", revoke_error);
            if (revoke_error) result = revoke_error;
            stop_event = nullptr;
            viewer_activation_event = nullptr;
        }
    } // Close the event only after control-handler retirement, before STOPPED.
    publish(SERVICE_STOPPED, result);
}
}
int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && wcscmp(argv[1], L"--complete-oobe-monitor") == 0)
        return static_cast<int>(monitor_helper());
    // No interactive install/test mode: accidental execution on L0 does nothing.
    if (argc != 1 || !dbi::guest::workspace::enabled_image()) return 2;
    SERVICE_TABLE_ENTRYW table[]{
        {const_cast<wchar_t*>(L"DbiWorkspaceSession"), service_main}, {nullptr, nullptr}};
    return StartServiceCtrlDispatcherW(table) ? 0 : 1;
}
