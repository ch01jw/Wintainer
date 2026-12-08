#pragma once
// One call that may wait on another program (the clipboard's owner answering WM_DESTROYCLIPBOARD or
// WM_RENDERFORMAT) runs on a detached worker while the control thread waits a bounded time. Kept out of
// main.cpp so the timing rules can be tested with a blocking fake.
#include <Windows.h>
#include <atomic>
#include <functional>
#include <memory>
#include <thread>

namespace dbi::guest::workspace::bounded_worker {

enum class Wait { done, timed_out, busy, start_failed, wait_failed };

// The worker's completion event, owned jointly by the caller and the worker so either may go first.
struct Done {
    HANDLE event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    ~Done() { if (event) CloseHandle(event); }
    Done() = default;
    Done(const Done&) = delete;
    Done& operator=(const Done&) = delete;
};

// Runs `work` on a detached thread unless one still runs (`busy`, then nothing starts), and waits up to
// `wait_ms`. The worker clears `busy` before it signals, also after the caller stopped waiting, so a
// request just after it ends is not refused. `work` must not throw (it runs noexcept on its thread); after
// timed_out the caller must not read what `work` writes (it may still be writing).
// When the wait ends without the work, `give_up` decides: true, and the caller stops (timed_out); false
// (the work is already past its point of no return), and the caller waits once more for the real result.
inline Wait run(std::atomic<bool>& busy, std::function<void()> work, DWORD wait_ms,
                const std::function<bool()>& give_up = {}) {
    auto done = std::make_shared<Done>();
    if (!done->event) return Wait::start_failed;
    if (busy.exchange(true)) return Wait::busy;
    try {
        std::thread([&busy, done, work = std::move(work)]() noexcept {
            try { work(); } catch (...) {}
            busy = false;
            SetEvent(done->event);
        }).detach();
    } catch (...) {
        busy = false;
        return Wait::start_failed;
    }
    DWORD waited = WaitForSingleObject(done->event, wait_ms);
    if (waited == WAIT_OBJECT_0) return Wait::done;
    if (give_up && !give_up()) {
        waited = WaitForSingleObject(done->event, wait_ms);
        if (waited == WAIT_OBJECT_0) return Wait::done;
    }
    return waited == WAIT_TIMEOUT ? Wait::timed_out : Wait::wait_failed;
}

// The point of no return of a job that changes something (the clipboard write): the worker takes it
// with commit() just before the change, the caller who stops waiting takes abandon(). Exactly one wins.
class Stage {
public:
    bool commit() { return move(running, committed); }   // false: the caller has given up; do not change it
    bool abandon() { return move(running, abandoned); }  // false: the change is under way (or done); wait for it
    bool given_up() const { return value_ == abandoned; }

private:
    static constexpr int running = 0, committed = 1, abandoned = 2;
    bool move(int from, int to) { int expected = from; return value_.compare_exchange_strong(expected, to); }
    std::atomic<int> value_{running};
};
}
