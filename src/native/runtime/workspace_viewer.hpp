#pragma once
// `dbictl workspace viewer`: a WindowsSandboxClient window on one workspace (the
// viewer the P2-GUI gates are judged with, D-20261023-01). The command
//   1. asks the broker for the workspace's container id,
//   2. asks the guest (control action viewer_credential) for its one-time viewer
//      account: WorkspaceAgent re-keys the local DbiViewer account and returns the
//      fresh password over the control channel (I-45),
//   3. hosts the WsbRemoteClient RPC endpoint the client insists on (WsbShim's three
//      no-op procs; the real manager is WindowsSandbox.exe) for as long as the window
//      lives, and
//   4. starts WindowsSandboxClient.exe with the <ContainerId>/<AccountUser>/
//      <AccountPassword> fragment and returns when the window closes, and
//   5. logs the guest viewer session off (control action viewer_logoff) once the
//      window is gone, unless the caller keeps it: closing the client only
//      disconnects the session, and a logged-on viewer session on one VM blocks the
//      first viewer logon on every other VM of the same host (I-55, D-20261024-01).
//      The automation session is untouched; the viewer session's own
//      application state is lost by design.
// The password is never written anywhere by this process. It is visible in the
// child's command line to processes of the same user, as the fragment format
// requires, and a host that audits process creation with command lines (Security
// 4688, ProcessCreationIncludeCmdLine_Enabled) would record it: the command refuses
// to start the viewer on such a host unless the caller accepts that. A new password
// is issued for every viewer start. The viewer must run as the broker identity:
// that identity is the only one the enhanced-session pipe admits (workspace start
// --viewer passes current_user_sid()).
#include "common/platform.hpp"
#include <functional>
#include <string_view>
#include <utility>
#include <vector>

