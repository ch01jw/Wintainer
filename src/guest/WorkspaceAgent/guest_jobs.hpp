#pragma once
// Work the host starts in this VM and reads back later (2026-12-03):
//   exec_start  a program whose output and exit code the caller wants (the launcher's exec). Its stdout and stderr
//               are pipes this agent reads; stdin is NUL; a console program gets no window (CREATE_NO_WINDOW).
//               The older `run` (run_start.hpp) stays what it was: a start on the VM's desktop, nothing read back.
//   copy_start  a copy between a folder the host shared with this workspace (workspace share) and a place in the
//               VM (the launcher's cp). The host names the share by its id and one name in it; the share's path
//               is built here, so a request cannot point that end anywhere else.
//   job_status  the state of one job and the next part of a program's output.
//   job_kill    ends a program (everything in its job object when it could be put in one, also what it left
//               behind after it ended itself, whether or not that still holds the program's pipes) or cancels a
//               copy. A kill of a program that is still being started is remembered and done as soon as the
//               program exists.
//   job_release the caller will not read this job any more (a window program it only started): its record goes,
//               its output is no longer kept, and the program runs on - as long as this agent does: the agent and
//               everything it started are in one job object of WorkspaceSession, which ends them together when it
//               stops or replaces the agent (the next agent then knows none of these jobs: job_not_found).
// A start may carry a token the caller chose: a second start with the same token answers with the job the first
// one made, so a caller that got no reply can ask again without starting the work twice.
// A copy replaces a file that is already there (docker cp does), never follows or makes a link, and refuses a
// destination inside its own source.
// The agent serves one request at a time and the host's whole control call has 7 s (runtime/workspace_control.cpp),
// so nothing here waits for the work itself: a job runs on threads of its own and the caller asks again. A status
// request may wait a little (wait_ms, at most kMaxWaitMs) for something new, so a caller that polls is not told
// "nothing yet" several times a second.
// Output is kept from the oldest byte the caller has not acknowledged (the offset of its next status request), at
// most kStreamKeep per stream: a program that writes faster than it is read loses its oldest unread bytes, and the
// status says how many (dropped). The program itself never blocks on a caller that went away.
// Records: the last kMaxJobs jobs. A new job takes the place of a finished one - first one whose end the caller
// has read, then one whose output is all read or closed, then any finished one (what it left running keeps its
// pipes, but nothing of it is kept any more); when all of them still run, the start is refused (jobs_full).
// Job ids begin at a number drawn when the agent starts, so the id of a job of an earlier agent process does not
// name a job of this one.
#include <Windows.h>

#include <nlohmann/json.hpp>

#include "common/workspace_bootstrap.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace dbi::guest::workspace::jobs {

using Json = nlohmann::json;

inline constexpr std::size_t kMaxJobs = 32;
inline constexpr std::size_t kStreamKeep = 4u * 1024 * 1024;  // unread output kept per stream
inline constexpr std::size_t kMaxChunk = 192u * 1024;         // bytes of one stream in one status reply
inline constexpr DWORD kMaxWaitMs = 1500;
inline constexpr int kMaxDepth = 64;                          // folders below the copied one
inline constexpr std::size_t kMaxLine = 8192;                 // UTF-8 bytes of a command line
inline constexpr std::size_t kMaxPath = 1024;                 // UTF-8 bytes of a path in a request

inline std::string base64(std::string_view bytes) {
    static constexpr char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    std::size_t i = 0;
    const auto byte = [&](std::size_t at) { return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at])); };
    for (; i + 2 < bytes.size(); i += 3) {
        const std::uint32_t n = (byte(i) << 16) | (byte(i + 1) << 8) | byte(i + 2);
        out += table[(n >> 18) & 63];
        out += table[(n >> 12) & 63];
        out += table[(n >> 6) & 63];
        out += table[n & 63];
    }
    if (i < bytes.size()) {
        std::uint32_t n = byte(i) << 16;
        if (i + 1 < bytes.size()) n |= byte(i + 1) << 8;
        out += table[(n >> 18) & 63];
        out += table[(n >> 12) & 63];
        out += i + 1 < bytes.size() ? table[(n >> 6) & 63] : '=';
        out += '=';
    }
    return out;
}

// One output stream of a program: the bytes from offset `base` on.
struct Stream {
    std::string data;
    std::uint64_t base{};     // the offset of data[0] in everything the program wrote
    std::uint64_t total{};    // bytes the program wrote so far
    std::uint64_t dropped{};  // bytes dropped unread
    bool closed{};            // the pipe reached its end (every holder of its write end closed it)

    void append(const char* bytes, std::size_t count) {
        data.append(bytes, count);
        total += count;
        if (data.size() > kStreamKeep) {
            const std::size_t cut = data.size() - kStreamKeep;
            data.erase(0, cut);
            base += cut;
            dropped += cut;
        }
    }
    // Everything before `offset` is acknowledged and freed; returns where the returned bytes begin (later than
    // `offset` when bytes in between were dropped) and at most `limit` bytes from there.
    // An offset past what was written acknowledges nothing (the caller refuses it before it gets here).
    std::pair<std::uint64_t, std::string> read(std::uint64_t offset, std::size_t limit) {
        if (offset > base && offset <= total) {
            data.erase(0, static_cast<std::size_t>(offset - base));
            base = offset;
        }
        return {base, data.substr(0, limit)};
    }
};

