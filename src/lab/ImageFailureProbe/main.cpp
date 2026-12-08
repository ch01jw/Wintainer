// Explicit, checkpointed L1-only failure acceptance. No production contract override.
#include "image/build_runner.hpp"
#include "image/automation_assets.hpp"
#include "runtime/workspace.hpp"
#include "runtime/workspace_image.hpp"
#include "runtime/instance_storage.hpp"
#include <objbase.h>
#include <algorithm>
#include <array>
#include <iostream>

namespace {
using namespace dbi;
void require(bool value, const char* why) { if (!value) throw Error("lab_refused", why); }
uint64_t ticks(FILETIME time) { return (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime; }
Json identity(HANDLE process, DWORD pid) {
    FILETIME creation{}, exit{}, kernel{}, user{};
    require(GetProcessTimes(process, &creation, &exit, &kernel, &user) != 0, "Process identity unavailable");
    std::wstring program(32768, L'\0'); DWORD length = static_cast<DWORD>(program.size());
    require(QueryFullProcessImageNameW(process, 0, program.data(), &length) != 0, "Process path unavailable");
    program.resize(length);
    return {{"pid", pid}, {"creation_time_100ns", ticks(creation)}, {"cpu_100ns", ticks(kernel) + ticks(user)},
        {"program", utf8(program)}};
}
void note(const fs::path& path, const Json& value) {
    auto pending = path; pending += L".pending";
    write_new_json(pending, value);
    require(MoveFileExW(pending.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH) != 0, "Evidence publication failed");
}
void guard(const fs::path& root) {
    wchar_t name[256]{}; DWORD length = 256, ubr{}, bytes = sizeof(ubr); wchar_t build[32]{}; DWORD size = sizeof(build);
    const auto version = LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion)";
    require(GetComputerNameW(name, &length) && _wcsicmp(name, L"DBI-LAB") == 0, "Only DBI-LAB is allowed");
    require(RegGetValueW(HKEY_LOCAL_MACHINE, version, L"CurrentBuildNumber", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY,
        nullptr, build, &size) == ERROR_SUCCESS && std::wstring(build) == L"29683" &&
        RegGetValueW(HKEY_LOCAL_MACHINE, version, L"UBR", RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY,
            nullptr, &ubr, &bytes) == ERROR_SUCCESS && ubr == 1000, "Only observed 29683.1000 build is allowed");
    require(runtime::current_user_sid() == "S-1-5-18", "Only explicit SYSTEM lab task is allowed");
    const auto absolute = fs::absolute(root).lexically_normal().native();
    const std::wstring prefix = LR"(C:\lab\tmp\p506-failures-)";
    require(root.is_absolute() && absolute.size() > prefix.size() && _wcsnicmp(absolute.c_str(), prefix.c_str(), prefix.size()) == 0,
        "Evidence must remain in this experiment's L1 temp directory");
    for (auto p = root; !p.empty(); p = p.parent_path()) {
        const auto attributes = GetFileAttributesW(p.c_str());
        require(attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_REPARSE_POINT), "Reparse evidence path refused");
        if (p == p.parent_path()) break;
    }
}
std::wstring final_path(HANDLE file) {
    std::wstring path(32768, L'\0');
    const auto size = GetFinalPathNameByHandleW(file, path.data(), static_cast<DWORD>(path.size()), FILE_NAME_NORMALIZED);
    require(size && size < path.size(), "Final file path unavailable"); path.resize(size);
    if (path.starts_with(LR"(\\?\)")) path.erase(0, 4);
    return path;
}
Json file_attributes(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION info{};
    require(GetFileInformationByHandle(file, &info) != 0, "File identity unavailable");
    return {{"volume", info.dwVolumeSerialNumber}, {"file_index", (static_cast<uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow},
        {"links", info.nNumberOfLinks}, {"attributes", info.dwFileAttributes}, {"path", utf8(final_path(file))}};
}
void fault_hive(const image::BuildOutcome& build, const fs::path& root, const fs::path& record_path) {
    const auto durable = image::from_json(read_json(record_path));
    require(durable.layer_id == build.layer_id && !durable.storage_id.empty(), "Actual layer/storage ownership is not durable");
    const auto expected_layer = fs::path(LR"(C:\ProgramData\Microsoft\Windows\Containers\Layers)") / wide(build.layer_id) / L"Files";
    require(_wcsicmp(expected_layer.c_str(), build.layer_path.c_str()) == 0, "Unexpected service-owned layer path");
    bool owned = false;
    for (const auto& resource : durable.owns)
        if (resource.kind == image::ResourceKind::Layer && resource.id == build.layer_id && resource.path == path_utf8(expected_layer)) owned = true;
    require(owned, "No exact layer ownership claim");
    const auto target = expected_layer / LR"(Windows\System32\config\SOFTWARE)";
    Handle file(CreateFileW(target.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    require(static_cast<bool>(file), "Owned SOFTWARE cannot be exclusively opened for writing");
    const auto info = file_attributes(file.get());
    require(_wcsicmp(wide(info.at("path").get<std::string>()).c_str(), target.c_str()) == 0 &&
        info.at("links") == 1 && !(info.at("attributes").get<DWORD>() & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)),
        "Owned hive is not an independent ordinary single-link file");
    Handle host(CreateFileW(LR"(C:\Windows\System32\config\SOFTWARE)", FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    require(static_cast<bool>(host), "Host SOFTWARE identity cannot be checked");
    const auto host_info = file_attributes(host.get());
    require(info.at("volume") != host_info.at("volume") || info.at("file_index") != host_info.at("file_index"),
        "Target is host SOFTWARE");
    LARGE_INTEGER length{};
    require(GetFileSizeEx(file.get(), &length) && length.QuadPart >= 4096 && length.QuadPart <= 128 * 1024 * 1024,
        "Unexpected owned hive size");
    std::string original(static_cast<size_t>(length.QuadPart), '\0'); DWORD read{};
    require(ReadFile(file.get(), original.data(), static_cast<DWORD>(original.size()), &read, nullptr) && read == original.size(),
        "Owned hive backup read failed");
    require(original.substr(0, 4) == "regf", "Target is not the expected registry hive");
    const auto backup_path = root / L"SOFTWARE.original.bin";
    Handle backup(CreateFileW(backup_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD written{};
    require(backup && WriteFile(backup.get(), original.data(), read, &written, nullptr) && written == read && FlushFileBuffers(backup.get()),
        "Owned hive backup was not durable");
    note(root / L"fault-intent.json", {{"at", utc_now()}, {"layer_id", build.layer_id}, {"storage_id", durable.storage_id},
        {"target", info}, {"host_identity", host_info}, {"original_sha256", sha256(original)},
        {"backup", path_utf8(backup_path)}, {"operation", "same verified handle; replace four-byte regf signature with FAIL"}});
    LARGE_INTEGER zero{};
    require(SetFilePointerEx(file.get(), zero, nullptr, FILE_BEGIN) && WriteFile(file.get(), "FAIL", 4, &written, nullptr) &&
        written == 4 && FlushFileBuffers(file.get()), "Owned hive fault write failed");
    require(SetFilePointerEx(file.get(), zero, nullptr, FILE_BEGIN), "Owned hive verification seek failed");
    LARGE_INTEGER after_length{};
    require(GetFileSizeEx(file.get(), &after_length) && after_length.QuadPart == length.QuadPart, "Owned hive length changed");
    std::string actual(original.size(), '\0');
    require(ReadFile(file.get(), actual.data(), static_cast<DWORD>(actual.size()), &read, nullptr) && read == actual.size() &&
        actual.substr(0, 4) == "FAIL" && actual.compare(4, std::string::npos, original, 4, std::string::npos) == 0,
        "Owned hive change exceeded exactly four header bytes");
    note(root / L"fault-applied.json", {{"at", utc_now()}, {"target", file_attributes(file.get())}, {"verified_header", "FAIL"},
        {"length", actual.size()}, {"original_sha256", sha256(original)}, {"modified_sha256", sha256(actual)}, {"remaining_bytes_equal", true}});
}
void fault_metadata(const fs::path& path, const fs::path& root) {
    require(path.parent_path() == root / L"work" && path.extension() == L".json", "Only generated private metadata is allowed");
    Handle file(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    require(static_cast<bool>(file), "Private metadata cannot be opened");
    const auto info = file_attributes(file.get());
    require(_wcsicmp(wide(info.at("path").get<std::string>()).c_str(), path.c_str()) == 0 && info.at("links") == 1 &&
        !(info.at("attributes").get<DWORD>() & FILE_ATTRIBUTE_REPARSE_POINT), "Unexpected private metadata identity");
    LARGE_INTEGER length{};
    require(GetFileSizeEx(file.get(), &length) && length.QuadPart > 0 && length.QuadPart < 65536 && !(length.QuadPart % 2),
        "Unexpected UTF16 metadata size");
    std::wstring original(static_cast<size_t>(length.QuadPart / 2), L'\0'); DWORD count{};
    require(ReadFile(file.get(), original.data(), static_cast<DWORD>(length.QuadPart), &count, nullptr) && count == length.QuadPart,
        "Metadata read failed");
    const auto document = image::LayerJson::parse(utf8(original));
    auto changed = document;
    auto& descriptors = changed.at("WcifsConfiguration").at("LayerDescriptors");
    require(descriptors.size() == 1 && descriptors[0].at("LayerId").get<std::string>() == image::kRecipeWcifsLayerId,
        "Expected unchanged recipe WCIFS descriptor");
    const auto absent = workspace::new_id();
    descriptors[0]["LayerId"] = absent;
    const auto replacement = wide(changed.dump());
    auto restored = changed;
    restored["WcifsConfiguration"]["LayerDescriptors"][0]["LayerId"] = std::string(image::kRecipeWcifsLayerId);
    require(wide(restored.dump()) == original, "Metadata fault changed encoding/order beyond the single descriptor GUID");
    const auto original_bytes = std::string_view(reinterpret_cast<const char*>(original.data()), static_cast<size_t>(length.QuadPart));
    Handle backup(CreateFileW((root / L"metadata.original.bin").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD backup_written{};
    require(backup && WriteFile(backup.get(), original_bytes.data(), static_cast<DWORD>(original_bytes.size()), &backup_written, nullptr) &&
        backup_written == original_bytes.size() && FlushFileBuffers(backup.get()), "Metadata original backup was not durable");
    note(root / L"metadata-fault-intent.json", {{"at", utc_now()}, {"file", info}, {"before", document}, {"after", changed},
        {"original_sha256", sha256(original_bytes)}, {"single_field_roundtrip_exact", true},
        {"fresh_missing_descriptor", absent}, {"scope", "Private generated metadata only, after valid plan and before actual CreateLayer"}});
    LARGE_INTEGER zero{}; DWORD written{};
    const auto bytes = static_cast<DWORD>(replacement.size() * sizeof(wchar_t));
    require(SetFilePointerEx(file.get(), zero, nullptr, FILE_BEGIN) && WriteFile(file.get(), replacement.data(), bytes, &written, nullptr) &&
        written == bytes && SetEndOfFile(file.get()) && FlushFileBuffers(file.get()), "Metadata fault write failed");
    require(SetFilePointerEx(file.get(), zero, nullptr, FILE_BEGIN), "Metadata verification seek failed");
    std::wstring actual(replacement.size(), L'\0');
    require(ReadFile(file.get(), actual.data(), bytes, &count, nullptr) && count == bytes && actual == replacement, "Metadata fault reread mismatch");
    note(root / L"metadata-fault-applied.json", {{"at", utc_now()}, {"verified", true}, {"before_sha256_utf8", sha256(utf8(original))},
        {"after_sha256_utf8", sha256(utf8(actual))}, {"after_sha256", sha256(std::string_view(reinterpret_cast<const char*>(actual.data()), bytes))},
        {"after", Json::parse(utf8(actual))}});
}
image::BuildRequest request(const fs::path& root) {
    image::BuildRequest build;
    build.host_build = "29683.1000"; build.host_edition = "Professional";
    build.recipe = image::read_recipe(image::recipe_at(fs::path(LR"(C:\Windows\WinSxS)") /
        L"amd64_microsoft-windows-professional-config_31bf3856ad364e35_10.0.29683.1000_none_658830872fef46aa", build.host_edition));
    build.servicing_stack = fs::path(LR"(C:\Windows\WinSxS)") /
        L"amd64_microsoft-windows-servicingstack_31bf3856ad364e35_10.0.29683.1000_none_744b1c49802c0a56";
    build.layer_id = workspace::new_id(); build.work_directory = root / L"work";
    // The accepted v21 builder was SYSTEM, but its package worker actually used
    // a borrowed TrustedInstaller token (result.json: as_token=true). Preserve it.
    build.worker_as_trustedinstaller = true;
    build.automation = true; build.automation_viewer_listener = true;
    build.automation_expected_inputs = image::automation_inputs(LR"(C:\Windows)", executable_directory(), true);
    return build;
}
int build_case(const fs::path& root, const std::string& mode) {
    require(!fs::exists(root / L"work"), "A build attempt cannot reuse earlier work");
    fs::create_directory(root / L"work");
    const auto build = request(root); const auto plan = image::plan_build(build);
    require(plan.can_execute, "Actual build plan refused");
    const auto record_path = build.work_directory / (wide(build.layer_id) + L".imagerecord.json");
    note(root / L"build-intent.json", {{"at", utc_now()}, {"mode", mode}, {"process", identity(GetCurrentProcess(), GetCurrentProcessId())},
        {"record", path_utf8(record_path)}, {"planned_id", build.layer_id}, {"plan", image::to_json(plan)}});
    if (mode == "record-exists") write_new_json(record_path, {{"fixture", "must remain unchanged"}});
    if (mode == "journal-denied") fs::create_directory(build.work_directory / L"operations.jsonl");
    const auto result = image::execute_build(build, plan, true, record_path,
        [&](const image::BuildOutcome& owned) {
            if (mode == "hive-fault") fault_hive(owned, root, record_path);
            if (mode == "wcifs-fault") {
                std::error_code error; size_t count{}; Json sample = Json::array();
                for (fs::directory_iterator it(owned.layer_path / LR"(Windows\WinSxS)", error), end;
                    !error && it != end; it.increment(error)) {
                    ++count;
                    if (sample.size() < 10) sample.push_back(path_utf8(it->path().filename()));
                }
                note(root / L"view-observation.json", {{"at", utc_now()}, {"layer_id", owned.layer_id},
                    {"entries", count}, {"sample", sample}, {"query_error", error.value()}});
            }
        },
        [&](const fs::path& metadata) { if (mode == "wcifs-fault") fault_metadata(metadata, root); });
    note(root / L"build-result.json", {{"at", utc_now()}, {"failed_step", result.failed_step}, {"record", image::to_json(result.record)},
        {"persisted", result.persisted}, {"platform_ready", result.platform_ready}});
    return result.platform_ready ? 0 : 2;
}
struct Child {
    Handle job, process, thread, recorded_worker; DWORD pid{}; fs::path root; bool cleanup_saved{};
    Child(const fs::path& directory, const std::string& mode) : root(directory) {
        job = Handle(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        require(job && SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)),
            "Owned builder job unavailable");
        SIZE_T length{}; InitializeProcThreadAttributeList(nullptr, 1, 0, &length);
        require(length != 0, "Builder attribute size unavailable");
        std::vector<unsigned char> bytes(length);
        auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(bytes.data());
        require(InitializeProcThreadAttributeList(list, 1, 0, &length) != 0, "Builder attributes unavailable");
        struct Attributes { LPPROC_THREAD_ATTRIBUTE_LIST list; ~Attributes() { DeleteProcThreadAttributeList(list); } } attributes{list};
        HANDLE handle = job.get();
        require(UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &handle, sizeof(handle), nullptr, nullptr) != 0,
            "Builder atomic containment unavailable");
        const auto program = executable_directory() / L"ImageFailureProbe.exe";
        auto command = L"\"" + program.native() + L"\" --build \"" + root.native() + L"\" " + wide(mode) + L" --confirm-l1";
        STARTUPINFOEXW startup{}; startup.StartupInfo.cb = sizeof(startup); startup.lpAttributeList = list;
        PROCESS_INFORMATION info{};
        require(CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
            nullptr, nullptr, &startup.StartupInfo, &info) != 0, "Owned builder launch failed");
        process = Handle(info.hProcess); thread = Handle(info.hThread); pid = info.dwProcessId;
    }
    void keep_worker(HANDLE worker) {
        HANDLE copy{};
        require(DuplicateHandle(GetCurrentProcess(), worker, GetCurrentProcess(), &copy, 0, FALSE, DUPLICATE_SAME_ACCESS) != 0,
            "Worker cleanup handle could not be retained"); recorded_worker = Handle(copy);
    }
    Json finish() {
        Json report{{"at", utc_now()}, {"builder_pid", pid}, {"cleanup_confirmed", false}};
        std::vector<Handle> children;
        const DWORD worker_pid = recorded_worker ? GetProcessId(recorded_worker.get()) : 0;
        std::vector<ULONG_PTR> buffer(4098);
        auto* list = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(buffer.data());
        bool coverage = QueryInformationJobObject(job.get(), JobObjectBasicProcessIdList, list,
            static_cast<DWORD>(buffer.size() * sizeof(ULONG_PTR)), nullptr) != 0;
        if (coverage) for (DWORD i = 0; i < list->NumberOfProcessIdsInList; ++i) {
            const auto child_pid = static_cast<DWORD>(list->ProcessIdList[i]);
            if (child_pid == pid || child_pid == worker_pid) continue;
            Handle child(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, child_pid));
            BOOL member{};
            if (!child || !IsProcessInJob(child.get(), job.get(), &member) || !member) { coverage = false; continue; }
            children.push_back(std::move(child));
        }
        const bool terminated = TerminateJobObject(job.get(), ERROR_PROCESS_ABORTED) != 0;
        report["terminate_requested"] = terminated;
        if (!terminated) report["terminate_error"] = GetLastError();
        const auto deadline = GetTickCount64() + 10000;
        const auto wait = [&](HANDLE target) {
            const auto now = GetTickCount64();
            return WaitForSingleObject(target, now < deadline ? static_cast<DWORD>(deadline - now) : 0) == WAIT_OBJECT_0;
        };
        const bool builder_done = wait(process.get());
        const bool worker_done = !recorded_worker || wait(recorded_worker.get());
        bool children_done = true;
        for (const auto& child : children) children_done = wait(child.get()) && children_done;
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
        const bool queried = QueryInformationJobObject(job.get(), JobObjectBasicAccountingInformation, &accounting, sizeof(accounting), nullptr) != 0;
        const size_t known = 1 + (recorded_worker ? 1 : 0) + children.size();
        report["builder_terminated"] = builder_done; report["recorded_worker_terminated"] = worker_done;
        report["held_processes"] = known; report["job_total_processes"] = queried ? Json(accounting.TotalProcesses) : Json(nullptr);
        report["job_active_processes"] = queried ? Json(accounting.ActiveProcesses) : Json(nullptr);
        report["cleanup_confirmed"] = terminated && coverage && builder_done && worker_done && children_done && queried &&
            !accounting.ActiveProcesses && accounting.TotalProcesses == known;
        note(root / L"driver-cleanup.json", report); cleanup_saved = true;
        return report;
    }
    ~Child() {
        if (!cleanup_saved) {
            try { (void)finish(); } catch (...) {
                if (job) TerminateJobObject(job.get(), ERROR_PROCESS_ABORTED);
                // No record can be called cleanup-confirmed when reporting itself failed.
            }
        }
    }
};
int run_case(const fs::path& root, const std::string& mode) {
    require(!fs::exists(root), "A trial must use a fresh directory"); fs::create_directories(root);
    note(root / L"driver.json", {{"at", utc_now()}, {"mode", mode}, {"process", identity(GetCurrentProcess(), GetCurrentProcessId())}});
    Child child(root, mode);
    note(root / L"builder-identity.json", identity(child.process.get(), child.pid));
    const bool kill = mode == "worker-kill" || mode == "builder-kill";
    const auto deadline = GetTickCount64() + 240000;
    Handle worker; Json observation;
    fs::path record_path;
    while (WaitForSingleObject(child.process.get(), 50) == WAIT_TIMEOUT) {
        require(GetTickCount64() < deadline, "Builder exceeded experiment deadline");
        if (!kill || worker || !fs::exists(root / L"build-intent.json")) continue;
        record_path = wide(read_json(root / L"build-intent.json").at("record").get<std::string>());
        if (!fs::exists(record_path)) continue;
        const auto record = image::from_json(read_json(record_path));
        for (const auto& entry : record.log) {
            if (entry.step != "install_packages" || !entry.detail.contains("worker")) continue;
            const auto observed = entry.detail.at("worker");
            if (!observed.value("resumed", false)) continue;
            require(observed.value("as_token", false) && entry.detail.at("identity").value("ok", false) &&
                !entry.detail.at("identity").contains("fell_back_to"), "Actual TI worker is required before fault injection");
            const auto pid = observed.at("pid").get<DWORD>();
            Handle bound(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, pid));
            require(static_cast<bool>(bound), "Recorded worker cannot be bound");
            const auto before = identity(bound.get(), pid);
            require(before.at("creation_time_100ns") == observed.at("creation_time_100ns") && before.at("program") == observed.at("program") &&
                observed.at("parent_pid") == child.pid && observed.at("arguments").get<std::string>().find(record.layer_id) != std::string::npos,
                "Recorded worker identity/parent/layer mismatch");
            require(WaitForSingleObject(bound.get(), 500) == WAIT_TIMEOUT, "Worker finished before fault boundary");
            const auto running = identity(bound.get(), pid);
            require(running.at("cpu_100ns").get<uint64_t>() > 0, "Worker execution was not observed");
            observation = {{"at", utc_now()}, {"recorded", observed}, {"before", before}, {"running", running},
                {"layer_id", record.layer_id}, {"storage_id", record.storage_id}, {"record_sha256_before", file_identity(record_path).at("sha256")}};
            note(root / L"termination-intent.json", observation);
            worker = std::move(bound);
            child.keep_worker(worker.get());
            const auto target = mode == "worker-kill" ? worker.get() : child.process.get();
            require(TerminateProcess(target, 0xE0506001) != 0, "Exact owned process termination failed");
            note(root / L"termination-request.json", {{"at", utc_now()}, {"target", mode}, {"exit_code", "0xE0506001"}});
            break;
        }
    }
    DWORD code{}; require(GetExitCodeProcess(child.process.get(), &code) != 0, "Builder exit unavailable");
    if (kill) require(worker && WaitForSingleObject(worker.get(), 10000) == WAIT_OBJECT_0, "Owned worker termination not confirmed");
    if (record_path.empty()) record_path = wide(read_json(root / L"build-intent.json").at("record").get<std::string>());
    const auto record_hash = file_identity(record_path).at("sha256");
    Json cache;
    try { (void)workspace::read_image_cache(root / L"work", std::string(64, '0')); cache = {{"refused", false}}; }
    catch (const Error& error) { cache = {{"refused", true}, {"code", error.code()}}; }
    require(cache.value("refused", false) && cache.value("code", "") == "image_needs_reconcile" &&
        file_identity(record_path).at("sha256") == record_hash && !fs::exists(root / L"work" / L"ready.json"),
        "Failed cache retry did not preserve/refuse the original image");
    DWORD worker_exit{};
    if (worker) require(GetExitCodeProcess(worker.get(), &worker_exit) != 0, "Terminated worker result unavailable");
    const auto cleanup = child.finish();
    note(root / L"result.json", {{"at", utc_now()}, {"mode", mode}, {"builder_exit", hex_code(code)},
        {"worker_terminated", worker ? Json(true) : Json(nullptr)}, {"worker_exit", worker ? Json(hex_code(worker_exit)) : Json(nullptr)},
        {"record", read_json(record_path)}, {"record_sha256", record_hash}, {"cache_retry", cache},
        {"driver_cleanup", cleanup},
        {"note", "Scenario acceptance and resource preservation require independent comparison; no layer deletion attempted"}});
    return 0;
}
}
int wmain(int argc, wchar_t** argv) {
    fs::path evidence;
    try {
        require(argc == 5 && std::wstring_view(argv[4]) == L"--confirm-l1", "Explicit four-argument L1 confirmation required");
        const fs::path root = argv[2]; guard(root);
        evidence = root;
        const auto mode = utf8(argv[3]);
        require(mode == "hive-fault" || mode == "wcifs-fault" || mode == "worker-kill" || mode == "builder-kill" || mode == "record-exists" || mode == "journal-denied",
            "Unknown failure case");
        const auto hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED); require(SUCCEEDED(hr), "COM unavailable");
        struct Com { ~Com() { CoUninitialize(); } } com;
        if (std::wstring_view(argv[1]) == L"--build") return build_case(root, mode);
        require(std::wstring_view(argv[1]) == L"--run", "Unknown action");
        return run_case(root, mode);
    } catch (const std::exception& error) {
        if (!evidence.empty() && fs::is_directory(evidence)) {
            try { note(evidence / (L"exception-" + std::to_wstring(GetCurrentProcessId()) + L".json"),
                {{"at", utc_now()}, {"message", error.what()}}); } catch (...) {}
        }
        std::cerr << error.what() << '\n'; return 3;
    }
}
