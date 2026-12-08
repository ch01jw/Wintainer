#pragma once
#include "common/platform.hpp"

namespace dbi::workspace {
// Only starts this installation's broker, not an arbitrary shell command.
// The caller must already be an elevated High administrator. Keep its own token,
// verify the native parent and suspended child, then use authenticated IPC.
bool process_in_job();
std::wstring broker_arguments(const fs::path& root, const fs::path& report = {});
fs::path launch_workspace_broker(const fs::path& root);
void require_native_broker_context();
}