// A handle this code closes; release() hands it on.
class Owned {
    HANDLE value_{};
public:
    explicit Owned(HANDLE value = nullptr) : value_(value) {}
    Owned(const Owned&) = delete;
    Owned& operator=(const Owned&) = delete;
    ~Owned() { reset(); }
    HANDLE get() const { return value_; }
    explicit operator bool() const { return value_ && value_ != INVALID_HANDLE_VALUE; }
    HANDLE release() { return std::exchange(value_, nullptr); }
    void reset(HANDLE value = nullptr) {
        if (value_ && value_ != INVALID_HANDLE_VALUE) CloseHandle(value_);
        value_ = value;
    }
};

enum class State { starting, running, exited, done, failed, cancelled };
inline const char* name(State state) {
    switch (state) {
    case State::starting: return "starting";
    case State::running: return "running";
    case State::exited: return "exited";
    case State::done: return "done";
    case State::failed: return "failed";
    default: return "cancelled";
    }
}
inline bool finished(State state) { return state != State::starting && state != State::running; }

struct Job {
    std::uint64_t id{};
    bool copy{};                      // a copy, else a program
    ULONGLONG started_ms{};
    std::mutex mutex;                 // everything below, the atomics aside
    std::condition_variable changed;
    State state{State::starting};
    ULONGLONG finished_ms{};
    DWORD win32{};                    // why it failed
    // A program.
    DWORD pid{};
    DWORD exit_code{};
    bool gui{};                       // its image is a window program (PE subsystem)
    bool subsystem_known{};
    bool killed{};
    bool grouped{};                   // it is in `group`, so a kill ends what it started too
    bool delivered{};                 // a status reply carried its end and all of its output (or the end of a copy)
    std::string token;                // the caller's own name for this start, or empty
    std::atomic<bool> kill_requested{false};  // a kill came while it was still being started
    std::atomic<bool> discard{false};         // nobody reads it any more: its output is not kept
    Stream out, err;
    Owned process, group;
    // A copy.
    std::atomic<bool> cancel{false};
    std::atomic<std::uint64_t> bytes{}, current{};  // finished files, and the file under way
    std::uint64_t files{}, skipped_links{};
    std::wstring failed_path, target;
};

// The PE subsystem a program file names (IMAGE_SUBSYSTEM_WINDOWS_GUI, IMAGE_SUBSYSTEM_WINDOWS_CUI, ...), 0 when
// the file cannot be read as one.
inline WORD file_subsystem(const std::wstring& path) {
    Owned file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr));
    if (!file) return 0;
    IMAGE_DOS_HEADER dos{};
    DWORD got = 0;
    if (!ReadFile(file.get(), &dos, sizeof(dos), &got, nullptr) || got != sizeof(dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0)
        return 0;
    LARGE_INTEGER at{};
    at.QuadPart = dos.e_lfanew;
    if (!SetFilePointerEx(file.get(), at, nullptr, FILE_BEGIN)) return 0;
    // Signature, file header, then the optional header up to Subsystem (offset 68 in both the 32 and 64 bit forms).
    struct Head { DWORD signature; IMAGE_FILE_HEADER file; BYTE optional[70]; } head{};
    if (!ReadFile(file.get(), &head, sizeof(head), &got, nullptr) || got != sizeof(head) || head.signature != IMAGE_NT_SIGNATURE) return 0;
    if (head.file.SizeOfOptionalHeader < sizeof(head.optional)) return 0;
    return static_cast<WORD>(head.optional[68] | (head.optional[69] << 8));
}
inline WORD process_subsystem(HANDLE process) {
    std::vector<wchar_t> path(32768);
    DWORD size = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(process, 0, path.data(), &size) || !size) return 0;
    return file_subsystem(std::wstring(path.data(), size));
}

