#pragma once
// Pure decisions for the opt-in viewer-listener step in WorkspaceSession, kept
// apart so they can be tested without a service control manager or a guest.
#include <Windows.h>

namespace dbi::guest::workspace::viewer {
// Marker value written by the image builder; the session service acts only on
// a contract it knows. Bump both sides together when the guest step changes.
// 3: image also disables the first-sign-in user OOBE, and WorkspaceAgent serves
// viewer_credential (one-time local account) on this marker.
constexpr DWORD contract = 7;  // 7: complete the monitor only after a runtime viewer request, never in image preparation.
constexpr auto stop_event_name = LR"(Global\DBI.WorkspaceSessionStop)";
constexpr auto activation_event_name = LR"(Global\DBI.WorkspaceViewerRequested)";
inline DWORD revoke_error(DWORD error) {
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? ERROR_SUCCESS : error;
}
inline DWORD stop_error(HANDLE event) {
    const auto state = WaitForSingleObject(event, 0);
    return state == WAIT_TIMEOUT ? ERROR_SUCCESS : state == WAIT_OBJECT_0 ? ERROR_CANCELLED : GetLastError();
}
inline DWORD stop_error() {
    const auto event = OpenEventW(SYNCHRONIZE, FALSE, stop_event_name);
    if (!event) return GetLastError();
    const auto error = stop_error(event);
    CloseHandle(event);
    return error;
}

inline bool prepared(bool current_boot, DWORD listener, DWORD user_oobe, DWORD monitor) {
    return current_boot && listener == ERROR_SUCCESS && user_oobe == ERROR_SUCCESS && monitor == ERROR_SUCCESS;
}

// First boot of this image runs setup/OOBE. Setup\Upgrade present during that
// phase left the guest with OOBEInProgress=1 for good and the connection
// manager never started (I-41, and again when written early at runtime), so the
// value is written only once both progress flags read 0.
inline bool setup_complete(DWORD system_setup_in_progress, DWORD oobe_in_progress) {
    return system_setup_in_progress == 0 && oobe_in_progress == 0;
}

enum class Action { refuse, none, wait, start_only, restart };
struct Decision {
    Action action;
    DWORD error;  // the reason for refuse, else ERROR_SUCCESS
};
// What to do with TermService. Listeners already up (the layer's first boot wrote
// Setup\Upgrade, so termsrv created them on its own start) mean nothing: restarting
// a running TermService left every later session creation failing (LSM 36
// EvCsrInitialized 0x80004005, winlogon 4005; 3 of 6 lab VMs, I-48). Otherwise,
// after Setup\Upgrade is written, a stopped service only needs starting (its next
// start reads the value); a running or pending one is restarted so the connection
// manager re-runs listener setup. A disabled service is refused before anything
// is written.
// upgrade_present: Setup\Upgrade already exists (the layer kept the value its first
// boot wrote), so termsrv creates the listeners on its own start. The step then only
// waits for them: at boot+8 s they were sometimes not up yet, and restarting the
// service in that window broke every later session (I-53: restart branch -> LSM 36 +
// winlogon 4005 on both VMs; none branch -> fine).
inline Decision service_action(DWORD start_type, DWORD current_state, DWORD listeners, bool upgrade_present) {
    if (listeners) return {Action::none, ERROR_SUCCESS};
    if (start_type == SERVICE_DISABLED) return {Action::refuse, ERROR_SERVICE_DISABLED};
    if (current_state == SERVICE_STOPPED) return {Action::start_only, ERROR_SUCCESS};
    if (upgrade_present) return {Action::wait, ERROR_SUCCESS};
    return {Action::restart, ERROR_SUCCESS};
}
}
