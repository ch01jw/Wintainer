// The guest agent's jobs (guest/WorkspaceAgent/guest_jobs.hpp): a program whose output and exit code are read back,
// and a copy between a shared folder and a place in the VM. The programs started here are this PC's own cmd.exe
// and ping.exe (echo, exit, ping to 127.0.0.1); the copies stay inside a folder this test makes under %TEMP% and
// removes again.
#include <Windows.h>
#include <TlHelp32.h>
#include "WorkspaceAgent/guest_jobs.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace {
using namespace dbi::guest::workspace;
using Json = nlohmann::json;
namespace fs = std::filesystem;
int checks = 0;
int skipped = 0;
void expect(bool condition, const std::string& what) {
    ++checks;
    if (!condition) throw std::runtime_error(what);
}
// cmd.exe reports the current directory with the filesystem's own casing, which
// can differ from the case this test built the path with. Windows paths are
// case-insensitive, so compare them that way (ASCII is enough for these paths).
bool same_path_ci(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    const auto low = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
    for (std::size_t i = 0; i < a.size(); ++i)
        if (low(a[i]) != low(b[i])) return false;
    return true;
}
std::string decode(const std::string& text) {
    static const std::string table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    unsigned value = 0;
    int bits = 0;
    for (const char c : text) {
        if (c == '=') break;
        const auto at = table.find(c);
        if (at == std::string::npos) throw std::runtime_error("not base64");
        value = (value << 6) | static_cast<unsigned>(at);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += static_cast<char>((value >> bits) & 0xFF);
        }
    }
    return out;
}
// Asks for the job's state as a caller would, gathering both streams, until the job has ended and (for a program)
// every byte is read and both pipes are closed, or `limit_ms` passed.
struct Outcome {
    Json last;
    std::string out, err;
    ULONGLONG took_ms{};
    bool settled{};  // ended, read and closed within the limit
};
Outcome follow(jobs::Table& table, std::uint64_t id, DWORD limit_ms = 60000) {
    Outcome outcome;
    std::uint64_t out_next = 0, err_next = 0;
    const ULONGLONG began = GetTickCount64();
    while (GetTickCount64() - began < limit_ms) {
        outcome.last = table.handle("job_status", Json{{"cmd", "job_status"}, {"job_id", id}, {"stdout_offset", out_next},
                                                        {"stderr_offset", err_next}, {"wait_ms", 100}});
        if (!outcome.last.value("ok", false)) break;
        if (outcome.last.contains("stdout")) {
            outcome.out += decode(outcome.last.at("stdout").get<std::string>());
            outcome.err += decode(outcome.last.at("stderr").get<std::string>());
            out_next = outcome.last.at("stdout_next").get<std::uint64_t>();
            err_next = outcome.last.at("stderr_next").get<std::uint64_t>();
        }
        const auto state = outcome.last.value("state", "");
        const bool ended = state != "starting" && state != "running";
        const bool read = !outcome.last.contains("stdout_total") ||
                          (out_next == outcome.last.at("stdout_total").get<std::uint64_t>() && err_next == outcome.last.at("stderr_total").get<std::uint64_t>() &&
                           outcome.last.value("stdout_closed", false) && outcome.last.value("stderr_closed", false));
        if (ended && read) { outcome.settled = true; break; }
    }
    outcome.took_ms = GetTickCount64() - began;
    return outcome;
}
// The job's state once it is no longer being started (10 s at most).
Json started(jobs::Table& table, std::uint64_t id) {
    Json last;
    for (const ULONGLONG deadline = GetTickCount64() + 10000; GetTickCount64() < deadline;) {
        last = table.handle("job_status", Json{{"cmd", "job_status"}, {"job_id", id}, {"max_bytes", 0}});
        if (last.value("state", "starting") != "starting") break;
        Sleep(20);
    }
    return last;
}
std::string text_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
void write(const fs::path& file, const std::string& text) {
    std::ofstream out(file, std::ios::binary);
    out << text;
}
}  // namespace