namespace detail {
inline void fail(Job& job, DWORD error) {
    std::lock_guard lock(job.mutex);
    job.state = State::failed;
    job.win32 = error ? error : static_cast<DWORD>(ERROR_GEN_FAILURE);
    job.finished_ms = GetTickCount64();
    job.out.closed = job.err.closed = true;
    job.changed.notify_all();
}
// Reads one pipe to its end into the job's stream.
inline void pump(std::shared_ptr<Job> job, HANDLE pipe, bool error_stream) {
    Owned owned(pipe);
    try {
        std::vector<char> buffer(64 * 1024);
        for (;;) {
            DWORD got = 0;
            // Only a failed read ends the pipe (ERROR_BROKEN_PIPE once every writer closed it): a program may
            // write zero bytes, and that read succeeds with nothing.
            if (!ReadFile(owned.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr)) break;
            if (!got || job->discard.load()) continue;
            std::lock_guard lock(job->mutex);
            (error_stream ? job->err : job->out).append(buffer.data(), got);
            job->changed.notify_all();
        }
    } catch (const std::exception&) {}  // out of memory: the stream ends here, the agent goes on
    owned.reset();
    std::lock_guard lock(job->mutex);
    (error_stream ? job->err : job->out).closed = true;
    job->changed.notify_all();
}
// A process made suspended is ended again unless it was let go (resumed, or ended on purpose).
struct SuspendedGuard {
    HANDLE process{};
    ~SuspendedGuard() { if (process) TerminateProcess(process, 1); }  // only the still suspended process this code made
};
// The program of one exec job, from its start to its exit. `desktop` empty: the caller's own (tests).
inline void run_program_body(const std::shared_ptr<Job>& job, std::wstring line, std::wstring directory, std::wstring desktop) {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    HANDLE read_end = nullptr, write_end = nullptr;
    if (!CreatePipe(&read_end, &write_end, &inherit, 64 * 1024)) return fail(*job, GetLastError());
    Owned out_read(read_end), out_write(write_end);
    if (!CreatePipe(&read_end, &write_end, &inherit, 64 * 1024)) return fail(*job, GetLastError());
    Owned err_read(read_end), err_write(write_end);
    Owned input(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr));
    if (!input || !SetHandleInformation(out_read.get(), HANDLE_FLAG_INHERIT, 0) || !SetHandleInformation(err_read.get(), HANDLE_FLAG_INHERIT, 0))
        return fail(*job, GetLastError());
    // Only these three handles reach the program, whatever else in this agent is inheritable.
    HANDLE inherited[3]{input.get(), out_write.get(), err_write.get()};
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<unsigned char> storage(bytes);
    const auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (storage.empty() || !InitializeProcThreadAttributeList(list, 1, 0, &bytes)) return fail(*job, GetLastError());
    struct ListGuard {
        LPPROC_THREAD_ATTRIBUTE_LIST list;
        ~ListGuard() { DeleteProcThreadAttributeList(list); }
    } guard{list};
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited), nullptr, nullptr))
        return fail(*job, GetLastError());
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input.get();
    startup.StartupInfo.hStdOutput = out_write.get();
    startup.StartupInfo.hStdError = err_write.get();
    if (!desktop.empty()) startup.StartupInfo.lpDesktop = desktop.data();
    startup.lpAttributeList = list;
    PROCESS_INFORMATION made{};
    // Suspended until it is in its job object and its kind is read, so a kill reaches what it starts from its
    // first instruction on.
    if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
                        nullptr, directory.empty() ? nullptr : directory.c_str(), &startup.StartupInfo, &made))
        return fail(*job, GetLastError());
    Owned process(made.hProcess), thread(made.hThread);
    SuspendedGuard suspended{made.hProcess};
    Owned group(CreateJobObjectW(nullptr, nullptr));
    const bool grouped = group && AssignProcessToJobObject(group.get(), process.get());
    const WORD subsystem = process_subsystem(process.get());
    const HANDLE waited = process.get();
    {
        // The job record owns the process and job object handles from here (a kill uses them under the job's lock).
        std::lock_guard lock(job->mutex);
        job->pid = made.dwProcessId;
        job->gui = subsystem == IMAGE_SUBSYSTEM_WINDOWS_GUI;
        job->subsystem_known = subsystem != 0;
        job->grouped = grouped;
        job->process.reset(process.release());
        if (grouped) job->group.reset(group.release());
    }
    bool pumping = false;
    try {
        std::thread(pump, job, out_read.get(), false).detach();
        (void)out_read.release();
        std::thread(pump, job, err_read.get(), true).detach();
        (void)err_read.release();
        pumping = true;
    } catch (const std::exception&) {}
    // A kill that came while the program was being started: it never runs.
    const bool unwanted = job->kill_requested.load();
    if (!pumping || unwanted || ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
        const DWORD error = !pumping ? static_cast<DWORD>(ERROR_NOT_ENOUGH_MEMORY) : unwanted ? static_cast<DWORD>(ERROR_CANCELLED) : GetLastError();
        TerminateProcess(waited, 1);  // the still suspended process this call made
        suspended.process = nullptr;
        out_write.reset();
        err_write.reset();
        if (unwanted) {
            std::lock_guard lock(job->mutex);
            job->killed = true;
        }
        return fail(*job, error);
    }
    suspended.process = nullptr;
    // This agent's copies of the program's ends: closed, so each pipe ends when the program (and what inherited
    // it) is done with it.
    out_write.reset();
    err_write.reset();
    input.reset();
    {
        std::lock_guard lock(job->mutex);
        job->state = State::running;
        // A kill that came between the check above and here.
        if (job->kill_requested.load()) {
            if (job->grouped ? TerminateJobObject(job->group.get(), 1) : TerminateProcess(waited, 1)) job->killed = true;
        }
        job->changed.notify_all();
    }
    WaitForSingleObject(waited, INFINITE);
    DWORD code = 0;
    const bool read = GetExitCodeProcess(waited, &code) != FALSE;
    std::lock_guard lock(job->mutex);
    job->state = read ? State::exited : State::failed;
    if (read) job->exit_code = code;
    else job->win32 = GetLastError();
    job->finished_ms = GetTickCount64();
    job->changed.notify_all();
}
inline void run_program(std::shared_ptr<Job> job, std::wstring line, std::wstring directory, std::wstring desktop) {
    try { run_program_body(job, std::move(line), std::move(directory), std::move(desktop)); }
    catch (const std::exception&) {
        // Out of memory on the way (SuspendedGuard ended a process that was not resumed yet).
        bool open = false;
        {
            std::lock_guard lock(job->mutex);
            open = !finished(job->state);
        }
        if (open) fail(*job, ERROR_NOT_ENOUGH_MEMORY);
    }
}

