#include "runtime/workspace_viewer.hpp"
#include "runtime/workspace_broker.hpp"
#include <rpc.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>
#include <thread>
#ifdef DBI_WSB_STUB
#include "wsb.h"  // MIDL server header from src/lab/WsbShim/wsb.idl (dbi_wsb_stub)
#endif

#ifdef DBI_WSB_STUB
// What the client's Initialize calls carried: the RPC object UUID it bound with and the
// container argument. That the client binds with ObjectUuid = container GUID is static
// analysis only (binary-analyst Q9); the viewer result reports what it really did.
// Every call is counted and the first ones kept (one client run made three, progress #171;
// allow_local lets other local callers in too), so no single call can stand for all.
namespace {
struct InitializeCall {
    RPC_STATUS object_status = RPC_S_OK;
    UUID object{}, container{};
};
struct InitializeSeen {
    std::mutex lock;
    unsigned calls = 0;
    std::array<InitializeCall, 16> first{};  // fixed: the RPC worker thread never allocates here
} initialize_seen;
}

// Manager routines the generated stub dispatches to. They are the WsbShim no-ops:
// the client only needs the interface to answer; CmService owns the real session.
extern "C" {
long WsbRemoteClientInitialize(handle_t binding, WSB_GUID container, WSB_SESSION_HANDLE* session) {
    static_assert(sizeof(WSB_GUID) == sizeof(UUID));
    {
        InitializeCall call;
        call.object_status = RpcBindingInqObject(binding, &call.object);
        std::memcpy(&call.container, &container, sizeof(UUID));
        std::lock_guard guard(initialize_seen.lock);
        if (initialize_seen.calls < initialize_seen.first.size()) initialize_seen.first[initialize_seen.calls] = call;
        ++initialize_seen.calls;
    }
    if (!session) return E_POINTER;
    auto* copy = static_cast<WSB_GUID*>(std::malloc(sizeof(WSB_GUID)));
    if (!copy) return E_OUTOFMEMORY;
    std::memcpy(copy, &container, sizeof(WSB_GUID));
    *session = copy;
    return S_OK;
}
long WsbRemoteSessionConnected(WSB_SESSION_HANDLE) { return S_OK; }
long WsbRemoteClientClose(WSB_SESSION_HANDLE* session) {
    if (session && *session) { std::free(*session); *session = nullptr; }
    return S_OK;
}
void __RPC_USER WSB_SESSION_HANDLE_rundown(WSB_SESSION_HANDLE session) { std::free(session); }
void* __RPC_USER MIDL_user_allocate(size_t bytes) { return std::malloc(bytes); }
void __RPC_USER MIDL_user_free(void* memory) { std::free(memory); }
}
#endif

