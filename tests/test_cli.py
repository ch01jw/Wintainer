"""Read-only Windows CLI integration checks. Run with python -B; all output stays in tmp."""
import argparse
import copy
import datetime
import json
import os
from pathlib import Path
import subprocess
import sys

sys.dont_write_bytecode = True
from jsonschema import Draft202012Validator, FormatChecker


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--snapshot", type=Path, required=True)
    parser.add_argument("--run-dir", type=Path, required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    run = args.run_dir.resolve()
    if not run.is_relative_to(root / "tmp"):
        parser.error("--run-dir must be inside the project tmp directory")
    run.mkdir(parents=True, exist_ok=False)
    tool_temp = run / "tool-temp"
    tool_temp.mkdir()
    env = os.environ | {"TEMP": str(tool_temp), "TMP": str(tool_temp), "PYTHONDONTWRITEBYTECODE": "1"}
    exe = args.exe.resolve()
    snapshot_path = args.snapshot.resolve()
    checks = []
    validators = {}

    def read(path):
        return json.loads(path.read_text(encoding="utf-8-sig"))

    def write(name, value):
        path = run / name
        with path.open("x", encoding="utf-8", newline="\n") as output:
            json.dump(value, output, ensure_ascii=True, indent=2)
            output.write("\n")
        return path

    def invoke(arguments, expected=0, cwd=None, error=None):
        result = subprocess.run([str(exe), *map(str, arguments)], cwd=cwd or run, env=env,
                                capture_output=True, encoding="utf-8", timeout=45)
        assert result.returncode == expected, (result.returncode, expected, result.stderr[:1000])
        value = json.loads(result.stderr if error else result.stdout)
        if error:
            assert value["error"]["code"] == error, value
        return value

    def check(name, action):
        action()
        checks.append({"name": name, "passed": True})
        print("PASS " + name)

    def assert_that(condition, message):
        assert condition, message

    try:
        for name in ("host-inspection", "observation-profile", "image-plan", "profile-refresh", "sandbox-status", "layer-census"):
            schema = read(root / "schemas" / (name + ".schema.json"))
            Draft202012Validator.check_schema(schema)
            validators[name] = Draft202012Validator(schema, format_checker=FormatChecker())
        snapshot = read(snapshot_path)
        check("inspection schema", lambda: validators["host-inspection"].validate(snapshot))
        def repository_profiles():
            for path in sorted((root / "profiles").glob("*.json")):
                validators["observation-profile"].validate(read(path))
        check("repository profiles match the schema", repository_profiles)
        # Profiles are generated from this host, so no check depends on a particular build number.
        profiles = run / "profiles"
        profiles.mkdir()
        profile = invoke(["profile", "generate", "--snapshot", snapshot_path, "--out", profiles / "generated.json"])
        check("generated profile schema, identity and serialized output", lambda: (
            validators["observation-profile"].validate(profile),
            assert_that(profile == read(profiles / "generated.json"), "stdout/file mismatch"),
            assert_that(profile["execution_contract"] == "unverified", "profile claims execution"),
            assert_that((profile["os"]["build"], profile["os"]["ubr"]) == (snapshot["os"]["build"], snapshot["os"]["ubr"]), "profile OS differs from snapshot")))
        offline = invoke(["image", "plan", "--snapshot", snapshot_path, "--profiles", profiles, "--out", run / "plan-offline.json"])
        pin_count = len(profile["binaries"]) + len(profile["recipe"]["files"]) + len(profile["servicing_stack"]["files"])
        check("offline plan schema and serialized output", lambda: (
            validators["image-plan"].validate(offline),
            assert_that(offline == read(run / "plan-offline.json"), "stdout/file mismatch"),
            assert_that(offline["profile"]["status"] == "observation_match" and offline["image_key"] is not None, "snapshot does not match its own profile")))
        live_profiles = run / "live-profiles"
        live_profiles.mkdir()
        live_profile = invoke(["profile", "generate", "--out", live_profiles / "live.json"])
        live = invoke(["image", "plan", "--profiles", live_profiles, "--out", run / "plan-live.json"])
        pinned = ("os", "binaries", "recipe", "servicing_stack", "environment")
        check("live profile, pins and candidate identity", lambda: (
            validators["image-plan"].validate(live),
            assert_that(live_profile["id"] == profile["id"] and all(live_profile[k] == profile[k] for k in pinned), "host changed since snapshot"),
            assert_that(live["profile"]["status"] == "observation_match", "host drift or unsupported profile"),
            assert_that(len(live["file_checks"]) == pin_count and all(x["matches"] for x in live["file_checks"]), "pin mismatch"),
            assert_that(live["image_key"] is not None and live["image_key"] == offline["image_key"], "live/snapshot key mismatch"),
            assert_that(live["host_fingerprint"] == offline["host_fingerprint"], "host changed"),
            assert_that(live["can_execute"] is False, "live plan executable")))
        def ready_scope_schema():
            # Schema-only candidate, never sent to any execution API.
            candidate = copy.deepcopy(live)
            candidate.update(status="ready_for_explicit_start", can_execute=True, blockers=[])
            candidate["profile"]["execution_contract"] = "verified_candidate"
            scope = {"version": 2, "viewer_listener": True, "automation_inputs_sha256": "a" * 64, "host_execution_context": "administrator_high"}
            candidate["contract"] = {"status": "recorded", "id": "schema-fixture", "applies": True,
                                     "execution_supported": True, "execution_scope": scope,
                                     "parts": {part: "verified" for part in ("build_contract", "boot_contract", "guest_session_contract")}}
            validators["image-plan"].validate(candidate)
            missing = copy.deepcopy(candidate)
            del missing["contract"]["execution_scope"]
            assert list(validators["image-plan"].iter_errors(missing)), "ready schema accepted missing scope"
            # A ready (verified, executable) plan pins the product version: v3 with its payload is accepted.
            v3 = scope | {"version": 3, "payload_sha256": "b" * 64}
            valid_v3 = copy.deepcopy(candidate)
            valid_v3["contract"]["execution_scope"] = v3
            validators["image-plan"].validate(valid_v3)
            no_automation_v3 = {k: v for k, v in v3.items() if k != "automation_inputs_sha256"}
            # v4 pins no product version and only runs as a trial (D-20261103-01), never as a ready plan.
            v4 = {"version": 4, "viewer_listener": True, "host_execution_context": "administrator_high"}
            for bad_scope in (None, {}, scope | {"viewer_listener": False}, scope | {"version": 1},
                              scope | {"host_execution_context": "SYSTEM"},
                              scope | {"automation_inputs_sha256": "invalid"}, scope | {"unchecked_mode": True},
                              scope | {"payload_sha256": "b" * 64}, scope | {"version": 3}, no_automation_v3,
                              v4, v4 | {"payload_sha256": "b" * 64}, v4 | {"automation_inputs_sha256": "a" * 64}):
                invalid = copy.deepcopy(candidate)
                invalid["contract"]["execution_scope"] = bad_scope
                assert list(validators["image-plan"].iter_errors(invalid)), f"ready schema accepted invalid scope {bad_scope}"
        check("ready plan schema requires an enforceable execution scope", ready_scope_schema)
        check("require-ready returns 3 and still writes blocked plan", lambda: validators["image-plan"].validate(
            invoke(["image", "plan", "--snapshot", snapshot_path, "--profiles", profiles, "--require-ready"], expected=3)))
        refresh_dir = run / "refresh-profiles"
        refresh_dir.mkdir()
        def refresh_lifecycle():
            created = invoke(["profile", "refresh", "--snapshot", snapshot_path, "--profiles", refresh_dir])
            validators["profile-refresh"].validate(created)
            assert created["status"] == "created" and Path(created["path"]).parent == refresh_dir, created["status"]
            written = Path(created["path"]).read_bytes()
            assert all(read(Path(created["path"]))[k] == created["profile"][k] == profile[k] for k in pinned)
            current = invoke(["profile", "refresh", "--snapshot", snapshot_path, "--profiles", refresh_dir])
            validators["profile-refresh"].validate(current)
            assert current["status"] == "current" and current["path"] is None and current["matched_profile_id"] == profile["id"]
            assert Path(created["path"]).read_bytes() == written and len(list(refresh_dir.iterdir())) == 1
        check("refresh creates once, then reports current", refresh_lifecycle)
        def refresh_trailing_separator():
            target = run / "trailing-separator"
            target.mkdir()
            value = invoke(["profile", "refresh", "--snapshot", snapshot_path, "--profiles", str(target) + "\\"])
            assert value["status"] == "created" and len(list(target.iterdir())) == 1
        check("refresh accepts a directory with a trailing separator", refresh_trailing_separator)
        drift_dir = run / "drifted-profiles"
        drift_dir.mkdir()
        tampered = copy.deepcopy(profile)
        tampered["binaries"][sorted(tampered["binaries"])[0]] = "0" * 64
        (drift_dir / "tampered.json").write_text(json.dumps(tampered), encoding="utf-8")
        def refresh_drift():
            before = (drift_dir / "tampered.json").read_bytes()
            drifted = invoke(["profile", "refresh", "--snapshot", snapshot_path, "--profiles", drift_dir], expected=3)
            validators["profile-refresh"].validate(drifted)
            assert drifted["status"] == "drifted" and drifted["differences"] == ["binaries"], drifted["differences"]
            assert (drift_dir / "tampered.json").read_bytes() == before and len(list(drift_dir.iterdir())) == 1
        check("refresh never replaces a drifted profile", refresh_drift)
        def refresh_matching():
            extra_dir = run / "extra-os-field"
            extra_dir.mkdir()
            extra = copy.deepcopy(profile)
            extra["os"]["display_version"] = "fixture"
            (extra_dir / "hand.json").write_text(json.dumps(extra), encoding="utf-8")
            value = invoke(["profile", "refresh", "--snapshot", snapshot_path, "--profiles", extra_dir])
            assert value["status"] == "current" and len(list(extra_dir.iterdir())) == 1, value["status"]
            ambiguous_dir = run / "ambiguous-profiles"
            ambiguous_dir.mkdir()
            for name in ("a", "b"):
                twin = copy.deepcopy(profile)
                twin["id"] = profile["id"] + "-" + name
                (ambiguous_dir / (name + ".json")).write_text(json.dumps(twin), encoding="utf-8")
            invoke(["profile", "refresh", "--snapshot", snapshot_path, "--profiles", ambiguous_dir], 2, error="ambiguous_profile")
            occupied_dir = run / "occupied-profiles"
            occupied_dir.mkdir()
            other = copy.deepcopy(profile)
            other["id"] = "other-edition"
            other["os"]["edition"] = "Enterprise"
            target = occupied_dir / ("windows-%d.%d-%s.json" % (profile["os"]["build"], profile["os"]["ubr"], profile["os"]["architecture"]))
            target.write_text(json.dumps(other), encoding="utf-8")
            before = target.read_bytes()
            invoke(["profile", "refresh", "--snapshot", snapshot_path, "--profiles", occupied_dir], 1, error="profile_path_occupied")
            assert target.read_bytes() == before and len(list(occupied_dir.iterdir())) == 1
        check("refresh matches OS identity like plan and reports conflicts", refresh_matching)
        def refresh_path_escape():
            escape_root = run / "escape"
            escape_dir = escape_root / "a" / "b" / "profiles"
            escape_dir.mkdir(parents=True)
            hostile = copy.deepcopy(snapshot)
            hostile["os"]["architecture"] = "x64\\..\\..\\..\\x"
            hostile_path = write("hostile-architecture.json", hostile)
            invoke(["profile", "refresh", "--snapshot", hostile_path, "--profiles", escape_dir], 2, error="invalid_snapshot")
            assert [p for p in escape_root.rglob("*") if p.is_file()] == []
        check("refresh cannot write outside the profile directory", refresh_path_escape)
        def invalid_utf8():
            path = run / "invalid-utf8.json"
            path.write_bytes(b'{"\xff')
            invoke(["image", "plan", "--snapshot", path], 2, error="invalid_json")
        check("invalid UTF-8 input is reported as JSON", invalid_utf8)
        check("explicit missing contract directory is an error", lambda: invoke(
            ["image", "plan", "--snapshot", snapshot_path, "--profiles", profiles, "--contracts", run / "no-such-contracts"], 2, error="contracts_missing"))
        def winner_observation():
            for section in ("recipes", "servicing_stacks"):
                winner = snapshot[section].get("winner")
                assert winner is not None, section + " has no winner observation"
                if len(snapshot[section]["candidates"]) > 1:
                    assert winner["status"] == "ok", section + " winner unavailable with several candidates"
            assert "winner" in profile["selection_basis"] or "only candidate" in profile["selection_basis"], profile["selection_basis"]
        check("inspection records CBS winners used for selection", winner_observation)
        def contract_records():
            empty = run / "empty-contracts"
            empty.mkdir()
            missing = invoke(["image", "plan", "--snapshot", snapshot_path, "--profiles", profiles, "--contracts", empty])
            assert missing["contract"]["status"] == "missing" and missing["profile"]["execution_contract"] == "unverified"
            records = run / "contracts"
            records.mkdir()
            record_id = "windows-%d.%d-%s" % (snapshot["os"]["build"], snapshot["os"]["ubr"], snapshot["os"]["architecture"])
            record = {"kind": "dbi.contract-draft", "schema_version": 1, "profile_id": profile["id"],
                      **{part: {"status": "unverified"} for part in ("build_contract", "boot_contract", "guest_session_contract")}}
            (records / (record_id + ".json")).write_text(json.dumps(record), encoding="utf-8")
            recorded = invoke(["image", "plan", "--snapshot", snapshot_path, "--profiles", profiles, "--contracts", records])
            validators["image-plan"].validate(recorded)
            assert recorded["contract"]["status"] == "recorded" and recorded["contract"]["applies"] is True
            assert recorded["profile"]["execution_contract"] == "unverified" and recorded["can_execute"] is False
            for part in ("build_contract", "boot_contract", "guest_session_contract"):
                record[part] = {"status": "verified"}
            (records / (record_id + ".json")).write_text(json.dumps(record), encoding="utf-8")
            unsupported = invoke(["image", "plan", "--snapshot", snapshot_path, "--profiles", profiles, "--contracts", records])
            validators["image-plan"].validate(unsupported)
            assert unsupported["profile"]["execution_contract"] == "unverified" and unsupported["can_execute"] is False
            assert "execution_not_supported" in {x["code"] for x in unsupported["blockers"]}
            record["build_contract"] = {}
            (records / (record_id + ".json")).write_text(json.dumps(record), encoding="utf-8")
            invoke(["image", "plan", "--snapshot", snapshot_path, "--profiles", profiles, "--contracts", records], 2, error="invalid_contract")
        check("contract records only apply to the exact build", contract_records)
        def shipped_trial_record():
            # Every record in the repository loads (one invalid record fails the whole plan).
            invoke(["image", "plan", "--snapshot", snapshot_path, "--profiles", profiles, "--contracts", root / "contracts"])
            # The shipped 26200.9711 record (scope v4, D-20261103-01), retargeted to this host: a trial that runs
            # this build's package (image keys computed from its real layer inputs and payload), never verified.
            record = read(root / "contracts" / "windows-26200.9711-x64.json")
            assert record["execution_scope"] == {"version": 4, "viewer_listener": True, "host_execution_context": "administrator_high"}, record["execution_scope"]
            assert all(record[part]["status"] == "trial" for part in ("build_contract", "boot_contract", "guest_session_contract"))
            record["profile_id"] = live_profile["id"]
            folder = run / "shipped-trial"
            folder.mkdir()
            record_id = "windows-%d.%d-%s" % (snapshot["os"]["build"], snapshot["os"]["ubr"], snapshot["os"]["architecture"])
            (folder / (record_id + ".json")).write_text(json.dumps(record), encoding="utf-8")
            plan = invoke(["image", "plan", "--profiles", live_profiles, "--contracts", folder])
            validators["image-plan"].validate(plan)
            assert plan["contract"]["applies"] is True and plan["can_execute"] is False, plan["contract"]
            others = {x["code"] for x in plan["blockers"]} - {"generation_contract_unverified", "independent_boot_unverified", "background_gui_unverified"}
            # Only where nothing else blocks (elevated, no pending restart) does the record decide alone.
            if not others:
                assert plan["trial"]["eligible"] is True, plan["trial"]
                keys = plan.get("execution_image_keys") or {}
                assert len(keys.get("current") or "") == 64, plan.get("execution_image_keys_error")
            else:
                print("NOTE shipped trial record not decided here: " + ", ".join(sorted(others)))
        check("the shipped v4 trial record runs this package as a trial, never as verified", shipped_trial_record)
        def sandbox_status():
            # Read-only. Whether the user's Sandbox runs here is not fixed, so the check is that the answer
            # follows from what was seen: a Sandbox process or a WindowsSandbox-owned VM, and CmService busy.
            value = invoke(["sandbox", "status"])
            validators["sandbox-status"].validate(value)
            if value["hcs"]["status"] != "ok":
                # Not elevated, or HCS off: only the process names decided, and nothing was classified.
                print("NOTE sandbox status without HCS here: " + json.dumps(value["hcs"]))
                assert value["systems"] == [] and value["other_owners"] == [] and value["platform_busy"] is False, value
            kinds = [row["kind"] for row in value["systems"]]
            assert value["running"] == (bool(value["processes"]) or "user_sandbox" in kinds), value
            assert value["platform_busy"] == ("platform_busy" in kinds), value
            out = run / "sandbox-status.json"
            again = invoke(["sandbox", "status", "--out", out])
            validators["sandbox-status"].validate(read(out))
            assert read(out) == again
            invoke(["sandbox", "status", "--snapshot", snapshot_path], 2, error="invalid_arguments")
            # The schema's HCS-unavailable branch: no classified systems, never busy.
            unavailable = dict(value, systems=[], other_owners=[], platform_busy=False, running=False, processes=[],
                               hcs={"status": "unavailable", "hresult": None, "error": "hcs_library_unavailable: 0x0000007E"})
            validators["sandbox-status"].validate(unavailable)
            busy_without_hcs = dict(unavailable, platform_busy=True)
            assert not validators["sandbox-status"].is_valid(busy_without_hcs), "unavailable HCS cannot report a busy platform"
            # A clone without an owner (the rule that catches a renamed Sandbox) is a valid row.
            clone = dict(value, running=True, systems=[{"id": "c10685fb-69ef-4ae1-b28d-0aff11fd9b4b", "owner": "", "state": "Running",
                "runtime_template_id": "cf7d44b9-5c4d-4370-a47e-4ccc17b14033", "kind": "user_sandbox", "basis": "template_clone",
                "template_owner": "CmService"}], hcs={"status": "ok", "hresult": "0x00000000"})
            validators["sandbox-status"].validate(clone)
        check("sandbox status says whether the user's Sandbox runs, from processes and compute systems", sandbox_status)
        def layer_census():
            # Read-only. How many layers this PC holds is not fixed, so the check is that the counts follow from the
            # rows and that a root nobody prepared an image in owns none of them.
            value = invoke(["image", "layers"])
            validators["layer-census"].validate(value)
            assert value["root"] is None, value["root"]
            now = [row for row in value["layers"] if row["current_build"]]
            counts = value["this_build"]
            assert counts["total"] == len(now), value
            for role in ("sandbox_base", "this_root", "other"):
                assert counts[role] == len([row for row in now if row["role"] == role]), (role, value)
            assert counts["this_root"] == 0 and value["other_builds"] == len(value["layers"]) - len(now), value
            assert value["room_for_new_image"] == (counts["other"] < value["other_image_limit"]), value
            if value["base_descriptor"] is None:
                assert counts["sandbox_base"] == 0, value
            empty_root = run / "census-root"
            empty_root.mkdir()
            out = run / "layer-census.json"
            rooted = invoke(["image", "layers", "--root", empty_root, "--out", out])
            validators["layer-census"].validate(read(out))
            assert read(out) == rooted and rooted["root"] == str(empty_root) and rooted["this_build"]["this_root"] == 0, rooted
            invoke(["image", "layers", "--root", "relative-folder"], 2, error="invalid_arguments")
            invoke(["image", "layers", "--snapshot", snapshot_path], 2, error="invalid_arguments")
        check("image layers counts this PC's container layers by owner, read-only", layer_census)
        unicode_dir = run / "\ud14c\uc2a4\ud2b8 \uacf5\ubc31"
        unicode_dir.mkdir()
        unicode_snapshot = unicode_dir / "\uad00\uce21.json"
        unicode_snapshot.write_text(json.dumps(snapshot), encoding="utf-8-sig")
        check("Unicode BOM input and non-project working directory", lambda: assert_that(
            invoke(["image", "plan", "--snapshot", unicode_snapshot, "--profiles", profiles, "--out", unicode_dir / "\uacc4\ud68d.json"], cwd=unicode_dir)["image_key"] == offline["image_key"], "path/BOM handling changed key"))
        sentinel = run / "existing.json"
        sentinel.write_bytes(b"preserve-this-file\n")
        def no_overwrite():
            invoke(["image", "plan", "--snapshot", snapshot_path, "--out", sentinel], 1, error="output_create_failed")
            assert sentinel.read_bytes() == b"preserve-this-file\n"
        check("existing output is preserved", no_overwrite)
        check("unimplemented prepare command is rejected", lambda: invoke(["image", "prepare"], 2, error="invalid_arguments"))
        malformed = run / "malformed.json"
        malformed.write_text("{", encoding="utf-8")
        check("invalid JSON is reported", lambda: invoke(["image", "plan", "--snapshot", malformed], 2, error="invalid_json"))
        deep = run / "deep.json"
        deep.write_text("[" * 70 + "0" + "]" * 70, encoding="utf-8")
        check("JSON depth is bounded", lambda: invoke(["image", "plan", "--snapshot", deep], 2, error="json_depth_limit"))
        check("duplicate options are rejected", lambda: invoke(["image", "plan", "--json", "--json"], 2, error="invalid_arguments"))
        missing = copy.deepcopy(snapshot)
        del missing["os"]
        missing_path = write("missing-section.json", missing)
        check("missing required input is rejected", lambda: invoke(["image", "plan", "--snapshot", missing_path], 2, error="invalid_snapshot"))
        def build_variant(name, delta):
            variant = copy.deepcopy(snapshot)
            variant["os"]["ubr"] += delta
            return write(name, variant)
        newer_path, older_path = build_variant("build-newer.json", 1), build_variant("build-older.json", -1)
        def check_newer():
            value = invoke(["image", "plan", "--snapshot", newer_path, "--profiles", profiles])
            validators["image-plan"].validate(value)
            assert value["image_key"] is None and value["profile"]["status"] == "stale" and value["profile"]["id"] == profile["id"]
            assert "profile_stale" in {x["code"] for x in value["blockers"]}
        check("newer host build reports the profile as stale", check_newer)
        def check_older():
            value = invoke(["image", "plan", "--snapshot", older_path, "--profiles", profiles])
            assert value["image_key"] is None
            assert "unsupported_host_profile" in {x["code"] for x in value["blockers"]}
        check("older host build yields an explicit blocked plan", check_older)
        failed = copy.deepcopy(snapshot)
        failed["hcs"] = {"status": "error", "result_hresult": "0x80070005"}
        failed_path = write("hcs-access-failure.json", failed)
        check("HCS access failure remains visible", lambda: assert_that(
            "hcs_query_failed" in {x["code"] for x in invoke(["image", "plan", "--snapshot", failed_path])["blockers"]}, "HCS failure lost"))
        bad_profiles = run / "bad-profiles"
        bad_profiles.mkdir()
        invalid_profile = copy.deepcopy(profile)
        invalid_profile["execution_contract"] = "verified"
        (bad_profiles / "profile.json").write_text(json.dumps(invalid_profile), encoding="utf-8")
        check("generate rejects an unknown recipe", lambda: invoke(["profile", "generate", "--snapshot", snapshot_path, "--recipe", "missing"], 2, error="component_not_found"))
        check("generate rejects plan-only options", lambda: invoke(["profile", "generate", "--profiles", run], 2, error="invalid_arguments"))
        check("profile cannot enable execution", lambda: invoke(["image", "plan", "--profiles", bad_profiles, "--snapshot", snapshot_path], 2, error="invalid_profile"))
        empty_profiles = run / "empty-profiles"
        empty_profiles.mkdir()
        check("missing matching profile cannot publish a candidate", lambda: assert_that(
            invoke(["image", "plan", "--profiles", empty_profiles, "--snapshot", snapshot_path])["image_key"] is None, "unprofiled image key published"))
    except Exception as error:
        checks.append({"name": "integration failure", "passed": False, "error": str(error)})
        print(str(error), file=sys.stderr)
    passed = all(item["passed"] for item in checks)
    write("test-results.json", {"captured_at": datetime.datetime.now(datetime.timezone.utc).isoformat(),
                               "passed": passed, "count": len(checks), "checks": checks})
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
