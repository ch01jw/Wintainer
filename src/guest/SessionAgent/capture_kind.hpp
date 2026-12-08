// Classification of Desktop Duplication results and of a whole capture run for SessionAgent (gate
// P2-GUI-02). Kept apart from the D3D code so the unit tests can check that "nothing changed" (timeout)
// is never reported as a session problem, a session problem is never reported as "nothing changed",
// and a target-window problem never hides either of them.
#pragma once
#include <Windows.h>

namespace dbi::guest::agent {

enum class Kind {
    frame,                 // the desktop image was updated since the previous acquisition
    pointer_only,          // acquired, but only the pointer changed (LastPresentTime == 0)
    timeout,               // no update within the timeout; the duplication is still valid
    access_lost,           // desktop switch, mode change or device loss: recreate, new display epoch
    session_disconnected,  // the session has no connected display path
    unavailable,           // not allowed right now (secure desktop, duplication limit reached)
    error,                 // anything else; also recreates the duplication
};

enum class Stage { duplicate, acquire };

constexpr const char* kind_name(Kind kind) {
    switch (kind) {
    case Kind::frame: return "frame";
    case Kind::pointer_only: return "pointer_only";
    case Kind::timeout: return "timeout";
    case Kind::access_lost: return "access_lost";
    case Kind::session_disconnected: return "session_disconnected";
    case Kind::unavailable: return "unavailable";
    case Kind::error: return "error";
    }
    return "unknown";
}

// last_present_time is DXGI_OUTDUPL_FRAME_INFO::LastPresentTime and only matters when an acquisition
// succeeded. A successful DuplicateOutput is not a frame; callers classify only its failures.
constexpr Kind classify(Stage stage, HRESULT hr, LONGLONG last_present_time = 0) {
    if (SUCCEEDED(hr)) return stage == Stage::acquire && last_present_time == 0 ? Kind::pointer_only : Kind::frame;
    switch (hr) {
    case DXGI_ERROR_WAIT_TIMEOUT: return stage == Stage::acquire ? Kind::timeout : Kind::error;
    case DXGI_ERROR_ACCESS_LOST:
    case DXGI_ERROR_DEVICE_REMOVED:
    case DXGI_ERROR_DEVICE_RESET: return Kind::access_lost;
    case DXGI_ERROR_SESSION_DISCONNECTED: return Kind::session_disconnected;
    case DXGI_ERROR_NOT_CURRENTLY_AVAILABLE:
    case E_ACCESSDENIED: return Kind::unavailable;
    // DuplicateOutput documents UNSUPPORTED as "retry after a desktop switch or mode change".
    case DXGI_ERROR_UNSUPPORTED: return stage == Stage::duplicate ? Kind::unavailable : Kind::error;
    default: return Kind::error;
    }
}

// Whether the duplication (and device) must be dropped and created again before the next attempt.
constexpr bool needs_recreate(Kind kind) {
    return kind != Kind::frame && kind != Kind::pointer_only && kind != Kind::timeout;
}

// Counts over one capture run. A "new" frame is an image frame other than the first acquisition after
// each successful DuplicateOutput, which returns the current desktop rather than a new present.
struct Tally {
    unsigned new_frames = 0;
    unsigned target_frames = 0;     // new frames whose target area was read back successfully
    unsigned target_not_found = 0;  // new frames while the window did not exist
    unsigned target_unusable = 0;   // new frames while the window existed but could not be read (minimized, other output, off-screen, rotated)
    unsigned read_errors = 0;       // new frames whose read-back failed
    unsigned first_read_errors = 0; // first acquisitions whose read-back failed (each one also recreates)
    unsigned problems = 0;          // access_lost, session_disconnected, unavailable and error results (including a
                                    // DuplicateOutput that cannot start: missing output, enumeration failure), release failures
};

enum class Outcome { frames_acquired, fatal, session_problem, no_new_frames, target_not_found, target_unusable, read_failed };

constexpr const char* outcome_name(Outcome outcome) {
    switch (outcome) {
    case Outcome::frames_acquired: return "frames_acquired";
    case Outcome::fatal: return "fatal";
    case Outcome::session_problem: return "session_problem";
    case Outcome::no_new_frames: return "no_new_frames";
    case Outcome::target_not_found: return "target_not_found";
    case Outcome::target_unusable: return "target_unusable";
    case Outcome::read_failed: return "read_failed";
    }
    return "unknown";
}

constexpr int exit_code(Outcome outcome) {
    switch (outcome) {
    case Outcome::frames_acquired: return 0;
    case Outcome::fatal: return 1;
    case Outcome::session_problem: return 3;
    case Outcome::no_new_frames: return 4;
    case Outcome::target_not_found: return 5;
    case Outcome::target_unusable: return 6;
    case Outcome::read_failed: return 7;
    }
    return 1;
}

// Without a new frame the run is judged by the session and duplication alone (a read that failed on every
// first acquisition is a read failure, not "only timeouts"); target problems are only reported when new
// frames arrived but none of them could be read at the target.
constexpr Outcome decide(const Tally& tally) {
    if (tally.target_frames > 0) return Outcome::frames_acquired;
    if (tally.new_frames == 0) {
        if (tally.problems) return Outcome::session_problem;
        return tally.first_read_errors ? Outcome::read_failed : Outcome::no_new_frames;
    }
    if (tally.read_errors) return Outcome::read_failed;
    if (tally.target_unusable) return Outcome::target_unusable;
    if (tally.target_not_found) return Outcome::target_not_found;
    return Outcome::read_failed;
}

}  // namespace dbi::guest::agent