namespace dbi::workspace {
namespace {
void wipe(std::wstring& secret) {
    if (!secret.empty()) SecureZeroMemory(secret.data(), secret.size() * sizeof(wchar_t));
    secret.clear();
}
void wipe(std::string& secret) {
    if (!secret.empty()) SecureZeroMemory(secret.data(), secret.size());
    secret.clear();
}

#ifdef DBI_WSB_STUB
// Any local caller may reach the three no-op procs: the viewer runs as this user,
// and the procs change nothing. Authentication would only decide who gets S_OK.
RPC_STATUS RPC_ENTRY allow_local(RPC_IF_HANDLE, void*) { return RPC_S_OK; }

// The endpoint lives as long as this object: registered before the viewer starts,
// withdrawn after it exits. It is published under this workspace's container GUID as
// the object UUID - the client binds with ObjectUuid = container GUID and a NULL
// endpoint (code, static only: binary-analyst Q9, progress 2026-10-09 #168; the
// Initialize record above observes it) - and with RpcEpRegisterNoReplaceW, so another
// server of the same interface (the user's own Windows Sandbox manager, another dbictl
// viewer) is neither replaced while this one runs nor removed when it unregisters, and
// a client of another container never resolves to this one (host-safety review 2026-10-28).
class Endpoint {
public:
    explicit Endpoint(const std::string& container_id) {
        if (!valid_id(container_id)) throw Error("viewer_container_invalid", "The workspace has no canonical container id");
        auto text = wide(container_id);
        if (UuidFromStringW(reinterpret_cast<RPC_WSTR>(text.data()), &object_) != RPC_S_OK)
            throw Error("viewer_container_invalid", "The container id is not a UUID");
        objects_.Count = 1;
        objects_.Uuid[0] = &object_;
        auto status = RpcServerUseProtseqW(reinterpret_cast<RPC_WSTR>(const_cast<wchar_t*>(L"ncalrpc")),
                                           RPC_C_PROTSEQ_MAX_REQS_DEFAULT, nullptr);
        if (status != RPC_S_OK && status != RPC_S_DUPLICATE_ENDPOINT)
            throw Error("viewer_endpoint_failed", "Could not open the local RPC protocol sequence: " + hex_code(status));
        status = RpcServerRegisterIf3(WsbRemoteClient_v1_0_s_ifspec, nullptr, nullptr,
                                      RPC_IF_AUTOLISTEN | RPC_IF_ALLOW_CALLBACKS_WITH_NO_AUTH,
                                      RPC_C_LISTEN_MAX_CALLS_DEFAULT, 0, allow_local, nullptr);
        if (status != RPC_S_OK)
            throw Error("viewer_endpoint_failed", "Could not register the viewer manager interface: " + hex_code(status));
        registered_ = true;
        status = RpcServerInqBindings(&bindings_);
        if (status != RPC_S_OK) {
            release();
            throw Error("viewer_endpoint_failed", "Could not read the local RPC bindings: " + hex_code(status));
        }
        status = RpcEpRegisterNoReplaceW(WsbRemoteClient_v1_0_s_ifspec, bindings_, &objects_,
                                         reinterpret_cast<RPC_WSTR>(const_cast<wchar_t*>(L"DBI workspace viewer")));
        if (status != RPC_S_OK) {
            release();
            throw Error("viewer_endpoint_failed", "Could not publish the viewer manager endpoint: " + hex_code(status));
        }
        published_ = true;
    }
    Endpoint(const Endpoint&) = delete;
    Endpoint& operator=(const Endpoint&) = delete;
    ~Endpoint() { release(); }
    bool published() const { return published_; }
    const UUID& object() const { return object_; }
private:
    void release() {
        if (published_) RpcEpUnregister(WsbRemoteClient_v1_0_s_ifspec, bindings_, &objects_);
        if (bindings_) RpcBindingVectorFree(&bindings_);
        if (registered_) RpcServerUnregisterIfEx(WsbRemoteClient_v1_0_s_ifspec, nullptr, TRUE);
        published_ = registered_ = false;
        bindings_ = nullptr;
    }
    RPC_BINDING_VECTOR* bindings_ = nullptr;
    UUID object_{};
    UUID_VECTOR objects_{};
    bool registered_ = false, published_ = false;
};

std::string uuid_text(const UUID& value) {
    RPC_CSTR text = nullptr;
    if (UuidToStringA(&value, &text) != RPC_S_OK || !text) return {};
    std::string result(reinterpret_cast<const char*>(text));
    RpcStringFreeA(&text);
    return result;
}
// The client's Initialize calls as this process's endpoint saw them ({"calls": 0} when
// no client reached it): each kept call with its binding object and container argument,
// and how many of the kept calls matched the container the endpoint was published for.
Json initialize_report(const UUID& expected) {
    std::lock_guard guard(initialize_seen.lock);
    const auto kept = (std::min)(static_cast<size_t>(initialize_seen.calls), initialize_seen.first.size());
    Json recorded = Json::array();
    unsigned object_matched = 0, argument_matched = 0;
    for (size_t i = 0; i < kept; ++i) {
        const auto& call = initialize_seen.first[i];
        const bool object_known = call.object_status == RPC_S_OK;
        if (object_known && std::memcmp(&call.object, &expected, sizeof(UUID)) == 0) ++object_matched;
        if (std::memcmp(&call.container, &expected, sizeof(UUID)) == 0) ++argument_matched;
        Json entry{{"binding_object", object_known ? Json(uuid_text(call.object)) : Json(nullptr)},
                   {"container_argument", uuid_text(call.container)}};
        if (!object_known) entry["binding_object_error"] = hex_code(call.object_status);
        recorded.push_back(std::move(entry));
    }
    return {{"calls", initialize_seen.calls}, {"recorded", std::move(recorded)},
            {"object_matched_calls", object_matched}, {"argument_matched_calls", argument_matched}};
}
#endif

// serve_broker answers {"ok": bool, "result": <dispatch result>} or {"ok": false, "error": ...}.
// The result is moved out so the envelope does not keep a second copy of a credential.
Json unwrap(Json&& response, const char* what) {
    if (!response.value("ok", false) || !response.contains("result"))
        throw Error("workspace_unavailable", std::string("The broker refused ") + what +
                    (response.contains("error") ? ": " + response.at("error").dump() : std::string()));
    return std::move(response.at("result"));
}

struct Child {
    HANDLE process = nullptr, thread = nullptr;
    ~Child() { if (thread) CloseHandle(thread); if (process) CloseHandle(process); }
};
// Guest replies are untrusted JSON: a flag counts only as a boolean true, an error only as text.
bool flag(const Json& value, const char* key) {
    return value.is_object() && value.contains(key) && value.at(key).is_boolean() && value.at(key).get<bool>();
}
std::string error_text(const Json& value) {
    if (!value.is_object() || !value.contains("error")) return {};
    return value.at("error").is_string() ? value.at("error").get<std::string>() : value.at("error").dump();
}
// Releases only this request's broker-side viewer slot: armed before the claim,
// disarmed once the guest session is really the holder (credential issued and the
// client started), so every failure in between gives the slot back.
struct ClaimGuard {
    const fs::path& root;
    const std::string& id;
    const std::string& claim_id;
    bool armed = true;
    ~ClaimGuard() { if (armed) release_viewer_session(root, id, claim_id); }
    void cleanup_or_throw(const std::string& reason) {
        if (!armed) return;
        armed = false;
        if (!release_viewer_session(root, id, claim_id))
            throw Error("viewer_cleanup_unconfirmed", "Viewer preparation failed (" + reason +
                        "); release of this request's claim is unconfirmed. Inspect the workspace or request viewer_logoff.");
    }
};
}

ViewerRequest::~ViewerRequest() { wipe(password); }

bool fragment_safe(std::wstring_view value) {
    if (value.empty() || value.size() > 256) return false;
    for (const auto c : value) {
        if (c <= L' ' || c >= 0x7f) return false;
        if (c == L'<' || c == L'>' || c == L'&' || c == L'"' || c == L'\'') return false;
    }
    return true;
}

std::wstring viewer_fragment(const std::string& container_id, const std::wstring& account, const std::wstring& password) {
    if (!valid_id(container_id)) throw Error("viewer_container_invalid", "The workspace has no canonical container id");
    if (!fragment_safe(account) || !fragment_safe(password))
        throw Error("viewer_credential_unsafe", "The guest credential cannot be placed in the viewer fragment");
    std::wstring fragment;
    fragment.reserve(96 + account.size() + password.size());  // one buffer: no reallocation after the password lands
    fragment += L"<ContainerId>"; fragment += wide(container_id); fragment += L"</ContainerId><AccountUser>";
    fragment += account; fragment += L"</AccountUser><AccountPassword>"; fragment += password;
    fragment += L"</AccountPassword>";
    return fragment;
}

void claim_viewer_session(const fs::path& root, const std::string& id, unsigned timeout_ms, const std::string& claim_id,
                          bool second_desktop, bool console) {
    Json claim{{"method", "viewer_session"}, {"id", id}, {"active", true}};
    if (!claim_id.empty()) claim["claim_id"] = claim_id;
    if (second_desktop) claim["second_desktop"] = true;
    if (console) claim["console"] = true;  // the console desktop's claim from the start (desktop_logon)
    auto response = call_broker(root, claim, timeout_ms);
    if (response.value("ok", false)) return;
    const auto& error = response.contains("error") ? response.at("error") : Json::object();
    const auto code = error.is_object() ? error.value("code", std::string()) : std::string();
    const auto message = error.is_object() ? error.value("message", std::string()) : error.dump();
    if (code == "viewer_busy") throw Error("viewer_busy", message);
    throw Error("workspace_unavailable", "The broker refused the viewer session claim: " + (code.empty() ? message : code + ": " + message));
}

bool release_viewer_session(const fs::path& root, const std::string& id, const std::string& claim_id, unsigned timeout_ms) noexcept {
    try {
        Json release{{"method", "viewer_session"}, {"id", id}, {"active", false}};
        if (!claim_id.empty()) release["claim_id"] = claim_id;
        // Separate cleanup budget: the serial broker may still be finishing the
        // guest's bounded7s request after the preparation deadline has expired.
        const auto response = call_broker(root, release, timeout_ms);
        if (!flag(response, "ok") || !response.contains("result") || !response["result"].is_object() ||
            !response["result"].contains("viewer_session")) return false;
        const auto& session = response["result"]["viewer_session"];
        if (session.is_null()) return true;
        // A console claim goes back to kept instead of away: this request no longer holds it.
        if (session.is_object() && session.value("kept", false) == true) return true;
        return !claim_id.empty() && session.is_object() && session.value("claim_id", std::string()) != claim_id;
    }
    catch (...) { return false; }
}

ViewerRequest viewer_request(const fs::path& root, const std::string& id, unsigned preparation_timeout_ms,
                             const std::function<void(const std::string&)>& before_credential, bool console,
                             bool second_desktop) {
    if (!valid_id(id)) throw Error("invalid_arguments", "Use a canonical workspace --id");
    if (!preparation_timeout_ms || preparation_timeout_ms > 120000)
        throw Error("invalid_arguments", "Viewer preparation budget must be between1 and120000ms");
    const auto deadline = GetTickCount64() + preparation_timeout_ms;
    const auto budget = [&](unsigned cap) {
        const auto now = GetTickCount64();
        if (now >= deadline) throw Error("viewer_initialization_timeout", "The guest did not finish viewer preparation in time");
        return static_cast<unsigned>((std::min)(deadline - now, static_cast<ULONGLONG>(cap)));
    };
    ViewerRequest request;
    request.workspace_id = id;
    const auto record = unwrap(call_broker(root, {{"method", "status"}, {"id", id}}, budget(10000)), "status");
    if (!record.contains("container_id") || !record.at("container_id").is_string() ||
        !valid_id(record.at("container_id").get<std::string>()))
        throw Error("viewer_container_invalid", "The workspace is not running a container yet");
    request.container_id = record.at("container_id").get<std::string>();
    if (!record.value("viewer", false))
        throw Error("viewer_not_requested", "The workspace was started without --viewer; its image has no viewer listener or account");
    // One viewer logon session per host (I-55): claim the slot before the guest is asked.
    // The guard gives it back on any failure below; the caller disarms it once the
    // client is running (viewer()) or keeps it armed through its own guard.
    request.claim_id = new_id();
    ClaimGuard claim{root, id, request.claim_id};
    try {
    try { claim_viewer_session(root, id, budget(10000), request.claim_id, second_desktop); }
    catch (const Error& error) {
        if (error.code() == "viewer_busy") claim.armed = false; // this attempt never acquired it
        throw;
    }
    // The caller's last step before the guest is asked: the slot is ours, no credential exists yet.
    if (before_credential) before_credential(request.container_id);
    // Best effort: the reply's password field is wiped before the reply goes out of
    // scope; the pipe read buffer and envelope copies are not.
    Json issued;
    bool envelope_ok{};
    Json action{{"cmd", "viewer_credential"}};
    if (console) action["account"] = "console";
    for (;;) {
        auto response = call_broker(root, {{"method", "control"}, {"id", id}, {"claim_id", request.claim_id},
                                            {"action", action}}, budget(30000));
        envelope_ok = flag(response, "ok");
        if (!response.is_object() || !response.contains("ok") || !response.at("ok").is_boolean() ||
            !response.contains("result") || !response.at("result").is_object())
            issued = unwrap(std::move(response), "viewer_credential");
        else issued = std::move(response.at("result"));
        auto& pending = issued["reply"];
        if (GetTickCount64() >= deadline) {
            if (pending.is_object() && pending.contains("password") && pending.at("password").is_string())
                wipe(pending.at("password").get_ref<std::string&>());
            throw Error("viewer_initialization_timeout", "The guest returned after the viewer preparation deadline");
        }
        // GuestControl exits3 for a parsed guest error (including pending),
        // and0 only for success. Transport failure1 is never retryable here.
        const bool helper_guest_error = issued.contains("helper_exit_code") && issued.at("helper_exit_code").is_number_integer() &&
                                        issued.at("helper_exit_code") == 3;
        const bool preparing = response.contains("ok") && response.at("ok") == false &&
            issued.contains("acknowledged") && issued.at("acknowledged").is_boolean() && !issued.at("acknowledged").get<bool>() &&
            helper_guest_error && !issued.contains("error") && pending.is_object() &&
            pending.contains("ok") && pending.at("ok").is_boolean() && !pending.at("ok").get<bool>() &&
            pending.contains("error") && pending.at("error").is_string() && pending.at("error") == "viewer_initialization_pending" &&
            pending.contains("win32") && pending.at("win32").is_number_integer() && pending.at("win32") == ERROR_IO_PENDING &&
            !pending.contains("password");
        if (!preparing) break;
        const auto after = GetTickCount64();
        if (after < deadline) Sleep(static_cast<DWORD>((std::min)(ULONGLONG{250}, deadline - after)));
    }
    auto& reply = issued["reply"];
    const bool ok = envelope_ok && flag(issued, "acknowledged") && issued.contains("helper_exit_code") &&
                    issued.at("helper_exit_code").is_number_integer() && issued.at("helper_exit_code") == 0 && flag(reply, "ok") &&
                    reply.contains("password") && reply.at("password").is_string() &&
                    (!reply.contains("account") || reply.at("account").is_string());
    if (ok) {
        request.password = wide(reply.at("password").get_ref<const std::string&>());
        request.account = reply.value("account", std::string());
        request.account_created = flag(reply, "created");
    }
    if (reply.is_object() && reply.contains("password") && reply.at("password").is_string())
        wipe(reply.at("password").get_ref<std::string&>());
    if (!ok) {
        std::string detail;
        if (reply.is_object() && reply.contains("error")) detail += " guest_error=" + reply.at("error").dump();
        if (reply.is_object() && reply.contains("win32")) detail += " guest_win32=" + reply.at("win32").dump();
        if (issued.contains("error")) detail += " broker_error=" + issued.at("error").dump();
        throw Error("viewer_credential_failed", "The guest did not issue a viewer credential." + detail);
    }
    claim.armed = false;  // the caller now owns the claim (the guest is about to log the session on)
    return request;
    } catch (const Error& error) {
        claim.cleanup_or_throw(error.code());
        throw;
    } catch (...) {
        claim.cleanup_or_throw("unexpected error");
        throw;
    }
}

namespace {
// One guest viewer command (viewer_logoff / viewer_detach) over the broker, unwrapped as
// viewer_logoff documents it in the header.
Json guest_viewer_command(const fs::path& root, const std::string& id, const char* cmd, unsigned timeout_ms) {
    if (!valid_id(id)) throw Error("invalid_arguments", "Use a canonical workspace --id");
    auto response = call_broker(root, {{"method", "control"}, {"id", id}, {"action", {{"cmd", cmd}}}}, timeout_ms);
    // A broker refusal (unknown workspace, access) is an ok=false envelope without a
    // result; a helper that did not acknowledge is an ok=false envelope WITH the result
    // (acknowledged=false, error). Both are returned, not thrown, with their error text.
    if (!response.contains("result") || !response.at("result").is_object()) {
        Json result{{"ok", false}, {"acknowledged", false}};
        if (response.contains("error")) {
            const auto& error = response.at("error");  // {code, message} from the broker, or a bare string
            if (error.is_object()) {
                result["error"] = error.value("code", "workspace_unavailable");
                if (error.contains("message")) result["message"] = error.at("message");
            } else result["error"] = error.is_string() ? error.get<std::string>() : error.dump();
        }
        return result;
    }
    const auto& issued = response.at("result");
    Json result = issued.contains("reply") && issued.at("reply").is_object() ? issued.at("reply") : Json::object();
    result["acknowledged"] = flag(issued, "acknowledged");
    if (!flag(result, "ok")) result["ok"] = false;  // a non-boolean guest ok is no ok
    if (!result.value("acknowledged", false)) {
        result["ok"] = false;
        if (issued.contains("error")) result["error"] = issued.at("error");
    }
    if (issued.contains("claim_persist_error")) result["claim_persist_error"] = issued.at("claim_persist_error");
    return result;
}
}

Json viewer_logoff(const fs::path& root, const std::string& id, unsigned timeout_ms) {
    return guest_viewer_command(root, id, "viewer_logoff", timeout_ms);
}

Json viewer_detach(const fs::path& root, const std::string& id, unsigned deadline_ms) {
    const auto started = GetTickCount64();
    Json last;
    unsigned attempts = 0;
    for (;;) {
        ++attempts;
        try { last = guest_viewer_command(root, id, "viewer_detach", 10000); }
        catch (const Error& error) { last = {{"ok", false}, {"error", error.code()}, {"message", error.what()}}; }
        catch (const std::exception& error) { last = {{"ok", false}, {"error", "viewer_detach_failed"}, {"message", error.what()}}; }
        // Done once the guest answers ok and is no longer working on it (or relocating its
        // agent). The detach is idempotent (re-key, attach while possible), so any other
        // answer - a timeout, a lost transport, an agent restarting - is asked again in time.
        if (flag(last, "ok") && !flag(last, "in_progress")) break;
        if (GetTickCount64() - started >= deadline_ms) {
            if (flag(last, "in_progress")) last["error"] = "viewer_detach_timeout";
            last["ok"] = false;
            break;
        }
        Sleep(1000);
    }
    last["attempts"] = attempts;
    return last;
}

bool keep_viewer_session(const fs::path& root, const std::string& id, const std::string& claim_id, unsigned timeout_ms,
                         bool attached) noexcept {
    try {
        Json request{{"method", "viewer_session"}, {"id", id}, {"active", false}, {"claim_id", claim_id}, {"kept", true}};
        if (attached) request["attached"] = true;
        const auto response = call_broker(root, request, timeout_ms);
        if (!flag(response, "ok") || !response.contains("result") || !response["result"].is_object()) return false;
        const auto& session = response["result"].value("viewer_session", Json());
        return session.is_object() && session.value("claim_id", std::string()) == claim_id && flag(session, "kept");
    }
    catch (...) { return false; }
}

Json desktop_logon(const fs::path& root, const std::string& id, unsigned deadline_ms, bool accept_unverified_part) {
    if (!valid_id(id)) throw Error("invalid_arguments", "Use a canonical workspace --id");
    const auto started = GetTickCount64();
    const auto elapsed = [&] { return GetTickCount64() - started; };
    Json outcome{{"workspace_id", id}, {"method", "self_logon"}, {"hidden", true}, {"session", "console"}};
    const auto record = unwrap(call_broker(root, {{"method", "status"}, {"id", id}}, 10000), "status");
    if (!record.value("viewer", false))
        throw Error("viewer_not_requested", "The workspace was started without --viewer; its image has no prepared console account");
    // The host's one logged-on desktop (I-156), claimed before the guest is asked, so a second logon - which
    // Winlogon refuses and which costs that VM its agent connection - is never attempted. It is the console
    // desktop's claim from the start: a plain release (ClaimGuard on a throw) keeps it as kept instead of freeing
    // the slot, because the guest may still be logging on. A kept claim of this workspace (already the desktop,
    // or a run that ended uncertain) is taken over and the guest asked again: it answers at once when logged on.
    const auto claim_id = new_id();
    ClaimGuard claim{root, id, claim_id};
    try { claim_viewer_session(root, id, 10000, claim_id, false, true); }
    catch (const Error& error) {
        if (error.code() == "viewer_busy") claim.armed = false;  // never acquired
        throw;
    }
    // Asked again while the guest prepares or logs on, and through transport trouble (a slow accept, a busy
    // broker): the guest's worker goes on either way. deadline_ms counts from the guest's first in_progress, so
    // a long preparation does not cut the logon's own time short. A guest answer is any reply GuestControl
    // parsed (exit 0, or 3 for a guest-side error, with a boolean ok); acknowledged alone would count every guest
    // error as "no answer" (workspace_control.cpp). A broker refusal that asking again cannot change ends it.
    Json last;
    bool final_answer = false;
    std::string broker_refusal;
    unsigned attempts = 0, transport_failures = 0;
    ULONGLONG logon_started = 0;
    Json action{{"cmd", "console_logon"}};
    if (accept_unverified_part) action["accept_unverified_part"] = true;
    for (;;) {
        ++attempts;
        Json issued;
        bool enveloped = false;
        try {
            auto response = call_broker(root, {{"method", "control"}, {"id", id}, {"claim_id", claim_id}, {"action", action}}, 20000);
            if (response.contains("result") && response.at("result").is_object()) { issued = std::move(response.at("result")); enveloped = true; }
            else {
                const auto& error = response.contains("error") ? response.at("error") : Json("workspace_unavailable");
                issued = {{"error", error}};
                const auto code = error.is_object() ? error.value("code", std::string()) : std::string();
                if (code == "viewer_claim_lost" || code == "workspace_not_running" || code == "workspace_stopping" ||
                    code == "workspace_not_found" || code == "workspace_not_owned" || code == "invalid_request" ||
                    code == "invalid_action") broker_refusal = code;
            }
        } catch (const Error& error) {
            issued = {{"error", error.code()}, {"message", error.what()}};
        }
        const auto exit_code = issued.contains("helper_exit_code") && issued.at("helper_exit_code").is_number_integer()
                                   ? issued.at("helper_exit_code").get<long long>() : -1;
        const bool answered = enveloped && (exit_code == 0 || exit_code == 3) && issued.contains("reply") &&
                              issued.at("reply").is_object() && issued.at("reply").contains("ok") && issued.at("reply").at("ok").is_boolean();
        if (!broker_refusal.empty()) { last["broker_refusal"] = broker_refusal; break; }
        if (!answered) {
            // No guest answer this time: kept as it was, asked again.
            ++transport_failures;
            last["transport_error"] = issued.contains("error") ? issued.at("error") : Json("no_reply");
        } else {
            last = issued.at("reply");
            const bool preparing = last.value("error", Json()) == "viewer_initialization_pending";
            if (flag(last, "in_progress") && !logon_started) logon_started = GetTickCount64();
            if (!preparing && !flag(last, "in_progress")) { final_answer = true; break; }
        }
        const auto now = GetTickCount64();
        const auto budget_from = logon_started ? logon_started : started;
        if (now - budget_from >= deadline_ms) break;
        Sleep(1000);
    }
    last["attempts"] = attempts;
    last["transport_failures"] = transport_failures;
    outcome["logon"] = last;
    const bool logged_on = final_answer && flag(last, "logged_on");
    // The guest's cleanup: incomplete when it says so or an armed marker is left; known clean only from a final
    // answer that carries armed_marker_present false. Anything else (no final answer, an older agent) is unknown.
    // An in_progress answer carries the marker of the logon under way (armed until it disarms): only a final
    // answer says anything about the cleanup.
    const bool cleanup_incomplete = final_answer && (flag(last, "cleanup_incomplete") || flag(last, "armed_marker_present"));
    const bool cleanup_known_clean = final_answer && !cleanup_incomplete && last.contains("armed_marker_present") &&
                                     last.at("armed_marker_present").is_boolean();
    const auto keep = [&](bool attached) {
        for (int i = 0; i < 3; ++i) if (keep_viewer_session(root, id, claim_id, 10000, attached)) return true;
        return false;
    };
    outcome["cleanup_incomplete"] = cleanup_incomplete ? Json(true) : cleanup_known_clean ? Json(false) : Json();
    if (logged_on) {
        const bool kept = keep(true);
        // Not kept: the guard stays armed, so its plain release turns this console claim into kept on the way out.
        claim.armed = !kept;
        outcome["viewer_session_kept"] = kept;
        outcome["console_attached"] = kept;
        outcome["already_logged_on"] = flag(last, "already");
        outcome["hidden_logon_incomplete"] = !kept;
        outcome["ok"] = kept && cleanup_known_clean;
    } else if (final_answer && flag(last, "released_safe") && cleanup_known_clean) {
        // The guest confirmed: no logon, everything undone, no session of the console account. Only then is the
        // host's one desktop slot given back.
        bool released = false;
        try {
            const auto response = call_broker(root, {{"method", "viewer_session"}, {"id", id}, {"active", false},
                                                     {"claim_id", claim_id}, {"console_gone", true}}, 10000);
            released = flag(response, "ok") && response.contains("result") && response.at("result").is_object() &&
                       response.at("result").value("viewer_session", Json()).is_null();
        } catch (...) {}
        claim.armed = !released;  // unconfirmed: the guard's plain release keeps it as kept (never freed blindly)
        outcome["claim_released"] = released;
        outcome["console_attached"] = false;
        outcome["hidden_logon_incomplete"] = true;
        outcome["ok"] = false;
    } else if (!broker_refusal.empty()) {
        // The broker will not take this request (the claim was lost, the workspace is stopping or no longer
        // runs, the request itself was refused). A plain release: nothing for a lost claim, and this workspace's
        // console claim turns kept (never freed blindly, never left active and ownerless). Unconfirmed, the
        // guard tries the same once more on the way out.
        claim.armed = !release_viewer_session(root, id, claim_id);
        Json session;
        try {
            const auto status = call_broker(root, {{"method", "status"}, {"id", id}}, 10000);
            if (flag(status, "ok") && status.contains("result") && status.at("result").is_object())
                session = status.at("result").value("viewer_session", Json());
        } catch (...) {}
        outcome["broker_refusal"] = broker_refusal;
        outcome["viewer_session"] = session;
        outcome["console_attached"] = false;
        outcome["hidden_logon_incomplete"] = true;
        outcome["ok"] = false;
    } else {
        // No logon, but no confirmation either (a session or an armed autologon may remain, or no final answer by
        // the deadline - the guest may still log on): the claim stays this workspace's (kept), so no other VM tries.
        // A later desktop-logon asks again; stopping the workspace ends it.
        const bool kept = keep(false);
        claim.armed = !kept;
        outcome["claim_kept"] = true;
        outcome["claim_held_uncertain"] = !final_answer;
        outcome["viewer_session_kept"] = kept;
        outcome["already_logged_on"] = last.value("error", Json()) == "console_logon_account_session_elsewhere";
        outcome["console_attached"] = false;
        outcome["hidden_logon_incomplete"] = true;
        if (!final_answer) outcome["error"] = "console_logon_unconfirmed";
        outcome["ok"] = false;
    }
    outcome["elapsed_ms"] = elapsed();
    return outcome;
}

Json viewer_release(const fs::path& root, const std::string& id, bool keep_session, unsigned deadline_ms) {
    if (keep_session) return {{"session_logoff", {{"requested", false}}}, {"session_released", false}};
    const auto started = std::chrono::steady_clock::now();
    Json last;
    unsigned attempts = 0;
    bool released = false;
    auto elapsed_ms = [&] {
        return static_cast<unsigned long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count());
    };
    for (;;) {
        ++attempts;
        // One broker call: the guest answers within its 7 s budget; a longer wait only
        // happens behind another control call on the same workspace, and never past the deadline.
        const auto remaining = deadline_ms > elapsed_ms() ? deadline_ms - static_cast<unsigned>(elapsed_ms()) : 0u;
        try { last = viewer_logoff(root, id, (std::max)(1000u, (std::min)(10000u, remaining))); }
        catch (const Error& error) { last = {{"ok", false}, {"error", error.code()}, {"message", error.what()}}; }
        catch (const std::exception& error) { last = {{"ok", false}, {"error", "viewer_logoff_failed"}, {"message", error.what()}}; }
        if (flag(last, "gone") && flag(last, "ok")) { released = true; break; }
        // A guest command that overran its budget once is retried; any other failure ends the release.
        const bool retryable = flag(last, "ok") || error_text(last) == "guest_command_timeout";
        if (!retryable) break;
        Sleep(1500);
        // No new attempt starts past the deadline (the last reply stays, marked as a timeout).
        if (elapsed_ms() >= deadline_ms) { last["error"] = "viewer_logoff_timeout"; last["ok"] = false; break; }
    }
    last["requested"] = true;
    last["attempts"] = attempts;
    last["release_elapsed_ms"] = elapsed_ms();  // host side; the guest's own elapsed_ms stays as reported
    return {{"session_logoff", std::move(last)}, {"session_released", released}};
}

