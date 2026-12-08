#pragma once
#include "common/platform.hpp"

// Orchestrator policy engine (the "brain"): take a DECOMPOSED task plan, measure each unit's R/W/X operations and the
// trust of each named resource (default-deny: only user/derived/builtin-origin resources are trusted; web/external/unknown
// are untrusted), and decide per unit whether it runs on the HOST or must be routed to the disposable no-network sandbox.
// For sandbox units it emits an isolated-run request (schemas/isolated-run.schema.json) ready for the executor.
//
// The routing decision is deterministic and auditable -- this engine, not the plan author, is the security boundary. A
// separate decomposer (built elsewhere) may PRODUCE the plan, but it is always validated and routed here.
namespace dbi::orchestrator {

// Validate (structural + referential) and route a plan. Throws dbi::Error("invalid_plan", ...) on a malformed/hostile
// plan (undeclared resource, bad op mode, a sandbox unit with no command, ...). Returns {task, task_id, routing[]}.
Json route(const Json& plan);

}  // namespace dbi::orchestrator
