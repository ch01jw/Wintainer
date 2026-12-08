#pragma once
#include "common/platform.hpp"
#include "image/build_record.hpp"
#include "image/builder.hpp"
#include <functional>

// Runs the build. This is the part that touches the machine: it creates a layer in the container
// store, fills it, and registers it.
//
// It is deliberately separate from builder.hpp, which only plans and refuses. A caller that wants to
// know what a build would do never has to link against anything that could start one.
//
// Everything here was run by hand first (LayerProbe, 2026-10-02) and the call shapes come from that,
// not from documentation: cmclient.dll's servicing exports are undocumented and resolved by name at
// run time, so a host that does not have them produces a recorded refusal rather than a crash.
namespace dbi::image {


struct BuildOutcome {
    ImageRecord record;
    std::string layer_id;   // what the service assigned, lowercase; empty if we never got that far
    fs::path layer_path;    // <store>\Layers\<guid>\Files
    bool persisted = false;
    bool platform_ready = false;
    std::string failed_step;  // the step that stopped the build, empty when it finished
    // Empty when the host's recipe and servicing stack were the same at both ends.
    std::vector<std::string> host_changes;
};

// File-only preparation boundary shared by execute_build and its provenance tests.
// Does not call CmService, load a hive or create a VM.
Json prepare_build_automation_assets(const BuildRequest& request, const fs::path& tools);

// Executes the plan.
//
// Refuses, without creating anything, when the plan cannot execute or `confirmed` is false: this
// creates state on the machine and that must be asked for, not inferred (AGENTS.md rule 1).
//
// `record_path` is required and acquired with create-new before creating any
// layer. A refused existing record is never replaced by exception reporting.
// Subsequent updates replace only this call's acquired record atomically.
// Trusted C++ experiment boundary only; production supplies no callback and
// neither the CLI nor an environment variable exposes it. Ownership is durable
// before this callback, which runs after setup_view and before worker creation.
using BeforePackages = std::function<void(const BuildOutcome&)>;
// Trusted lab fault boundary on this call's newly written private metadata only.
// Production supplies neither callback; no CLI/environment switch exposes them.
using BeforeCreate = std::function<void(const fs::path&)>;
BuildOutcome execute_build(const BuildRequest& request, const BuildPlan& plan, bool confirmed,
                           const fs::path& record_path, const BeforePackages& before_packages = {},
                           const BeforeCreate& before_create = {});

// What our image records claim against what the machine actually has.
//
// The image side of what `instance list`/`instance sweep` do for the runtime. It answers the two
// questions a crash leaves behind: which resources we claim that are gone, and which layers exist
// that no record of ours accounts for.
//
// It deletes nothing, and that is deliberate rather than unfinished. We have no safe primitive for
// removing a layer: the servicing API we call has no delete we have identified, and taking the
// registry key and the directory apart by hand is not something to do to a store that also holds
// the machine's own layers. So this reports, and the judgement stays with a person - which is the
// "NeedsReconcile" half of the gate rather than a substitute for it.
//
// `record_directory` is searched (not recursively) for *.imagerecord.json. `layer_store` defaults
// to the real store; it is a parameter so a test can point at a directory it made.
// Every storage and snapshot the service currently has, as {"storages":[...],"snapshots":[...]}.
// Reads HKLM\...\Containers\CmService. Exposed so reconcile can be given a different answer in a
// test; nothing else should need it.
Json registry_resources();

// `registry` defaults to reading the machine. A test passes its own so the comparison can be
// checked without a CmService to talk to.
Json reconcile_images(const fs::path& record_directory, const fs::path& layer_store = {},
                      const Json* registry = nullptr);
}
