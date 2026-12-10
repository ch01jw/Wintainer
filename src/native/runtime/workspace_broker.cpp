#include "runtime/workspace_broker.hpp"
#include "runtime/broker_launch.hpp"
#include "runtime/workspace_image.hpp"
#include "runtime/workspace_view.hpp"
#include "runtime/workspace_viewer.hpp"
#include <sddl.h>
#include <aclapi.h>
#include <array>
#include <cwctype>
#include <iostream>
#include <mutex>
#include <set>

namespace dbi::workspace {
namespace {
constexpr DWORD kMaxMessage = 1024 * 1024;
constexpr DWORD kIoTimeout = 10000;
// --report FILE of viewer and desktop-logon: the result (or the error) also goes to a new file, so a caller can
// start them without redirecting - and so without handing its own output handles to a long-lived child. A new
// file only (never an existing one); a failure is said on stderr, the result still on stdout. ASCII JSON (\u
// escapes): Windows PowerShell 5.1 reads a BOM-less file in the ANSI code page, and the close path can carry
// Korean window titles.
void write_report_file(const fs::path& report, const Json& value) {
    if (report.empty()) return;
    Handle file(CreateFileW(report.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    const auto text = value.dump(2, ' ', true) + "\n";
    DWORD written = 0, error = ERROR_SUCCESS;
    if (!file) error = GetLastError();
    else if (!WriteFile(file.get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr)) error = GetLastError();
    else if (written != text.size()) error = ERROR_WRITE_FAULT;
    else if (!FlushFileBuffers(file.get())) error = GetLastError();
    if (error != ERROR_SUCCESS) std::cerr << "{\"report_write_failed\":" << error << "}\n";
}
struct LocalMemory {
    void* p = nullptr;
    ~LocalMemory() { if (p) LocalFree(p); }
};
Identity token_identity(HANDLE token) {
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    if (!bytes) throw Error("identity_failed", "Could not size token user");
    std::vector<unsigned char> user(bytes);
    if (!GetTokenInformation(token, TokenUser, user.data(), bytes, &bytes))
        throw Error("identity_failed", "Could not read token user");
    LocalMemory text;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid,
                                reinterpret_cast<LPWSTR*>(&text.p)))
        throw Error("identity_failed", "Could not format token user");
    Identity result{utf8(static_cast<wchar_t*>(text.p)), 0};
    bytes = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &bytes);
    if (!bytes) throw Error("identity_failed", "Could not size integrity label");
    std::vector<unsigned char> label(bytes);
    if (!GetTokenInformation(token, TokenIntegrityLevel, label.data(), bytes, &bytes))
        throw Error("identity_failed", "Could not read integrity label");
    const auto sid = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(label.data())->Label.Sid;
    if (!IsValidSid(sid) || !*GetSidSubAuthorityCount(sid))
        throw Error("identity_failed", "Invalid integrity label");
    result.integrity = *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1);
    return result;
}
Identity client_identity(HANDLE pipe) {
    // Microsoft requires refusing the request if impersonation fails. Reading the
    // token is the only operation performed while impersonating.
    if (!ImpersonateNamedPipeClient(pipe)) throw Error("authentication_failed", "Pipe impersonation failed");
    struct Revert {
        ~Revert() { if (!RevertToSelf()) std::terminate(); }
    } revert;
    HANDLE raw = nullptr;
    if (!OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &raw))
        throw Error("authentication_failed", "Could not query authenticated pipe token");
    Handle token(raw);
    return token_identity(token.get());
}
fs::path normalized_root(const fs::path& root) {
    if (!root.is_absolute() || root == root.root_path())
        throw Error("invalid_root", "Use an absolute, dedicated runtime directory");
    const auto path = root.lexically_normal();
    // Reject junctions/symlinks instead of traversing into a different owner/store.
    for (auto p = path; !p.empty(); p = p.parent_path()) {
        const DWORD attributes = GetFileAttributesW(p.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw Error("unsafe_root", "Runtime paths cannot traverse reparse points");
        if (p == p.root_path()) break;
    }
    return path;
}
void prepare_root(const fs::path& root, const Identity& owner) {
    const auto path = normalized_root(root);
    const auto marker = path / L"owner.json";
    if (!fs::exists(path)) {
        if (!fs::is_directory(path.parent_path())) throw Error("invalid_root", "Runtime parent directory must already exist");
        LocalMemory sd;
        const auto sddl = L"O:" + wide(owner.sid) + L"D:P(A;OICI;FA;;;" + wide(owner.sid) +
            L")(A;OICI;FA;;;SY)S:(ML;OICI;NW;;;S-1-16-" + std::to_wstring(owner.integrity) + L")";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                reinterpret_cast<PSECURITY_DESCRIPTOR*>(&sd.p), nullptr))
            throw Error("root_acl_failed", "Could not build runtime ACL");
        SECURITY_ATTRIBUTES sa{sizeof(sa), sd.p, FALSE};
        if (!CreateDirectoryW(path.c_str(), &sa)) throw Error("root_create_failed", "Could not create private runtime directory");
        write_new_json(marker, {{"kind", "dbi.workspace-owner"}, {"sid", owner.sid}, {"schema_version", 1}});
    }
    const auto identity = read_json(marker);
    const auto marker_attributes = GetFileAttributesW(marker.c_str());
    if (marker_attributes == INVALID_FILE_ATTRIBUTES || (marker_attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        identity.value("kind", "") != "dbi.workspace-owner" || identity.value("sid", "") != owner.sid ||
        identity.value("schema_version", 0) != 1)
        throw Error("root_owner_mismatch", "This is not this user's runtime directory");
    for (const auto* directory : {L"workspaces", L"images"}) {
        const auto child = path / directory;
        normalized_root(child);
    }
}
Handle private_store_lock(const fs::path& root, const Identity& owner) {
    PSID actual_owner = nullptr;
    PACL dacl = nullptr, sacl = nullptr;
    LocalMemory sd;
    const DWORD queried = GetNamedSecurityInfoW(root.c_str(), SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION,
        &actual_owner, nullptr, &dacl, &sacl, reinterpret_cast<PSECURITY_DESCRIPTOR*>(&sd.p));
    if (queried != ERROR_SUCCESS || !actual_owner || !dacl)
        throw Error("unsafe_root_acl", "Could not verify runtime ownership and private ACL");
    LocalMemory expected, system;
    if (!ConvertStringSidToSidW(wide(owner.sid).c_str(), reinterpret_cast<PSID*>(&expected.p)) ||
        !ConvertStringSidToSidW(L"S-1-5-18", reinterpret_cast<PSID*>(&system.p)) ||
        !EqualSid(actual_owner, expected.p))
        throw Error("unsafe_root_acl", "Runtime directory is owned by a different principal");
    SECURITY_DESCRIPTOR_CONTROL controls{};
    DWORD revision = 0;
    if (!GetSecurityDescriptorControl(sd.p, &controls, &revision) || !(controls & SE_DACL_PROTECTED))
        throw Error("unsafe_root_acl", "Runtime directory must have a protected ACL");
    for (DWORD i = 0; i < dacl->AceCount; ++i) {
        void* raw = nullptr;
        if (!GetAce(dacl, i, &raw)) throw Error("unsafe_root_acl", "Cannot read directory ACL");
        const auto* header = static_cast<ACE_HEADER*>(raw);
        if (header->AceType == ACCESS_DENIED_ACE_TYPE) continue;
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE)
            throw Error("unsafe_root_acl", "Unsupported runtime ACL entry");
        const auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
        auto* sid = const_cast<DWORD*>(&ace->SidStart);
        if (!EqualSid(sid, expected.p) && !EqualSid(sid, system.p))
            throw Error("unsafe_root_acl", "Runtime ACL grants access to another principal");
    }
    bool label_ok = false;
    if (sacl) for (DWORD i = 0; i < sacl->AceCount; ++i) {
        void* raw = nullptr;
        if (!GetAce(sacl, i, &raw)) throw Error("unsafe_root_acl", "Cannot read integrity ACL");
        const auto* header = static_cast<ACE_HEADER*>(raw);
        if (header->AceType != SYSTEM_MANDATORY_LABEL_ACE_TYPE) continue;
        const auto* ace = static_cast<SYSTEM_MANDATORY_LABEL_ACE*>(raw);
        auto* sid = const_cast<DWORD*>(&ace->SidStart);
        if (IsValidSid(sid) && *GetSidSubAuthorityCount(sid)) {
            const auto level = *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1);
            label_ok = level >= owner.integrity && (ace->Mask & SYSTEM_MANDATORY_LABEL_NO_WRITE_UP);
        }
    }
    if (!label_ok) throw Error("unsafe_root_acl", "Runtime integrity label permits lower-integrity writes");
    // Windows share exclusion follows the actual file identity, including short
    // names/trailing-dot aliases, not the spelling used to name the pipe.
    const auto path = root / L"broker.lock";
    Handle lock(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!lock) throw Error("store_locked", "A broker already owns this physical runtime store, or its lock is inaccessible");
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(lock.get(), &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw Error("unsafe_root", "Store lock must be an ordinary file");
    return lock;
}
void transfer(HANDLE pipe, void* buffer, DWORD length, bool writing, ULONGLONG deadline) {
    auto* cursor = static_cast<unsigned char*>(buffer);
    while (length) {
        Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!event) throw Error("ipc_failed", "Could not create I/O event");
        OVERLAPPED operation{};
        operation.hEvent = event.get();
        DWORD done = 0;
        const BOOL immediate = writing ? WriteFile(pipe, cursor, length, &done, &operation)
                                      : ReadFile(pipe, cursor, length, &done, &operation);
        if (!immediate) {
            if (GetLastError() != ERROR_IO_PENDING) throw Error("ipc_disconnected", "Pipe closed or I/O failed");
            const auto now = GetTickCount64();
            const DWORD remain = now < deadline ? static_cast<DWORD>(deadline - now) : 0;
            if (WaitForSingleObject(event.get(), remain) != WAIT_OBJECT_0) {
                CancelIoEx(pipe, &operation);
                // CancelIoEx is asynchronous. Keep the OVERLAPPED and buffer alive
                // until completion, including the ERROR_NOT_FOUND completion race.
                GetOverlappedResult(pipe, &operation, &done, TRUE);
                throw Error("ipc_timeout", "Pipe request exceeded its deadline");
            }
            if (!GetOverlappedResult(pipe, &operation, &done, FALSE))
                throw Error("ipc_disconnected", "Pipe I/O did not complete");
        }
        if (!done) throw Error("ipc_disconnected", "Pipe made no progress");
        cursor += done;
        length -= done;
    }
}
Json receive(HANDLE pipe, ULONGLONG deadline) {
    DWORD bytes = 0;
    transfer(pipe, &bytes, sizeof(bytes), false, deadline);
    if (!bytes || bytes > kMaxMessage) throw Error("message_limit", "Pipe message must be 1 byte to 1 MiB");
    std::string body(bytes, '\0');
    transfer(pipe, body.data(), bytes, false, deadline);
    return Json::parse(body, [](int depth, Json::parse_event_t, Json&) {
        if (depth > 32) throw Error("message_depth", "Pipe JSON nesting exceeds 32");
        return true;
    });
}
void send(HANDLE pipe, const Json& document, ULONGLONG deadline) {
    auto body = document.dump(); // UTF-8, never an ANSI/ASCII conversion
    if (body.empty() || body.size() > kMaxMessage) throw Error("message_limit", "Reply exceeds 1 MiB");
    DWORD length = static_cast<DWORD>(body.size());
    transfer(pipe, &length, sizeof(length), true, deadline);
    transfer(pipe, body.data(), length, true, deadline);
}
void reply(HANDLE pipe, const Json& document, ULONGLONG deadline) {
    send(pipe, document, deadline);
    unsigned char acknowledged = 0;
    transfer(pipe, &acknowledged, 1, false, GetTickCount64() + 1000);
    if (acknowledged != 6) throw Error("ipc_protocol", "Expected receipt acknowledgement");
}
std::wstring executable() {
    std::array<wchar_t, 32768> buffer{};
    const auto count = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (!count || count >= buffer.size()) throw Error("executable_path_failed", "Could not locate dbictl");
    return std::wstring(buffer.data(), count);
}
}  // namespace (reopened below)
// SHA-256 of this dbictl.exe, read once. A broker started by another build keeps that build's rules for as
// long as it runs (lab 2026-11-02: an older broker answered a newer client's retirement with the old rule).
std::string own_binary_sha256() {
    // Kept once read; a failed read is not kept (the next call reads again) and throws, so neither side
    // ever compares an empty identity.
    static std::mutex lock;
    static std::string sha256;
    std::lock_guard guard(lock);
    if (sha256.empty()) {
        const auto identity = file_identity(fs::path(executable()));
        if (!identity.contains("sha256") || !identity["sha256"].is_string() || identity["sha256"].get<std::string>().empty())
            throw Error("executable_identity_failed", "Could not hash this dbictl.exe");
        sha256 = identity["sha256"].get<std::string>();
    }
    return sha256;
}
namespace {
void await_native_broker(const fs::path& root, const fs::path& report) {
    // This query does not start a VM. A timeout/cancel must never retry the launch.
    Json response;
    const auto deadline = GetTickCount64() + 90000;
    for (;;) {
        try {
            response = call_broker(root, {{"method", "broker_context"}, {"client_binary", own_binary_sha256()}}, 500);
            break;
        } catch (const Error& error) {
            // The pipe exists before the broker serves it (the store lock, the binary hash and the Manager, which
            // reads every workspace record, come first). A root with many records answers later than one
            // 500 ms query waits (lab 2026-11-15, 189 records: ipc_timeout). The query is repeated, never the launch.
            if (error.code() != "broker_unavailable" && error.code() != "broker_busy" && error.code() != "ipc_timeout" &&
                error.code() != "ipc_disconnected")
                throw;
            if (!report.empty() && fs::exists(report)) {
                const auto outcome = read_json(report);
                if (!outcome.value("ok", false)) throw Error("broker_launch_context_failed", outcome.dump());
            }
            if (GetTickCount64() >= deadline) throw;
        }
    }
    if (!response.value("ok", false))
        throw Error("broker_launch_handshake_failed", response.dump());
    const auto& result = response.at("result");
    if (result.value("in_job", true) || result.value("integrity_rid", 0u) != SECURITY_MANDATORY_HIGH_RID ||
        result.value("user_sid", "") != current_identity().sid || result.value("binary_sha256", "") != own_binary_sha256())
        throw Error("broker_launch_handshake_failed", "Broker execution context or build does not match; no VM request sent");
}
}
Identity current_identity() {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw))
        throw Error("identity_failed", "Could not open process token");
    Handle token(raw);
    return token_identity(token.get());
}
bool authorized(const Identity& owner, const Identity& peer) {
    return !owner.sid.empty() && owner.sid == peer.sid && peer.integrity >= owner.integrity;
}
std::wstring pipe_name(const fs::path& root, const Identity& owner) {
    auto path = normalized_root(root).native();
    for (auto& c : path) c = static_cast<wchar_t>(std::towlower(c));
    return LR"(\\.\pipe\dbi-workspace-)" + wide(sha256(owner.sid + "|" + utf8(path)));
}
Json call_broker(const fs::path& root, const Json& request, DWORD timeout_ms) {
    const auto owner = current_identity();
    const auto name = pipe_name(root, owner);
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    Handle pipe;
    for (;;) {
        pipe = Handle(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                         FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
        if (pipe) break;
        const auto error = GetLastError();
        // Anything but busy/missing (for example access denied on a pipe another identity
        // owns) is its own failure, not absence: callers must not launch or report "gone".
        if (error != ERROR_PIPE_BUSY && error != ERROR_FILE_NOT_FOUND)
            throw Error("broker_open_failed", "Could not open workspace broker: " + hex_code(error));
        // A broker serving another client (one pipe instance) is alive; say so, rather than
        // "unavailable", which callers take as "nobody is listening".
        if (GetTickCount64() >= deadline)
            throw Error(error == ERROR_PIPE_BUSY ? "broker_busy" : "broker_unavailable",
                        error == ERROR_PIPE_BUSY ? "Workspace broker is serving another client" : "No workspace broker is listening");
        WaitNamedPipeW(name.c_str(), 50);
        Sleep(10);
    }
    // Authenticate the server too; do not send a request to a name squatter.
    ULONG pid = 0;
    if (!GetNamedPipeServerProcessId(pipe.get(), &pid)) throw Error("authentication_failed", "Could not identify broker process");
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    HANDLE raw = nullptr;
    if (!process || !OpenProcessToken(process.get(), TOKEN_QUERY, &raw))
        throw Error("authentication_failed", "Could not query broker owner");
    Handle token(raw);
    const auto server = token_identity(token.get());
    if (!authorized(owner, server)) throw Error("authentication_failed", "Broker is not owned by this user at this integrity level");
    send(pipe.get(), request, deadline);
    const auto response = receive(pipe.get(), deadline);
    unsigned char acknowledged = 6;
    transfer(pipe.get(), &acknowledged, 1, true, deadline);
    return response;
}
int serve_broker(const fs::path& root, Runner runner, std::stop_token stop, Controller controller, ResponseObserver before_response, ShareFactory shares,
                 Reconciler reconciler) {
    const auto owner = current_identity();
    const auto name = pipe_name(root, owner);
    LocalMemory sd;
    const auto sddl = L"D:P(A;;GA;;;" + wide(owner.sid) + L")";
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
            reinterpret_cast<PSECURITY_DESCRIPTOR*>(&sd.p), nullptr))
        throw Error("pipe_acl_failed", "Could not create owner-only pipe ACL");
    SECURITY_ATTRIBUTES sa{sizeof(sa), sd.p, FALSE};
    Handle pipe(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 65536, kIoTimeout, &sa));
    if (!pipe) throw Error("broker_exists", "Could not exclusively own the broker pipe");
    prepare_root(root, owner);
    Handle directory(CreateFileW(root.c_str(), FILE_READ_ATTRIBUTES | READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!directory) throw Error("store_locked", "Could not pin runtime directory against rename");
    auto store_lock = private_store_lock(root, owner);
    fs::create_directories(root / L"images");
    const auto broker_binary = own_binary_sha256();
    Manager manager(normalized_root(root), owner.sid, std::move(runner), std::move(controller), std::move(shares),
                    std::move(reconciler));
    for (;;) {
        if (stop.stop_requested()) return 0;
        Handle connected(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!connected) { Sleep(100); continue; } // keep independent VM holders alive
        OVERLAPPED operation{};
        operation.hEvent = connected.get();
        if (!ConnectNamedPipe(pipe.get(), &operation)) {
            const DWORD error = GetLastError();
            if (error == ERROR_IO_PENDING) {
                DWORD ignored = 0;
                while (WaitForSingleObject(connected.get(), 100) == WAIT_TIMEOUT) {
                    if (stop.stop_requested()) {
                        CancelIoEx(pipe.get(), &operation);
                        GetOverlappedResult(pipe.get(), &operation, &ignored, TRUE);
                        return 0;
                    }
                }
                if (!GetOverlappedResult(pipe.get(), &operation, &ignored, FALSE)) {
                    CancelIoEx(pipe.get(), &operation);
                    GetOverlappedResult(pipe.get(), &operation, &ignored, TRUE);
                    DisconnectNamedPipe(pipe.get());
                    Sleep(10);
                    continue; // a failed client connection must not unwind Manager
                }
            } else if (error != ERROR_PIPE_CONNECTED) {
                DisconnectNamedPipe(pipe.get());
                Sleep(10);
                continue;
            }
        }
        bool shutdown = false;
        bool reply_started = false;
        try {
            const auto deadline = GetTickCount64() + kIoTimeout;
            auto request = receive(pipe.get(), deadline);
            const auto peer = client_identity(pipe.get());
            if (!authorized(owner, peer)) throw Error("access_denied", "Broker requires its owner at equal or higher integrity");
            // A client of another dbictl build must not get this build's decisions for its mutations.
            if (request.is_object() && request.contains("client_binary")) {
                const auto client = request["client_binary"].is_string() ? request["client_binary"].get<std::string>() : std::string();
                request.erase("client_binary");
                if (client != broker_binary)
                    throw Error("broker_version_mismatch", "This root's broker runs another dbictl build (" + broker_binary.substr(0, 16) +
                                "); stop its workspaces, run `workspace shutdown --confirm-stop`, then retry");
            }
            auto result = request.value("method", "") == "broker_context"
                ? Json{{"pid", GetCurrentProcessId()}, {"in_job", process_in_job()},
                    {"user_sid", owner.sid}, {"integrity_rid", owner.integrity}, {"binary_sha256", broker_binary}}
                : manager.dispatch(request, peer.sid);
            if (before_response) before_response(request, result);
            shutdown = request.at("method") == "shutdown";
            const bool ok = !result.contains("acknowledged") || result.at("acknowledged") == true;
            reply_started = true;
            // Image retirement waits on the service inside dispatch (its client waits 240 s), so it
            // gets its own reply window; every other method keeps the request's deadline.
            const auto reply_deadline = request.at("method") == "image_retire" || request.at("method") == "reconcile" ||
                                        request.at("method") == "kept_remove"
                                        ? GetTickCount64() + kIoTimeout : deadline;
            reply(pipe.get(), {{"ok", ok}, {"result", result}}, reply_deadline);
        } catch (const Error& error) {
            // A receipt timeout says nothing about whether a response was consumed.
            // Never revoke a claim from that signal or send another response after it.
            // The requesting client compensates by its own token on any failure.
            if (!reply_started) try { reply(pipe.get(), {{"ok", false}, {"error", {{"code", error.code()}, {"message", error.what()}}}},
                       GetTickCount64() + 1000); } catch (...) {}
        } catch (const std::exception&) {
            if (!reply_started) try { reply(pipe.get(), {{"ok", false}, {"error", {{"code", "invalid_request"}, {"message", "Request could not be processed"}}}},
                       GetTickCount64() + 1000); } catch (...) {}
        }
        DisconnectNamedPipe(pipe.get());
        if (shutdown) return 0;
    }
}
int cli(int argc, wchar_t** argv) {
    if (argc < 2) throw Error("invalid_arguments", "workspace needs start, list, status, stop, control, shares, share, unshare, view, viewer, window, serve, or shutdown");
    const std::wstring method = argv[1];
    const std::set<std::wstring> methods{L"start", L"list", L"status", L"stop", L"serve", L"shutdown", L"control", L"view", L"viewer", L"desktop-logon", L"window", L"shares", L"share", L"unshare", L"image-cleanup-plan", L"image-retire", L"reconcile", L"broker-context", L"kept", L"kept-remove"};
    if (!methods.contains(method)) throw Error("invalid_arguments", "Unknown workspace command");
    fs::path root;
    Json request{{"method", utf8(method)}};
    if (method == L"image-cleanup-plan") request["method"] = "image_cleanup_plan";
    if (method == L"image-retire") request["method"] = "image_retire";
    if (method == L"broker-context") request["method"] = "broker_context";
    if (method == L"kept") request["method"] = "kept_list";
    if (method == L"kept-remove") request["method"] = "kept_remove";
    bool confirm = false;
    bool native_context = false;
    fs::path launch_report;
    std::set<std::wstring> seen;
    for (int i = 2; i < argc; ++i) {
        const std::wstring option = argv[i];
        if (!seen.insert(option).second) throw Error("invalid_arguments", "Repeated workspace option");
        if (option == L"--native-context" && method == L"serve") { native_context = true; continue; }
        if (option == L"--confirm-start" && method == L"start") { confirm = true; continue; }
        if (option == L"--viewer" && method == L"start") { request["viewer"] = true; continue; }
        if (option == L"--confirm-network" && method == L"start") { request["network_consent"] = true; continue; }
        if (option == L"--kernel-debug" && method == L"start") { request["kernel_debug"] = true; continue; }
        if (option == L"--confirm-kernel-debug" && method == L"start") { request["kernel_debug_consent"] = true; continue; }
        if (option == L"--trial-unverified-build" && method == L"start") { request["trial_unverified_build"] = true; continue; }
        if (option == L"--allow-extra-image" && method == L"start") { request["allow_extra_image"] = true; continue; }
        if (option == L"--writable" && method == L"share") { request["writable"] = true; continue; }
        if ((option == L"--confirm-share" && method == L"share") || (option == L"--confirm-unshare" && method == L"unshare")) { confirm = true; continue; }
        if (option == L"--accept-audit" && method == L"viewer") { request["accept_audit"] = true; continue; }
        if (option == L"--keep-session" && method == L"viewer") { request["keep_session"] = true; continue; }
        if (option == L"--console" && method == L"viewer") { request["console"] = true; continue; }
        // The caller takes a Windows part the guest has no analyzed row for (D-20261129-01): qualify, whose hold
        // follows, and the launcher on a PC whose record shows that hold passed with this part.
        if (option == L"--accept-unverified-part" && method == L"desktop-logon") { request["accept_unverified_part"] = true; continue; }
        if (option == L"--hidden" && method == L"viewer") { request["hidden"] = true; continue; }
        // Lab experiment only (D-20261105-03): not offered by the launcher or the docker-style front.
        if (option == L"--experimental-second-desktop" && method == L"viewer") { request["second_desktop"] = true; continue; }
        if (option == L"--confirm-stop" && (method == L"stop" || method == L"shutdown")) { confirm = true; continue; }
        if (option == L"--confirm-delete-image" && method == L"image-retire") { confirm = true; continue; }
        if (option == L"--dry-run" && method == L"image-retire") { request["dry_run"] = true; continue; }
        if (option == L"--reconcile" && method == L"image-retire") { request["reconcile"] = true; continue; }
        if (option == L"--trial-unverified-build" && method == L"image-retire") { request["trial_unverified_build"] = true; continue; }
        if (option == L"--dry-run" && method == L"reconcile") { request["dry_run"] = true; continue; }
        if (option == L"--dry-run" && method == L"kept-remove") { request["dry_run"] = true; continue; }
        if (option == L"--confirm-delete-kept" && method == L"kept-remove") { confirm = true; continue; }
        if (option == L"--trial-unverified-build" && method == L"kept-remove") { request["trial_unverified_build"] = true; continue; }
        if (option == L"--confirm-delete-storage" && method == L"reconcile") { confirm = true; continue; }
        if (option == L"--trial-unverified-build" && method == L"reconcile") { request["trial_unverified_build"] = true; continue; }
        if (++i >= argc || std::wstring_view(argv[i]).starts_with(L"--"))
            throw Error("invalid_arguments", "Missing workspace option value");
        const std::wstring value = argv[i];
        if (option == L"--root") root = value;
        else if (option == L"--launch-report" && method == L"serve") launch_report = value;
        else if (option == L"--label" && method == L"start") request["label"] = utf8(value);
        // A kept VM (workspace.hpp): --keep-as makes a new one of that name, --resume starts an existing one.
        else if ((option == L"--keep-as" || option == L"--resume") && method == L"start") {
            if (!valid_kept_name(utf8(value)))
                throw Error("invalid_arguments", utf8(option) + " takes a name of 1 to 32 of a-z, 0-9, '-' and '_', starting with a letter or a digit");
            request[option == L"--keep-as" ? "keep_as" : "resume"] = utf8(value);
        }
        else if (option == L"--name" && method == L"kept-remove") request["name"] = utf8(value);
        else if (option == L"--network" && method == L"start") {
            if (value != L"none" && value != L"proxy") throw Error("invalid_arguments", "--network takes none or proxy");
            request["network"] = utf8(value);
        }
        else if (option == L"--allow" && method == L"start") {
            // Comma-separated allow list for --network proxy: name, *.name, either with :port (443 by default).
            // The broker validates and normalizes every entry (shared/egress_policy.hpp).
            request["allow"] = Json::array();
            for (size_t at = 0; at <= value.size();) {
                const auto comma = value.find(L',', at);
                const auto item = value.substr(at, comma == std::wstring::npos ? std::wstring::npos : comma - at);
                if (!item.empty()) request["allow"].push_back(utf8(item));
                if (comma == std::wstring::npos) break;
                at = comma + 1;
            }
        }
        else if (option == L"--id" && (method == L"stop" || method == L"status" || method == L"control" || method == L"view" || method == L"viewer" || method == L"desktop-logon" || method == L"window" || method == L"shares" || method == L"share" || method == L"unshare")) request["id"] = utf8(value);
        else if (option == L"--report" && (method == L"window" || method == L"viewer" || method == L"desktop-logon")) request["report"] = utf8(value);
        else if (option == L"--resolution" && method == L"viewer") {
            const auto [width, height] = parse_resolution(value);
            if (!width) throw Error("invalid_arguments", "--resolution takes WxH between 640x480 and 3840x2160, for example 1280x800");
            request["resolution"] = {{"width", width}, {"height", height}};
        }
        else if (option == L"--path" && method == L"share") request["path"] = utf8(value);
        else if (option == L"--expect-layer" && method == L"image-retire") request["expect_layer"] = utf8(value);
        else if (option == L"--share-id" && method == L"unshare") request["share_id"] = utf8(value);
        else if (option == L"--image-key" && (method == L"image-cleanup-plan" || method == L"image-retire")) request["image_key"] = utf8(value);
        else if ((option == L"--expect-storages" && method == L"reconcile") || (option == L"--expect-rebuilt" && method == L"image-retire")) {
            // Comma-separated GUIDs from the dry run (storages to delete, or entries the service rebuilt), or "none".
            const char* field = method == L"reconcile" ? "expect_storages" : "expect_rebuilt";
            request[field] = Json::array();
            for (size_t at = 0; value != L"none" && at <= value.size();) {
                const auto comma = value.find(L',', at);
                const auto item = utf8(value.substr(at, comma == std::wstring::npos ? std::wstring::npos : comma - at));
                if (!valid_id(item)) throw Error("invalid_arguments", utf8(option) + " takes canonical GUIDs separated by commas, or none");
                request[field].push_back(item);
                if (comma == std::wstring::npos) break;
                at = comma + 1;
            }
        }
        else if (option == L"--port" && method == L"view") {
            // Below 1024 a browser may omit the port from Host (e.g. 80), which the Host check cannot accept.
            if (value.empty() || value.size() > 5 || value.find_first_not_of(L"0123456789") != std::wstring::npos ||
                std::stoi(value) > 65535 || (std::stoi(value) != 0 && std::stoi(value) < 1024))
                throw Error("invalid_arguments", "--port must be 0 (pick a free port) or 1024..65535");
            request["port"] = std::stoi(value);
        }
        else if (option == L"--action" && method == L"control") {
            request["action"] = read_json(value);
            validate_action(request["action"]);
            // The one-time credential is issued only inside `workspace viewer`, which
            // consumes it; `control` would print it to stdout (and into any log).
            if (request["action"].value("cmd", "") == "viewer_credential")
                throw Error("invalid_arguments", "viewer_credential is issued only by workspace viewer");
            // The console logon needs the host's viewer slot claimed first (I-156): only desktop-logon does that.
            if (request["action"].value("cmd", "") == "console_logon")
                throw Error("invalid_arguments", "console_logon is run only by workspace desktop-logon");
        }
        else if ((option == L"--memory-mb" || option == L"--startup-timeout-ms" || option == L"--preparation-timeout-ms") &&
                 method == L"start") {
            if (value.empty() || value.find_first_not_of(L"0123456789") != std::wstring::npos || value.size() > 7)
                throw Error("invalid_arguments", "Workspace numeric options must be decimal integers");
            const auto number = std::stoi(value);
            const int lo = option == L"--memory-mb" ? kWorkspaceMemoryMinMb : option == L"--startup-timeout-ms" ? 1000 : 60000;
            const int hi = option == L"--memory-mb" ? kWorkspaceMemoryMaxMb : option == L"--startup-timeout-ms" ? 600000 : 7200000;
            if (number < lo || number > hi)
                throw Error("invalid_arguments", utf8(option) + " must be between " + std::to_string(lo) + " and " + std::to_string(hi));
            // More than this PC has: refused here, so that no broker is started (and no root made) for it.
            if (option == L"--memory-mb") require_memory_fits_host(number);
            request[option == L"--memory-mb" ? "memory_mb" : option == L"--startup-timeout-ms" ? "startup_timeout_ms"
                                                                                              : "preparation_timeout_ms"] = number;
        } else throw Error("invalid_arguments", "Unknown workspace option");
    }
    normalized_root(root);
    if ((method == L"image-cleanup-plan" || method == L"image-retire") && (!request.contains("image_key") ||
        !valid_image_key(request["image_key"].get_ref<const std::string&>())))
        throw Error("invalid_arguments", "Image cleanup inspection requires a lowercase --image-key HEX64");
    if (method == L"image-retire" && !request.value("dry_run", false) && !request.value("reconcile", false)) {
        if (!confirm) throw Error("confirmation_required", "Deleting an image's service layer requires --confirm-delete-image");
        if (!request.contains("expect_layer") || !valid_id(request["expect_layer"].get<std::string>()))
            throw Error("invalid_arguments", "Retirement requires --expect-layer GUID from its --dry-run report");
    }
    if (method == L"status" || method == L"stop" || method == L"control" || method == L"view" || method == L"viewer" || method == L"desktop-logon" || method == L"window" || method == L"shares" || method == L"share" || method == L"unshare") {
        if (!request.contains("id") || !valid_id(request["id"].get<std::string>()))
            throw Error("invalid_arguments", "Use a canonical workspace --id");
    }
    if (method == L"control" && !request.contains("action"))
        throw Error("invalid_arguments", "Control requires --action ACTION.json");
    if (method == L"share" && (!request.contains("path") || request["path"].get_ref<const std::string&>().empty()))
        throw Error("invalid_arguments", "Share requires --path DIR; read-only is the default");
    if (method == L"unshare" && (!request.contains("share_id") || !valid_id(request["share_id"].get<std::string>())))
        throw Error("invalid_arguments", "Unshare requires a canonical --share-id GUID");
    if ((method == L"share" || method == L"unshare") && !confirm)
        throw Error("confirmation_required", "Folder mutations require --confirm-share or --confirm-unshare");
    if (method == L"reconcile" && !request.value("dry_run", false) && (!confirm || !request.contains("expect_storages")))
        throw Error("confirmation_required", "Settling records deletes their storage; use --dry-run first, then --confirm-delete-storage --expect-storages LIST|none");
    if (method == L"start" && request.contains("keep_as") && request.contains("resume"))
        throw Error("invalid_arguments", "--keep-as and --resume exclude each other");
    if (method == L"kept-remove") {
        if (!request.contains("name") || !valid_kept_name(request["name"].get_ref<const std::string&>()))
            throw Error("invalid_arguments", "kept-remove needs --name NAME");
        if (!request.value("dry_run", false) && !confirm)
            throw Error("confirmation_required", "Removing a kept VM deletes its disk; use --dry-run first, then --confirm-delete-kept");
    }
    if ((method == L"start" || method == L"stop" || method == L"shutdown") && !confirm)
        throw Error("confirmation_required", "Workspace mutations require their --confirm-start/--confirm-stop flag");
    if (method == L"serve") {
        if (!native_context && process_in_job()) {
            const auto report = launch_workspace_broker(root);
            await_native_broker(root, report);
            return 0;
        }
        try { require_native_broker_context(); } // before Manager, image preparation or any VM work
        catch (const Error& error) {
            write_report_file(launch_report, {{"ok", false}, {"pid", GetCurrentProcessId()},
                {"error", {{"code", error.code()}, {"message", error.what()}}}});
            throw;
        }
        write_report_file(launch_report, {{"ok", true}, {"pid", GetCurrentProcessId()}, {"in_job", false}});
        return serve_broker(root, native_runner(root), {}, native_controller(root), {}, native_share_factory(root),
                            native_reconciler(root));
    }
    if (method == L"view") return view(root, request["id"].get<std::string>(), static_cast<unsigned short>(request.value("port", 0)));
    if (method == L"window") {
        const auto report = request.contains("report") ? fs::path(wide(request["report"].get<std::string>())) : fs::path();
        std::cout << open_window(root, request["id"].get<std::string>(), report).dump(2) << "\n";
        return 0;
    }
    if (method == L"desktop-logon") {
        // The logged-on desktop by the guest's own console logon (D-20261105-03 (b)); exit 0 once it is
        // the kept console desktop (or already was), 4 otherwise. Same --report contract as viewer.
        const fs::path report = request.contains("report") ? fs::path(wide(request["report"].get<std::string>())) : fs::path();
        Json outcome;
        try { outcome = desktop_logon(root, request["id"].get<std::string>(), 90000, request.value("accept_unverified_part", false)); }
        catch (const Error& error) {
            write_report_file(report, {{"ok", false}, {"error", {{"code", error.code()}, {"message", error.what()}}}});
            throw;
        } catch (const std::exception&) {
            write_report_file(report, {{"ok", false}, {"error", {{"code", "desktop_logon_failed"}, {"message", "unexpected error"}}}});
            throw;
        }
        write_report_file(report, outcome);
        std::cout << outcome.dump(2, ' ', true) << "\n";
        return outcome.is_object() && outcome.contains("ok") && outcome["ok"].is_boolean() && outcome["ok"].get<bool>() ? 0 : 4;
    }
    if (method == L"viewer") {
        const bool sized = request.contains("resolution");
        // --report FILE: the result (or the error) also goes to a new file, so a caller can start this
        // without redirecting - and so without handing its own output handles to a long-lived viewer.
        const fs::path report = request.contains("report") ? fs::path(wide(request["report"].get<std::string>())) : fs::path();
        const auto write_report = [&report](const Json& value) { write_report_file(report, value); };
        Json outcome;
        try {
            outcome = viewer(root, request["id"].get<std::string>(), request.value("accept_audit", false),
                             request.value("keep_session", false), request.value("console", false),
                             request.value("hidden", false),
                             sized ? request["resolution"]["width"].get<int>() : 0,
                             sized ? request["resolution"]["height"].get<int>() : 0,
                             request.value("second_desktop", false));
            // Requested only: whether a claim went past another desktop is on the workspace record
            // (viewer_session.second_desktop and bypassed).
            if (request.value("second_desktop", false) && outcome.is_object()) outcome["second_desktop_requested"] = true;
        } catch (const Error& error) {
            write_report({{"ok", false}, {"error", {{"code", error.code()}, {"message", error.what()}}}});
            throw;
        } catch (const std::exception&) {
            write_report({{"ok", false}, {"error", {{"code", "viewer_failed"}, {"message", "unexpected error"}}}});
            throw;
        }
        write_report(outcome);
        // ASCII as well: the launcher reads this output from a file with Windows PowerShell 5.1 (ANSI code page).
        std::cout << outcome.dump(2, ' ', true) << "\n";
        return viewer_exit_code(outcome);
    }
    if (method == L"kept") {
        // A listing needs no broker: without one the records are read as they are (no VM of this root runs then).
        try { (void)call_broker(root, {{"method", "ping"}}, 200); }
        catch (const Error& error) {
            if (error.code() == "broker_unavailable") {
                std::cout << Json{{"ok", true}, {"result", {{"kept", read_kept_records(root)}, {"broker", false}}}}.dump(2) << "\n";
                return 0;
            }
            if (error.code() != "broker_busy") throw;
        }
    }
    if (method == L"start" || method == L"image-retire" || method == L"reconcile" || method == L"kept-remove") {
        try { (void)call_broker(root, {{"method", "ping"}}, 200); }
        catch (const Error& error) {
            // busy = a broker is alive serving another client; the request below waits for it.
            if (error.code() == "broker_busy") {}
            else if (error.code() != "broker_unavailable") throw;
            else {
                const auto report = launch_workspace_broker(root);
                await_native_broker(root, report);
            }
        }
    }
    // The decisions these make are the broker's: it must be this build (own_binary_sha256).
    if (method == L"start" || method == L"image-retire" || method == L"reconcile" || method == L"image-cleanup-plan" ||
        method == L"kept-remove")
        request["client_binary"] = own_binary_sha256();
    // Retirement waits for the service to remove the layer (up to 180 s) inside the broker; removing a kept VM
    // waits for its disk to be gone (up to about 45 s).
    const auto response = call_broker(root, request, method == L"image-retire" || method == L"reconcile" ? 240000
                                                     : method == L"kept-remove" ? 120000 : 10000);
    std::cout << response.dump(2) << "\n";
    if (method == L"image-retire" && response.value("ok", false)) {
        const auto& result = response.contains("result") ? response["result"] : Json::object();
        if (result.value("dry_run", false)) return 0;
        const auto outcome = result.value("outcome", "");
        return outcome == "deleted" || outcome == "already_absent" ? 0 : 4;
    }
    if (method == L"kept-remove" && response.value("ok", false)) {
        const auto& result = response.contains("result") ? response["result"] : Json::object();
        return result.value("dry_run", false) || result.value("removed", false) ? 0 : 4;
    }
    return response.value("ok", false) ? 0 : 3;
}
}