inline bool separator(wchar_t c) { return c == L'\\' || c == L'/'; }
// Without trailing separators, a drive's root ("C:\") aside.
inline std::wstring trimmed(std::wstring path) {
    while (path.size() > 3 && separator(path.back())) path.pop_back();
    return path;
}
inline std::wstring joined(const std::wstring& folder, const std::wstring& leaf) {
    return folder + (!folder.empty() && separator(folder.back()) ? L"" : L"\\") + leaf;
}
inline std::wstring parent_of(const std::wstring& path) {
    const auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    return trimmed(path.substr(0, slash + 1));
}
inline bool is_folder(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}
// Makes a folder and the folders above it that are missing. ERROR_SUCCESS or why not.
inline DWORD ensure_folder(const std::wstring& path, int depth = 0) {
    if (path.empty() || is_folder(path)) return ERROR_SUCCESS;
    if (depth > kMaxDepth) return ERROR_FILENAME_EXCED_RANGE;
    const auto parent = parent_of(path);
    if (!parent.empty() && parent != path) {
        if (const DWORD above = ensure_folder(parent, depth + 1)) return above;
    }
    if (CreateDirectoryW(path.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) return ERROR_SUCCESS;
    return GetLastError();
}
// A full path: one on a drive (C:\x) or a UNC or device one (two separators first).
inline bool absolute(const std::wstring& path) {
    if (path.size() >= 3 && path[1] == L':' && separator(path[2]) &&
        ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z'))) return true;
    return path.size() >= 3 && separator(path[0]) && separator(path[1]);
}
// What a folder is, whatever name led to it: volume serial and file index. False when it cannot be read.
inline bool folder_identity(const std::wstring& path, DWORD& volume, std::uint64_t& index) {
    Owned folder(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    BY_HANDLE_FILE_INFORMATION facts{};
    if (!folder || !GetFileInformationByHandle(folder.get(), &facts)) return false;
    volume = facts.dwVolumeSerialNumber;
    index = (static_cast<std::uint64_t>(facts.nFileIndexHigh) << 32) | facts.nFileIndexLow;
    return index != 0;  // a file system that names no index says nothing about identity
}
// Whether `inner` is `outer` or below it by the names alone (no file system is asked; letter case is ignored).
inline bool named_within(std::wstring outer, std::wstring inner) {
    const auto plain = [](std::wstring& path) {
        std::replace(path.begin(), path.end(), L'/', L'\\');
        while (!path.empty() && path.back() == L'\\') path.pop_back();
    };
    plain(outer);
    plain(inner);
    if (outer.empty() || inner.size() < outer.size()) return false;
    if (CompareStringOrdinal(inner.c_str(), static_cast<int>(outer.size()), outer.c_str(), static_cast<int>(outer.size()), TRUE) != CSTR_EQUAL) return false;
    return inner.size() == outer.size() || inner[outer.size()] == L'\\';
}
// Whether `inner` is `outer` or lies below it. By name first: that needs nothing from the file system, so it also
// holds where a file system names no identity. Then every folder from `inner` (or its nearest existing one) up to
// its root is compared with `outer` by identity, so another name for the same place (a drive letter of a share, a
// junction above it) counts.
inline bool lies_within(const std::wstring& outer, std::wstring inner) {
    if (named_within(outer, inner)) return true;
    DWORD outer_volume = 0, volume = 0;
    std::uint64_t outer_index = 0, index = 0;
    if (!folder_identity(outer, outer_volume, outer_index)) return false;
    for (int depth = 0; depth <= 2 * kMaxDepth && !inner.empty(); ++depth) {
        if (folder_identity(inner, volume, index) && volume == outer_volume && index == outer_index) return true;
        const auto parent = parent_of(inner);
        if (parent.empty() || parent == inner) break;
        inner = parent;
    }
    return false;
}
inline DWORD CALLBACK copy_progress(LARGE_INTEGER, LARGE_INTEGER transferred, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE, LPVOID context) {
    auto& job = *static_cast<Job*>(context);
    job.current.store(static_cast<std::uint64_t>(transferred.QuadPart));
    return job.cancel.load() ? PROGRESS_CANCEL : PROGRESS_CONTINUE;
}
// Copies a file, or a folder with what is in it. A link (any reparse point: symbolic link, junction, placeholder)
// is not followed and not copied; it is counted. ERROR_SUCCESS or the first error, with its path in the job.
inline DWORD copy_tree(Job& job, const std::wstring& from, const std::wstring& to, int depth, bool writable_staging) {
    const auto failed = [&](DWORD error, const std::wstring* where = nullptr) {
        std::lock_guard lock(job.mutex);
        if (job.failed_path.empty()) job.failed_path = where ? *where : from;
        return error ? error : static_cast<DWORD>(ERROR_GEN_FAILURE);
    };
    if (job.cancel.load()) return ERROR_CANCELLED;
    WIN32_FILE_ATTRIBUTE_DATA facts{};
    if (!GetFileAttributesExW(from.c_str(), GetFileExInfoStandard, &facts)) return failed(GetLastError());
    const DWORD attributes = facts.dwFileAttributes;
    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        std::lock_guard lock(job.mutex);
        ++job.skipped_links;
        return ERROR_SUCCESS;
    }
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        const BOOL copied = CopyFileExW(from.c_str(), to.c_str(), copy_progress, &job, nullptr, 0);
        const DWORD error = copied ? static_cast<DWORD>(ERROR_SUCCESS) : GetLastError();
        job.current.store(0);
        if (!copied) return error == ERROR_REQUEST_ABORTED ? static_cast<DWORD>(ERROR_CANCELLED) : failed(error);
        // Only cp-out's newly copied staging file must be deletable by the host after delivery.
        // Preserve the guest source, directories, other attributes, and ordinary cp-in semantics.
        if (writable_staging) {
            const DWORD copied_attributes = GetFileAttributesW(to.c_str());
            if (copied_attributes == INVALID_FILE_ATTRIBUTES) return failed(GetLastError(), &to);
            if (copied_attributes & FILE_ATTRIBUTE_READONLY) {
                const DWORD writable = copied_attributes & ~FILE_ATTRIBUTE_READONLY;
                if (!SetFileAttributesW(to.c_str(), writable ? writable : FILE_ATTRIBUTE_NORMAL)) return failed(GetLastError(), &to);
            }
        }
        job.bytes.fetch_add((static_cast<std::uint64_t>(facts.nFileSizeHigh) << 32) | facts.nFileSizeLow);
        std::lock_guard lock(job.mutex);
        ++job.files;
        return ERROR_SUCCESS;
    }
    if (depth > kMaxDepth) return failed(ERROR_FILENAME_EXCED_RANGE);
    if (!CreateDirectoryW(to.c_str(), nullptr)) {
        const DWORD error = GetLastError();
        // Something of that name is there: fine when it is a folder, said with its own path when it is a file.
        if (error != ERROR_ALREADY_EXISTS) return failed(error, &to);
        if (!is_folder(to)) return failed(ERROR_DIRECTORY, &to);
    }
    WIN32_FIND_DATAW entry{};
    const HANDLE search = FindFirstFileW(joined(from, L"*").c_str(), &entry);
    if (search == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND ? static_cast<DWORD>(ERROR_SUCCESS) : failed(GetLastError());
    struct SearchGuard {
        HANDLE search;
        ~SearchGuard() { FindClose(search); }
    } guard{search};
    do {
        const std::wstring leaf = entry.cFileName;
        if (leaf == L"." || leaf == L"..") continue;
        if (const DWORD error = copy_tree(job, joined(from, leaf), joined(to, leaf), depth + 1, writable_staging)) return error;
    } while (FindNextFileW(search, &entry));
    const DWORD ended = GetLastError();
    return ended == ERROR_NO_MORE_FILES ? static_cast<DWORD>(ERROR_SUCCESS) : failed(ended);
}
// One copy job. into_vm: `item` (in the share) to `path` in the VM - into `path` under the item's own name when
// `path` is a folder or ends in a separator, else as `path` itself; missing folders above it are made. Otherwise
// `path` in the VM to `item` in the share.
inline void run_copy_body(const std::shared_ptr<Job>& job, bool into_vm, const std::wstring& item, const std::wstring& leaf, std::wstring path) {
    std::replace(path.begin(), path.end(), L'/', L'\\');
    std::wstring from, to;
    if (into_vm) {
        from = item;
        const bool folder = separator(path.back()) || is_folder(path);
        to = folder ? joined(trimmed(path), leaf) : path;
    } else {
        from = trimmed(path);
        to = item;
    }
    {
        std::lock_guard lock(job->mutex);
        job->target = to;
        job->state = State::running;
        job->changed.notify_all();
    }
    DWORD error = ERROR_SUCCESS;
    const auto blame = [&](const std::wstring& where) {
        std::lock_guard lock(job->mutex);
        job->failed_path = where;
    };
    // The source first: nothing is made in the VM for a copy that cannot begin.
    const DWORD attributes = GetFileAttributesW(from.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        error = GetLastError();
        blame(from);
    } else if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        // What is asked for is itself a link: said, not silently skipped.
        error = ERROR_CANT_ACCESS_FILE;
        blame(from);
    } else if ((attributes & FILE_ATTRIBUTE_DIRECTORY) && lies_within(from, to)) {
        // A folder copied into itself would copy what it just made, level after level.
        error = ERROR_BAD_PATHNAME;
        blame(to);
    } else if (into_vm && (error = ensure_folder(parent_of(to))) != ERROR_SUCCESS) {
        blame(to);
    } else error = copy_tree(*job, from, to, 0, !into_vm);
    std::lock_guard lock(job->mutex);
    job->win32 = error;
    job->state = !error ? State::done : error == ERROR_CANCELLED ? State::cancelled : State::failed;
    job->finished_ms = GetTickCount64();
    job->changed.notify_all();
}
inline void run_copy(std::shared_ptr<Job> job, bool into_vm, std::wstring item, std::wstring leaf, std::wstring path) {
    try { run_copy_body(job, into_vm, item, leaf, std::move(path)); }
    catch (const std::exception&) {
        std::lock_guard lock(job->mutex);
        if (!finished(job->state)) {
            job->win32 = ERROR_NOT_ENOUGH_MEMORY;
            job->state = State::failed;
            job->finished_ms = GetTickCount64();
            job->changed.notify_all();
        }
    }
}
// How many processes of a job object still run; 0 when that cannot be read.
inline DWORD active_processes(HANDLE group) {
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION facts{};
    return QueryInformationJobObject(group, JobObjectBasicAccountingInformation, &facts, sizeof(facts), nullptr) ? facts.ActiveProcesses : 0;
}
// Text for a reply: never throws on text that is not valid UTF-16.
inline std::string shown(const std::wstring& text) {
    try { return utf8(text); }
    catch (const std::exception&) { return {}; }
}
}  // namespace detail

