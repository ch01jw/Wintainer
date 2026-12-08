#pragma once
#include "runtime/workspace.hpp"

namespace dbi::workspace {
struct Identity {
    std::string sid;
    DWORD integrity = 0;
};
Identity current_identity();
bool authorized(const Identity& owner, const Identity& peer);
std::wstring pipe_name(const fs::path& root, const Identity& owner);
Json call_broker(const fs::path& root, const Json& request, DWORD timeout_ms = 10000);
// SHA-256 of the running dbictl.exe. The CLI sends it with start, image-retire, reconcile and
// image-cleanup-plan as "client_binary"; a broker of another build refuses those (broker_version_mismatch).
std::string own_binary_sha256();
// Injectable boundaries are for in-process contract tests, not CLI test modes.
// The observer can model a reply delayed after a real state mutation.
using ResponseObserver = std::function<void(const Json&, const Json&)>;
// reconciler: answers the "reconcile" request (Manager::reconcile); none in tests unless given.
int serve_broker(const fs::path& root, Runner runner, std::stop_token stop = {}, Controller controller = {},
                 ResponseObserver before_response = {}, ShareFactory shares = {}, Reconciler reconciler = {});
int cli(int argc, wchar_t** argv);
}