int viewer_exit_code(const Json& outcome) {
    if (!outcome.value("ok", false)) return 3;
    if (outcome.value("console_detach_incomplete", false) || outcome.value("hidden_logon_incomplete", false)) return 4;
    // --resolution that ended while the workspace still runs: the session lost its client (usually left
    // disconnected, not on the console, I-97).
    if (outcome.contains("logon") && outcome.at("logon").is_object() && outcome.at("logon").contains("resolution_ended")) return 4;
    const auto& logoff = outcome.contains("session_logoff") ? outcome.at("session_logoff") : Json::object();
    const bool requested = logoff.is_object() && logoff.value("requested", false);
    return !requested || outcome.value("session_released", false) ? 0 : 4;
}

// Hidden logon readiness from one agent info reply: the agent left its baseline session for a session
// whose shell (explorer) runs. Without a known baseline nothing counts as ready.
bool shell_ready(const Json& reply, const Json& baseline) {
    // Not the input desktop: while the RDP client is connected the session's input desktop stayed
    // Winlogon for 300 s with explorer running (L1 2026-10-29, also I-97 at +40 s); it becomes Default
    // once the session is on the console terminal.
    if (!flag(reply, "ok") || !flag(reply, "shell_running")) return false;
    if (!reply.contains("session") || !reply.at("session").is_number_integer()) return false;
    const auto session = reply.at("session").get<int64_t>();
    if (session < 0) return false;
    return baseline.is_number_integer() && baseline.get<int64_t>() != session;
}

