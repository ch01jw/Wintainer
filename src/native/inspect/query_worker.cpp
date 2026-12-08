#include "inspect/query_worker.hpp"
#include <algorithm>
#include <array>
#include <set>

namespace dbi::inspection {
namespace {
struct Attributes {
    std::vector<unsigned char> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST value{};
    Attributes() {
        SIZE_T bytes{};
        InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes);
        if (!bytes) throw Error("query_attributes_size", hex_code(GetLastError()));
        storage.resize(bytes);
        value = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(value, 2, 0, &bytes)) {
            value = nullptr;
            throw Error("query_attributes_initialize", hex_code(GetLastError()));
        }
    }
    ~Attributes() { if (value) DeleteProcThreadAttributeList(value); }
};
struct OwnedChild {
    // The unnamed job handle is not inherited. Creation assigns the new child
    // atomically via PROC_THREAD_ATTRIBUTE_JOB_LIST, before it can execute.
    Handle job, process, thread;
    DWORD cleanup_ms{};
    DWORD wait_result{WAIT_OBJECT_0}, cleanup_error{}, terminate_error{};
    const char* cleanup_stage = "not_started";
    bool finished{}, cleanup_attempted{};
    explicit OwnedChild(DWORD timeout) : cleanup_ms(timeout) {}
    bool finish() noexcept {
        if (cleanup_attempted) return finished;
        cleanup_attempted = true;
        if (!process) { cleanup_stage = "no_child"; finished = true; return true; }
        cleanup_stage = "initial_wait";
        wait_result = WaitForSingleObject(process.get(), 0);
        if (wait_result == WAIT_FAILED) cleanup_error = GetLastError();
        if (wait_result == WAIT_OBJECT_0) {
            cleanup_stage = "already_exited";
            finished = true;
            return true;
        }
        // This job contains only the child we just created. Never open a
        // PID by name, adopt a job, or touch any service/VM process.
        const auto terminated = TerminateJobObject(job.get(), ERROR_CANCELLED);
        if (!terminated) terminate_error = GetLastError();
        cleanup_stage = terminated ? "wait_after_terminate" : "wait_after_terminate_failure";
        wait_result = WaitForSingleObject(process.get(), cleanup_ms);
        if (wait_result == WAIT_FAILED && !cleanup_error) cleanup_error = GetLastError();
        finished = wait_result == WAIT_OBJECT_0;
        return finished;
    }
    ~OwnedChild() { (void)finish(); }
};
}
Json query_metadata(const QueryResult& result) {
    return {{"outcome", result.outcome}, {"initial_outcome", result.initial_outcome}, {"pid", result.pid},
        {"exit_code", result.exit_code_known ? Json(result.exit_code) : Json(nullptr)},
        {"cleanup_confirmed", result.cleanup_confirmed}, {"native_error", result.native_error},
        {"native_detail", result.native_detail},
        {"cleanup_stage", result.cleanup_stage}, {"cleanup_wait_result", result.cleanup_wait_result},
        {"cleanup_error", result.cleanup_error}, {"terminate_error", result.terminate_error},
        {"elapsed_ms", result.elapsed_ms}, {"output_bytes", result.output.size()},
        {"scope", "owned read-only child only; not a host service or VM"}};
}
namespace {
Json failed(const char* code, const QueryResult& result) {
    return {{"status", "error"}, {"error", {{"code", code},
        {"message", "Optional-feature observation unavailable; no enabled/disabled state inferred"}}},
        {"query_worker", query_metadata(result)}};
}
}

