#include "runtime/workspace.hpp"
#include <array>

namespace dbi::workspace {
namespace {
std::wstring quote(std::wstring_view text) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (const wchar_t c : text) {
        if (c == L'\\') { ++slashes; continue; }
        result.append(slashes * (c == L'"' ? 2 : 1), L'\\');
        slashes = 0;
        if (c == L'"') result += L'\\';
        result += c;
    }
    result.append(slashes * 2, L'\\');
    return result + L"\"";
}
struct Attributes {
    std::vector<unsigned char> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
    explicit Attributes(const std::array<HANDLE, 2>& handles) {
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        storage.resize(bytes);
        list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes)) {
            list = nullptr;
            throw Error("control_launch_failed", "Could not initialize child handle allowlist");
        }
        if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                const_cast<HANDLE*>(handles.data()), sizeof(handles), nullptr, nullptr)) {
            DeleteProcThreadAttributeList(list);
            list = nullptr;
            throw Error("control_launch_failed", "Could not set child handle allowlist");
        }
    }
    ~Attributes() { if (list) DeleteProcThreadAttributeList(list); }
};
Json execute(const std::vector<std::wstring>& arguments, std::stop_token stop) {
    if (stop.stop_requested()) throw Error("workspace_stopping", "Guest command cancelled");
    const auto exe = executable_directory() / L"GuestControl.exe";
    auto command = quote(exe.native());
    for (const auto& argument : arguments) command += L" " + quote(argument);
    if (command.size() >= 32767) throw Error("invalid_action", "Guest command exceeds Windows command line limit");
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE raw_read = nullptr, raw_write = nullptr;
    if (!CreatePipe(&raw_read, &raw_write, &security, 0))
        throw Error("control_launch_failed", "Could not create guest control output pipe");
    Handle read(raw_read), write(raw_write);
    if (!SetHandleInformation(read.get(), HANDLE_FLAG_INHERIT, 0))
        throw Error("control_launch_failed", "Could not protect broker-side pipe");
    Handle null_input(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 &security, OPEN_EXISTING, 0, nullptr));
    if (!null_input) throw Error("control_launch_failed", "Could not create child stdin");
    Attributes attributes({write.get(), null_input.get()});
    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        throw Error("control_launch_failed", "Could not contain guest control helper");
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.StartupInfo.wShowWindow = SW_HIDE;
    startup.StartupInfo.hStdInput = null_input.get();
    startup.StartupInfo.hStdOutput = write.get();
    startup.StartupInfo.hStdError = write.get();
    startup.lpAttributeList = attributes.list;
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
            CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
            nullptr, nullptr, &startup.StartupInfo, &child))
        throw Error("control_launch_failed", "Could not start the packaged GuestControl helper");
    Handle process(child.hProcess), thread(child.hThread);
    if (!AssignProcessToJobObject(job.get(), process.get())) {
        TerminateProcess(process.get(), 1); // only this still-suspended, just-created child
        WaitForSingleObject(process.get(), 2000);
        throw Error("control_launch_failed", "Could not contain the new helper process");
    }
    if (ResumeThread(thread.get()) == static_cast<DWORD>(-1))
        throw Error("control_launch_failed", "Could not resume the new helper");
    write = Handle();
    const auto deadline = GetTickCount64() + 7000;
    std::string output;
    DWORD code = STILL_ACTIVE;
    for (;;) {
        if (stop.stop_requested()) throw Error("workspace_stopping", "Guest command cancelled");
        if (GetTickCount64() >= deadline) throw Error("guest_command_timeout", "Guest command exceeded 7 seconds; helper termination requested");
        DWORD available = 0;
        const BOOL readable = PeekNamedPipe(read.get(), nullptr, 0, nullptr, &available, nullptr);
        if (readable && available) {
            std::array<char, 8192> bytes{};
            DWORD received = 0;
            if (!ReadFile(read.get(), bytes.data(), (std::min)(available, static_cast<DWORD>(bytes.size())), &received, nullptr))
                throw Error("guest_reply_failed", "Could not read helper reply");
            output.append(bytes.data(), received);
            // A job status carries up to 192 KiB of each output stream as base64 (guest_jobs.hpp kMaxChunk).
            if (output.size() > 768 * 1024) throw Error("guest_reply_limit", "Guest reply exceeded 768 KiB");
            continue;
        }
        if (!GetExitCodeProcess(process.get(), &code)) throw Error("guest_reply_failed", "Could not query helper exit status");
        if (code != STILL_ACTIVE) {
            // The child may have written and exited between our first peek and
            // its exit-status query. Drain again before accepting EOF.
            DWORD remaining = 0;
            if (PeekNamedPipe(read.get(), nullptr, 0, nullptr, &remaining, nullptr) && remaining) continue;
            break;
        }
        Sleep(10);
    }
    if (output.empty()) throw Error("guest_reply_failed", "Helper returned no reply");
    Json reply;
    try { reply = Json::parse(output); }
    catch (const Json::exception&) { throw Error("guest_reply_failed", "Helper reply was not one JSON object"); }
    if (!reply.is_object()) throw Error("guest_reply_failed", "Guest reply was not an object");
    const bool ok = code == 0 && !reply.contains("error") && reply.value("ok", true);
    return {{"acknowledged", ok}, {"helper_exit_code", code}, {"reply", reply}};
}
}
std::vector<std::wstring> guest_control_arguments(const Json& action, const std::wstring& capture_file) {
    std::vector<std::wstring> args;
    const auto cmd = action.at("cmd").get<std::string>();
    if (action.contains("hwnd"))
        args.insert(args.end(), {L"--target", std::to_wstring(action.at("hwnd").get<uint64_t>()),
                                std::to_wstring(action.at("pid").get<uint64_t>())});
    if (cmd == "capture") {
        args.insert(args.end(), {L"--capture", capture_file});
    } else if (cmd == "type" || cmd == "run") {
            args.insert(args.end(), {cmd == "type" ? L"--type" : L"--run",
                                    wide(action.at(cmd == "type" ? "text" : "exe").get<std::string>())});
        } else if (cmd == "click" || cmd == "move") {
            // validate_action admitted the epoch only on an untargeted click/move and the frame size
            // only on a window click (after --target above).
            if (action.contains("epoch"))
                args.insert(args.end(), {L"--epoch", std::to_wstring(action.at("epoch").get<uint64_t>())});
            if (action.contains("frame_width"))
                args.insert(args.end(), {L"--frame", std::to_wstring(action.at("frame_width").get<uint64_t>()),
                                        std::to_wstring(action.at("frame_height").get<uint64_t>())});
            // count 2 (validate_action: screen only) is GuestControl's protocol-3 --dblclick.
            const bool twice = cmd == "click" && action.value("count", 1) == 2;
            args.insert(args.end(), {twice ? L"--dblclick" : cmd == "click" ? L"--click" : L"--move",
                                    std::to_wstring(action.at("x").get<int>()), std::to_wstring(action.at("y").get<int>())});
            // validate_action admitted a button only on a single screen click.
            if (cmd == "click" && !twice && action.value("button", std::string("left")) == "right") args.push_back(L"right");
        } else if (cmd == "scroll" || cmd == "drag") {
            if (action.contains("epoch"))
                args.insert(args.end(), {L"--epoch", std::to_wstring(action.at("epoch").get<uint64_t>())});
            const auto number = [&](const char* key) { return std::to_wstring(action.at(key).get<int>()); };
            if (cmd == "scroll") {
                args.insert(args.end(), {L"--scroll", number("x"), number("y"), number("delta")});
                if (action.value("horizontal", false)) args.push_back(L"h");
            } else {
                args.insert(args.end(), {L"--drag", number("x"), number("y"), number("x2"), number("y2")});
            }
        } else if (cmd == "keys") {
            // Three-digit codes: GuestControl reads a single digit as that digit's key, so 9 (Tab) is "009".
            std::wstring chord;
            for (const auto& vk : action.at("vks")) {
                wchar_t code[8]{};
                swprintf_s(code, L"%03d", vk.get<int>());
                chord += (chord.empty() ? L"" : L"+") + std::wstring(code);
            }
            args.insert(args.end(), {L"--keys", chord});
        } else if (cmd == "clipboard_set") {
            args.insert(args.end(), {L"--clip-set", wide(action.at("text").get<std::string>())});  // the VM's clipboard
        } else if (cmd == "clipboard_get") {
            args.push_back(L"--clip-get");
        } else if (cmd == "network") {
            args.push_back(L"--network");  // the broker admits it only for a proxy workspace with a running listener
        } else if (cmd == "mount") {
            if (action.contains("file"))
                args.insert(args.end(), {L"--mount-file", wide(action.at("share").get<std::string>()), wide(action.at("name").get<std::string>()),
                                         wide(action.at("file").get<std::string>())});
            else
                args.insert(args.end(), {L"--mount", wide(action.at("share").get<std::string>()), wide(action.at("name").get<std::string>())});
        } else if (cmd == "exec_start" || cmd == "copy_start" || cmd == "job_status" || cmd == "job_kill" || cmd == "job_release") {
            // The job family goes as its validated JSON object (GuestControl --request parses it again).
            args.insert(args.end(), {L"--request", wide(action.dump())});
        } else if (cmd == "key") {
            args.insert(args.end(), {L"--key", std::to_wstring(action.at("vk").get<int>())});
            if (!action.at("down").get<bool>()) args.push_back(L"up");
        } else if (cmd == "viewer_credential") {
            args.push_back(L"--viewer-credential");  // reply carries the one-time password; returned to the caller only
            if (action.contains("account")) args.push_back(L"console");  // validate_action admits only "console"
        } else if (cmd == "viewer_logoff") {
            args.push_back(L"--viewer-logoff");  // logs the viewer account's session off (D-20261024-01)
        } else if (cmd == "viewer_detach") {
            args.push_back(L"--viewer-detach");  // keeps the console account's session, re-keys it (D-20261029-01)
        } else if (cmd == "console_logoff") {
            args.push_back(L"--console-logoff");  // logs the console account's session off (D-20261104-04)
        } else if (cmd == "console_logon") {
            args.push_back(L"--console-logon");  // the console account's own autologon (D-20261105-03 (b))
            if (action.value("accept_unverified_part", false)) args.push_back(L"accept-unverified");  // D-20261129-01
        } else args.push_back(cmd == "windows" ? L"--win" : cmd == "display" ? L"--display" : L"--info");
    return args;
}
Controller native_controller(const fs::path& root) {
    return [root](const Json& record, const Json& action, std::stop_token stop) {
        validate_action(action);
        const auto id = record.at("id").get<std::string>();
        const auto container = record.at("container_id").get<std::string>();
        if (!valid_id(id) || !valid_id(container)) throw Error("workspace_not_owned", "Invalid owned workspace identity");
        std::vector<std::wstring> args{L"--vmid", wide(container), L"--accept-timeout-ms", L"3000"};
        const auto cmd = action.at("cmd").get<std::string>();
        fs::path frame;
        if (cmd == "capture") {
            const auto frames = root / L"workspaces" / wide(id);
            const auto attributes = GetFileAttributesW(frames.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
                throw Error("unsafe_capture_path", "Capture directory cannot be a reparse point");
            fs::create_directories(frames);
            frame = frames / (wide(new_id()) + L".png");
        }
        const auto command = guest_control_arguments(action, frame.native());
        args.insert(args.end(), command.begin(), command.end());
        auto result = execute(args, stop);
        result["workspace_id"] = id;
        result["container_id"] = container;
        result["action"] = cmd;
        result["task_completed"] = false; // start/input acknowledgement is not application exit or file-save acceptance
        if (!frame.empty() && result.at("acknowledged") == true) {
            if (!fs::is_regular_file(frame) || fs::file_size(frame) == 0)
                throw Error("capture_not_saved", "Guest frame was not written");
            result["frame"] = path_utf8(frame);
        }
        return result;
    };
}
}
