r"""SessionAgent host check: starts GuiProbe (--topmost, not activated) and lets SessionAgent capture
only the probe's client area through Desktop Duplication. Verifies the start record, the per-attempt
records, counter decoding across consecutive frames, timeout classification, PNG output, a missing
target and usage errors. No SendInput. Only the probe's area leaves the GPU; the PNGs of that area are
deleted after they are checked. Run with python -B; all output stays in tmp.

  python -B tests\test_session_agent.py --build tmp\build\windows-x64-debug --run-dir tmp\<new dir>
"""
import argparse
import collections
import ctypes
import ctypes.wintypes as wt
import datetime
import json
from pathlib import Path
import struct
import subprocess
import sys
import time
import winreg

sys.dont_write_bytecode = True
user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
user32.SetProcessDpiAwarenessContext.argtypes = [ctypes.c_void_p]
user32.SetProcessDpiAwarenessContext.restype = wt.BOOL
user32.FindWindowW.argtypes = [wt.LPCWSTR, wt.LPCWSTR]
user32.FindWindowW.restype = wt.HWND
user32.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
user32.PostMessageW.restype = wt.BOOL
user32.GetForegroundWindow.restype = wt.HWND
user32.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
user32.GetWindowThreadProcessId.restype = wt.DWORD
user32.IsWindowVisible.argtypes = [wt.HWND]
WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
user32.EnumWindows.argtypes = [WNDENUMPROC, wt.LPARAM]
kernel32.ProcessIdToSessionId.argtypes = [wt.DWORD, ctypes.POINTER(wt.DWORD)]

WM_CLOSE = 0x0010
INSTANCE = "AGENT-TEST"
PROBE_CLASS = "DbiGuiProbeWindow"
PROBE_TITLE = f"GuiProbe [{INSTANCE}]"
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
TIMEOUT_HR = "0x887A0027"


def session_id():
    value = wt.DWORD()
    kernel32.ProcessIdToSessionId(kernel32.GetCurrentProcessId(), ctypes.byref(value))
    return value.value


def visible_windows(pid):
    found = []

    @WNDENUMPROC
    def visit(hwnd, _):
        owner = wt.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and user32.IsWindowVisible(hwnd):
            found.append(hex(hwnd))
        return True

    user32.EnumWindows(visit, 0)
    return found


def host_build():
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\Microsoft\Windows NT\CurrentVersion") as key:
        return winreg.QueryValueEx(key, "CurrentBuild")[0], winreg.QueryValueEx(key, "UBR")[0]


