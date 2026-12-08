#include "WorkspaceSession/owned_worker.hpp"
#include "WorkspaceSession/viewer_lifetime.hpp"
#include <iostream>
#include <thread>

using namespace dbi::guest::workspace;
struct CreationNotice { DWORD* pid; HANDLE ready; };
void wait_after_creation(DWORD pid, void* raw) {
    const auto& notice = *static_cast<CreationNotice*>(raw);
    *notice.pid = pid;
    MemoryBarrier();
    SetEvent(notice.ready);
    Sleep(INFINITE);  // parent-death fixture: killed before ResumeThread
}
int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && wcscmp(argv[1], L"--stall") == 0) { Sleep(INFINITE); return 1; }
    if (argc == 2 && wcscmp(argv[1], L"--exit37") == 0) return 37;
    if (argc == 3 && wcscmp(argv[1], L"--signal") == 0) {
        Handle event(OpenEventW(EVENT_MODIFY_STATE, FALSE, argv[2]));
        if (!event || !SetEvent(event.get())) return 2;
        return 37;
    }
    if (argc == 3 && wcscmp(argv[1], L"--parent-death") == 0) {
        Handle mapping(OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, argv[2]));
        Handle ready(OpenEventW(EVENT_MODIFY_STATE, FALSE, (std::wstring(argv[2]) + L"-ready").c_str()));
        if (!mapping || !ready) return 2;
        auto* pid = static_cast<DWORD*>(MapViewOfFile(mapping.get(), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(DWORD)));
        if (!pid) return 2;
        Handle cancel(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        wchar_t self[32768]{};
        const auto count = GetModuleFileNameW(nullptr, self, 32768);
        if (!cancel || !count || count >= 32768) return 2;
        CreationNotice notice{pid, ready.get()};
        owned_worker::Hooks hooks{wait_after_creation, nullptr, &notice};
        (void)owned_worker::run(std::wstring(self, count), L"--stall", cancel.get(), 10000, &hooks);
        UnmapViewOfFile(pid);
        return 3;
    }
    try {
        unsigned checks{};
        const auto check = [&](bool condition, const char* name) {
            if (!condition) throw std::runtime_error(name);
            ++checks;
        };
        {
            struct Registry {
                bool ready = true;
                DWORD error{};
                HANDLE entered{}, proceed{};
            } registry;
            const auto revoke = [](void* value) -> DWORD {
                auto& state = *static_cast<Registry*>(value);
                if (state.entered) {
                    SetEvent(state.entered);
                    if (WaitForSingleObject(state.proceed, 5000) != WAIT_OBJECT_0) return ERROR_TIMEOUT;
                }
                if (!state.error) state.ready = false;
                return state.error;
            };
            Handle stopped(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            viewer::Lifetime lifetime;
            check(!lifetime.begin(stopped.get(), revoke, &registry) && !registry.ready,
                  "service start invalidates a preceding generation Ready");
            check(!lifetime.commit_ready([&]() -> DWORD { registry.ready = true; return ERROR_SUCCESS; }),
                  "only the current running generation commits readiness");
            registry.error = ERROR_ACCESS_DENIED;
            Handle entered(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            Handle proceed(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            Handle finished(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            registry.entered = entered.get(); registry.proceed = proceed.get();
            DWORD stop_error{}, finish_error{};
            std::thread handler([&] { stop_error = lifetime.request_stop(); });
            const auto entered_wait = WaitForSingleObject(entered.get(), 3000);
            const auto stopping = viewer::stop_error(stopped.get());
            std::thread finalizer([&] { finish_error = lifetime.finish(); SetEvent(finished.get()); });
            const auto early_finish = WaitForSingleObject(finished.get(), 50);
            SetEvent(proceed.get());
            handler.join(); finalizer.join();
            check(entered_wait == WAIT_OBJECT_0 && stopping == ERROR_CANCELLED && early_finish == WAIT_TIMEOUT &&
                  stop_error == ERROR_ACCESS_DENIED && finish_error == ERROR_ACCESS_DENIED && registry.ready,
                  "finalization waits for delayed STOP deletion and preserves its error");
            check(lifetime.commit_ready([]() -> DWORD { return ERROR_SUCCESS; }) == ERROR_NOT_READY &&
                  lifetime.request_stop() == ERROR_ACCESS_DENIED,
                  "retired event cannot be reused by late control callbacks or Ready commits");
            registry.entered = nullptr; registry.proceed = nullptr;
            Handle restarted(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            viewer::Lifetime next_generation;
            check(next_generation.begin(restarted.get(), revoke, &registry) == ERROR_ACCESS_DENIED &&
                  viewer::stop_error(restarted.get()) == ERROR_CANCELLED &&
                  next_generation.commit_ready([]() -> DWORD { return ERROR_SUCCESS; }) == ERROR_ACCESS_DENIED,
                  "failed revocation followed by same-boot restart still blocks readiness");
            check(next_generation.finish() == ERROR_ACCESS_DENIED, "startup revocation error survives retirement");
            registry.error = ERROR_SUCCESS;
            Handle publication_stop(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            viewer::Lifetime publication;
            check(!publication.begin(publication_stop.get(), revoke, &registry), "publication fixture begins clear");
            const auto publication_error = publication.commit_ready([&]() -> DWORD {
                registry.ready = true; return ERROR_SUCCESS;
            }, []() -> DWORD { return ERROR_DISK_FULL; });
            check(publication_error == ERROR_DISK_FULL && !registry.ready &&
                  viewer::stop_error(publication_stop.get()) == ERROR_CANCELLED,
                  "failed MonitorResult publication revokes Ready and signals stop");
            registry.error = ERROR_ACCESS_DENIED;
            check(publication.finish() == ERROR_DISK_FULL,
                  "the original state publication error survives later revocation errors");
        }
        Handle cancel(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!cancel) throw std::runtime_error("cancel event");
        wchar_t path[32768]{};
        const auto size = GetModuleFileNameW(nullptr, path, 32768);
        if (!size || size >= 32768) throw std::runtime_error("fixture path");
        const std::wstring self(path, size);
        auto result = owned_worker::run(self, L"--exit37", cancel.get(), 5000);
        check(!result.error && !result.cleanup_error && result.pid && result.exit_code == 37,
              "child exit and job cleanup are independent of an exit code of zero");
        auto started = GetTickCount64();
        result = owned_worker::run(self, L"--stall", cancel.get(), 100);
        check(result.error == ERROR_TIMEOUT && !result.cleanup_error && result.pid && GetTickCount64() - started < 12000,
              "blocked child times out and its owned job is confirmed empty");
        SetEvent(cancel.get());
        result = owned_worker::run(self, L"--stall", cancel.get(), 100);
        check(result.error == ERROR_CANCELLED && !result.pid && !result.cleanup_error,
              "pre-existing cancellation starts no child");
        ResetEvent(cancel.get());
        std::thread cancellation([&] { Sleep(100); SetEvent(cancel.get()); });
        result = owned_worker::run(self, L"--stall", cancel.get(), 5000);
        cancellation.join();
        check(result.error == ERROR_CANCELLED && !result.cleanup_error,
              "in-flight cancellation cleans up the retained job");
        ResetEvent(cancel.get());
        result = owned_worker::run(self + L".missing", L"", cancel.get(), 100);
        check(result.error != ERROR_SUCCESS && !result.pid && !result.cleanup_error,
              "launch failure is visible without a child to clean up");
        owned_worker::Hooks cleanup_cancel;
        cleanup_cancel.before_cleanup = [](void* event) { SetEvent(static_cast<HANDLE>(event)); };
        cleanup_cancel.context = cancel.get();
        result = owned_worker::run(self, L"--exit37", cancel.get(), 5000, &cleanup_cancel);
        check(result.error == ERROR_CANCELLED && !result.cleanup_error && result.exit_code == 37,
              "cancellation between child exit and job cleanup never returns success");
        ResetEvent(cancel.get());
        const auto name = L"Local\\DbiOwnedWorkerTest-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
        Handle executed(CreateEventW(nullptr, TRUE, FALSE, (name + L"-executed").c_str()));
        if (!executed) throw std::runtime_error("execution marker");
        owned_worker::Hooks cancel_created;
        cancel_created.created = [](DWORD, void* event) { SetEvent(static_cast<HANDLE>(event)); };
        cancel_created.context = cancel.get();
        result = owned_worker::run(self, L"--signal " + name + L"-executed", cancel.get(), 5000, &cancel_created);
        check(result.error == ERROR_CANCELLED && !result.cleanup_error && result.pid &&
              WaitForSingleObject(executed.get(), 0) == WAIT_TIMEOUT, "cancellation during creation prevents child execution");
        ResetEvent(cancel.get());
        owned_worker::Hooks late_created;
        late_created.created = [](DWORD, void*) { Sleep(100); };
        result = owned_worker::run(self, L"--signal " + name + L"-executed", cancel.get(), 50, &late_created);
        check(result.error == ERROR_TIMEOUT && !result.cleanup_error && result.pid &&
              WaitForSingleObject(executed.get(), 0) == WAIT_TIMEOUT, "creation uses the same deadline and late children never execute");
        Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(DWORD), name.c_str()));
        Handle ready(CreateEventW(nullptr, TRUE, FALSE, (name + L"-ready").c_str()));
        if (!mapping || !ready) throw std::runtime_error("parent-death fixture objects");
        auto* shared_pid = static_cast<DWORD*>(MapViewOfFile(mapping.get(), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(DWORD)));
        if (!shared_pid) throw std::runtime_error("shared PID mapping");
        struct View { void* value; ~View() { UnmapViewOfFile(value); } } view{shared_pid};
        *shared_pid = 0;
        auto command = L"\"" + self + L"\" --parent-death " + name;
        STARTUPINFOW startup{}; startup.cb = sizeof(startup);
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(self.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                            nullptr, nullptr, &startup, &info)) throw std::runtime_error("parent fixture launch");
        Handle parent(info.hProcess), parent_thread(info.hThread);
        const auto notified = WaitForSingleObject(ready.get(), 5000);
        MemoryBarrier();
        Handle suspended(*shared_pid ? OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, *shared_pid) : nullptr);
        const auto killed = TerminateProcess(parent.get(), 73);
        const auto parent_gone = WaitForSingleObject(parent.get(), 5000);
        const auto child_gone = suspended ? WaitForSingleObject(suspended.get(), 5000) : WAIT_FAILED;
        if (suspended && child_gone != WAIT_OBJECT_0) { TerminateProcess(suspended.get(), 74); WaitForSingleObject(suspended.get(), 5000); }
        check(notified == WAIT_OBJECT_0 && killed && parent_gone == WAIT_OBJECT_0 && child_gone == WAIT_OBJECT_0,
              "parent death before ResumeThread removes the atomically contained suspended child");
        std::cout << checks << " owned worker process checks passed; no VM, registry mutation or COM activation\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\n"; return 1; }
}
