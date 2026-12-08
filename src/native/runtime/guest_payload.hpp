#pragma once
#include "common/platform.hpp"
#include <array>
#include <string>
#include <vector>

// The agent payload a workspace receives at start (D-20261028-04). The layer carries only
// DbiBoot; the broker stages these files with a manifest under its root and attaches the
// directory to the running VM as a read-only VSMB share named "dbi-payload" - the same
// mechanism as a Windows Sandbox mapped folder or a Docker volume. DbiBoot (src/guest/DbiBoot)
// copies them after checking each SHA-256 and starts DbiWorkspaceSession.
namespace dbi::workspace {
inline constexpr std::array<const wchar_t*, 3> payload_files{L"WorkspaceSession.exe", L"WorkspaceAgent.exe", L"GuiProbe.exe"};
// The Wintainer Display driver and its setup tool (D-20261110-02): in the payload when the build made both (it needs
// the WDK, CMakeLists.txt DBI_WDK_DIR). Only .exe/.dll names, as DbiBoot accepts (src/guest/DbiBoot/boot_plan.hpp).
inline constexpr std::array<const wchar_t*, 2> display_payload_files{L"WintainerDisplay.exe", L"WintainerDisplay.dll"};
// The payload names for this tools folder: the required files, then the display pair when both are there.
std::vector<std::wstring> payload_names(const fs::path& tools);
inline constexpr char payload_share_name[] = "dbi-payload";

// {"text": manifest bytes, "sha256": digest of those bytes, "files": [{name, sha256}]} for the
// payload files next to the tools; throws when one is missing. The digest is what an execution
// scope v3 pins as payload_sha256 (a v4 scope accepts any digest, D-20261103-01).
Json payload_manifest(const fs::path& tools);
// Stages the payload at root\payload\<sha256>\ (created once, verified when present) with a
// protected ACL: owner and SYSTEM full, the Hyper-V "Virtual Machines" group read/execute so the
// VM worker can serve the share. Returns {"directory", "sha256"}.
Json stage_payload(const fs::path& root, const fs::path& tools, const std::string& owner_sid);
// The HCS modify document that attaches (or removes) the payload share.
Json payload_share_modification(const fs::path& directory, bool add);
}
