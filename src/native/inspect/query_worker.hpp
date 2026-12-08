#pragma once
#include "common/platform.hpp"
#include <functional>
#include <stop_token>

namespace dbi::inspection {
inline constexpr wchar_t feature_worker_argument[] = L"__inspect-features-v1";
inline constexpr size_t query_output_limit = 64 * 1024;
struct QueryOptions {
    DWORD timeout_ms = 15000;
    DWORD cleanup_timeout_ms = 3000;
    size_t max_output_bytes = query_output_limit;
    ULONGLONG deadline_tick{};
    std::stop_token stop;
};
struct QueryResult {
    std::string outcome = "not_started";
    std::string initial_outcome;
    std::string output;
    std::string native_detail;
    std::string cleanup_stage = "not_started";
    DWORD pid{}, exit_code{}, native_error{};
    DWORD cleanup_wait_result{WAIT_OBJECT_0}, cleanup_error{}, terminate_error{};
    bool exit_code_known{}, cleanup_confirmed = true;
    ULONGLONG elapsed_ms{};
};
using QueryObserver = std::function<void(const QueryResult&)>;
// Internal boundary, not a shell/external-command API. Production passes only
// the absolute packaged dbictl path and the fixed read-only worker argument.
QueryResult run_query_worker(const fs::path& executable, std::wstring_view argument,
                             const QueryOptions& options = {});
Json interpret_feature_query(const QueryResult& result);
Json query_metadata(const QueryResult& result);
Json inspect_features(std::stop_token stop = {}, ULONGLONG deadline_tick = 0,
                      const QueryObserver& observer = {});
int feature_worker_main() noexcept;
}