QueryResult run_query_worker(const fs::path& executable, std::wstring_view argument,
                             const QueryOptions& options) {
    QueryResult result;
    const auto started = GetTickCount64();
    const auto finish_time = started + options.timeout_ms;
    // A workspace startup deadline includes cleanup. Reserve its cleanup
    // allowance before launching rather than silently spending extra time.
    const auto workspace_query_deadline = options.deadline_tick > options.cleanup_timeout_ms
        ? options.deadline_tick - options.cleanup_timeout_ms : 0;
    const auto deadline = options.deadline_tick
        ? std::min(finish_time, workspace_query_deadline) : finish_time;
    OwnedChild child(options.cleanup_timeout_ms);
    const auto finish = [&] {
        result.initial_outcome = result.outcome;
        result.cleanup_confirmed = child.finish();
        result.cleanup_stage = child.cleanup_stage;
        result.cleanup_wait_result = child.wait_result;
        result.cleanup_error = child.cleanup_error;
        result.terminate_error = child.terminate_error;
        if (child.process && result.cleanup_confirmed) {
            result.exit_code_known = GetExitCodeProcess(child.process.get(), &result.exit_code) != FALSE;
            if (!result.exit_code_known) {
                result.native_error = GetLastError();
                result.outcome = "exit_code_unavailable";
            }
        }
        if (!result.cleanup_confirmed) result.outcome = "cleanup_unconfirmed";
        result.elapsed_ms = GetTickCount64() - started;
        return result;
    };
    if (!executable.is_absolute() || argument.empty() || argument.size() > 128 ||
        argument.find_first_of(L" \t\r\n\"") != std::wstring_view::npos ||
        argument.find(L'\0') != std::wstring_view::npos || options.timeout_ms == 0 ||
        options.timeout_ms > 15000 || options.cleanup_timeout_ms > 3000 ||
        options.max_output_bytes == 0 || options.max_output_bytes > query_output_limit) {
        result.outcome = "invalid_options";
        return finish();
    }
    if (options.stop.stop_requested()) { result.outcome = "cancelled_before_start"; return finish(); }
    if (GetTickCount64() >= deadline) { result.outcome = "deadline_before_start"; return finish(); }
    try {
        // Reject a substituted leaf. The application/package directory itself
        // remains part of the install trust boundary; this is not a sandbox.
        const auto attributes = GetFileAttributesW(executable.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
            result.native_error = attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_INVALID_NAME;
            result.outcome = "worker_unavailable";
            return finish();
        }
        child.job = Handle(CreateJobObjectW(nullptr, nullptr));
        if (!child.job) throw Error("query_job_create", hex_code(GetLastError()));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
            JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_PROCESS_MEMORY |
            JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
        limits.BasicLimitInformation.ActiveProcessLimit = 1;
        limits.ProcessMemoryLimit = 128 * 1024 * 1024;
        if (!SetInformationJobObject(child.job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
            throw Error("query_job_limits", hex_code(GetLastError()));
        SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
        HANDLE raw_read{}, raw_write{};
        if (!CreatePipe(&raw_read, &raw_write, &inheritable, 4096))
            throw Error("query_pipe", hex_code(GetLastError()));
        Handle read(raw_read), write(raw_write);
        if (!SetHandleInformation(read.get(), HANDLE_FLAG_INHERIT, 0))
            throw Error("query_pipe_inheritance", hex_code(GetLastError()));
        Handle input(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
            &inheritable, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!input) throw Error("query_null_input", hex_code(GetLastError()));
        Attributes attributes_list;
        std::array<HANDLE, 2> handles{write.get(), input.get()};
        HANDLE job = child.job.get();
        if (!UpdateProcThreadAttribute(attributes_list.value, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                handles.data(), sizeof(handles), nullptr, nullptr) ||
            !UpdateProcThreadAttribute(attributes_list.value, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                &job, sizeof(job), nullptr, nullptr))
            throw Error("query_attributes_update", hex_code(GetLastError()));
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        startup.StartupInfo.wShowWindow = SW_HIDE;
        startup.StartupInfo.hStdInput = input.get();
        startup.StartupInfo.hStdOutput = write.get();
        startup.StartupInfo.hStdError = write.get();
        startup.lpAttributeList = attributes_list.value;
        std::wstring command = L"\"" + executable.native() + L"\" " + std::wstring(argument);
        PROCESS_INFORMATION process{};
        if (options.stop.stop_requested()) { result.outcome = "cancelled_before_start"; return finish(); }
        if (GetTickCount64() >= deadline) { result.outcome = "deadline_before_start"; return finish(); }
        if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                executable.parent_path().c_str(), &startup.StartupInfo, &process))
            throw Error("query_process_create", hex_code(GetLastError()));
        child.process = Handle(process.hProcess);
        child.thread = Handle(process.hThread);
        result.pid = process.dwProcessId;
        write = Handle(); // No parent writer survives to disguise child EOF.
        if (options.stop.stop_requested()) { result.outcome = "cancelled"; return finish(); }
        if (GetTickCount64() >= deadline) { result.outcome = "timeout"; return finish(); }
        if (ResumeThread(child.thread.get()) == static_cast<DWORD>(-1))
            throw Error("query_process_resume", hex_code(GetLastError()));
        std::array<char, 4096> buffer{};
        for (;;) {
            if (options.stop.stop_requested()) { result.outcome = "cancelled"; break; }
            const auto now = GetTickCount64();
            if (now >= deadline) { result.outcome = "timeout"; break; }
            DWORD available{};
            if (!PeekNamedPipe(read.get(), nullptr, 0, nullptr, &available, nullptr)) {
                const auto error = GetLastError();
                if (error != ERROR_BROKEN_PIPE) {
                    result.outcome = "pipe_read_failed"; result.native_error = error; break;
                }
                available = 0;
            }
            if (available) {
                if (available > options.max_output_bytes - result.output.size()) {
                    result.outcome = "output_limit"; break;
                }
                DWORD count{};
                const auto amount = std::min(available, static_cast<DWORD>(buffer.size()));
                if (!ReadFile(read.get(), buffer.data(), amount, &count, nullptr) || !count) {
                    result.outcome = "pipe_read_failed"; result.native_error = GetLastError(); break;
                }
                result.output.append(buffer.data(), count);
                continue;
            }
            const auto wait = WaitForSingleObject(child.process.get(),
                static_cast<DWORD>(std::min<ULONGLONG>(10, deadline - now)));
            if (wait == WAIT_FAILED) {
                result.outcome = "process_wait_failed"; result.native_error = GetLastError(); break;
            }
            if (wait == WAIT_OBJECT_0) {
                // Drain bytes already written at exit, but do not wait forever
                // for EOF if an unrelated caller inherited a duplicate handle.
                if (!PeekNamedPipe(read.get(), nullptr, 0, nullptr, &available, nullptr)) {
                    const auto error = GetLastError();
                    if (error != ERROR_BROKEN_PIPE) {
                        result.outcome = "pipe_read_failed"; result.native_error = error; break;
                    }
                    available = 0;
                }
                if (available) continue;
                if (options.stop.stop_requested()) { result.outcome = "cancelled"; break; }
                if (GetTickCount64() >= deadline) { result.outcome = "timeout"; break; }
                result.outcome = "completed";
                break;
            }
        }
    } catch (const Error& error) {
        result.outcome = error.code();
        result.native_detail = error.what();
    } catch (...) {
        result.outcome = "worker_boundary_failed";
    }
    return finish();
}

