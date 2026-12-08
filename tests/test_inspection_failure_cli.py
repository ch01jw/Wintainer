"""Read-only CLI checks using an already captured failed feature observation."""
import argparse
import copy
import datetime
import json
import os
from pathlib import Path
import subprocess
import sys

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
        parser.error("--run-dir must be inside project tmp")
    run.mkdir(parents=True, exist_ok=False)
    temp = run / "process-temp"
    temp.mkdir()
    env = os.environ | {"TEMP": str(temp), "TMP": str(temp), "PYTHONDONTWRITEBYTECODE": "1"}
    checks = []

    def read(path):
        return json.loads(path.read_text(encoding="utf-8-sig"))

    def write(name, value):
        path = run / name
        with path.open("x", encoding="utf-8", newline="\n") as output:
            json.dump(value, output, ensure_ascii=True, indent=2)
            output.write("\n")
        return path

    def invoke(arguments, expected=0):
        result = subprocess.run([str(args.exe.resolve()), *map(str, arguments)],
                                cwd=run, env=env, capture_output=True,
                                encoding="utf-8", timeout=15)
        assert result.returncode == expected, (result.returncode, result.stderr[:1000])
        return json.loads(result.stdout)

    def check(name, condition):
        assert condition, name
        checks.append({"name": name, "passed": True})
        print("PASS " + name)

    def validate(name, value):
        schema = read(root / "schemas" / (name + ".schema.json"))
        Draft202012Validator.check_schema(schema)
        Draft202012Validator(schema, format_checker=FormatChecker()).validate(value)

    try:
        snapshot_path = args.snapshot.resolve()
        snapshot = read(snapshot_path)
        validate("host-inspection", snapshot)
        check("failed live feature observation retains error and child metadata",
              snapshot["features"]["status"] == "error"
              and "records" not in snapshot["features"]
              and isinstance(snapshot["features"]["query_worker"]["cleanup_confirmed"], bool))
        profiles = run / "profiles"
        profiles.mkdir()
        profile = invoke(["profile", "generate", "--snapshot", snapshot_path,
                          "--out", profiles / "observed.json"])
        validate("observation-profile", profile)
        check("failed feature query cannot promote a generated profile",
              profile["execution_contract"] == "unverified")
        plan_path = run / "blocked-plan.json"
        plan = invoke(["image", "plan", "--snapshot", snapshot_path, "--profiles", profiles,
                       "--out", plan_path])
        validate("image-plan", plan)
        check("offline plan is serialized and pins still match",
              plan == read(plan_path) and plan["profile"]["status"] == "observation_match")
        check("unavailable features publish neither an image key nor execution permission",
              plan["image_key"] is None and plan["can_execute"] is False)
        codes = {item["code"] for item in plan["blockers"]}
        check("query failure is not interpreted as disabled features",
              "inspection_incomplete" in codes and "required_feature_unavailable" not in codes)
        required_path = run / "require-ready.json"
        required = invoke(["image", "plan", "--snapshot", snapshot_path, "--profiles", profiles,
                           "--require-ready", "--out", required_path], expected=3)
        check("require-ready fails with exit 3 and preserves its blocked output",
              required == read(required_path) and required["can_execute"] is False
              and required["image_key"] is None)
        variant = copy.deepcopy(snapshot)
        variant["features"]["query_worker"]["pid"] = 123
        variant["features"]["query_worker"]["elapsed_ms"] = 42
        variant_path = write("synthetic-worker-metadata-variant.json", variant)
        varied = invoke(["image", "plan", "--snapshot", variant_path, "--profiles", profiles])
        check("volatile worker identity and timing do not affect stable host inputs",
              varied["host_fingerprint"] == plan["host_fingerprint"] and varied["image_key"] is None)
        variant["features"]["query_worker"]["cleanup_confirmed"] = False
        variant_path = write("synthetic-cleanup-uncertainty.json", variant)
        uncertain = invoke(["image", "plan", "--snapshot", variant_path, "--profiles", profiles])
        check("synthetic unconfirmed cleanup cannot enable execution",
              uncertain["image_key"] is None and uncertain["can_execute"] is False)
    except Exception as error:
        checks.append({"name": "degraded inspection CLI failure", "passed": False, "error": str(error)})
        print(str(error), file=sys.stderr)
    passed = all(item["passed"] for item in checks)
    write("test-results.json", {"captured_at": datetime.datetime.now(datetime.timezone.utc).isoformat(),
                               "source_snapshot": str(args.snapshot.resolve()),
                               "live_wmi_calls": 0, "passed": passed,
                               "count": len(checks), "checks": checks})
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
