#pragma once
#include "common/platform.hpp"
#include <functional>

namespace dbi::image {
// Only installed OS action files and our packaged executables are inputs.
// No existing Sandbox/Layer/template, Panther log or host answer file is read.
// viewer_listener (opt-in) adds a recorded flag; install then enables the
// guest's enhanced-session listener for a WindowsSandboxClient viewer.
Json automation_inputs(const fs::path& windows, const fs::path& tools, bool viewer_listener = false);
Json stage_automation_assets(const fs::path& windows, const fs::path& tools, const fs::path& output,
                             const Json& expected_inputs = Json(), bool viewer_listener = false);
void verify_automation_assets(const fs::path& assets, const Json& expected);
// Caller must supply the new layer Files path returned by its own create.
// Stops on incomplete copy/hive edits; never changes a user account or password
// (the generated answer file only describes the guest's own setup, D-20261028-02).
// The Sysprep action files enter the layer through filter_sysprep_actions against the
// layer's own files; the result reports each removed block.
Json install_automation_assets(const fs::path& assets, const fs::path& owned_layer_files, const Json& expected);
// Host Sysprep action files list the plugins of every component installed on the host,
// including roles a container layer never receives (Hyper-V: HyperVSysprepProvider.dll).
// Specialize stalls on a plugin it cannot load, so the platform-ready Sysprep VM idles
// for its whole 600 s (I-85). Returns `text` without each <imaging>...</imaging> block
// that names a sysprepModule for which module_present is false, and lists the removed
// blocks ({assembly, modules}) in `removed`. Text outside the blocks is kept byte for
// byte. Unbalanced blocks (including a stray </imaging> before a block) throw
// Error("action_file_unparsable"). install_automation_assets removes a block only when a
// module is positively absent inside the layer; undecidable modules keep the block and
// are listed in action_files[].undetermined.
std::string filter_sysprep_actions(const std::string& text, const std::function<bool(const std::string&)>& module_present,
                                   Json& removed);
}