class Table {
public:
    // The path of a share of this workspace by its id; empty when the id is not one.
    using ShareRoot = std::function<std::wstring(const std::string& id)>;
    // Whether a name is one file or folder name (no path).
    using ValidName = std::function<bool(const std::wstring& name)>;

    Table(ShareRoot share_root, ValidName valid_name, std::wstring desktop)
        : share_root_(std::move(share_root)), valid_name_(std::move(valid_name)), desktop_(std::move(desktop)) {
        LARGE_INTEGER counter{};
        QueryPerformanceCounter(&counter);
        const std::uint64_t mixed = static_cast<std::uint64_t>(counter.QuadPart) ^ (static_cast<std::uint64_t>(GetCurrentProcessId()) << 16) ^ GetTickCount64();
        next_ = ((mixed & 0x3FFFFFFFull) << 10) + 1;  // below 2^41: exact in every JSON reader
    }

    Json handle(const std::string& command, const Json& request) {
        try {
            if (command == "exec_start") return exec_start(request);
            if (command == "copy_start") return copy_start(request);
            if (command == "job_status") return status_request(request);
            if (command == "job_kill") return kill(request);
            if (command == "job_release") return release(request);
        } catch (const std::system_error&) {
            return refusal("job_thread", ERROR_NOT_ENOUGH_MEMORY);
        }
        return refusal("unknown_command", ERROR_INVALID_PARAMETER);
    }

private:
    static Json refusal(const char* error, DWORD win32) {
        return {{"ok", false}, {"error", error}, {"win32", win32}, {"agent_pid", GetCurrentProcessId()}, {"task_completed", false}};
    }
    // A text field of at most `limit` UTF-8 bytes without a NUL; false when it is not that.
    static bool text(const Json& request, const char* field, std::size_t limit, bool required, std::wstring& out) {
        out.clear();
        const auto found = request.find(field);
        if (found == request.end()) return !required;
        if (!found->is_string()) return false;
        const auto& value = found->get_ref<const std::string&>();
        if (value.size() > limit || value.find('\0') != std::string::npos || (required && value.empty())) return false;
        try { out = wide(value); }
        catch (const std::exception&) { return false; }
        return true;
    }
    // An unsigned field up to `maximum`; `fallback` when absent; false when it is something else.
    static bool number(const Json& request, const char* field, std::uint64_t maximum, std::uint64_t fallback, std::uint64_t& out) {
        out = fallback;
        const auto found = request.find(field);
        if (found == request.end()) return true;
        if (!found->is_number_integer() || (!found->is_number_unsigned() && found->get<std::int64_t>() < 0)) return false;
        out = found->get<std::uint64_t>();
        return out <= maximum;
    }

