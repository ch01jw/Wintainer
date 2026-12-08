#pragma once
#include "common/platform.hpp"
#include "image/profile.hpp"
namespace dbi {
Json stable_inputs(const Json& snapshot);
void validate_snapshot(const Json& snapshot);
// Contract records keyed by file stem (windows-<build>.<ubr>-<arch>): {"id", "record"}.
// A missing directory yields none unless it was named explicitly (required).
std::vector<Json> load_contracts(const fs::path& directory, bool required = false);
// Shipped records plus this PC's own qualification records (D-20261030-02). A local record replaces
// the shipped one with the same id and is marked "source": "local"; it must be a trial ("trial" in
// every part, a named trial decision) and say "local": true, so a PC can qualify itself for a trial
// but can never claim a verified contract. Throws invalid_local_contract otherwise.
std::vector<Json> merge_contracts(std::vector<Json> shipped, std::vector<Json> local);
// <directory>\contracts and, when present, <directory>\contracts.local.
std::vector<Json> load_contract_set(const fs::path& directory);
Json plan_image(const Json& snapshot, const std::vector<Json>& profiles, bool offline, const std::vector<Json>& contracts = {});
// Pin the complete staged payload/settings independently of its installation directory.
std::string automation_scope_fingerprint(const Json& assets);
// The host plan is a candidate; actual request/payload checks precede cache use and boot.
// payload_sha256 is the run-time agent payload digest (pinned by scope v3, any digest under v4);
// empty for a v2 layer.
void require_execution_scope(const Json& plan, const Json& assets, bool viewer, const std::string& payload_sha256 = {});
// Cache admission includes the complete execution context except the run-time payload and the
// package's location (the inputs' source paths).
std::string execution_image_key(const Json& plan, const Json& assets, bool viewer, const std::string& payload_sha256 = {});
// The key images were prepared under before 2026-10-30, which also hashed the source paths: still
// looked up so a PC keeps the layer it already has.
std::string legacy_execution_image_key(const Json& plan, const Json& assets, bool viewer, const std::string& payload_sha256 = {});
// Trial execution on a build without a verified contract (D-20261028-01). A contract
// record whose parts are "trial" (or "verified") with execution_supported, a valid
// scope and a "trial" object naming the decision makes plan.trial.eligible true while
// can_execute stays false. Only when the request explicitly asks for it does this
// return the plan with trial.accepted=true; otherwise the plan is returned unchanged.
// can_execute, status, blockers and contract are never rewritten, so a stored plan
// stays a valid dbi.image-plan v1 document (schemas/image-plan.schema.json).
Json accept_trial(Json plan, bool requested);
// True when the plan permits execution: a verified candidate (can_execute) or an
// accepted trial. The runtime gates and require_execution_scope use this.
bool plan_permits(const Json& plan);
}
