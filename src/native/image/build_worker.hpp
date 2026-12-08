#pragma once
#include "common/platform.hpp"
#include <functional>

namespace dbi::image {
// Called with exact owned process identity while suspended, and after Resume.
// Production persists the record; failure prevents further package processing.
using BuildWorkerObserver = std::function<void(const Json&)>;
Json run_build_worker(const fs::path& program, const std::wstring& arguments,
                      HANDLE primary_token, DWORD timeout_ms, const BuildWorkerObserver& record_worker);
}