int main() {
    fs::path scratch;
    int result = 0;
    try {
        // base64 and the stream window.
        expect(jobs::base64("") == "" && jobs::base64("f") == "Zg==" && jobs::base64("fo") == "Zm8=" && jobs::base64("foo") == "Zm9v" &&
                   jobs::base64("foobar") == "Zm9vYmFy" && jobs::base64(std::string("\x00\xff\x10", 3)) == "AP8Q", "base64 of the known examples");
        {
            jobs::Stream stream;
            stream.append("hello", 5);
            auto [start, bytes] = stream.read(0, 3);
            expect(start == 0 && bytes == "hel" && stream.total == 5, "a part is read from the offset asked for");
            std::tie(start, bytes) = stream.read(3, 100);
            expect(start == 3 && bytes == "lo" && stream.base == 3 && stream.data == "lo", "what is before the offset is acknowledged and freed");
            std::tie(start, bytes) = stream.read(99, 100);
            expect(start == 3 && bytes == "lo" && stream.data == "lo", "an offset past the end acknowledges nothing");
            std::tie(start, bytes) = stream.read(5, 100);
            expect(start == 5 && bytes.empty() && stream.data.empty(), "the offset of the end acknowledges everything");
            const std::string block(1024 * 1024, 'x');
            for (int k = 0; k < 5; ++k) stream.append(block.data(), block.size());
            expect(stream.data.size() == jobs::kStreamKeep && stream.dropped == 1024 * 1024 && stream.base == 5 + 1024 * 1024 &&
                       stream.total == 5 + 5 * 1024 * 1024, "output nobody reads is kept up to the limit, the oldest dropped and counted");
            std::tie(start, bytes) = stream.read(5, 10);
            expect(start == stream.base && bytes.size() == 10, "a reader that fell behind is told where its bytes begin");
        }
        // The pump: a write of zero bytes is not the end of the pipe.
        {
            HANDLE read_end = nullptr, write_end = nullptr;
            expect(CreatePipe(&read_end, &write_end, nullptr, 0) != FALSE, "test pipe");
            auto job = std::make_shared<jobs::Job>();
            std::thread pump(jobs::detail::pump, job, read_end, false);
            DWORD written = 0;
            expect(WriteFile(write_end, "", 0, &written, nullptr) != FALSE, "a zero-byte write");
            Sleep(100);
            {
                std::lock_guard lock(job->mutex);
                expect(!job->out.closed, "a zero-byte write does not close the stream");
            }
            expect(WriteFile(write_end, "after", 5, &written, nullptr) != FALSE && written == 5, "a write after it");
            CloseHandle(write_end);
            pump.join();
            std::lock_guard lock(job->mutex);
            expect(job->out.closed && job->out.data == "after", "what follows a zero-byte write arrives, then the stream closes");
        }
        // The kind of a program file, read without running it.
        std::wstring windows(MAX_PATH, L'\0');
        windows.resize(GetWindowsDirectoryW(windows.data(), MAX_PATH));
        expect(jobs::file_subsystem(windows + L"\\System32\\cmd.exe") == IMAGE_SUBSYSTEM_WINDOWS_CUI, "cmd.exe is a console program");
        expect(jobs::file_subsystem(windows + L"\\explorer.exe") == IMAGE_SUBSYSTEM_WINDOWS_GUI, "explorer.exe is a window program");
        expect(jobs::file_subsystem(windows + L"\\win.ini") == 0 && jobs::file_subsystem(windows + L"\\no-such-file.exe") == 0,
               "a file that is no program, or is not there, has no kind");
        expect(jobs::detail::absolute(L"C:\\a") && jobs::detail::absolute(L"\\\\?\\VMSMB\\x") && !jobs::detail::absolute(L"a\\b") &&
                   !jobs::detail::absolute(L"C:a") && !jobs::detail::absolute(L"\\a"), "which paths are full paths");

        scratch = fs::temp_directory_path() / (L"dbi-agent-jobs-" + std::to_wstring(GetCurrentProcessId()));
        fs::remove_all(scratch);
        const fs::path share = scratch / L"share", vm = scratch / L"vm";
        fs::create_directories(share);
        fs::create_directories(vm);
        const std::string share_id = "11111111-2222-3333-4444-555555555555";
        const auto share_root = [&](const std::string& id) { return id == share_id ? share.native() : std::wstring(); };
        const auto one_name = [](const std::wstring& leaf) {
            return !leaf.empty() && leaf.find_first_of(L"\\/:*?\"<>|") == std::wstring::npos && leaf != L"." && leaf != L"..";
        };
        jobs::Table table(share_root, one_name, L"");
        const std::string cmd = dbi::guest::workspace::utf8(windows + L"\\System32\\cmd.exe");
        const std::string ping = dbi::guest::workspace::utf8(windows + L"\\System32\\PING.EXE");
        const auto exec = [&](const std::string& line) { return table.handle("exec_start", Json{{"cmd", "exec_start"}, {"line", line}}); };
        const auto id_of = [](const Json& reply) { return reply.at("job_id").get<std::uint64_t>(); };

        // A program: both streams, the exit code, its kind.
        auto begun = exec(cmd + " /d /c \"echo out-line& echo err-line 1>&2& exit /b 7\"");
        expect(begun.value("ok", false) && begun.value("kind", "") == "exec" && begun.contains("job_id"), "a program start answers with its job: " + begun.dump());
        auto outcome = follow(table, id_of(begun));
        expect(outcome.settled && outcome.last.value("state", "") == "exited" && outcome.last.value("exit_code", 0u) == 7u, "the exit code is read back: " + outcome.last.dump());
        expect(outcome.out == "out-line\r\n" && outcome.err == "err-line \r\n", "stdout and stderr are read back apart: [" + outcome.out + "] [" + outcome.err + "]");
        expect(outcome.last.value("gui", true) == false && outcome.last.value("subsystem_known", false) && outcome.last.value("pid", 0u) != 0u,
               "cmd.exe is reported as a console program with its pid: " + outcome.last.dump());

        // Its folder.
        begun = table.handle("exec_start", Json{{"cmd", "exec_start"}, {"line", cmd + " /d /c cd"}, {"cwd", dbi::guest::workspace::utf8(vm.native())}});
        outcome = follow(table, id_of(begun));
        expect(outcome.last.value("exit_code", 1u) == 0u && same_path_ci(outcome.out, dbi::guest::workspace::utf8(vm.native()) + "\r\n"), "cwd is the program's folder: [" + outcome.out + "] expected [" + dbi::guest::workspace::utf8(vm.native()) + "]");

        // More output than one part carries: every line, once, in order.
        begun = exec(cmd + " /d /c \"for /L %i in (1,1,20000) do @echo line-%i-0123456789012345678901234567890123456789\"");
        outcome = follow(table, id_of(begun));
        std::string expected;
        for (int k = 1; k <= 20000; ++k) expected += "line-" + std::to_string(k) + "-0123456789012345678901234567890123456789\r\n";
        expect(outcome.settled && outcome.last.value("exit_code", 1u) == 0u && outcome.out.size() > jobs::kMaxChunk && outcome.out == expected &&
                   outcome.last.value("stdout_dropped", 1u) == 0u,
               "output longer than one part arrives whole, every line once and in order: " + std::to_string(outcome.out.size()) + " of " + std::to_string(expected.size()));

        // A program that is not there.
        begun = exec("C:\\no-such-folder-dbi\\nothing.exe");
        outcome = follow(table, id_of(begun));
        expect(outcome.last.value("state", "") == "failed" &&
                   (outcome.last.value("win32", 0u) == ERROR_FILE_NOT_FOUND || outcome.last.value("win32", 0u) == ERROR_PATH_NOT_FOUND),
               "a program that cannot be started is a failed job with the Windows error: " + outcome.last.dump());

        // A kill ends the program and what it started, and their pipes close with them.
        begun = exec(cmd + " /d /c \"" + ping + " -n 60 127.0.0.1 > nul\"");
        const auto long_id = id_of(begun);
        auto state = started(table, long_id);
        expect(state.value("state", "") == "running" && state.value("kill_reaches_children", false), "a long program runs, in a job object of its own: " + state.dump());
        const auto killed = table.handle("job_kill", Json{{"cmd", "job_kill"}, {"job_id", long_id}});
        expect(killed.value("ok", false) && killed.value("killed", false), "a kill is acknowledged: " + killed.dump());
        outcome = follow(table, long_id, 15000);
        expect(outcome.settled && outcome.took_ms < 10000 && outcome.last.value("state", "") == "exited" && outcome.last.value("exit_code", 0u) == 1u &&
                   outcome.last.value("killed", false) && outcome.last.value("stdout_closed", false) && outcome.last.value("stderr_closed", false),
               "a killed program and the ping it started have ended (both pipes closed) in " + std::to_string(outcome.took_ms) + " ms: " + outcome.last.dump());

        // A program that ends but leaves something running: its job ends, the pipes stay open until a kill.
        begun = exec(cmd + " /d /c \"start \"\" /b " + ping + " -n 60 127.0.0.1\"");
        const auto left_id = id_of(begun);
        for (const ULONGLONG deadline = GetTickCount64() + 10000; GetTickCount64() < deadline;) {
            state = table.handle("job_status", Json{{"cmd", "job_status"}, {"job_id", left_id}, {"max_bytes", 0}, {"wait_ms", 200}});
            if (state.value("state", "") == "exited") break;
        }
        expect(state.value("state", "") == "exited" && !state.value("stdout_closed", true), "the program ended, what it left running holds the pipe: " + state.dump());
        // Asked from the end of what was written so far: the answer comes with new output or after the wait, not at once.
        const std::uint64_t out_before = state.value("stdout_total", std::uint64_t{0}), err_before = state.value("stderr_total", std::uint64_t{0});
        const ULONGLONG waited_from = GetTickCount64();
        state = table.handle("job_status", Json{{"cmd", "job_status"}, {"job_id", left_id}, {"stdout_offset", out_before}, {"stderr_offset", err_before}, {"wait_ms", 400}});
        expect(state.value("ok", false) && (GetTickCount64() - waited_from >= 300 || state.value("stdout_total", std::uint64_t{0}) > out_before ||
                                            state.value("stderr_total", std::uint64_t{0}) > err_before),
               "between the exit and the closed pipes a status still waits: " + state.dump());
        const auto swept = table.handle("job_kill", Json{{"cmd", "job_kill"}, {"job_id", left_id}});
        expect(swept.value("ok", false) && swept.value("killed", false), "a kill after the exit ends what was left: " + swept.dump());
        outcome = follow(table, left_id, 15000);
        expect(outcome.settled && outcome.took_ms < 10000, "then both pipes close: " + outcome.last.dump());

        // A program that ends and leaves something running that does not hold its pipes (started without handle
        // inheritance): its pipes close, and a kill still ends what it left.
        {
            const std::string powershell = dbi::guest::workspace::utf8(windows + L"\\System32\\WindowsPowerShell\\v1.0\\powershell.exe");
            begun = exec(powershell + " -NoProfile -NonInteractive -Command \"Start-Process -WindowStyle Hidden -FilePath '" + ping + "' -ArgumentList '-n 60 127.0.0.1'\"");
            const auto quiet_id = id_of(begun);
            outcome = follow(table, quiet_id, 30000);
            const DWORD parent = outcome.last.value("pid", 0u);
            DWORD left = 0;
            {
                jobs::Owned snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
                PROCESSENTRY32W entry{};
                entry.dwSize = sizeof(entry);
                if (snapshot && parent && Process32FirstW(snapshot.get(), &entry)) {
                    do {
                        if (entry.th32ParentProcessID == parent && CompareStringOrdinal(entry.szExeFile, -1, L"PING.EXE", -1, TRUE) == CSTR_EQUAL) left = entry.th32ProcessID;
                    } while (!left && Process32NextW(snapshot.get(), &entry));
                }
            }
            jobs::Owned held(left ? OpenProcess(SYNCHRONIZE, FALSE, left) : nullptr);
            // Looked at before the kill: afterwards "it has ended" would be the kill's own doing, and a reply that
            // is wrong while the processes still die would go unseen (native review 2026-12-07).
            const bool left_running = outcome.settled && held && WaitForSingleObject(held.get(), 0) == WAIT_TIMEOUT;
            const auto ended = table.handle("job_kill", Json{{"cmd", "job_kill"}, {"job_id", quiet_id}});
            if (left_running) {
                expect(ended.value("ok", false) && ended.value("killed", false), "a kill after the exit ends what was left although the pipes are closed: " + ended.dump());
                expect(WaitForSingleObject(held.get(), 10000) == WAIT_OBJECT_0, "and what was left has ended");
            } else {
                ++skipped;
                std::cout << "skipped: no program was left running without the pipes before the kill (pipes closed: " << (outcome.settled ? "yes" : "no")
                          << ", left program found: " << (left ? "yes" : "no") << "), so that kill was not exercised\n";
            }
        }

        // A kill right after the start - whether the program was still being started or already ran - ends it.
        begun = table.handle("exec_start", Json{{"cmd", "exec_start"}, {"line", ping + " -n 60 127.0.0.1"}, {"wait_ms", 0}});
        const auto early_id = id_of(begun);
        const auto early_kill = table.handle("job_kill", Json{{"cmd", "job_kill"}, {"job_id", early_id}});
        outcome = follow(table, early_id, 15000);
        expect(early_kill.value("ok", false) && outcome.settled && outcome.took_ms < 10000 && outcome.last.value("killed", false) &&
                   (outcome.last.value("state", "") == "exited" || outcome.last.value("state", "") == "failed"),
               "a kill right after the start ends the program: " + begun.dump() + " " + outcome.last.dump());

        // The same start asked again (its first reply was lost) names the same job.
        const Json twice{{"cmd", "exec_start"}, {"line", cmd + " /d /c echo once"}, {"token", "retry-1"}};
        const auto first_start = table.handle("exec_start", twice);
        const auto second_start = table.handle("exec_start", twice);
        expect(first_start.value("ok", false) && id_of(first_start) == id_of(second_start), "a repeated start with its token is the same job");
        outcome = follow(table, id_of(first_start));
        expect(outcome.out == "once\r\n", "and the program ran once: [" + outcome.out + "]");

        // A job nobody reads any more is released: its record goes, the program runs on.
        begun = exec(ping + " -n 60 127.0.0.1");
        const auto released_id = id_of(begun);
        state = started(table, released_id);
        const DWORD released_pid = state.value("pid", 0u);
        const auto released = table.handle("job_release", Json{{"cmd", "job_release"}, {"job_id", released_id}});
        expect(released.value("released", false) && table.handle("job_status", Json{{"cmd", "job_status"}, {"job_id", released_id}}).value("error", "") == "job_not_found",
               "a released job has no record: " + released.dump());
        {
            jobs::Owned still(OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, released_pid));
            expect(still && WaitForSingleObject(still.get(), 0) == WAIT_TIMEOUT, "and its program still runs");
            TerminateProcess(still.get(), 1);  // the ping this test started
        }

        // Refusals.
        expect(table.handle("job_status", Json{{"cmd", "job_status"}, {"job_id", 1}}).value("error", "") == "job_not_found", "an unknown job is not found");
        expect(exec("").value("error", "") == "invalid_exec", "an empty command line is refused");
        expect(table.handle("exec_start", Json{{"cmd", "exec_start"}, {"line", 5}}).value("error", "") == "invalid_exec", "a command line that is no text is refused");
        expect(table.handle("exec_start", Json{{"cmd", "exec_start"}, {"line", "a"}, {"token", "no spaces"}}).value("error", "") == "invalid_exec", "a token with a space is refused");
        expect(table.handle("job_status", Json{{"cmd", "job_status"}, {"job_id", "x"}}).value("error", "") == "invalid_job_request", "a job id that is no number is refused");
        expect(table.handle("job_status", Json{{"cmd", "job_status"}, {"job_id", id_of(first_start)}, {"stdout_offset", 999999}}).value("error", "") == "invalid_offset",
               "an offset past the output is refused, not taken as an acknowledgement");
        const auto copy_request = [&](const char* direction, const std::string& leaf, const std::string& path) {
            return table.handle("copy_start", Json{{"cmd", "copy_start"}, {"share", share_id}, {"direction", direction}, {"name", leaf}, {"path", path}});
        };
        expect(table.handle("copy_start", Json{{"cmd", "copy_start"}, {"share", "22222222-2222-3333-4444-555555555555"}, {"direction", "to_vm"},
                                               {"name", "a"}, {"path", "C:\\a"}}).value("error", "") == "invalid_copy", "a copy through no share of this VM is refused");
        expect(copy_request("to_vm", "..\\a", "C:\\a").value("error", "") == "invalid_copy", "the share end of a copy is one name");
        expect(copy_request("to_vm", "a", "relative\\place").value("error", "") == "invalid_copy", "the place in the VM is a full path");

        // A copy into the VM: a file into a folder (its own name), a file as a new name (folders above it made), a
        // folder with what is in it; a link in it is not followed.
        write(share / L"note.txt", "from the host");
        fs::create_directories(share / L"tree" / L"inner");
        write(share / L"tree" / L"a.txt", "a");
        write(share / L"tree" / L"inner" / L"b.bin", std::string(300000, 'b'));
        const auto copy = [&](const char* direction, const std::wstring& leaf, const fs::path& path) {
            const auto begin = copy_request(direction, dbi::guest::workspace::utf8(leaf), dbi::guest::workspace::utf8(path.native()));
            if (!begin.value("ok", false)) return begin;
            return follow(table, begin.at("job_id").get<std::uint64_t>()).last;
        };
        auto copied = copy("to_vm", L"note.txt", vm);
        expect(copied.value("state", "") == "done" && copied.value("files", 0u) == 1u && copied.value("bytes", 0u) == 13u &&
                   text_of(vm / L"note.txt") == "from the host", "a file copied into a folder keeps its name: " + copied.dump());
        copied = copy("to_vm", L"note.txt", vm / L"new" / L"deeper" / L"renamed.txt");
        expect(copied.value("state", "") == "done" && text_of(vm / L"new" / L"deeper" / L"renamed.txt") == "from the host",
               "a file copied to a new name, the folders above it made: " + copied.dump());
        write(vm / L"note.txt", "older text that is longer");
        copied = copy("to_vm", L"note.txt", vm);
        expect(copied.value("state", "") == "done" && text_of(vm / L"note.txt") == "from the host", "a file that is already there is replaced");
        const bool linked = std::system(("mklink /J \"" + (share / L"tree" / L"link").string() + "\" \"" + vm.string() + "\" > nul 2>&1").c_str()) == 0;
        copied = copy("to_vm", L"tree", vm / L"");
        expect(copied.value("state", "") == "done" && copied.value("files", 0u) == 2u && copied.value("bytes", 0u) == 300001u &&
                   text_of(vm / L"tree" / L"a.txt") == "a" && fs::file_size(vm / L"tree" / L"inner" / L"b.bin") == 300000,
               "a folder is copied with what is in it: " + copied.dump());
        if (linked) {
            expect(!fs::exists(vm / L"tree" / L"link") && copied.value("skipped_links", 0u) == 1u, "a link in it is left out and counted: " + copied.dump());
            fs::remove(share / L"tree" / L"link");
        } else {
            ++skipped;
            std::cout << "skipped: a junction could not be made here, so the link rule was not exercised\n";
        }
        // A source that is not there: nothing is made in the VM for it.
        copied = copy("to_vm", L"missing.txt", vm / L"never" / L"made" / L"x.txt");
        expect(copied.value("state", "") == "failed" && copied.value("win32", 0u) == ERROR_FILE_NOT_FOUND && !fs::exists(vm / L"never"),
               "a copy that cannot begin makes no folder: " + copied.dump());
        // A file where a folder is to be made: said with that path.
        write(vm / L"blocked", "a file");
        fs::create_directories(share / L"blocked");
        write(share / L"blocked" / L"c.txt", "c");
        copied = copy("to_vm", L"blocked", vm / L"");
        expect(copied.value("state", "") == "failed" && copied.value("win32", 0u) == ERROR_DIRECTORY &&
                   copied.value("failed_path", "") == dbi::guest::workspace::utf8((vm / L"blocked").native()),
               "a file in the way of a folder is named: " + copied.dump());
        // Out of the VM, under the name the host chose; a source that is not there fails with its path.
        write(vm / L"result.txt", "from the vm");
        copied = copy("from_vm", L"item", vm / L"result.txt");
        expect(copied.value("state", "") == "done" && text_of(share / L"item") == "from the vm", "a file copied out of the VM lands under the host's name: " + copied.dump());
        // Read-only sources remain untouched, while outgoing staging copies can be cleaned after delivery.
        const auto readonly = [](const fs::path& path) { return (GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_READONLY) != 0; };
        write(vm / L"readonly.txt", "preserve the guest source");
        expect(SetFileAttributesW((vm / L"readonly.txt").c_str(), FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ARCHIVE) != FALSE,
               "the outgoing read-only fixture is prepared");
        copied = copy("from_vm", L"readonly-item", vm / L"readonly.txt");
        const bool outgoing_attributes = readonly(vm / L"readonly.txt") && !readonly(share / L"readonly-item") &&
            (GetFileAttributesW((share / L"readonly-item").c_str()) & FILE_ATTRIBUTE_ARCHIVE);
        SetFileAttributesW((vm / L"readonly.txt").c_str(), FILE_ATTRIBUTE_NORMAL);
        SetFileAttributesW((share / L"readonly-item").c_str(), FILE_ATTRIBUTE_NORMAL);
        expect(copied.value("state", "") == "done" && outgoing_attributes && text_of(share / L"readonly-item") == "preserve the guest source",
               "cp-out clears only the staging copy's read-only bit, keeping its other attributes and source: " + copied.dump());

        fs::create_directories(vm / L"readonly-tree" / L"inner");
        write(vm / L"readonly-tree" / L"inner" / L"note.txt", "nested read-only source");
        expect(SetFileAttributesW((vm / L"readonly-tree" / L"inner" / L"note.txt").c_str(), FILE_ATTRIBUTE_READONLY) != FALSE,
               "the nested read-only fixture is prepared");
        copied = copy("from_vm", L"readonly-tree-copy", vm / L"readonly-tree");
        const auto nested_source = vm / L"readonly-tree" / L"inner" / L"note.txt";
        const auto nested_copy = share / L"readonly-tree-copy" / L"inner" / L"note.txt";
        const bool nested_attributes = readonly(nested_source) && !readonly(nested_copy);
        SetFileAttributesW(nested_source.c_str(), FILE_ATTRIBUTE_NORMAL);
        SetFileAttributesW(nested_copy.c_str(), FILE_ATTRIBUTE_NORMAL);
        expect(copied.value("state", "") == "done" && nested_attributes && text_of(nested_copy) == "nested read-only source",
               "cp-out also leaves nested staging files writable without changing their sources: " + copied.dump());

        write(share / L"readonly-in.txt", "incoming read-only source");
        expect(SetFileAttributesW((share / L"readonly-in.txt").c_str(), FILE_ATTRIBUTE_READONLY) != FALSE,
               "the incoming read-only fixture is prepared");
        copied = copy("to_vm", L"readonly-in.txt", vm);
        const bool incoming_attributes = readonly(share / L"readonly-in.txt") && readonly(vm / L"readonly-in.txt");
        SetFileAttributesW((share / L"readonly-in.txt").c_str(), FILE_ATTRIBUTE_NORMAL);
        SetFileAttributesW((vm / L"readonly-in.txt").c_str(), FILE_ATTRIBUTE_NORMAL);
        expect(copied.value("state", "") == "done" && incoming_attributes && text_of(vm / L"readonly-in.txt") == "incoming read-only source",
               "cp-in preserves the source and destination read-only attributes: " + copied.dump());
        copied = copy("from_vm", L"item2", vm / L"missing.txt");
        expect(copied.value("state", "") == "failed" && copied.value("win32", 0u) == ERROR_FILE_NOT_FOUND && copied.contains("failed_path") &&
                   !fs::exists(share / L"item2"), "a missing source is a failed copy that names it: " + copied.dump());
        // A folder is never copied into itself (the share reached by another name).
        copied = copy("from_vm", L"backup", share);
        expect(copied.value("state", "") == "failed" && copied.value("win32", 0u) == ERROR_BAD_PATHNAME && !fs::exists(share / L"backup"),
               "a folder copied into itself is refused: " + copied.dump());

        // Into the VM too: a folder is not copied to a place inside itself.
        copied = copy("to_vm", L"tree", share / L"tree" / L"inner");
        expect(copied.value("state", "") == "failed" && copied.value("win32", 0u) == ERROR_BAD_PATHNAME && !fs::exists(share / L"tree" / L"inner" / L"tree"),
               "a folder copied into a folder of its own is refused: " + copied.dump());
        expect(jobs::detail::named_within(L"C:\\a", L"C:\\a") && jobs::detail::named_within(L"C:\\a\\", L"c:/A/b") && jobs::detail::named_within(L"C:\\", L"C:\\x") &&
                   !jobs::detail::named_within(L"C:\\a", L"C:\\ab") && !jobs::detail::named_within(L"C:\\a\\b", L"C:\\a") && !jobs::detail::named_within(L"", L"C:\\a"),
               "which path lies within which, by the names alone");
        // Where no identity can be read (here: folders that are not there) the rule itself answers by the names. The
        // copies above are refused by identity as well, so they do not show that the rule asks the names at all.
        const std::wstring absent = (scratch / L"not-there" / L"a").native();
        expect(jobs::detail::lies_within(absent, absent + L"\\b") && jobs::detail::lies_within(absent, absent) && !jobs::detail::lies_within(absent, absent + L"b"),
               "a place inside a folder is found by name where the file system gives no identity");
        if (linked) {
            // The same folder under another name (a junction above it) is still the same folder.
            const fs::path alias = scratch / L"alias";
            if (std::system(("mklink /J \"" + alias.string() + "\" \"" + scratch.string() + "\" > nul 2>&1").c_str()) == 0) {
                copied = copy("from_vm", L"backup2", alias / L"share");
                RemoveDirectoryW(alias.c_str());  // the junction itself, before anything walks this folder
                expect(copied.value("state", "") == "failed" && copied.value("win32", 0u) == ERROR_BAD_PATHNAME && !fs::exists(share / L"backup2"),
                       "a folder copied into itself under another name is refused: " + copied.dump());
            } else {
                ++skipped;
                std::cout << "skipped: a junction above the share could not be made here, so the other-name rule was not exercised\n";
            }
            // What is asked for is itself a link: said, not followed.
            if (std::system(("mklink /J \"" + (share / L"toplink").string() + "\" \"" + vm.string() + "\" > nul 2>&1").c_str()) == 0) {
                copied = copy("to_vm", L"toplink", vm / L"through-a-link");
                RemoveDirectoryW((share / L"toplink").c_str());
                expect(copied.value("state", "") == "failed" && copied.value("win32", 0u) == ERROR_CANT_ACCESS_FILE && !fs::exists(vm / L"through-a-link"),
                       "a link asked for by name is refused: " + copied.dump());
            } else {
                ++skipped;
                std::cout << "skipped: a junction in the share could not be made here, so the link-by-name rule was not exercised\n";
            }
        }

        // A copy can be cancelled: many small files, a kill right after the start.
        fs::create_directories(share / L"many");
        for (int k = 0; k < 3000; ++k) write(share / L"many" / (L"f" + std::to_wstring(k) + L".txt"), "x");
        const auto many = copy_request("to_vm", "many", dbi::guest::workspace::utf8((vm / L"").native()));
        const auto cancel = table.handle("job_kill", Json{{"cmd", "job_kill"}, {"job_id", id_of(many)}});
        const auto cancelled = follow(table, id_of(many)).last;
        expect(cancel.value("ok", false) && cancelled.value("state", "") == "cancelled" && cancelled.value("files", 3000u) < 3000u,
               "a cancelled copy stops between files: " + cancelled.dump());

        // Records. As many running jobs as are kept: one more is refused and none of them is lost.
        {
            jobs::Table busy(share_root, one_name, L"");
            std::vector<std::uint64_t> running;
            for (std::size_t k = 0; k < jobs::kMaxJobs; ++k) {
                const auto one = busy.handle("exec_start", Json{{"cmd", "exec_start"}, {"line", ping + " -n 60 127.0.0.1"}});
                expect(one.value("ok", false), "running job " + std::to_string(k) + ": " + one.dump());
                running.push_back(id_of(one));
            }
            const auto extra = busy.handle("exec_start", Json{{"cmd", "exec_start"}, {"line", ping + " -n 60 127.0.0.1"}});
            expect(extra.value("error", "") == "jobs_full", "with every record running one more start is refused: " + extra.dump());
            expect(busy.handle("job_status", Json{{"cmd", "job_status"}, {"job_id", running.front()}, {"max_bytes", 0}}).value("ok", false),
                   "and the first of them still has its record");
            for (const auto id : running) busy.handle("job_kill", Json{{"cmd", "job_kill"}, {"job_id", id}});
            for (const auto id : running) expect(follow(busy, id, 20000).settled, "every one of them ends on its kill");
        }
        // Which record makes room: one whose end was read goes before an older one nobody has read yet.
        {
            jobs::Table order(share_root, one_name, L"");
            const auto unread_id = id_of(order.handle("exec_start", Json{{"cmd", "exec_start"}, {"line", cmd + " /d /c echo kept"}}));
            Json unread;
            for (const ULONGLONG deadline = GetTickCount64() + 10000; GetTickCount64() < deadline;) {
                unread = order.handle("job_status", Json{{"cmd", "job_status"}, {"job_id", unread_id}, {"max_bytes", 0}});
                if (unread.value("state", "") == "exited" && unread.value("stdout_closed", false) && unread.value("stderr_closed", false)) break;
                Sleep(20);
            }
            expect(unread.value("state", "") == "exited" && unread.value("stdout_closed", false), "a program ended and nobody read its output: " + unread.dump());
            std::uint64_t first_read = 0;
            for (std::size_t k = 0; k < jobs::kMaxJobs + 2; ++k) {
                const auto begin = order.handle("copy_start", Json{{"cmd", "copy_start"}, {"share", share_id}, {"direction", "to_vm"}, {"name", "note.txt"},
                                                                    {"path", dbi::guest::workspace::utf8((vm / L"order.txt").native())}});
                expect(begin.value("ok", false), "copy " + std::to_string(k) + " for the order of records: " + begin.dump());
                expect(follow(order, id_of(begin)).last.value("state", "") == "done", "and it is done and read");
                if (!k) first_read = id_of(begin);
            }
            expect(order.handle("job_status", Json{{"cmd", "job_status"}, {"job_id", unread_id}, {"max_bytes", 0}}).value("ok", false),
                   "the unread job still has its record although it is the oldest");
            expect(order.handle("job_status", Json{{"cmd", "job_status"}, {"job_id", first_read}}).value("error", "") == "job_not_found",
                   "and a newer job whose end was read made room instead");
        }
        // More finished jobs than are kept: the oldest ones whose end was read make room and are then not found.
        std::uint64_t first = 0;
        for (std::size_t k = 0; k < jobs::kMaxJobs + 4; ++k) {
            const auto one = copy("to_vm", L"note.txt", vm / L"again.txt");
            expect(one.value("state", "") == "done", "copy " + std::to_string(k) + " of many: " + one.dump());
            if (!k) first = one.at("job_id").get<std::uint64_t>();
        }
        expect(table.handle("job_status", Json{{"cmd", "job_status"}, {"job_id", first}}).value("error", "") == "job_not_found",
               "finished jobs whose end was read make room for new ones");
        std::cout << "agent jobs: " << checks << " checks passed" << (skipped ? ", " + std::to_string(skipped) + " skipped" : "") << "\n";
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << "\n";
        result = 1;
    }
    if (!scratch.empty()) {
        std::error_code ignored;
        fs::remove_all(scratch, ignored);
    }
    return result;
}
