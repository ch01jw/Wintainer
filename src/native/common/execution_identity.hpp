#pragma once
#include "common/platform.hpp"

namespace dbi {
// Reject any existing thread token, including identification-only tokens.
// Query failure is not absence. Does not change the caller's identity.
void require_process_execution_context();
// The scoped runtime uses its own elevated High administrator process. Enable
// and read back its SeDebug privilege once needed, and retain it for this process
// lifetime (no per-build restore that races other workspace threads).
// Never borrows a token, starts a service, or changes another process.
Json prepare_high_execution_context();
}