Json interpret_feature_query(const QueryResult& result) {
    if (!result.cleanup_confirmed) return failed("wmi_worker_cleanup_unconfirmed", result);
    if (result.outcome != "completed") return failed("wmi_worker_incomplete", result);
    if (!result.exit_code_known || result.exit_code != 0) return failed("wmi_worker_failed", result);
    try {
        if (result.output.size() > query_output_limit) return failed("wmi_worker_output_limit", result);
        const auto value = Json::parse(result.output, [](int depth, Json::parse_event_t, Json&) {
            if (depth > 8) throw Error("query_json_depth", "Feature JSON too deeply nested");
            return true;
        });
        if (!value.is_object() || !value.contains("status") || !value.at("status").is_string())
            return failed("wmi_worker_invalid_result", result);
        if (value.at("status") == "error") {
            const auto& error = value.at("error");
            if (!error.is_object() || !error.at("code").is_string() || !error.at("message").is_string() ||
                error.at("code").get_ref<const std::string&>().size() > 128 ||
                error.at("message").get_ref<const std::string&>().size() > 1024)
                return failed("wmi_worker_invalid_result", result);
            return {{"status", "error"}, {"error", {{"code", error.at("code")}, {"message", error.at("message")}}},
                    {"query_worker", query_metadata(result)}};
        }
        if (value.at("status") != "ok" || !value.at("records").is_array() || value.at("records").size() > 4)
            return failed("wmi_worker_invalid_result", result);
        const std::set<std::string> expected{"Containers-DisposableClientVM", "Containers",
            "Microsoft-Hyper-V-Hypervisor", "VirtualMachinePlatform"};
        std::set<std::string> seen;
        Json records = Json::array();
        for (const auto& row : value.at("records")) {
            if (!row.is_object() || !row.at("name").is_string() || !row.at("install_state").is_number_integer())
                return failed("wmi_worker_invalid_result", result);
            const auto name = row.at("name").get<std::string>();
            const auto state = row.at("install_state").get<int64_t>();
            if (!expected.contains(name) || !seen.insert(name).second || state < 1 || state > 4)
                return failed("wmi_worker_invalid_result", result);
            records.push_back({{"name", name}, {"install_state", state}});
        }
        std::sort(records.begin(), records.end(), [](const Json& a, const Json& b) { return a.at("name") < b.at("name"); });
        return {{"status", "ok"}, {"source", "Win32_OptionalFeature; InstallState 1 = Enabled"},
                {"records", records}, {"query_worker", query_metadata(result)}};
    } catch (...) {
        return failed("wmi_worker_invalid_result", result);
    }
}

Json inspect_features(std::stop_token stop, ULONGLONG deadline_tick, const QueryObserver& observer) {
    QueryOptions options;
    options.stop = stop;
    options.deadline_tick = deadline_tick;
    const auto result = run_query_worker(executable_directory() / L"dbictl.exe", feature_worker_argument, options);
    // Notify the owner before JSON interpretation or any subsequent inspector
    // section can fail. Do not catch observer exceptions or lose cleanup debt.
    if (observer) observer(result);
    return interpret_feature_query(result);
}
}