int pick_confirmation(const std::vector<WindowFact>& windows) {
    int found = -1;
    for (size_t i = 0; i < windows.size(); ++i) {
        const auto& window = windows[i];
        if (!window.visible || !window.dialog_class || window.in_snapshot || !(window.owned_by_closed || window.unowned_same_title))
            continue;
        if (found >= 0) return -1;  // more than one: press nothing
        found = static_cast<int>(i);
    }
    return found;
}

bool command_line_audit_enabled() {
    DWORD value{}, bytes = sizeof(value);
    return RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System\Audit)",
                        L"ProcessCreationIncludeCmdLine_Enabled", RRF_RT_REG_DWORD, nullptr, &value, &bytes) == ERROR_SUCCESS &&
           value != 0;
}

namespace {
// Hidden logon (D-20261029-03). A private desktop of this window station: windows on it are never
// shown, and the client run there only signs the console account in.
struct HiddenDesktop {
    HDESK handle{};
    std::wstring path;  // WinSta0\<name>, for STARTUPINFO.lpDesktop
    HiddenDesktop() = default;
    HiddenDesktop(const HiddenDesktop&) = delete;
    HiddenDesktop& operator=(const HiddenDesktop&) = delete;
    ~HiddenDesktop() { if (handle) CloseDesktop(handle); }
    void create() {
        const auto name = L"DbiLogon-" + std::to_wstring(GetCurrentProcessId());
        // The desktop belongs to this process's window station; the child names it with that station.
        wchar_t station[256]{};
        DWORD bytes = 0;
        if (!GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, station, sizeof(station), &bytes))
            throw Error("viewer_launch_failed", "Could not name this window station: " + hex_code(GetLastError()));
        handle = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
        if (!handle) throw Error("viewer_launch_failed", "Could not create the hidden logon desktop: " + hex_code(GetLastError()));
        path = std::wstring(station) + L"\\" + name;
    }
};
// The guest agent's info reply, unwrapped from the broker's control envelope; an error code when there
// is none. One call, 10 s.
Json agent_info(const fs::path& root, const std::string& id, std::string& error) {
    error.clear();
    try {
        const auto response = call_broker(root, {{"method", "control"}, {"id", id}, {"action", {{"cmd", "info"}}}}, 10000);
        if (!flag(response, "ok") || !response.contains("result") || !response["result"].is_object()) {
            const auto& failure = response.value("error", Json());
            error = failure.is_object() ? failure.value("code", "broker_refused") : "broker_refused";
            return Json();
        }
        const auto& reply = response["result"].value("reply", Json());
        if (!flag(reply, "ok")) { error = "agent_not_ready"; return Json(); }
        return reply;
    } catch (const Error& failure) { error = failure.code(); }
    catch (...) { error = "agent_info_failed"; }
    return Json();
}
// Polls the guest until the agent has moved out of `baseline` (the session it ran in before the
// client connected) into a session whose shell runs - this client's logon - or the client exits, a
// final error comes back, or time runs out.
// Returns {ready, reason, polls, waited_ms, baseline, session, input_desktop, shell_running, last_error}.
Json wait_for_shell(const fs::path& root, const std::string& id, HANDLE client, Json baseline, unsigned timeout_ms) {
    const auto started = GetTickCount64();
    Json seen{{"session", nullptr}, {"input_desktop", nullptr}, {"shell_running", nullptr}, {"last_error", nullptr}};
    unsigned polls = 0;
    const auto report = [&](bool ready, const char* reason) {
        Json result{{"ready", ready}, {"reason", reason}, {"polls", polls}, {"waited_ms", GetTickCount64() - started},
                    {"baseline", baseline}};
        result.update(seen);
        return result;
    };
    while (GetTickCount64() - started < timeout_ms) {
        if (WaitForSingleObject(client, 2000) == WAIT_OBJECT_0) return report(false, "client_exited");
        ++polls;
        std::string error;
        const auto reply = agent_info(root, id, error);
        if (!error.empty()) {
            seen["last_error"] = error;
            if (error == "workspace_not_running" || error == "workspace_not_owned" || error == "workspace_unavailable")
                return report(false, "workspace_gone");
            if (error == "broker_unavailable" || error == "broker_open_failed" || error == "authentication_failed")
                return report(false, "broker_gone");
            continue;  // a busy broker or a restarting agent: ask again
        }
        for (const char* key : {"session", "input_desktop", "shell_running"})
            seen[key] = reply.contains(key) ? reply.at(key) : Json(nullptr);
        if (shell_ready(reply, baseline)) return report(true, "shell_running");
    }
    return report(false, "timeout");
}
// Runs `work` on a fresh thread attached to the private desktop: window messages only travel between
// windows of one desktop. Returns SetThreadDesktop's error, 0 when the work ran.
template <typename Work>
DWORD on_desktop(HDESK desktop, Work work) {
    DWORD error = 0;
    try {
        std::thread([&] {
            if (!SetThreadDesktop(desktop)) { error = GetLastError(); return; }
            // Physical pixels: the client's RDP session takes its size from them, and dbictl itself is not
            // DPI aware (on a 125-150 % host a logical 640x480 would become an 800x600+ session).
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            try { work(); } catch (...) { error = ERROR_INTERNAL_ERROR; }  // never std::terminate
        }).join();
    } catch (...) { error = ERROR_NOT_ENOUGH_MEMORY; }
    return error;
}
std::string window_text(HWND window, bool class_name) {
    wchar_t text[256]{};
    if (class_name) GetClassNameW(window, text, 256);
    else GetWindowTextW(window, text, 256);
    return utf8(text);
}
// Sizes the hidden client's main window so the RDP session's screen matches the console the session
// will move to: explorer lays its taskbar out for the session size and did not move it when the
// console's smaller screen took over (taskbar left at y=489 on a 640x480 console, L1 2026-10-29).
// Returns {target, requested, dpi, client_width, client_height, matched} or an error field.
Json fit_hidden_client(HDESK desktop, DWORD pid, int width, int height) {
    struct Search { DWORD pid; HWND main; } search{pid, nullptr};
    Json result{{"target", {{"width", width}, {"height", height}}}, {"requested", false}, {"matched", false}};
    const DWORD set_error = on_desktop(desktop, [&] {
        EnumDesktopWindows(desktop, [](HWND window, LPARAM parameter) -> BOOL {
            auto& state = *reinterpret_cast<Search*>(parameter);
            DWORD owner = 0;
            GetWindowThreadProcessId(window, &owner);
            wchar_t name[16]{};
            if (owner != state.pid || !IsWindowVisible(window) || GetWindow(window, GW_OWNER) ||
                !GetClassNameW(window, name, 16) || wcscmp(name, L"#32770") != 0) return TRUE;
            state.main = window;
            return FALSE;
        }, reinterpret_cast<LPARAM>(&search));
        if (!search.main) { result["error"] = "no_main_window"; return; }
        const UINT dpi = GetDpiForWindow(search.main);
        result["dpi"] = dpi;
        RECT frame{0, 0, width, height};
        const auto style = static_cast<DWORD>(GetWindowLongPtrW(search.main, GWL_STYLE));
        const auto extended = static_cast<DWORD>(GetWindowLongPtrW(search.main, GWL_EXSTYLE));
        if (!AdjustWindowRectExForDpi(&frame, style, FALSE, extended, dpi ? dpi : 96)) {
            result["error"] = "adjust_window_rect";
            result["win32"] = GetLastError();
            return;
        }
        if (!SetWindowPos(search.main, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                          SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS)) {
            result["error"] = "set_window_pos";
            result["win32"] = GetLastError();
            return;
        }
        result["requested"] = true;  // asynchronous: matched below says whether it took
    });
    if (set_error) result["set_desktop_error"] = set_error;
    if (!result.value("requested", false)) return result;
    Sleep(1000);
    const DWORD read_error = on_desktop(desktop, [&] {
        RECT client{};
        if (!GetClientRect(search.main, &client)) { result["read_error"] = GetLastError(); return; }
        result["client_width"] = client.right;
        result["client_height"] = client.bottom;
        result["matched"] = client.right == width && client.bottom == height;
    });
    if (read_error) result["read_desktop_error"] = read_error;
    return result;
}
// Asks the hidden client to close the way a user would. Pass 1 records every top-level window of the
// client and posts WM_CLOSE to its main window only (visible, unowned #32770 - the window that hosts
// the RDP control). If the client then asks for confirmation (I-47; an unowned #32770 titled like the
// main window, I-100), pass 2 presses OK/Yes on exactly one new such dialog (pick_confirmation) -
// never a prompt that was already there. What keeps this safe is the scope: our own child, on our
// private desktop, a window that appeared after our close request, and only when it is the only one. Returns {windows, posted, dialogs, exited, set_desktop_error,
// enum_error}.
Json close_hidden_client(HDESK desktop, DWORD pid, HANDLE process) {
    struct Search {
        DWORD pid;
        std::vector<HWND> snapshot, closed;
        std::vector<std::string> closed_titles;
        Json windows = Json::array();
        std::vector<HWND> found;
        std::vector<WindowFact> facts;
    } search{pid, {}, {}};
    const auto owned_by = [](HWND window, const std::vector<HWND>& owners) {
        HWND owner = GetWindow(window, GW_OWNER);
        for (int depth = 0; owner && depth < 8; ++depth, owner = GetWindow(owner, GW_OWNER))
            if (std::find(owners.begin(), owners.end(), owner) != owners.end()) return true;
        return false;
    };
    DWORD enum_error = 0;
    DWORD set_error = on_desktop(desktop, [&] {
        if (!EnumDesktopWindows(desktop, [](HWND window, LPARAM parameter) -> BOOL {
            auto& state = *reinterpret_cast<Search*>(parameter);
            DWORD owner = 0;
            GetWindowThreadProcessId(window, &owner);
            if (owner == state.pid) {
                try { state.snapshot.push_back(window); } catch (...) {}
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&search))) enum_error = GetLastError();
        for (const HWND window : search.snapshot) {
            const bool visible = IsWindowVisible(window) != FALSE, owned = GetWindow(window, GW_OWNER) != nullptr;
            const auto name = window_text(window, true);
            const bool main = visible && !owned && name == "#32770";
            Json entry{{"class", name}, {"visible", visible}, {"owned", owned}, {"posted", false}};
            if (main) {
                search.closed.push_back(window);  // recorded before the post: a later throw cannot hide it
                search.closed_titles.push_back(window_text(window, false));
                entry["posted"] = PostMessageW(window, WM_CLOSE, 0, 0) != FALSE;
                if (!entry["posted"].get<bool>()) { search.closed.pop_back(); search.closed_titles.pop_back(); }
            }
            search.windows.push_back(std::move(entry));
        }
    });
    Json dialogs = Json::array();
    bool exited = !search.closed.empty() && WaitForSingleObject(process, 10000) == WAIT_OBJECT_0;
    if (!exited && !search.closed.empty()) {
        const DWORD second = on_desktop(desktop, [&] {
            EnumDesktopWindows(desktop, [](HWND window, LPARAM parameter) -> BOOL {
                auto& state = *reinterpret_cast<Search*>(parameter);
                DWORD owner = 0;
                GetWindowThreadProcessId(window, &owner);
                if (owner == state.pid) {
                    try { state.found.push_back(window); } catch (...) {}
                }
                return TRUE;
            }, reinterpret_cast<LPARAM>(&search));
            for (const HWND window : search.found) {
                const auto title = window_text(window, false);
                const bool unowned = GetWindow(window, GW_OWNER) == nullptr && !title.empty();  // no title, no match
                search.facts.push_back({IsWindowVisible(window) != FALSE, window_text(window, true) == "#32770",
                                        std::find(search.snapshot.begin(), search.snapshot.end(), window) != search.snapshot.end(),
                                        owned_by(window, search.closed),
                                        unowned && std::find(search.closed_titles.begin(), search.closed_titles.end(), title) !=
                                                       search.closed_titles.end()});
            }
            const int pick = pick_confirmation(search.facts);
            for (size_t i = 0; i < search.found.size(); ++i) {
                if (!search.facts[i].dialog_class || search.facts[i].in_snapshot) continue;
                Json dialog{{"title", window_text(search.found[i], false)}, {"owned_by_closed", search.facts[i].owned_by_closed},
                            {"unowned_same_title", search.facts[i].unowned_same_title},
                            {"chosen", static_cast<int>(i) == pick}, {"pressed", nullptr}};
                if (static_cast<int>(i) == pick) {
                    for (const int id : {IDOK, IDYES}) {
                        const HWND button = GetDlgItem(search.found[i], id);
                        if (!button || !IsWindowVisible(button) || !IsWindowEnabled(button)) continue;
                        dialog["button"] = window_text(button, false);  // read before the click ends the dialog
                        DWORD_PTR ignored{};
                        SetLastError(ERROR_SUCCESS);
                        const bool sent = SendMessageTimeoutW(button, BM_CLICK, 0, 0, SMTO_ABORTIFHUNG, 5000, &ignored) != 0;
                        dialog["pressed"] = sent;
                        if (!sent) dialog["press_error"] = GetLastError();
                        break;
                    }
                }
                dialogs.push_back(std::move(dialog));
            }
        });
        if (!set_error) set_error = second;
        exited = WaitForSingleObject(process, 20000) == WAIT_OBJECT_0;
    }
    return {{"windows", search.windows}, {"posted", search.closed.size()}, {"dialogs", dialogs}, {"exited", exited},
            {"set_desktop_error", set_error}, {"enum_error", enum_error}};
}
}

