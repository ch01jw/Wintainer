// The guest agent's console_logoff decision (guest/WorkspaceAgent/console_logoff.hpp, D-20261104-04): no console
// account session is "gone"; a session is asked for once, then not again until kRetryMs passed or another session
// is there. end() logs a session off and is never called here (a host test must not end a session).
#include <Windows.h>
#include "WorkspaceAgent/console_logoff.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace dbi::guest::workspace;
int checks = 0;
void expect(bool condition, const std::string& what) {
    ++checks;
    if (!condition) throw std::runtime_error(what);
}
}

int main() {
    try {
        using console_logoff::decide;
        const ULONGLONG now = 10'000'000;
        auto step = decide(0, 0, 0, now);
        expect(step.gone && !step.request, "no console account session: gone, nothing to ask");
        step = decide(0, 2, now - 1000, now);
        expect(step.gone && !step.request, "gone after a logoff was asked for");
        step = decide(2, 0, 0, now);
        expect(!step.gone && step.request, "a session never asked for: ask now");
        step = decide(2, 2, now - 1000, now);
        expect(!step.gone && !step.request, "the same session asked for a moment ago: not again");
        step = decide(2, 2, now - console_logoff::kRetryMs, now);
        expect(!step.gone && step.request, "the same session still there after the retry time: ask again");
        step = decide(3, 2, now - 1000, now);
        expect(!step.gone && step.request, "another session (a new logon): ask for it");
        step = decide(2, 2, 0, now);
        expect(step.request, "no time recorded counts as never asked");

        // answer(): the reply for a lookup and the last attempt.
        using console_logoff::answer;
        viewer_account::ConsoleState state;
        bool request = true;
        state.error = ERROR_ACCESS_DENIED;
        auto reply = answer(state, nullptr, now, 1, request, true, 0);
        expect(!reply.value("ok", true) && reply.value("error", "") == "console_logoff_query" && reply.value("win32", 0) == 5 &&
                   !reply.contains("gone") && !request, "a failed lookup that found no session is a failure, never gone: " + reply.dump());
        state = {};
        reply = answer(state, nullptr, now, 1, request, true, 0);
        expect(reply.value("ok", false) && reply.value("gone", false) && !request, "no console account session: gone");
        reply = answer(state, nullptr, now, 1, request, false, 0);
        expect(reply.value("ok", false) && !reply.value("gone", true) && reply.value("settling", false) && !request,
               "no session but the console not settled (no idle logon screen twice): not gone yet");
        reply = answer(state, nullptr, now, 1, request, true, 5000);
        expect(reply.value("ok", false) && !reply.value("gone", true) && reply.value("logon_may_be_running", false) &&
                   reply.value("retry_in_ms", 0) == 5000 && !request, "within the grace after an unfinished console logon: not gone yet");
        state.session = 2;
        reply = answer(state, nullptr, now, 2, request, true, 5000);
        expect(request && !reply.value("gone", true), "a session found is logged off whatever the grace");
        state = {};
        state.session = 2;
        reply = answer(state, nullptr, now, 2, request, true, 0);
        expect(reply.value("ok", false) && !reply.value("gone", true) && reply.value("logoff_requested", false) && request &&
                   reply.value("own_session", false), "a session found: a logoff is asked for (this agent's own session): " + reply.dump());
        state.error = ERROR_ACCESS_DENIED;  // another session could not be read, this one was found
        reply = answer(state, nullptr, now, 1, request, true, 0);
        expect(reply.value("ok", false) && request && !reply.value("own_session", true), "a found session counts even if another could not be read");
        state.error = ERROR_SUCCESS;
        console_logoff::Attempt pending;
        pending.session = 2;
        pending.at = now - 1000;
        reply = answer(state, &pending, now, 1, request, true, 0);
        expect(reply.value("ok", false) && !request && !reply.value("logoff_requested", true) && reply.value("requested_ms_ago", 0) == 1000 &&
                   !reply.contains("ended"), "a logoff under way is not asked again and has no outcome yet: " + reply.dump());
        console_logoff::Attempt refused;
        refused.session = 2;
        refused.at = now - 2000;
        refused.outcome.ended = 3;
        refused.outcome.logoff_error = ERROR_ACCESS_DENIED;
        refused.done = true;
        reply = answer(state, &refused, now, 1, request, true, 0);
        expect(!reply.value("ok", true) && reply.value("error", "") == "console_logoff_refused" && reply.value("win32", 0) == 5 &&
                   reply.value("ended", 0) == 3 && !request, "a refused logoff is reported with its code: " + reply.dump());
        refused.at = now - console_logoff::kRetryMs;
        reply = answer(state, &refused, now, 1, request, true, 0);
        expect(request && reply.value("ok", false) && reply.value("logoff_requested", false) && reply.value("previous_logoff_win32", 0) == 5,
               "after the retry time it is asked again, the old refusal kept as history: " + reply.dump());
        state.session = 4;  // a new logon since
        reply = answer(state, &refused, now - console_logoff::kRetryMs + 1, 1, request, true, 0);
        expect(reply.value("ok", false) && request && !reply.contains("ended"), "another session is asked for, the old outcome is not its");
        std::cout << "console logoff checks passed: " << checks << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED after " << checks << " checks: " << error.what() << "\n";
        return 1;
    }
}
