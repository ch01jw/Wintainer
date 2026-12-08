#pragma once
#include "inspect/query_worker.hpp"
namespace dbi {
Json inspect_host(std::stop_token stop = {}, ULONGLONG deadline_tick = 0,
                  const inspection::QueryObserver& observer = {});
}
