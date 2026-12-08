#pragma once
#include "common/platform.hpp"

// Checks that a layer we built is the thing we think it is.
//
// The checks come from what the lab showed a finished layer looks like, and from what it showed a
// half-finished one looks like, because those are the two cases that must be told apart:
//
//   * the OS files are WCI placeholders - reparse points carrying the host's size, not copies. A layer
//     whose files are real copies is not reusing the host and is not what this product builds; a layer
//     with neither is one the install never filled.
//   * the guest hives exist and are registry files (regf), with COMPONENTS large because the component
//     store was written into it. An install that died before the registry commit leaves 8 KB stubs.
//   * WinSxS carries the component directories plus the names the servicing view and the install leave
//     behind: Catalogs, InstallTemp, Manifests, SettingsManifests, Temp. (migration.xml and pending.xml
//     exist only while an install is running; requiring them fails a good layer.)
//   * the boot files the firmware reads before the guest OS exists are present, and the ones
//     absent from the OS's own layer are absent here too. Five carry their own bytes, five are
//     placeholders, and only a file with its own bytes can disagree with the host about size -
//     a placeholder reports the host's size by construction, so that comparison cannot fail.
//   * the whole tree claims far more bytes than it occupies, because most files hold none here.
//
// Content is read only when asked for (--read-samples), on the theory that reading a placeholder
// hydrates it and so changes the layer.
//
// Measured 2026-10-02 (L1, 26200.9457), and the theory did not hold for the read we actually do:
// opening the three sample placeholders WITHOUT FILE_FLAG_OPEN_NO_RECALL and reading their first
// two bytes left the layer byte-identical - 52,446 files, 11,764,619,259 logical, 810,818,256
// allocated, 23,650 WCI tags before and after, and all three still placeholders with 0 allocated.
// That is two bytes each, not a full file; whether reading a placeholder to the end hydrates it is
// still unmeasured, so the flag stays opt-in.
namespace dbi::image {

struct VerifyOptions {
    fs::path layer_files;        // <store>\Layers\<guid>\Files
    fs::path host_root{LR"(C:\)"};
    // Hydrates the sampled files by reading their first bytes. Off by default: it changes the layer.
    bool read_samples = false;
    // How many WinSxS component directories to look at. All of them is tens of thousands of stats.
    unsigned sample_components = 200;
    // Walks the whole Files tree to compare what the layer claims to weigh with what it occupies on
    // this volume. A few seconds on an 80,000-file layer, and the one check that tests the product's
    // central claim rather than a symptom of it.
    bool measure_footprint = true;
    // The packages the recipe asked for. When this is non-empty, the layer is checked for evidence
    // that each one actually went in.
    //
    // This exists because of H-83: containerworker returns 0x00000000 for a package name it cannot
    // resolve, so a typo in the recipe silently yields a layer without that package, and nothing
    // else here would notice - plan_build only checks the list is non-empty, and the WinSxS check
    // counts directories.
    std::vector<std::string> expected_packages;
};

struct VerifyResult {
    Json report;
    bool ok = false;
    std::vector<std::string> problems;
};

// Reads only (unless options.read_samples). Never throws for a failed check - a failed check is a
// result, and a verifier that throws cannot report the other checks.
VerifyResult verify_layer(const VerifyOptions& options);
}
