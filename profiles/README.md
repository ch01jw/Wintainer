# Observation profiles

Profiles pin a build, recipe and servicing file identities to a local observation. A matching profile is **not** an approved image-generation ABI. Profiles always carry `execution_contract: "unverified"`.

## Generating profiles on the host

The project follows the host's Windows Update (D-20260927-02), so profiles are generated on the host instead of being pinned to one build:

```powershell
dbictl profile generate [--snapshot INSPECT.json] [--out NEW.json]      # print or save a profile for this host
dbictl profile refresh  [--snapshot INSPECT.json] [--profiles DIR]      # add a profile for a new OS build
```

- `refresh` writes `DIR/windows-<build>.<ubr>-<arch>.json` only when no profile matches the host's build, UBR, edition and architecture. If one matches, it reports `current` (exit 0) or `drifted` with the differing groups (exit 3). In that case it keeps the existing profile's recipe and servicing stack names and reports `selection_rule_differs` when the selection rule would choose differently. OS matching uses only build, UBR, edition and architecture, the same as `image plan`. It never replaces or deletes a profile; a file name used by another profile yields `profile_path_occupied`. Since 2026-10-30 the default `DIR` is `profiles.local` next to the executable (this PC's own observation, D-20261030-02); pass `--profiles profiles` to update this directory.

## This PC's records (D-20261030-02)

`dbictl` reads the shipped `profiles\` and `contracts\` next to it together with this PC's `profiles.local\` and `contracts.local\`, written by the launcher's `qualify -Trial`. A local profile replaces the shipped one for the same OS identity or id. A local contract must say `"local": true`, be `trial` in every part and name its `trial.decision`; it can never make a build verified, and a shipped contract never applies to a local profile. Plans report `profile.source` / `contract.source` (`shipped`, `local`, or `named` for an explicit `--profiles`/`--contracts`) and `shadowed_shipped`. Profile files may not carry `record_source`; `*.local` folders cannot be passed as `--profiles`/`--contracts`.
- Recipe and servicing stack candidates are chosen by explicit name (`--recipe`, `--servicing-stack`), then by the CBS component store's current winner (`HKLM\...\SideBySide\Winners`, read-only), then only if exactly one candidate exists. There is no highest-version rule. Snapshots taken before 0.2.0 have no winner data and need explicit names when several candidates exist.

## Planning

`dbictl image plan` matches the profile with the host's exact OS identity. If the host is newer than the closest profile of the same edition and architecture, the plan reports `profile.status: "stale"` with blocker `profile_stale`. If the host is older, the blocker is `unsupported_host_profile`.

Contract records in `../contracts/windows-<build>.<ubr>-<arch>.json` apply only to that exact build, the matched profile ID and unchanged inputs. Only parts marked `verified` remove their blocker. `verified_candidate` also requires `execution_supported: true` in the record and still has `can_execute: false`. An explicit `--contracts` directory must exist; the default copy next to the executable may be absent. The executable contains no image creation or VM lifecycle commands.

The planner includes package state, installed languages and the default system UI language in the image key. PID, timestamps, machine paths and live VM IDs are excluded. Snapshot plans are offline proposals and cannot authorize execution.

## Current file

`windows-26200.9457-x64.json` pins Windows 26200.9457 Professional x64 (ko-KR), the Professional 26100.9457 recipe and servicing stack 26100.9441: 12 file hashes. It was first observed in the P1 evidence (a development record, not in this repository). Observation (2026-09-27 16:58 KST, host 26200.9457, elevated token): `dbictl profile generate` reproduced the same ID and pins (comparison (a development record, not in this repository)). See the [schema](../schemas/observation-profile.schema.json).
