#pragma once
// A program's start (the agent's run). CreateProcessW returns once the new process exists, and for a large program
// on a shared folder that takes longer than the host waits for a reply: Code.exe of VS Code from a VSMB share took
// more than the host's 7 s (lab 2026-11-04, I-142). So the start runs on a worker (bounded_worker.hpp) and the reply
// waits at most wait_ms. If the start has not finished by then, the reply says it is still under way (pending, its
// run_id and the agent's pid, outcome unknown) and the worker finishes alone. The outcomes (pid or the error) of the
// last kRecent starts are kept and read back with runs() (the agent's info) once the worker marked each finished;
// nothing reads one before that. run_id counts from 1 in each agent process, so a caller matches run_id and
// agent_pid. One start at a time: another run while one is under way is refused (run_in_progress, with the run_id
// of the one under way; pending_ms while it is still starting, finishing while its worker is just ending).
// Budget: the host's whole control call (runtime/workspace_control.cpp execute()) gets 7 s: the helper's start, the
// agent's connection (accept up to 3 s), the request, this wait and the reply. The agent uses 2 s.
#include <Windows.h>

#include <nlohmann/json.hpp>

#include "bounded_worker.hpp"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace dbi::guest::workspace::run_start {

struct Outcome {
    DWORD pid{};
    DWORD error{};  // 0: the process was made
};
// Makes the process (CreateProcessW in the agent; a fake in tests). It may write into `line`.
using Start = std::function<Outcome(std::wstring& line)>;

struct Job {
    std::wstring line;
    std::uint64_t id{};
    ULONGLONG started_ms{};
    Outcome outcome;                     // written by the worker before `finished`
    ULONGLONG finished_ms{};             // likewise
    std::atomic<bool> finished{false};   // release by the worker, acquire by a reader
};

inline constexpr std::size_t kRecent = 8;

class Starter {
public:
    Starter(Start start, DWORD wait_ms) : state_(std::make_shared<State>()) {
        state_->start = std::move(start);
        state_->wait_ms = wait_ms;
    }

    nlohmann::json run(std::wstring line) {
        const auto state = state_;
        std::shared_ptr<Job> current;
        {
            std::lock_guard lock(state->mutex);
            if (!state->recent.empty()) current = state->recent.front();
        }
        // The agent serves one request at a time, so nothing else starts between this check and the worker.
        if (state->busy.load()) return refused(current);
        auto job = std::make_shared<Job>();
        job->line = std::move(line);
        job->id = state->next.fetch_add(1);
        job->started_ms = GetTickCount64();
        {
            std::lock_guard lock(state->mutex);
            state->recent.push_front(job);
            if (state->recent.size() > kRecent) state->recent.pop_back();
        }
        // The worker holds `state` (and with it the busy flag bounded_worker clears) until it ends.
        const auto waited = bounded_worker::run(state->busy, [state, job] {
            Outcome outcome;
            try { outcome = state->start(job->line); }
            catch (...) { outcome = {0, ERROR_INTERNAL_ERROR}; }
            job->outcome = outcome;
            job->finished_ms = GetTickCount64();
            job->finished.store(true, std::memory_order_release);
        }, state->wait_ms);
        const DWORD wait_error = waited == bounded_worker::Wait::wait_failed ? GetLastError() : ERROR_SUCCESS;
        switch (waited) {
        case bounded_worker::Wait::busy:
        case bounded_worker::Wait::start_failed: {
            // No worker took this job: the last start is still the earlier one.
            {
                std::lock_guard lock(state->mutex);
                if (!state->recent.empty() && state->recent.front() == job) state->recent.pop_front();
            }
            if (waited == bounded_worker::Wait::busy) return refused(current);
            return {{"ok", false}, {"error", "run_thread"}, {"win32", 0}, {"win32_known", false}, {"task_completed", false}};
        }
        case bounded_worker::Wait::timed_out:
            // No "started": the process may exist already; only its outcome is not known yet.
            return {{"ok", true}, {"pending", true}, {"outcome_unknown", true}, {"run_id", job->id}, {"agent_pid", GetCurrentProcessId()},
                    {"wait_ms", state->wait_ms}, {"task_completed", false}};
        case bounded_worker::Wait::wait_failed:
            return {{"ok", false}, {"error", "run_wait"}, {"win32", wait_error}, {"pending", true}, {"outcome_unknown", true},
                    {"run_id", job->id}, {"agent_pid", GetCurrentProcessId()}, {"task_completed", false}};
        case bounded_worker::Wait::done:
            break;
        }
        // done: the worker signalled after writing the outcome.
        if (job->outcome.error)
            return {{"ok", false}, {"error", "create_process"}, {"win32", job->outcome.error}, {"run_id", job->id},
                    {"agent_pid", GetCurrentProcessId()}, {"task_completed", false}};
        return {{"ok", true}, {"pid", job->outcome.pid}, {"started", true}, {"run_id", job->id}, {"agent_pid", GetCurrentProcessId()},
                {"task_completed", false}};
    }

    // A worker still runs (it clears this just after it marked its start finished).
    bool busy() const { return state_->busy.load(); }

    // The last start: null before any; pending with how long it has been going; or its pid or error.
    nlohmann::json last() const {
        std::shared_ptr<Job> job;
        {
            std::lock_guard lock(state_->mutex);
            if (!state_->recent.empty()) job = state_->recent.front();
        }
        return job ? describe(*job) : nlohmann::json(nullptr);
    }
    // The last kRecent starts, newest first, each as last() describes it.
    nlohmann::json runs() const {
        std::deque<std::shared_ptr<Job>> jobs;
        {
            std::lock_guard lock(state_->mutex);
            jobs = state_->recent;
        }
        auto out = nlohmann::json::array();
        for (const auto& job : jobs) out.push_back(describe(*job));
        return out;
    }

private:
    struct State {
        Start start;
        DWORD wait_ms{};
        std::atomic<bool> busy{false};
        std::atomic<std::uint64_t> next{1};
        mutable std::mutex mutex;
        std::deque<std::shared_ptr<Job>> recent;  // the starts a worker took, newest first, finished or not
    };

    static nlohmann::json describe(const Job& job) {
        nlohmann::json out{{"run_id", job.id}};
        if (!job.finished.load(std::memory_order_acquire)) {
            out["pending"] = true;
            out["pending_ms"] = GetTickCount64() - job.started_ms;
            return out;
        }
        out["pending"] = false;
        out["elapsed_ms"] = job.finished_ms - job.started_ms;
        if (job.outcome.error) {
            out["error"] = "create_process";
            out["win32"] = job.outcome.error;
        } else {
            out["pid"] = job.outcome.pid;
        }
        return out;
    }

    // The worker that runs is the newest start's (the only one that can be under way).
    static nlohmann::json refused(const std::shared_ptr<Job>& current) {
        nlohmann::json out{{"ok", false}, {"error", "run_in_progress"}, {"win32", ERROR_BUSY}, {"agent_pid", GetCurrentProcessId()},
                           {"task_completed", false}};
        if (current) {
            out["run_id"] = current->id;
            if (current->finished.load(std::memory_order_acquire)) out["finishing"] = true;  // its worker is just ending
            else out["pending_ms"] = GetTickCount64() - current->started_ms;
        }
        return out;
    }

    std::shared_ptr<State> state_;
};

}  // namespace dbi::guest::workspace::run_start
