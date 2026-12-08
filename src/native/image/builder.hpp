#pragma once
#include "common/platform.hpp"
#include "image/build_record.hpp"
#include "image/layer_metadata.hpp"
#include "image/recipe.hpp"

// DbiBuilder: the order a base image is built in, and what each step needs.
//
// The order is not ours. It is what updateagent!CreateContainerBaseImageInternal does
// (onecore\base\cbs\container\servicingcontainerhelper.cpp), and every step below was run by hand in
// the lab before it was written down here (H-46):
//
//   1 write LayerMetadata        BOM-less UTF-16LE; a fresh LayerId, the recipe's wcifs descriptor id
//   2 CmsServicingCreateLayer    the service assigns its own layer GUID and returns a handle
//   3 InitializeContainerBaseImage   turbostack builds the nucleus (fresh hives, empty WinSxS\Manifests)
//   4 CmsServicingSetupViewOfLayer   attaches the servicing view and returns a silo job handle
//   5 containerworker            installs the recipe's packages into the layer
//   6 CmsServicingAdjustLayer    applies the recipe's Adjustments.json
//   7 CmsServicingPersistLayer   registers the layer, its storage and its snapshot
//   8 CmsServicingWaitForPlatformReady   the platform materialises storage and specialisation
//
// Step 1 carries the requirement everything else depends on: the metadata's WcifsConfiguration
// descriptor id must be the recipe's own 6af57529-d6d7-4402-a31c-0828ede9e6f7. With any other value
// the servicing view projects a single entry instead of the host's 25,463, and step 5 dies in under a
// second with 0x80070002. That was isolated by experiment: same metadata but a fresh descriptor id
// fails under the TrustedInstaller token, and the recipe's descriptor id succeeds under plain SYSTEM
// (H-55). The worker's identity is therefore a preference, not a precondition - an earlier reading of
// this that blamed the token was wrong, because the run that first worked changed both at once.
//
// This header is the plan and its preconditions, kept separate from the Win32 calls so the order and
// the refusals can be tested without a machine that has CmService on it.
namespace dbi::image {

enum class BuildStep {
    WriteMetadata,
    CreateLayer,
    Nucleus,
    SetupView,
    InstallPackages,
    AdjustLayer,
    PersistLayer,
    WaitForPlatformReady,
};

std::string_view build_step_name(BuildStep step);

// Everything a build needs to know before it starts. A field that is empty is a build that cannot run,
// and plan_build says so by name rather than failing at the step that needed it.
struct BuildRequest {
    Recipe recipe;
    std::string layer_id;          // fresh GUID for this build; never the recipe's own
    fs::path work_directory;       // where the metadata document and the image record are written
    fs::path servicing_stack;      // the directory holding turbostack.dll and containerworker.exe
    fs::path host_root{LR"(C:\)"}; // the image the nucleus is derived from
    std::string host_build;        // 26200.9457, for the record
    std::string host_edition;      // Professional
    // The descriptor that layers our files over the host's drive. Changing it broke the build in the
    // one run that isolated it (H-55, this host at 26200.9457), so it is a field rather than a
    // constant only to let a test show that the refusal fires.
    std::string wcifs_layer_id{kRecipeWcifsLayerId};
    // Borrow the TrustedInstaller service's token for the worker. Preferred because it is the identity
    // the OS services with, not required: plain SYSTEM completes the install too (H-55).
    bool worker_as_trustedinstaller = true;
    // Experimental (H-147): a directory holding generalize/specialize scaffolding (Sysprep ActionFiles,
    // Setup\State\State.ini, Panther, and a SysprepStatus marker) to inject into the layer after adjust
    // and before persist. The native (CBS) layer has this scaffolding and the dbictl layer does not, and
    // CmSysprep specialize consumes it; this lets a run test whether injecting it unblocks wait-ready.
    // Empty = inject nothing (the default behaviour is unchanged).
    fs::path generalize_scaffold;
    // New product path: generate assets from this OS and packaged guest tools,
    // with a credential-free SYSTEM session service. Mutually exclusive with
    // historical --generalize-scaffold experiments.
    bool automation = false;
    // Preserve the exact observed source path used in automation_expected_inputs.
    // Empty retains the legacy host_root/Windows convention for native callers.
    fs::path automation_windows_directory;
    Json automation_expected_inputs; // optional cache-key pin, checked before layer creation
    // Opt-in with automation: enable the guest's enhanced-session listener so a
    // WindowsSandboxClient viewer can connect. Recorded in the asset manifest.
    bool automation_viewer_listener = false;
};

struct PlannedStep {
    BuildStep step;
    // What the step calls, in the words the evidence uses, so a reader can match a log line to a run.
    std::string calls;
    // Why it cannot run yet, empty when it can. A non-empty reason stops the whole plan: these steps
    // are not independent, and running a later one against a half-built layer is how resources leak.
    std::string blocked_by;
};

struct BuildPlan {
    std::vector<PlannedStep> steps;
    bool can_execute = false;
    std::vector<std::string> blockers;
};

// Builds the plan and checks the preconditions. Never touches the machine.
BuildPlan plan_build(const BuildRequest& request);

// The LayerMetadata options this request implies: the fresh layer id, and the recipe's shared wcifs
// descriptor id. Refuses a request whose layer id is the recipe's own, because PersistLayer then
// answers 0x800700B7 at the very end of a build that otherwise succeeded (H-47).
LayerMetadataOptions metadata_options_for(const BuildRequest& request);

// Starts the record for a build. The record is written before the first step so a build that dies in
// step 2 still leaves something that names what it was doing.
ImageRecord start_record(const BuildRequest& request, std::string image_id);

Json to_json(const BuildPlan& plan);
}