namespace dbi::workspace {
// The client argv fragment. Account and password must be printable ASCII without
// XML-special or blank characters (the guest's alphabet guarantees this; a value
// outside it is refused instead of escaped). container_id must be a canonical GUID.
std::wstring viewer_fragment(const std::string& container_id, const std::wstring& account, const std::wstring& password);
// True when `value` may be placed in the fragment verbatim.
bool fragment_safe(std::wstring_view value);

// What the two broker calls yield. `password` is wiped by the owner after use.
struct ViewerRequest {
    std::string workspace_id, container_id, account, claim_id;
    std::wstring password;
    bool account_created = false;
    ViewerRequest() = default;
    ViewerRequest(const ViewerRequest&) = delete;             // no silent second copy of the password
    ViewerRequest& operator=(const ViewerRequest&) = delete;
    ViewerRequest(ViewerRequest&&) = default;                 // the moved-from object wipes an empty string
    ViewerRequest& operator=(ViewerRequest&&) = default;
    ~ViewerRequest();
};
// Broker method viewer_session: claims (active=true) or releases (false) the host's
// single viewer slot for this workspace. A claim refused because another live
// workspace holds it throws Error("viewer_busy"); other refusals throw
// Error("workspace_unavailable"). Release never throws; false means unconfirmed.
// second_desktop (lab experiment, D-20261105-03): claim without the one-per-host rule (I-55).
void claim_viewer_session(const fs::path& root, const std::string& id, unsigned timeout_ms = 10000,
                          const std::string& claim_id = {}, bool second_desktop = false, bool console = false);
bool release_viewer_session(const fs::path& root, const std::string& id, const std::string& claim_id = {},
                            unsigned timeout_ms = 10000) noexcept;
// Status + viewer_session claim + viewer_credential over the broker, with the
// response envelopes unwrapped. The claim is released again when the credential
// step fails.
// Throws Error("viewer_not_requested") for a workspace started without --viewer and
// Error("viewer_credential_failed") with guest_error/guest_win32 in the message when
// the guest refuses, Error("viewer_busy") when another workspace's viewer session is
// still logged on (I-55). Wiping is best effort: the password also passes through the
// broker pipe read buffer and the JSON envelope copies, which are not scrubbed.
// Contract7 may first return a typed pending response while its owned monitor
// helper runs. Only that response is retried, within preparation_timeout_ms.
// Failure cleanup has its own10s budget; an unconfirmed release is reported as
// viewer_cleanup_unconfirmed. Abrupt client death still requires explicit recovery.
// before_credential, when set, runs with the container id after the claim and before
// the guest is asked; whatever it throws releases the claim and propagates. console asks
// for the console account (WDAGUtilityAccount, the session the agent follows) instead of DbiViewer.
ViewerRequest viewer_request(const fs::path& root, const std::string& id, unsigned preparation_timeout_ms = 120000,
                             const std::function<void(const std::string&)>& before_credential = {}, bool console = false,
                             bool second_desktop = false);
// True when this host records process command lines in its security audit log.
bool command_line_audit_enabled();
// One control action viewer_logoff over the broker with the envelopes unwrapped: the
// guest's reply ({ok, in_progress, sessions, logged_off, gone, ...}) extended with
// "acknowledged". A refusal anywhere on the way (broker envelope ok=false, helper not
// acknowledged, guest error) is returned as ok=false with its error, never thrown;
// only a non-canonical id throws.
Json viewer_logoff(const fs::path& root, const std::string& id, unsigned timeout_ms = 10000);
// The console counterpart (D-20261029-01): control action viewer_detach, repeated while the
// guest answers in_progress, until `deadline_ms`. The guest keeps the console account's
// session, attaches it to the console terminal while one exists and re-keys the account.
// Returns the last reply ({ok, session, console_session, attach_requested, attach_error,
// query_error, rekey_error} + attempts); a failure is returned as ok=false, never thrown.
Json viewer_detach(const fs::path& root, const std::string& id, unsigned deadline_ms = 20000);
// The logged-on desktop by the guest's own console logon (D-20261105-03 (b), I-156), instead of the hidden
// WindowsSandboxClient logon: claims this host's viewer slot (viewer_busy when another workspace holds the
// desktop; a second logon would be refused by Winlogon and cost that VM its agent), asks the guest's
// console_logon until it is no longer in progress (deadline_ms), and on a logon hands the claim back as the
// kept, attached console desktop. The reply has the hidden viewer's fields the launcher reads (ok,
// already_logged_on, console_attached, hidden_logon_incomplete, elapsed_ms) and the guest's answer (logon).
// accept_unverified_part: the caller takes a Windows part the guest has no analyzed row for (the guest refuses the
// logon there otherwise, viewer_part_unverified; D-20261129-01). For a caller that checks the result itself.
Json desktop_logon(const fs::path& root, const std::string& id, unsigned deadline_ms = 90000, bool accept_unverified_part = false);
// Marks this request's claim as kept (broker viewer_session active=false kept=true): the
// slot stays with the workspace because its console session stays logged on (I-55), and
// the workspace's next viewer request takes it over. False when not confirmed.
// attached: the guest put that session on its console terminal (recorded on the claim; the host
// slot stays with this workspace - I-99).
bool keep_viewer_session(const fs::path& root, const std::string& id, const std::string& claim_id,
                         unsigned timeout_ms = 10000, bool attached = false) noexcept;
// The release step of `workspace viewer`: repeats viewer_logoff until the guest reports
// gone (the guest answers within the broker's 7 s budget and polls only briefly), the
// guest or broker fails, or `deadline_ms` passes. Returns {"session_logoff": <last reply
// + requested, attempts, release_elapsed_ms>, "session_released": bool}. An enhanced
// session takes about 25 s to log off in the lab (I-56), so several attempts are normal. With keep_session no request is
// made ({"requested": false}). Never throws: a failure is reported in session_logoff.
Json viewer_release(const fs::path& root, const std::string& id, bool keep_session, unsigned deadline_ms = 45000);
// Process exit code for a viewer result: 0 = client ran and the session was released
// (or kept on request, or detached and kept in console mode), 3 = the client's outcome is
// unknown or it was not started, 4 = the client ran but the session could not be released
// (another VM's viewer logon would stall, I-55) or the console detach/keep was not confirmed.
int viewer_exit_code(const Json& outcome);
// Hidden logon readiness from one guest info reply (pure; tested): ok and shell running, in a session
// other than the known numeric `baseline` (no baseline: never ready). The input desktop is not
// required: it stays Winlogon while the RDP client is connected (I-99).
bool shell_ready(const Json& reply, const Json& baseline);
// --resolution takeover readiness from one guest info reply (pure; tested): baseline = {session, remote,
// epoch, pid} read before the client started. Ready when the agent is still in that session, the session is
// remote (session_observation.remote_session_metric true), and that is new: not remote at the baseline, or
// - same agent pid only, epochs restart with the agent - current_display_epoch moved since. Only booleans
// and integers of the expected kinds count.
bool takeover_ready(const Json& reply, const Json& baseline);
// One top-level window of the hidden client, as the close path sees it after asking the main window
// to close: visible, of dialog class #32770, already present before the close, owned (through its
// owner chain) by a window that was asked to close, unowned with the closed window's title.
struct WindowFact { bool visible; bool dialog_class; bool in_snapshot; bool owned_by_closed; bool unowned_same_title; };
// The one confirmation dialog to answer (pure; tested): a visible #32770 that appeared after the close
// and is owned by a closed window, or is unowned and titled like it (WindowsSandboxClient's close
// confirmation is an unowned 'Windows 샌드박스' dialog, L1 2026-10-29). -1 when none or more than one.
int pick_confirmation(const std::vector<WindowFact>& windows);
// Runs the viewer; blocks until WindowsSandboxClient exits. The credential is issued
// only after the client exe and the RPC endpoint are in place. The result reports the
// container id, account, the client's exit code and timing - never the password - and
// rpc_initialize: how many Initialize calls the endpoint received and, for the first 16,
// the client's binding object and container argument with per-call match counts. ok is
// false when the client's exit status could not be read; a non-zero client exit code is
// reported as viewer_exit_nonzero (its meaning is not documented; recorded for the lab).
// With accept_audit=false the viewer is not started on a host that audits command
// lines (result ok=false, error=credential_audit_risk). After the client exits
// viewer_release logs the guest viewer session off unless keep_session is set. ok
// describes the client run only; "session_released" tells whether the slot is free,
// and viewer_exit_code maps the pair to the process exit code.
// With console the window signs in with the console account (WDAGUtilityAccount, as Windows
// Sandbox does); the guest moves its automation agent into that session, so window and AI
// share one desktop. Closing the window only disconnects it (never logged off, keep_session
// is moot): viewer_detach then re-keys the account and re-attaches the session to the
// console terminal while one exists, and the slot claim is kept for this workspace
// ("viewer_session_kept"). Either step failing sets console_detach_incomplete (exit 4).
// With hidden (console only, D-20261029-03) nobody sees the client: it runs on a private desktop,
// in a job that ends it with this process, and only signs the console account in. The agent's session
// is read first (agent_unavailable when it cannot be, before any credential). Once the agent has left
// that session for one whose shell (explorer) runs, the client's main window is asked to close; its
// confirmation dialog is answered OK (only a new dialog, owned by that window or unowned and titled
// like it, and only if it is the only one); a client still running after that is terminated - only
// this child, by its handle. Before the close the client's window is sized (physical pixels) to the
// console's screen so the shell lays out for it ("logon.fit": target, dpi, client size, matched). The session then goes to the console as
// above: the logged-on desktop DbiView shows. "logon", "client_end" (self|closed|terminated|running)
// and "client_close" report it; a logon that did not complete sets hidden_logon_incomplete (exit 4).
// A workspace whose console account is already signed in (kept claim) starts nothing:
// {"already_logged_on": true, "console_attached": ...}.
// --resolution WxH (with --console --hidden): takes the LOGGED-ON desktop over from the console with a
// hidden client sized to WxH and keeps it connected, so the session keeps that screen (its RDP monitor)
// while the workspace runs. It needs the desktop first (run the hidden logon without --resolution;
// otherwise "resolution_needs_desktop"): a session logged on through the hidden client keeps Winlogon as
// its input desktop while that client stays (I-99), a session taken over from the console does not. The
// client window cannot outgrow this host's screen: logon.fit reports the size it got. The command returns
// when the workspace is no longer Running (client ended with it: "client_end": "terminated_with_workspace",
// nothing detached), or - exit 4, "logon.resolution_ended" - when the client left, the broker was gone for
// 60 s (or only busy for 5 min), or the session stopped being remote. Then the client is closed and the
// guest is asked to put the session on the console, but once a window took it off the console no console
// session comes back (I-97): it is normally left disconnected (window-level automation) until another
// takeover. To change the size, stop the workspace and start it again. One such session per host, like
// any logged-on viewer session (I-55, I-99).
inline constexpr int min_resolution_width = 640, min_resolution_height = 480;
inline constexpr int max_resolution_width = 3840, max_resolution_height = 2160;
inline bool resolution_allowed(int width, int height) {
    return width >= min_resolution_width && height >= min_resolution_height &&
           width <= max_resolution_width && height <= max_resolution_height;
}
// "1280x800" -> {1280, 800}; {0, 0} for anything else (no sign, no spaces, decimal only, within range).
inline std::pair<int, int> parse_resolution(std::wstring_view text) {
    const auto x = text.find(L'x');
    if (x == std::wstring_view::npos || x == 0 || x + 1 >= text.size() || text.size() > 9) return {0, 0};
    const auto number = [](std::wstring_view digits) {
        int value = 0;
        if (digits.empty() || digits.size() > 4) return 0;
        for (const auto c : digits) {
            if (c < L'0' || c > L'9') return 0;
            value = value * 10 + (c - L'0');
        }
        return value;
    };
    const int width = number(text.substr(0, x)), height = number(text.substr(x + 1));
    if (!resolution_allowed(width, height)) return {0, 0};
    return {width, height};
}
// second_desktop (lab experiment, D-20261105-03, with console and hidden): log this workspace's console
// account on even while another workspace holds the host's viewer slot; the result says so.
Json viewer(const fs::path& root, const std::string& id, bool accept_audit = false, bool keep_session = false,
            bool console = false, bool hidden = false, int stay_width = 0, int stay_height = 0,
            bool second_desktop = false);
}
