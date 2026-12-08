#pragma once
#include "viewer_plan.hpp"

namespace dbi::guest::workspace::viewer {
// The event is owned by service_main. Its retirement and every readiness
// mutation share this lock, including delayed control-handler completion.
class Lifetime {
    SRWLOCK lock_ = SRWLOCK_INIT;
    HANDLE event_{};
    DWORD (*revoke_)(void*){};
    void* context_{};
    DWORD error_{};
    bool started_{}, finished_{};
    struct Lock {
        SRWLOCK& value;
        explicit Lock(SRWLOCK& lock) : value(lock) { AcquireSRWLockExclusive(&value); }
        ~Lock() { ReleaseSRWLockExclusive(&value); }
    };
    void remember(DWORD error) { if (!error_) error_ = error; }
    DWORD stop_locked() {
        if (!started_ || finished_) return error_;
        if (!SetEvent(event_)) remember(GetLastError());
        remember(revoke_error(revoke_(context_)));
        return error_;
    }
public:
    DWORD begin(HANDLE event, DWORD (*revoke)(void*), void* context = nullptr) {
        Lock lock(lock_);
        if (started_) return ERROR_ALREADY_INITIALIZED;
        started_ = true; event_ = event; revoke_ = revoke; context_ = context;
        // A prior service's Ready cannot authorize this service generation.
        error_ = stop_error(event_);
        if (!error_) error_ = revoke_error(revoke_(context_));
        if (error_) SetEvent(event_);
        return error_;
    }
    DWORD request_stop() {
        Lock lock(lock_);
        return stop_locked();
    }
    template<class Write, class Publish> DWORD commit_ready(Write&& write, Publish&& publish) {
        Lock lock(lock_);
        if (!started_ || finished_) return ERROR_NOT_READY;
        if (error_) return error_;
        if (const auto error = stop_error(event_)) return error;
        auto error = write();
        if (!error) error = publish();
        if (error) { remember(error); return stop_locked(); }
        return ERROR_SUCCESS;
    }
    template<class Write> DWORD commit_ready(Write&& write) {
        return commit_ready(write, []() -> DWORD { return ERROR_SUCCESS; });
    }
    DWORD fail(DWORD error) {
        Lock lock(lock_);
        remember(error);
        return stop_locked();
    }
    DWORD finish() {
        Lock lock(lock_);
        // Waits for any handler to finish revoking before returning its error.
        // Late handlers see finished_ and never use the soon-to-close event.
        const auto error = stop_locked();
        event_ = nullptr;
        finished_ = true;
        return error;
    }
};
}
