#pragma once
#include "common/platform.hpp"

// Making the layer show the guest what the guest is supposed to see.
//
// A finished layer holds more than its Files directory (observed on 26200.9457):
//
//   Files\                        the OS tree, with Windows\System32\config\SYSTEM at 9,474,048 B
//   Specialization\Windows\...    the SPECIALISED hives, with SYSTEM at 9,699,328 B - a different file
//   Specialization\Bindings\      bindings.bcf entries, 511 KB and 1.2 MB
//   Bindings\config.json          {"Version":1}
//   Hives\{SYSTEM,SOFTWARE,SAM,SECURITY,DEFAULTUSER}_BASE   zero-length reparse points
//
// The compute system document shares Files and nothing else. So a guest that boots from the share
// alone reads the unspecialised hives - and that is a guest that cannot start. The platform closes
// that gap outside the document, by attaching a storage filter to the layer so that reading through
// Files yields the merged view.
//
// This is the step we were missing: without it a VM built from any layer - including the one the OS
// built for itself - resets 0.2 seconds after the firmware starts (H-59).
namespace dbi::runtime {

struct FilterResult {
    bool attached = false;
    Json detail = Json::object();
};

// Attaches the layer storage filter to `layer_root` (the directory holding Files, Hives and
// Specialization). Reports rather than throws: a platform that does not offer the export is an
// answer, not an exception.
FilterResult attach_layer_filter(const fs::path& layer_root, std::string_view layer_id);

// Detaches it again. Called when an instance stops, so a layer is not left filtered because a run
// ended badly.
Json detach_layer_filter(const fs::path& layer_root);
}