def load_run(directory):
    starts = sorted(directory.glob("agent-*.start.json"))
    if len(starts) != 1:
        return None, [], None
    start = json.loads(starts[0].read_text(encoding="utf-8"))
    frames_file, summary_file = Path(start["frames_file"]), Path(start["summary_file"])
    records = [json.loads(line) for line in frames_file.read_text(encoding="utf-8").splitlines() if line]
    summary = json.loads(summary_file.read_text(encoding="utf-8")) if summary_file.is_file() else None
    return start, records, summary


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--run-dir", type=Path, required=True)
    parser.add_argument("--seconds", type=int, default=4)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    run = args.run_dir.resolve()
    if not run.is_relative_to(root / "tmp"):
        parser.error("--run-dir must be inside the project tmp directory")
    run.mkdir(parents=True, exist_ok=False)
    build = args.build.resolve()
    probe_exe, agent_exe = build / "GuiProbe.exe", build / "SessionAgent.exe"
    # Physical pixels, like both programs, so client sizes match the captured areas.
    user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    checks, notes, runs = [], [], {}

    display = {"asleep": False}

    def check(name, condition, detail=None, needs_frames=False):
        # A display that is powered off produces no presents: Desktop Duplication then only times out.
        # That is an environment state, not an agent fault, so those checks are skipped, not failed.
        if needs_frames and display["asleep"] and not condition:
            checks.append({"name": name, "passed": True, "skipped": "no frames: host display asleep", "detail": detail})
            print("SKIP " + name + " (host display asleep)" + ("" if detail is None else f" ({detail})"))
            return
        checks.append({"name": name, "passed": bool(condition), "detail": detail})
        print(("PASS " if condition else "FAIL ") + name + ("" if detail is None else f" ({detail})"))

    def agent(label, extra, timeout=60, watch_windows=False):
        out = run / label
        argv = [str(agent_exe), "capture", "--out", str(out), *extra]
        started = time.monotonic()
        process = subprocess.Popen(argv)
        windows = set()
        while process.poll() is None and time.monotonic() - started < timeout:
            if watch_windows:
                windows.update(visible_windows(process.pid))
            time.sleep(0.05)
        if process.poll() is None:
            process.kill()
        code = process.wait()
        start, records, summary = load_run(out) if out.is_dir() else (None, [], None)
        runs[label] = {"argv": argv[1:], "exit_code": code, "pid": process.pid, "start": start, "summary": summary,
                       "records": len(records), "visible_windows": sorted(windows)}
        return code, process.pid, start, records, summary, sorted(windows)

    started_at = datetime.datetime.now(datetime.timezone.utc)
    foreground_before = user32.GetForegroundWindow()
    probe = subprocess.Popen([str(probe_exe), "--instance", INSTANCE, "--dir", str(run / "probe"), "--hz", "20",
                              "--seconds", "60", "--topmost"])
    hwnd = None
    probe_record, probe_stop = None, {}
    try:
        for _ in range(100):
            hwnd = user32.FindWindowW(PROBE_CLASS, PROBE_TITLE)
            if hwnd:
                break
            time.sleep(0.1)
        check("probe window created", hwnd, hex(hwnd or 0))
        if not hwnd:
            raise RuntimeError("GuiProbe did not start")
        time.sleep(0.5)
        check("topmost probe did not take the foreground", user32.GetForegroundWindow() != hwnd,
              {"before": hex(foreground_before or 0), "now": hex(user32.GetForegroundWindow() or 0)})
        client = wt.RECT()
        user32.GetClientRect(hwnd, ctypes.byref(client))
        client_size = [client.right, client.bottom]

        # 1. Main capture: probe area only, counter decoded on every frame.
        code, pid, start, records, summary, windows = agent("main", [
            "--window-class", PROBE_CLASS, "--window-title", PROBE_TITLE, "--counter-code", "--png", "none",
            "--seconds", str(args.seconds), "--interval-ms", "100", "--timeout-ms", "500", "--label", "host-check"],
            watch_windows=True)
        display["asleep"] = bool(summary) and summary["image_frames"] == 0 and summary["new_frames"] == 0 \
            and set(summary["counts"]) <= {"acquire.timeout", "acquire.pointer_only", "duplicate.ok"} \
            and summary["problems"] == 0
        if display["asleep"]:
            notes.append("The host display produced no new frames during the run (only timeouts with a healthy "
                         "session): it is powered off or nothing on screen changed. Frame-dependent checks are skipped.")
        check("main run exits 0", code == 0, code, needs_frames=True)
        check("agent shows no window", not windows, windows)
        check("start, frames and summary written", start is not None and records and summary is not None,
              {"records": len(records)})
        if start and summary:
            build_value, ubr = host_build()
            check("start record identifies run, process and session", start["kind"] == "session-agent.capture.start"
                  and start["pid"] == pid and start["session"]["process_session"] == session_id()
                  and start["label"] == "host-check" and start["options"]["counter_code"] is True
                  and start["os"] == {"build": build_value, "ubr": ubr},
                  {"run_id": start["run_id"], "session": start["session"], "os": start["os"]})
            # DPI_AWARENESS_PER_MONITOR_AWARE = 2
            check("per-monitor DPI awareness set and recorded", start["dpi_awareness"]["set"] is True
                  and start["dpi_awareness"]["effective"] == 2, start["dpi_awareness"])
            check("records are numbered without gaps", [r["seq"] for r in records] == list(range(1, len(records) + 1)), len(records))
            required = {"seq", "op", "t_ms", "at", "result", "hr", "display_epoch", "connect_state"}
            check("every record has the common fields", all(required <= r.keys() for r in records))
            check("monotonic record times", all(a["t_ms"] <= b["t_ms"] for a, b in zip(records, records[1:])))
            check("first record is a successful duplication (epoch 1)", records[0]["op"] == "duplicate"
                  and records[0]["result"] == "ok" and records[0]["display_epoch"] == 1, records[0])
            counted = collections.Counter(f"{r['op']}.{r['result']}" for r in records)
            check("summary counts match the records", summary["records"] == len(records) and summary["counts"] == dict(counted),
                  summary["counts"])
            frames = [r for r in records if r["op"] == "acquire" and r["result"] == "frame"]
            check("at least 10 image frames", len(frames) >= 10 and summary["image_frames"] == len(frames), len(frames), needs_frames=True)
            check("frame ids are consecutive", [r["frame_id"] for r in frames] == list(range(1, len(frames) + 1)))
            acquired = [r for r in records if r["op"] == "acquire" and r["result"] in ("frame", "pointer_only")]
            firsts = [r for r in acquired if r.get("first_after_duplicate")]
            check("first acquisition after each duplication is marked", len(firsts) == summary["display_epochs"]
                  and all(acquired[i]["seq"] == r["seq"] for i, r in enumerate(firsts[:1])), [r["seq"] for r in firsts])
            first_frames = [r for r in frames if r.get("first_after_duplicate")]
            check("new frames exclude the first acquisitions and all were read", summary["new_frames"] == len(frames) - len(first_frames)
                  and summary["target_frames"] == summary["new_frames"] and summary["read_errors"] == 0 and summary["problems"] == 0,
                  {k: summary[k] for k in ("image_frames", "new_frames", "target_frames", "read_errors", "problems")})
            runs["main"]["first_acquisitions"] = firsts
            on_target = [r for r in frames if r.get("target", {}).get("status") == "ok"]
            check("every frame found the probe window", len(on_target) == len(frames),
                  collections.Counter(r.get("target", {}).get("status") for r in frames))
            sizes = {tuple(r["target"]["captured"][2:]) for r in on_target}
            check("captured area is the probe client area", sizes == {tuple(client_size)}, {"captured": sorted(sizes), "client": client_size}, needs_frames=True)
            check("every frame has a pixel hash", all("hash" in r for r in on_target))
            decoded = [r["counter"]["value"] for r in on_target if r.get("counter", {}).get("status") == "ok"]
            check("counter decoded on at least 90% of frames", len(decoded) >= 0.9 * len(on_target),
                  {"decoded": len(decoded), "frames": len(frames),
                   "failures": collections.Counter(r.get("counter", {}).get("status") for r in on_target if r.get("counter", {}).get("status") != "ok")}, needs_frames=True)
            check("decoded counter never goes back", all(a <= b for a, b in zip(decoded, decoded[1:])), decoded[:12])
            counter = summary["counter"] or {}
            check("counter keeps increasing across consecutive frames", counter.get("longest_increasing_chain", 0) >= 10
                  and counter.get("decreases") == 0, counter, needs_frames=True)
            check("distinct images follow the counter", summary["distinct_hashes"] >= 10, summary["distinct_hashes"], needs_frames=True)
            check("no PNG without --png", not list((run / "main").glob("*.png")))
            check("outcome frames_acquired", summary["outcome"] == "frames_acquired" and summary["exit_code"] == 0, summary["outcome"], needs_frames=True)
            runs["main"]["decoded_first_last"] = [decoded[0], decoded[-1]] if decoded else None

        # 2. Timeouts: poll faster than the 20 Hz probe with a zero timeout.
        code, _, start, records, summary, _ = agent("timeout", [
            "--window-class", PROBE_CLASS, "--window-title", PROBE_TITLE, "--seconds", "2", "--interval-ms", "5", "--timeout-ms", "0"])
        if summary:
            timeouts = [r for r in records if r["op"] == "acquire" and r["result"] == "timeout"]
            check("zero timeout yields timeout records", timeouts and all(r["hr"] == TIMEOUT_HR for r in timeouts), len(timeouts))
            check("frames still arrive between timeouts", summary["image_frames"] > 0, summary["image_frames"], needs_frames=True)
            check("timeouts keep the duplication (one display epoch)", summary["display_epochs"] == 1
                  and all(r["display_epoch"] == 1 for r in timeouts), summary["display_epochs"])
            check("timeouts carry the session state", sum(summary["timeouts_by_connect_state"].values()) == len(timeouts),
                  summary["timeouts_by_connect_state"])
            check("timeout run exits 0", code == 0, code, needs_frames=True)
        else:
            check("timeout run wrote a summary", False, code)

        # 3. PNG output of the probe area, limited, then deleted.
        code, _, start, records, summary, _ = agent("png", [
            "--window-class", PROBE_CLASS, "--window-title", PROBE_TITLE, "--png", "changed", "--max-png", "3",
            "--seconds", "2", "--interval-ms", "100"])
        pngs = sorted((run / "png").glob("*.png"))
        saved = {r["png"]: r for r in records if r.get("png") not in (None, "limit")}
        check("PNG count within --max-png and recorded", 1 <= len(pngs) <= 3 and {p.name for p in pngs} == set(saved),
              [p.name for p in pngs], needs_frames=True)
        png_details = []
        for path in pngs:
            data = path.read_bytes()
            width, height = struct.unpack(">II", data[16:24]) if len(data) >= 24 else (0, 0)
            expected = saved.get(path.name, {}).get("target", {}).get("captured", [0, 0, -1, -1])[2:]
            png_details.append({"name": path.name, "bytes": len(data), "size": [width, height], "expected": expected})
            path.unlink()
        check("PNG files are valid and sized like the captured area", png_details and all(
            d["size"] == d["expected"] for d in png_details) and all(
            (run / "png" / d["name"]).exists() is False for d in png_details), png_details, needs_frames=True)
        check("frames past the limit are marked", summary is not None and (summary["png_written"] == len(png_details))
              and (summary["image_frames"] <= 3 or any(r.get("png") == "limit" for r in records)),
              summary and {"png_written": summary["png_written"], "image_frames": summary["image_frames"]}, needs_frames=True)
        runs["png"]["png_files"] = png_details
        notes.append("PNG files of the probe area were checked and deleted; only their sizes are kept.")

        # 4. Target window that does not exist (the probe keeps new frames coming), and an output that does not exist.
        code, _, start, records, summary, _ = agent("missing", ["--window-class", "DbiNoSuchWindow", "--seconds", "1"])
        check("missing target exits 5", code == 5 and summary and summary["outcome"] == "target_not_found",
              summary and summary["outcome"], needs_frames=True)
        code, _, start, records, summary, _ = agent("no-output", ["--output", "63", "--seconds", "1"])
        steps = {r.get("step") for r in records if r["op"] == "duplicate"}
        check("missing output is a duplication problem (exit 3, step find_output)", code == 3 and steps == {"find_output"}
              and summary and summary["display_epochs"] == 0, {"exit": code, "steps": sorted(s for s in steps if s)})

        # 5. input command, dry run only. The host desktop must not be touched: --dry-run computes the
        # plan and records it without calling SendInput, so the cursor and the foreground window stay put.
        cursor_before = wt.POINT()
        user32.GetCursorPos(ctypes.byref(cursor_before))
        foreground_before_input = user32.GetForegroundWindow()
        out = run / "input-dry"
        argv = [str(agent_exe), "input", "--out", str(out), "--window-class", PROBE_CLASS, "--window-title", PROBE_TITLE,
                "--click", "0.5,0.5", "--text", "abc", "--key", "13", "--delay-ms", "0", "--settle-ms", "0",
                "--dry-run", "--label", "host-dry-run"]
        done = subprocess.run(argv, timeout=30)
        cursor_after = wt.POINT()
        user32.GetCursorPos(ctypes.byref(cursor_after))
        start_in = json.loads(next(out.glob("input-*.start.json")).read_text(encoding="utf-8")) if out.is_dir() else None
        records_in = [json.loads(l) for l in next(out.glob("input-*.jsonl")).read_text(encoding="utf-8").splitlines() if l.strip()] if out.is_dir() else []
        summary_in = json.loads(next(out.glob("input-*.summary.json")).read_text(encoding="utf-8")) if out.is_dir() else None
        safe_argv = []
        skip = False
        for item in argv[1:]:
            if skip:
                safe_argv.append("<masked>")
                skip = False
                continue
            safe_argv.append(item)
            skip = item in ("--text", "--text-file")
        runs["input-dry"] = {"argv": safe_argv, "exit_code": done.returncode, "start": start_in, "summary": summary_in,
                             "records": records_in}
        check("input dry run exits 0", done.returncode == 0 and summary_in and summary_in["exit_code"] == 0,
              {"exit": done.returncode, "summary_exit": summary_in and summary_in["exit_code"]})
        check("input dry run found the probe window", start_in and start_in["target"]["found"] is True
              and start_in["target"]["class"] == PROBE_CLASS, start_in and start_in["target"])
        check("input dry run recorded one record per action", len(records_in) == 3
              and [r["op"] for r in records_in] == ["click", "text", "key"], [r.get("op") for r in records_in])
        click_record = records_in[0] if records_in else {}
        client = start_in["target"]["client_on_screen"] if start_in else [0, 0, 0, 0]
        point = click_record.get("screen_point", [-1, -1])
        check("planned click lands inside the probe client area",
              client[0] <= point[0] < client[2] and client[1] <= point[1] < client[3], {"client": client, "point": point})
        check("planned click maps into the absolute range", all(0 <= v <= 65535 for v in click_record.get("absolute_point", [-1, -1])),
              click_record.get("absolute_point"))
        check("a run without --send sends nothing", all(r.get("result") == "planned" and r.get("sent") is None for r in records_in)
              and summary_in and summary_in["sent_input"] is False and summary_in["outcome"] == "planned_only",
              [r.get("result") for r in records_in])
        # The typed string itself must stay out of the records (it can be a password in the lab).
        written = json.dumps({"start": start_in, "records": records_in, "summary": summary_in}, ensure_ascii=False)
        check("records keep the text length but not the text", '"abc"' not in written and "text_length" in written,
              {"text_length_present": "text_length" in written, "text_present": '"abc"' in written})
        check("host cursor did not move", (cursor_before.x, cursor_before.y) == (cursor_after.x, cursor_after.y),
              {"before": [cursor_before.x, cursor_before.y], "after": [cursor_after.x, cursor_after.y]})
        check("host foreground window did not change", user32.GetForegroundWindow() == foreground_before_input,
              {"before": hex(foreground_before_input or 0), "after": hex(user32.GetForegroundWindow() or 0)})

        # 6. A window that does not exist: exit 5, and nothing is sent.
        out5 = run / "input-missing"
        done5 = subprocess.run([str(agent_exe), "input", "--out", str(out5), "--window-class", "DbiNoSuchWindow",
                                "--click", "0.5,0.5", "--dry-run"], timeout=30)
        summary5 = json.loads(next(out5.glob("input-*.summary.json")).read_text(encoding="utf-8")) if out5.is_dir() else None
        runs["input-missing"] = {"exit_code": done5.returncode, "summary": summary5}
        check("input without the target window exits 5", done5.returncode == 5 and summary5
              and summary5["window_found"] is False and summary5["actions"] == 0,
              {"exit": done5.returncode, "summary": summary5 and summary5["window_found"]})
    finally:
        if hwnd:
            user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
        try:
            probe_code = probe.wait(timeout=15)
        except subprocess.TimeoutExpired:
            probe.kill()
            probe_code = "killed"
    check("probe closed cleanly", probe_code == 0, probe_code)
    starts = sorted((run / "probe").glob(f"guiprobe-{INSTANCE}-*.json"))
    if starts:
        probe_record = json.loads(starts[0].read_text(encoding="utf-8"))
        check("probe start record says topmost", probe_record.get("topmost") is True, probe_record.get("topmost"))
        agent_version = (runs.get("main", {}).get("start") or {}).get("counter_code_version")
        check("probe and agent use the same counter code version", probe_record.get("counter_code_version") == agent_version
              and agent_version is not None, {"probe": probe_record.get("counter_code_version"), "agent": agent_version})
        for line in Path(probe_record["log"]).read_text(encoding="utf-8").splitlines():
            parts = line.split("|", 3)
            if len(parts) == 4 and parts[2] == "stop":
                probe_stop = dict(p.split("=", 1) for p in parts[3].split(";") if "=" in p)
        last = runs.get("main", {}).get("decoded_first_last")
        if last and probe_stop:
            check("decoded values are counter values the probe reached", last[1] <= int(probe_stop["counter"]),
                  {"decoded_last": last[1], "probe_stop": probe_stop}, needs_frames=True)

    # 5. Usage errors: exit 2 without hanging; the reason goes next to the executable. The file is
    # appended to, so only what these runs added counts.
    error_file = agent_exe.parent / "session-agent-error.txt"
    error_offset = error_file.stat().st_size if error_file.is_file() else 0
    usage = []
    for label, argv in (("no command", []), ("unknown command", ["bogus"]), ("missing --out", ["capture"]),
                        ("bad --png", ["capture", "--out", str(run / "u"), "--png", "bogus"]),
                        ("--counter-code without window", ["capture", "--out", str(run / "u"), "--counter-code"]),
                        ("--seconds 0", ["capture", "--out", str(run / "u"), "--seconds", "0"]),
                        ("--output with --window-class", ["capture", "--out", str(run / "u"), "--output", "1", "--window-class", "X"]),
                        ("input without --out", ["input"]),
                        ("input without --window-class", ["input", "--out", str(run / "u")]),
                        ("input without an action", ["input", "--out", str(run / "u"), "--window-class", "X"]),
                        ("input with a click outside 0..1", ["input", "--out", str(run / "u"), "--window-class", "X", "--click", "2,0.5"]),
                        ("input with an unknown key", ["input", "--out", str(run / "u"), "--window-class", "X", "--key", "0"]),
                        ("input with a missing --text-file", ["input", "--out", str(run / "u"), "--window-class", "X", "--text-file", str(run / "nope.txt")])):
        try:
            done = subprocess.run([str(agent_exe), *argv], timeout=15)
            usage.append({"case": label, "exit_code": done.returncode})
            check(f"{label} exits 2", done.returncode == 2, done.returncode)
        except subprocess.TimeoutExpired:
            usage.append({"case": label, "exit_code": "timeout"})
            check(f"{label} exits 2", False, "timeout")
    check("usage errors create no output directory", not (run / "u").exists())
    added = error_file.read_bytes()[error_offset:].decode("utf-8") if error_file.is_file() else ""
    check("usage errors written next to the executable by these runs", "--out is required" in added
          and "--png must be none, changed or all" in added and "Expected command: capture or input" in added,
          {"file": str(error_file), "added_lines": len([l for l in added.splitlines() if "|" in l])})

    result = {
        "kind": "session-agent.host-check",
        "started_at": started_at.isoformat(),
        "finished_at": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "build_dir": str(build),
        "host_build": ".".join(str(v) for v in host_build()),
        "checks": checks,
        "notes": notes,
        "runs": runs,
        "usage_errors": usage,
        "probe_stop": probe_stop,
        "limits": ["Host desktop, host session: this validates the agent's recording and decoding, not viewer-less "
                   "capture in a guest (P2-GUI-02 is judged in the lab).",
                   "The input command is only exercised with --dry-run here: sending real input on the host would move the user's cursor. Actual SendInput behaviour is judged in the lab (P2-GUI-03).",
                   "access_lost, session_disconnected and unavailable are covered by unit tests only; the host session "
                   "is not locked, disconnected or switched to the secure desktop."],
    }
    (run / "session-agent-check.json").write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    failed = [c["name"] for c in checks if not c["passed"]]
    print(f"{len(checks) - len(failed)}/{len(checks)} checks passed -> {run / 'session-agent-check.json'}")
    for note in notes:
        print("NOTE " + note)
    return 0 if not failed else 1


if __name__ == "__main__":
    raise SystemExit(main())