    // A record for a new job, or null when every record still runs. Room is made by the oldest finished record
    // whose end the caller has read; else by the oldest whose pipes are closed; else by the oldest finished one,
    // whose pumps then keep nothing (what it left running holds the pipes until it ends).
    std::shared_ptr<Job> admit(bool copy, std::string token) {
        std::lock_guard lock(mutex_);
        if (jobs_.size() >= kMaxJobs) {
            auto chosen = jobs_.end();
            int best = 0;
            for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
                std::lock_guard job_lock((*it)->mutex);
                if (!finished((*it)->state)) continue;
                const bool closed = (*it)->copy || ((*it)->out.closed && (*it)->err.closed);
                const int rank = (*it)->delivered ? 3 : closed ? 2 : 1;
                if (rank > best) { best = rank; chosen = it; }
            }
            if (chosen == jobs_.end()) return nullptr;
            drop(**chosen);
            jobs_.erase(chosen);
        }
        auto job = std::make_shared<Job>();
        job->id = next_++;
        job->copy = copy;
        job->token = std::move(token);
        job->started_ms = GetTickCount64();
        jobs_.push_back(job);
        return job;
    }
    // Nothing of this job is read any more: its output is not kept (its pumps go on reading, so what still runs
    // never blocks on a full pipe).
    static void drop(Job& job) {
        job.discard.store(true);
        std::lock_guard lock(job.mutex);
        job.out.data.clear();
        job.out.data.shrink_to_fit();
        job.err.data.clear();
        job.err.data.shrink_to_fit();
    }
    std::shared_ptr<Job> find_token(const std::string& token, bool copy) {
        if (token.empty()) return nullptr;
        std::lock_guard lock(mutex_);
        for (const auto& job : jobs_)
            if (job->token == token && job->copy == copy) return job;
        return nullptr;
    }
    // The optional token of a start: up to 64 characters of [A-Za-z0-9-]; false when it is something else.
    static bool token_field(const Json& request, std::string& token) {
        token.clear();
        const auto found = request.find("token");
        if (found == request.end()) return true;
        if (!found->is_string()) return false;
        token = found->get<std::string>();
        if (token.empty() || token.size() > 64) return false;
        for (const char c : token)
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
        return true;
    }
    void forget(const std::shared_ptr<Job>& job) {
        std::lock_guard lock(mutex_);
        jobs_.erase(std::remove(jobs_.begin(), jobs_.end(), job), jobs_.end());
    }
    std::shared_ptr<Job> find(std::uint64_t id) {
        std::lock_guard lock(mutex_);
        for (const auto& job : jobs_)
            if (job->id == id) return job;
        return nullptr;
    }

    Json exec_start(const Json& request) {
        std::wstring line, directory;
        std::uint64_t wait_ms = 0;
        std::string token;
        if (!text(request, "line", kMaxLine, true, line) || !text(request, "cwd", kMaxPath, false, directory) ||
            !number(request, "wait_ms", kMaxWaitMs, 1000, wait_ms) || !token_field(request, token))
            return refusal("invalid_exec", ERROR_INVALID_PARAMETER);
        // The same start asked again (its first reply was lost): the job it made, not a second program.
        if (const auto known = find_token(token, false)) return status(*known, 0, 0, 0, static_cast<DWORD>(wait_ms), true);
        auto job = admit(false, token);
        if (!job) return refusal("jobs_full", ERROR_BUSY);
        try { std::thread(detail::run_program, job, std::move(line), std::move(directory), desktop_).detach(); }
        catch (...) { forget(job); throw; }
        return status(*job, 0, 0, 0, static_cast<DWORD>(wait_ms), true);
    }
    Json copy_start(const Json& request) {
        std::wstring leaf, path;
        std::string token;
        const auto share = request.find("share");
        const auto direction = request.find("direction");
        if (share == request.end() || !share->is_string() || direction == request.end() || !direction->is_string() ||
            !text(request, "name", kMaxPath, true, leaf) || !text(request, "path", kMaxPath, true, path) || !valid_name_(leaf) ||
            !token_field(request, token))
            return refusal("invalid_copy", ERROR_INVALID_PARAMETER);
        const auto way = direction->get<std::string>();
        const auto root = share_root_(share->get<std::string>());
        // The place in the VM is a full path: a relative one would mean this agent's own folder.
        if (root.empty() || (way != "to_vm" && way != "from_vm") || !detail::absolute(path)) return refusal("invalid_copy", ERROR_INVALID_PARAMETER);
        if (const auto known = find_token(token, true)) return status(*known, 0, 0, 0, 0, true);
        auto job = admit(true, token);
        if (!job) return refusal("jobs_full", ERROR_BUSY);
        try { std::thread(detail::run_copy, job, way == "to_vm", detail::joined(root, leaf), leaf, std::move(path)).detach(); }
        catch (...) { forget(job); throw; }
        return status(*job, 0, 0, 0, 0, true);
    }
    Json status_request(const Json& request) {
        std::uint64_t id = 0, out_offset = 0, err_offset = 0, limit = 0, wait_ms = 0;
        if (!request.contains("job_id") || !number(request, "job_id", (std::uint64_t{1} << 53) - 1, 0, id) ||
            !number(request, "stdout_offset", (std::uint64_t{1} << 53) - 1, 0, out_offset) ||
            !number(request, "stderr_offset", (std::uint64_t{1} << 53) - 1, 0, err_offset) ||
            !number(request, "max_bytes", kMaxChunk, kMaxChunk, limit) || !number(request, "wait_ms", kMaxWaitMs, 0, wait_ms))
            return refusal("invalid_job_request", ERROR_INVALID_PARAMETER);
        const auto job = find(id);
        if (!job) return refusal("job_not_found", ERROR_NOT_FOUND);
        return status(*job, out_offset, err_offset, static_cast<std::size_t>(limit), static_cast<DWORD>(wait_ms), false);
    }
    Json kill(const Json& request) {
        std::uint64_t id = 0;
        if (!request.contains("job_id") || !number(request, "job_id", (std::uint64_t{1} << 53) - 1, 0, id))
            return refusal("invalid_job_request", ERROR_INVALID_PARAMETER);
        const auto job = find(id);
        if (!job) return refusal("job_not_found", ERROR_NOT_FOUND);
        {
            std::lock_guard lock(job->mutex);
            if (job->copy) job->cancel.store(true);
            else if (job->state == State::starting) job->kill_requested.store(true);  // done once the program exists
            else if (job->state == State::running) {
                const BOOL ended = job->grouped ? TerminateJobObject(job->group.get(), 1) : TerminateProcess(job->process.get(), 1);
                if (!ended) return refusal("job_kill_failed", GetLastError());
                job->killed = true;
            } else if (job->state == State::exited && job->grouped &&
                       (!(job->out.closed && job->err.closed) || detail::active_processes(job->group.get()) > 0)) {
                // The program ended itself, but something it started still runs (it holds the program's pipes, or
                // it is simply still in the job object): that goes too.
                if (!TerminateJobObject(job->group.get(), 1)) return refusal("job_kill_failed", GetLastError());
                job->killed = true;
            }
        }
        return status(*job, 0, 0, 0, 500, false, true);
    }
    Json release(const Json& request) {
        std::uint64_t id = 0;
        if (!request.contains("job_id") || !number(request, "job_id", (std::uint64_t{1} << 53) - 1, 0, id))
            return refusal("invalid_job_request", ERROR_INVALID_PARAMETER);
        const auto job = find(id);
        if (!job) return refusal("job_not_found", ERROR_NOT_FOUND);
        if (job->copy) return refusal("invalid_job_request", ERROR_INVALID_PARAMETER);
        drop(*job);
        forget(job);
        return {{"ok", true}, {"job_id", id}, {"released", true}, {"agent_pid", GetCurrentProcessId()}, {"task_completed", false}};
    }

    // The job's state. first: the answer to its start (waits for the start itself, not for output or the end).
    // settle: waits for the end (after a kill).
    Json status(Job& job, std::uint64_t out_offset, std::uint64_t err_offset, std::size_t limit, DWORD wait_ms, bool first, bool settle = false) {
        std::unique_lock lock(job.mutex);
        // An offset past what the program wrote is the caller's mistake, never an acknowledgement.
        if (!job.copy && limit && (out_offset > job.out.total || err_offset > job.err.total))
            return refusal("invalid_offset", ERROR_INVALID_PARAMETER);
        if (wait_ms) {
            job.changed.wait_for(lock, std::chrono::milliseconds(wait_ms), [&] {
                if (first) return job.state != State::starting;
                if (settle) return finished(job.state) && (job.copy || (job.out.closed && job.err.closed));
                if (job.copy) return finished(job.state);
                // New output, or the end with both pipes closed (between the program's exit and that, what it
                // left running may still write: the caller is not answered "nothing yet" without a wait).
                return job.out.total > out_offset || job.err.total > err_offset ||
                       (finished(job.state) && job.out.closed && job.err.closed);
            });
        }
        const ULONGLONG now = GetTickCount64();
        Json out{{"ok", true}, {"job_id", job.id}, {"kind", job.copy ? "copy" : "exec"}, {"state", name(job.state)},
                 {"elapsed_ms", (finished(job.state) ? job.finished_ms : now) - job.started_ms},
                 {"agent_pid", GetCurrentProcessId()}, {"task_completed", false}};
        if (job.state == State::failed || (job.copy && job.win32)) out["win32"] = job.win32;
        if (job.copy) {
            out["files"] = job.files;
            out["bytes"] = job.bytes.load() + job.current.load();
            out["skipped_links"] = job.skipped_links;
            if (!job.target.empty()) out["target"] = detail::shown(job.target);
            if (!job.failed_path.empty()) out["failed_path"] = detail::shown(job.failed_path);
            if (finished(job.state)) job.delivered = true;
            return out;
        }
        if (job.state != State::starting && job.state != State::failed) {
            out["pid"] = job.pid;
            out["gui"] = job.gui;
            out["subsystem_known"] = job.subsystem_known;
            out["kill_reaches_children"] = job.grouped;
        }
        if (job.state == State::exited) out["exit_code"] = job.exit_code;
        if (job.killed) out["killed"] = true;
        const auto part = [&](Stream& stream, std::uint64_t offset, const char* field) {
            const std::string key(field);
            if (limit) {
                auto [start, bytes] = stream.read(offset, limit);
                out[key + "_offset"] = start;
                out[key + "_next"] = start + bytes.size();
                out[key] = base64(bytes);
            }
            out[key + "_total"] = stream.total;
            out[key + "_dropped"] = stream.dropped;
            out[key + "_closed"] = stream.closed;
        };
        part(job.out, out_offset, "stdout");
        part(job.err, err_offset, "stderr");
        if (job.kill_requested.load() && job.state == State::starting) out["kill_pending"] = true;
        // The caller now has the end and every byte: this record may make room first.
        if (limit && finished(job.state) && out.value("stdout_next", std::uint64_t{0}) == job.out.total &&
            out.value("stderr_next", std::uint64_t{0}) == job.err.total)
            job.delivered = true;
        return out;
    }

    ShareRoot share_root_;
    ValidName valid_name_;
    std::wstring desktop_;
    std::mutex mutex_;
    std::deque<std::shared_ptr<Job>> jobs_;
    std::uint64_t next_{1};
};

}  // namespace dbi::guest::workspace::jobs