// --resolution (P2-GUI-05, user 2026-11-02 "relax the constraints"): a hidden client takes the logged-on
// console session over and stays connected at the requested size, so the session keeps that screen (an
// RDP monitor) while the workspace runs. Only a takeover: a session logged on through the hidden client
// itself keeps Winlogon as its input desktop while that client is connected (I-99, L1 2026-11-02 20:43),
// while a session taken over from the console stayed on Default (L1 19:41, 20:55, also minimized).
//
// Takeover readiness from one agent info reply (pure; tested): the agent is still in the baseline session,
// that session is remote, and that is new - it was not remote at the baseline, or its display epoch has
// moved since (a session an earlier takeover left disconnected is remote before any client connects).
// Guest values are untrusted: only booleans and integers of the expected kinds count.
bool takeover_ready(const Json& reply, const Json& baseline) {
    if (!flag(reply, "ok") || !baseline.is_object() || !baseline.contains("session")) return false;
    if (!reply.contains("session") || !reply.at("session").is_number_integer() || reply.at("session") != baseline.at("session"))
        return false;
    if (!reply.contains("session_observation") || !flag(reply.at("session_observation"), "remote_session_metric")) return false;
    if (!flag(baseline, "remote")) return true;
    // An epoch is only comparable within one agent process: a restarted agent starts at a new random
    // value, which would look like a change. A different (or unknown) agent pid is not ready.
    if (!reply.contains("pid") || !reply.at("pid").is_number_unsigned() || !baseline.contains("pid") ||
        reply.at("pid") != baseline.at("pid")) return false;
    return reply.contains("current_display_epoch") && reply.at("current_display_epoch").is_number_unsigned() &&
           baseline.contains("epoch") && reply.at("current_display_epoch") != baseline.at("epoch");
}
// Waits for takeover_ready; baseline = {session, remote, epoch} read before the client started.
Json wait_for_takeover(const fs::path& root, const std::string& id, HANDLE client, Json baseline, unsigned timeout_ms) {
    const auto started = GetTickCount64();
    Json seen{{"session", nullptr}, {"remote", nullptr}, {"input_desktop", nullptr}, {"last_error", nullptr}};
    unsigned polls = 0;
    const auto report = [&](bool ready, const char* reason) {
        Json result{{"ready", ready}, {"reason", reason}, {"polls", polls}, {"waited_ms", GetTickCount64() - started},
                    {"baseline", baseline}, {"takeover", true}};
        result.update(seen);
        return result;
    };
    while (GetTickCount64() - started < timeout_ms) {
        if (WaitForSingleObject(client, 2000) == WAIT_OBJECT_0) return report(false, "client_exited");
        ++polls;
        std::string error;
        const auto reply = agent_info(root, id, error);
        if (!error.empty()) {
            seen["last_error"] = error;
            if (error == "workspace_not_running" || error == "workspace_not_owned") return report(false, "workspace_gone");
            continue;
        }
        seen["session"] = reply.contains("session") ? reply.at("session") : Json();
        seen["remote"] = reply.contains("session_observation") && flag(reply.at("session_observation"), "remote_session_metric");
        seen["input_desktop"] = reply.contains("input_desktop") ? reply.at("input_desktop") : Json();
        seen["epoch"] = reply.contains("current_display_epoch") ? reply.at("current_display_epoch") : Json();
        if (takeover_ready(reply, baseline)) return report(true, "session_remote");
    }
    return report(false, "timeout");
}
// Keeps the takeover client connected. Asks the broker (no guest round trip) every 2 s and the agent every
// 30 s. Ends: "client_exited" (the client left by itself), "workspace_not_running" (the broker says so:
// the caller ends the client, nothing to detach), "broker_unreachable" (no broker at all for 60 s, or only
// busy answers for 5 min - reconcile and image_retire hold its one pipe for up to ~4 min), "session_left_client"
// (the agent saw its session no longer remote twice in a row). Every ending but workspace_not_running leaves
// the session disconnected rather than on the console (once a window took it off the console, no console
// session comes back, I-97), so only these clear signals end it.
Json stay_connected(const fs::path& root, const std::string& id, HANDLE client) {
    const auto started = GetTickCount64();
    auto answered = started, reachable = started;
    unsigned polls = 0, local_twice = 0;
    std::string state, last_error;
    const auto report = [&](const char* ended) {
        return Json{{"ended", ended}, {"polls", polls}, {"stayed_ms", GetTickCount64() - started},
                    {"last_state", state.empty() ? Json(nullptr) : Json(state)},
                    {"last_error", last_error.empty() ? Json(nullptr) : Json(last_error)}};
    };
    for (;;) {
        if (WaitForSingleObject(client, 2000) == WAIT_OBJECT_0) return report("client_exited");
        ++polls;
        try {
            const auto status = call_broker(root, {{"method", "status"}, {"id", id}}, 3000);
            if (flag(status, "ok") && status.contains("result") && status["result"].is_object()) {
                state = status["result"].value("state", std::string());
                answered = reachable = GetTickCount64();
                last_error.clear();
                if (state != "Running") return report("workspace_not_running");
            } else {
                reachable = GetTickCount64();  // the broker answered, with an error
                last_error = status.contains("error") && status["error"].is_object() && status["error"].contains("code") &&
                                     status["error"]["code"].is_string()
                                 ? status["error"]["code"].get<std::string>() : std::string("status_refused");
                if (last_error == "workspace_not_owned") return report("workspace_not_running");
            }
        } catch (const Error& error) {
            last_error = error.code();
            if (last_error == "broker_busy") reachable = GetTickCount64();  // alive, serving another client
        } catch (const std::exception&) {
            last_error = "status_failed";
        }
        const auto now = GetTickCount64();
        if (now - reachable > 60000 || now - answered > 300000) return report("broker_unreachable");
        if (polls % 15 == 0 && state == "Running") {
            std::string error;
            const auto reply = agent_info(root, id, error);
            const bool remote = error.empty() && reply.contains("session_observation") &&
                                flag(reply.at("session_observation"), "remote_session_metric");
            local_twice = error.empty() && !remote ? local_twice + 1 : 0;
            if (local_twice >= 2) return report("session_left_client");
        }
    }
}
Json viewer(const fs::path& root, const std::string& id, bool accept_audit, bool keep_session, bool console, bool hidden,
            int stay_width, int stay_height, bool second_desktop) {
#ifndef DBI_WSB_STUB
    (void)root; (void)id; (void)accept_audit; (void)keep_session; (void)console; (void)hidden; (void)stay_width; (void)stay_height;
    (void)second_desktop;
    throw Error("viewer_unavailable", "This dbictl was built without the viewer manager stub (MIDL)");
#else
    const auto started = std::chrono::steady_clock::now();
    const bool audited = command_line_audit_enabled();
    if (audited && !accept_audit)
        return {{"ok", false}, {"error", "credential_audit_risk"}, {"workspace_id", id}, {"credential_in_argv", true},
                {"message", "This host records process command lines (Security 4688); the one-time password would be "
                            "written to the audit log. Pass --accept-audit to start the viewer anyway."}};
    // Everything that can fail without the guest comes first, so the one-time
    // password is only issued once the client can actually be started.
    wchar_t system32[MAX_PATH]{};
    if (!GetSystemDirectoryW(system32, MAX_PATH))
        throw Error("viewer_launch_failed", "Could not locate System32: " + hex_code(GetLastError()));
    const auto exe = fs::path(system32) / L"WindowsSandboxClient.exe";
    if (!fs::is_regular_file(exe)) throw Error("viewer_missing", "WindowsSandboxClient.exe is not installed on this host");
    if (hidden && !console) throw Error("invalid_arguments", "A hidden logon signs the console account in: use --console");
    const bool stay = stay_width != 0 || stay_height != 0;
    if (second_desktop && (!hidden || stay))
        throw Error("invalid_arguments", "--experimental-second-desktop is for the hidden console logon only (--console --hidden, no --resolution)");
    if (stay && (!hidden || !resolution_allowed(stay_width, stay_height)))
        throw Error("invalid_arguments", "--resolution WxH (640x480 .. 3840x2160) goes with --console --hidden");
    if (hidden) {
        // A workspace whose console account is already signed in keeps that desktop: a new client
        // would take the session off the console (I-97), so nothing is started - unless --resolution
        // asks for exactly that takeover (the client then stays, see stay_connected).
        const auto status = call_broker(root, {{"method", "status"}, {"id", id}}, 10000);
        if (stay && !flag(status, "ok")) {
            // The broker's own reason (unknown workspace, not owned, ...), not a guess about the desktop.
            Json refused{{"ok", false}, {"workspace_id", id}, {"hidden", true}};
            refused["error"] = status.contains("error") ? status["error"] : Json("status_failed");
            return refused;
        }
        const auto& record = flag(status, "ok") && status.contains("result") ? status["result"] : Json();
        const auto& session = record.is_object() ? record.value("viewer_session", Json()) : Json();
        const bool logged_on = session.is_object() && flag(session, "kept");
        if (logged_on && !stay)
            return {{"ok", true}, {"workspace_id", id}, {"hidden", true}, {"already_logged_on", true},
                    {"console_attached", flag(session, "attached")}};
        if (stay && session.is_object() && !logged_on)
            return {{"ok", false}, {"error", "viewer_busy"}, {"workspace_id", id}, {"hidden", true},
                    {"message", "This workspace's desktop is held by a running viewer or --resolution session; "
                                "stop the workspace to start it again at another size"}};
        if (stay && !logged_on)
            return {{"ok", false}, {"error", "resolution_needs_desktop"}, {"workspace_id", id}, {"hidden", true},
                    {"message", "--resolution takes over the logged-on desktop: run the hidden logon (without "
                                "--resolution) first, then again with it"}};
    }
    HiddenDesktop hidden_desktop;
    if (hidden) hidden_desktop.create();
    // Hidden: the agent's session before any client connects, so the wait counts only a move away from
    // it. Taken before the claim and the credential; without it the logon cannot be judged, so stop.
    Json baseline, console_size, takeover_baseline;
    std::string baseline_error;
    for (int attempt = 0; hidden && attempt < 3 && !baseline.is_number_integer(); ++attempt) {
        if (attempt) Sleep(2000);
        const auto reply = agent_info(root, id, baseline_error);
        baseline = reply.is_object() ? reply.value("session", Json()) : Json();
        if (reply.is_object()) {
            console_size = {{"width", reply.value("width", Json())}, {"height", reply.value("height", Json())}};
            // --resolution: what "the client now drives the session" is compared against (takeover_ready).
            takeover_baseline = {{"session", baseline},
                                 {"remote", reply.contains("session_observation") &&
                                                flag(reply.at("session_observation"), "remote_session_metric")},
                                 {"epoch", reply.contains("current_display_epoch") ? reply.at("current_display_epoch") : Json()},
                                 {"pid", reply.contains("pid") ? reply.at("pid") : Json()}};
        }
    }
    if (hidden && !baseline.is_number_integer())
        throw Error("agent_unavailable", "The guest agent did not report its session (" +
                    (baseline_error.empty() ? std::string("no session") : baseline_error) + "); no logon was started");
    // The endpoint is published under the container id once this request holds the viewer
    // slot and before the guest issues a credential, so a second viewer of the same
    // workspace is refused (viewer_busy) before it publishes anything. Declared first: it
    // outlives the request and the claim guard.
    std::optional<Endpoint> endpoint;
    auto request = viewer_request(root, id, 120000, [&](const std::string& container) { endpoint.emplace(container); }, console,
                                  second_desktop);
    ClaimGuard claim{root, id, request.claim_id};  // until the client is running, a failure gives the slot back
    try {
    auto fragment = viewer_fragment(request.container_id, wide(request.account), request.password);
    wipe(request.password);
    auto command = L"\"" + exe.native() + L"\" " + fragment;
    wipe(fragment);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    if (hidden) startup.lpDesktop = hidden_desktop.path.data();
    // Hidden: a job that ends the invisible client with this process, so it is never orphaned.
    Handle client_job;
    if (hidden) {
        client_job = Handle(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!client_job || !SetInformationJobObject(client_job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
            throw Error("viewer_launch_failed", "Could not contain the hidden client: " + hex_code(GetLastError()));
    }
    PROCESS_INFORMATION info{};
    const BOOL created = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, hidden ? CREATE_SUSPENDED : 0,
                                        nullptr, nullptr, &startup, &info);
    const auto launch_error = GetLastError();
    wipe(command);
    if (!created) {
        // The guest has not logged anything on (no client ever connected): the guard
        // returns the slot to the broker when this throws.
        throw Error("viewer_launch_failed", "Could not start WindowsSandboxClient: " + hex_code(launch_error));
    }
    Child child{info.hProcess, info.hThread};
    Json logon, close_report;
    std::string client_end = "self";
    DWORD terminate_error = 0;
    if (hidden) {
        // Still suspended: a failure here ends a client that never ran, and the armed guard gives the
        // claim back when the error is thrown.
        if (!AssignProcessToJobObject(client_job.get(), child.process)) {
            const auto error = GetLastError();
            TerminateProcess(child.process, 1);
            WaitForSingleObject(child.process, 5000);
            throw Error("viewer_launch_failed", "Could not put the hidden client in its job: " + hex_code(error));
        }
        if (ResumeThread(child.thread) == static_cast<DWORD>(-1)) {
            const auto error = GetLastError();
            TerminateProcess(child.process, 1);
            WaitForSingleObject(child.process, 5000);
            throw Error("viewer_launch_failed", "Could not resume the hidden client: " + hex_code(error));
        }
    }
    claim.armed = false;  // the client runs: the guest session is the holder until viewer_release logs it off
    if (hidden && !stay) {
        // First logon of the account (profile, shell) took about 40 s in the lab (I-97).
        logon = wait_for_shell(root, id, child.process, baseline, 300000);
        if (flag(logon, "ready")) {
            // Give the session the console's screen size while the client still drives it, then let the
            // shell settle at that size before the client goes.
            const auto width = console_size.value("width", Json()), height = console_size.value("height", Json());
            if (width.is_number_integer() && height.is_number_integer() && width.get<int64_t>() >= 320 && height.get<int64_t>() >= 240 &&
                width.get<int64_t>() <= 8192 && height.get<int64_t>() <= 8192)
                logon["fit"] = fit_hidden_client(hidden_desktop.handle, info.dwProcessId, width.get<int>(), height.get<int>());
            else logon["fit"] = {{"skipped", "console_size_unknown"}, {"console_size", console_size}};
            Sleep(10000);
        }
    }
    if (hidden && stay) {
        // --resolution: this client takes the logged-on session over from the console and keeps it at
        // WxH. The window cannot be larger than this host's screen allows; the size it got is reported
        // (logon.fit.client_width/height) and kept even when it is smaller than asked.
        logon = wait_for_takeover(root, id, child.process, takeover_baseline, 120000);
        if (flag(logon, "ready")) {
            logon["fit"] = fit_hidden_client(hidden_desktop.handle, info.dwProcessId, stay_width, stay_height);
            Sleep(3000);
            logon["stay"] = stay_connected(root, id, child.process);
            auto ended = logon["stay"].value("ended", std::string());
            if (ended == "client_exited") {
                // The VM stopping can end the client first: ask once before treating it as a closed window.
                try {
                    const auto status = call_broker(root, {{"method", "status"}, {"id", id}}, 3000);
                    if (flag(status, "ok") && status.contains("result") && status["result"].is_object() &&
                        status["result"].value("state", std::string()) != "Running") ended = "workspace_not_running";
                } catch (...) {}
            }
            if (ended == "workspace_not_running") {
                // The VM is gone: end this exact child (our handle, never a name or PID lookup). Its session
                // ended with the VM, so nothing is detached or kept.
                DWORD stay_terminate_error = 0;
                if (WaitForSingleObject(child.process, 0) == WAIT_TIMEOUT && !TerminateProcess(child.process, 1))
                    stay_terminate_error = GetLastError();
                const bool gone = WaitForSingleObject(child.process, 15000) == WAIT_OBJECT_0;
                const auto stayed_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
                Json stayed{{"ok", gone}, {"workspace_id", id}, {"container_id", request.container_id},
                            {"account", request.account}, {"account_created", request.account_created},
                            {"endpoint_published", endpoint && endpoint->published()}, {"credential_in_argv", true},
                            {"command_line_audited", audited}, {"viewer_pid", info.dwProcessId}, {"elapsed_ms", stayed_elapsed},
                            {"session", "console"}, {"hidden", true}, {"resolution", {{"width", stay_width}, {"height", stay_height}}},
                            {"logon", logon}, {"client_end", gone ? "terminated_with_workspace" : "running"},
                            {"session_detach", {{"skipped", "workspace_not_running"}}}};
                if (stay_terminate_error) stayed["terminate_error"] = stay_terminate_error;
                if (!gone) stayed["error"] = "viewer_still_running";
                return stayed;
            }
            // client_exited, broker_unreachable, session_left_client: the client is closed below and the guest
            // is asked to put the session on the console (viewer_detach). Once a window took the session off
            // the console no console session comes back (I-97), so it is normally left disconnected (window-level
            // automation only) until another takeover; the result says so and the exit code is 4.
            logon["resolution_ended"] = ended;
        }
    }
    if (hidden) {
        if (WaitForSingleObject(child.process, 0) != WAIT_OBJECT_0) {
            close_report = close_hidden_client(hidden_desktop.handle, info.dwProcessId, child.process);
            client_end = "closed";
            if (!flag(close_report, "exited")) {
                // The close was not confirmed in time: end this exact child (our handle, never a name or
                // PID lookup), which only ever talked to this workspace (host-safety, D-20261029-03).
                bool terminate_called = false;
                if (WaitForSingleObject(child.process, 0) == WAIT_TIMEOUT) {
                    terminate_called = true;
                    if (!TerminateProcess(child.process, 1)) terminate_error = GetLastError();
                }
                client_end = WaitForSingleObject(child.process, 15000) != WAIT_OBJECT_0 ? "running"
                           : terminate_called ? "terminated" : "closed";  // it ended on its own just in time
            }
        }
    }
    if (client_end != "running") WaitForSingleObject(child.process, INFINITE);
    DWORD exit_code = 0;
    const bool exit_known = client_end != "running" && GetExitCodeProcess(child.process, &exit_code) != 0;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    Json outcome{{"ok", exit_known}, {"workspace_id", id}, {"container_id", request.container_id}, {"account", request.account},
                 {"account_created", request.account_created}, {"endpoint_published", endpoint && endpoint->published()},
                 {"rpc_initialize", endpoint ? initialize_report(endpoint->object()) : Json(nullptr)},
                 {"credential_in_argv", true}, {"command_line_audited", audited},
                 {"viewer_pid", info.dwProcessId}, {"viewer_exit_code", exit_known ? Json(exit_code) : Json(nullptr)},
                 {"elapsed_ms", elapsed}, {"session", console ? "console" : "separate"}, {"hidden", hidden}};
    if (hidden) {
        outcome["logon"] = logon;
        if (stay) outcome["resolution"] = {{"width", stay_width}, {"height", stay_height}};
        outcome["client_end"] = client_end;  // self | closed | terminated | running
        if (!close_report.is_null()) outcome["client_close"] = close_report;
        if (terminate_error) outcome["terminate_error"] = terminate_error;
        if (!flag(logon, "ready") || client_end == "running") outcome["hidden_logon_incomplete"] = true;
    }
    if (client_end == "running") {
        outcome["ok"] = false;
        outcome["error"] = "viewer_still_running";
    } else if (!exit_known) outcome["error"] = "viewer_exit_unknown";
    else if (exit_code != 0) outcome["viewer_exit_nonzero"] = true;  // meaning undocumented; the lab records both cases
    if (console) {
        // The console account's session is the desktop the automation now works on (the guest
        // moved its agent there): closing the window only disconnects it. The guest puts it
        // back on the console terminal while one exists and replaces the password this window
        // used (viewer_detach). The session stays logged on, so the host slot stays with this
        // workspace (I-55) - kept, so this workspace's next viewer takes it over.
        outcome["session_logoff"] = {{"requested", false}, {"reason", "console_session_kept"}};
        outcome["session_released"] = false;
        outcome["session_detach"] = viewer_detach(root, id);
        const auto& detach = outcome["session_detach"];
        // Display of the kept session: attached to the console terminal (full desktop), or only
        // disconnected (no console session left after the first reattach: window-level automation).
        outcome["console_attached"] = flag(detach, "console_attached");
        const bool no_session = flag(detach, "ok") && detach.contains("session") && detach["session"].is_number_unsigned() &&
                                detach["session"].get<uint64_t>() == 0;
        if (no_session) {
            // Nothing stayed logged on (the client never signed in, or the session is gone): the
            // holding claim is released with console_gone. The result reports the broker's state.
            Json state;
            try {
                state = call_broker(root, {{"method", "viewer_session"}, {"id", id}, {"active", false},
                                           {"claim_id", request.claim_id}, {"console_gone", true}}, 10000);
            } catch (...) {}
            const bool answered = flag(state, "ok") && state.contains("result") && state["result"].is_object();
            const auto session = answered ? state["result"].value("viewer_session", Json()) : Json();
            const bool released = answered && session.is_null();
            outcome["viewer_session_claimed"] = !released;
            outcome["viewer_session_kept"] = session.is_object() && flag(session, "kept");
            if (!released) outcome["console_detach_incomplete"] = true;
            return outcome;
        }
        const bool kept = keep_viewer_session(root, id, request.claim_id, 10000, flag(detach, "console_attached"));
        outcome["viewer_session_claimed"] = true;
        outcome["viewer_session_kept"] = kept;
        if (!flag(detach, "ok") || !kept) outcome["console_detach_incomplete"] = true;
        return outcome;
    }
    // The window is gone; release the guest session so another VM's viewer can log
    // on (I-55). The endpoint is still published here, which does not matter to the guest.
    outcome.update(viewer_release(root, id, keep_session));
    // The broker clears the claim itself when the logoff reports the session gone; a
    // kept session keeps the claim (it is still logged on). A claim this request took over
    // from a console viewer is not the logoff's to clear: it goes back to kept through this
    // request's own release (D-20261029-01). The result reports the broker's state.
    Json held;
    bool known = false;
    try {
        const auto status = call_broker(root, {{"method", "status"}, {"id", id}}, 10000);
        if (flag(status, "ok") && status.contains("result") && status["result"].is_object()) {
            held = status["result"].value("viewer_session", Json());
            known = true;
        }
    } catch (...) {}
    if (held.is_object() && flag(held, "console") && !flag(held, "kept") &&
        held.value("claim_id", std::string()) == request.claim_id && release_viewer_session(root, id, request.claim_id))
        held["kept"] = true;
    outcome["viewer_session_claimed"] = known ? held.is_object() : !outcome.value("session_released", false);
    if (held.is_object() && flag(held, "console")) outcome["viewer_session_kept"] = flag(held, "kept");
    return outcome;
    } catch (const Error& error) {
        claim.cleanup_or_throw(error.code());
        throw;
    } catch (...) {
        claim.cleanup_or_throw("unexpected error");
        throw;
    }
#endif
}
}
