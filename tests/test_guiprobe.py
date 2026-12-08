r"""GuiProbe host check: launches the probe, posts click/key messages straight to its window
(no SendInput, so nothing enters the host input queue), reads the log while the probe is
still running, then verifies the log, the saved input file, the start record, the counter
rate and the automatic-mode error paths. Run with python -B; all output stays in tmp.

  python -B tests\test_guiprobe.py --exe tmp\build\windows-x64-debug\GuiProbe.exe --run-dir tmp\<new dir>
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import datetime
import json
from pathlib import Path
import subprocess
import sys
import time

sys.dont_write_bytecode = True
user32 = ctypes.WinDLL("user32", use_last_error=True)
user32.FindWindowW.argtypes = [wt.LPCWSTR, wt.LPCWSTR]
user32.FindWindowW.restype = wt.HWND
user32.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
user32.PostMessageW.restype = wt.BOOL
user32.GetForegroundWindow.restype = wt.HWND
user32.GetCursorPos.argtypes = [ctypes.POINTER(wt.POINT)]
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
user32.GetWindowThreadProcessId.restype = wt.DWORD


class GUITHREADINFO(ctypes.Structure):
    _fields_ = [("cbSize", wt.DWORD), ("flags", wt.DWORD), ("hwndActive", wt.HWND), ("hwndFocus", wt.HWND),
                ("hwndCapture", wt.HWND), ("hwndMenuOwner", wt.HWND), ("hwndMoveSize", wt.HWND),
                ("hwndCaret", wt.HWND), ("rcCaret", wt.RECT)]


user32.GetGUIThreadInfo.argtypes = [wt.DWORD, ctypes.POINTER(GUITHREADINFO)]
user32.GetGUIThreadInfo.restype = wt.BOOL

WM_KEYDOWN, WM_CHAR = 0x0100, 0x0102
WM_LBUTTONDOWN, WM_LBUTTONUP, WM_RBUTTONDOWN, WM_RBUTTONUP, WM_MBUTTONDOWN, WM_MBUTTONUP = 0x201, 0x202, 0x204, 0x205, 0x207, 0x208
MK_LBUTTON, MK_RBUTTON, MK_MBUTTON, VK_RETURN = 0x0001, 0x0002, 0x0010, 0x0D
INSTANCE = "HARNESS-TEST"
TYPED = "hi 안녕"


def lparam_point(x, y):
    return ((y & 0xFFFF) << 16) | (x & 0xFFFF)


def cursor():
    point = wt.POINT()
    user32.GetCursorPos(ctypes.byref(point))
    return [point.x, point.y]


def parse_log(text):
    events = {}
    lines = [line for line in text.split("\n") if line]
    for line in lines:
        parts = line.split("|", 3)
        if len(parts) >= 3:
            events.setdefault(parts[2], []).append(parts[3] if len(parts) > 3 else "")
    return lines, events


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--run-dir", type=Path, required=True)
    parser.add_argument("--seconds", type=int, default=6)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    run = args.run_dir.resolve()
    if not run.is_relative_to(root / "tmp"):
        parser.error("--run-dir must be inside the project tmp directory")
    run.mkdir(parents=True, exist_ok=False)
    exe = args.exe.resolve()
    checks = []
    notes = []

    def check(name, condition, detail=None):
        checks.append({"name": name, "passed": bool(condition), "detail": detail})
        print(("PASS " if condition else "FAIL ") + name + ("" if detail is None else f" ({detail})"))

    def post(hwnd, message, wparam, lparam):
        if not user32.PostMessageW(hwnd, message, wparam, lparam):
            notes.append(f"PostMessage 0x{message:03X} failed: {ctypes.get_last_error()}")

    cursor_before = cursor()
    started = datetime.datetime.now(datetime.timezone.utc)
    process = subprocess.Popen([str(exe), "--instance", INSTANCE, "--dir", str(run), "--hz", "20", "--seconds", str(args.seconds)])
    hwnd = None
    log_lines, input_text, rate, record, early_lines = [], "", 0.0, None, []
    try:
        for _ in range(100):
            hwnd = user32.FindWindowW("DbiGuiProbeWindow", f"GuiProbe [{INSTANCE}]")
            if hwnd:
                break
            time.sleep(0.1)
        check("window created", hwnd, hex(hwnd or 0))
        if hwnd:
            time.sleep(0.5)
            starts = sorted(run.glob(f"guiprobe-{INSTANCE}-*.json"))
            check("start record written", len(starts) == 1, [p.name for p in starts])
            if starts:
                record = json.loads(starts[0].read_text(encoding="utf-8"))
                # The log must be readable while the probe holds it open (shared read).
                try:
                    early_lines, early_events = parse_log(Path(record["log"]).read_text(encoding="utf-8"))
                    check("log readable while running", "start" in early_events, early_lines[:1])
                except OSError as exc:
                    check("log readable while running", False, str(exc))
            # Focus follows activation (WM_ACTIVATE must reach DefWindowProc); only checkable when active.
            info = GUITHREADINFO()
            info.cbSize = ctypes.sizeof(GUITHREADINFO)
            thread_id = user32.GetWindowThreadProcessId(hwnd, None)
            if user32.GetGUIThreadInfo(thread_id, ctypes.byref(info)) and info.hwndActive == hwnd:
                check("focus assigned when active", info.hwndFocus == hwnd, {"active": hex(info.hwndActive or 0), "focus": hex(info.hwndFocus or 0)})
            else:
                notes.append("probe window not active during the check; focus assignment not verified")
            # Messages go directly to the probe window; nothing is injected into the host input queue.
            post(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, lparam_point(40, 50))
            post(hwnd, WM_LBUTTONUP, 0, lparam_point(40, 50))
            post(hwnd, WM_RBUTTONDOWN, MK_RBUTTON, lparam_point(300, 120))
            post(hwnd, WM_RBUTTONUP, 0, lparam_point(300, 120))
            post(hwnd, WM_MBUTTONDOWN, MK_MBUTTON, lparam_point(10, 10))
            post(hwnd, WM_MBUTTONUP, 0, lparam_point(10, 10))
            post(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, lparam_point(-10, -10))
            post(hwnd, WM_LBUTTONUP, 0, lparam_point(-10, -10))
            post(hwnd, WM_KEYDOWN, VK_RETURN, 1)
            for ch in TYPED:
                post(hwnd, WM_CHAR, ord(ch), 1)
            high, low = 0xD83D, 0xDE00  # U+1F600 as a UTF-16 surrogate pair, then Backspace removes both
            post(hwnd, WM_CHAR, high, 1)
            post(hwnd, WM_CHAR, low, 1)
            post(hwnd, WM_CHAR, 0x08, 1)
            post(hwnd, WM_CHAR, 0x0D, 1)
        exit_code = process.wait(timeout=args.seconds + 30)
    finally:
        if process.poll() is None:
            process.kill()
    check("clean exit", exit_code == 0, exit_code)
    cursor_after = cursor()
    print(f"INFO host cursor before={cursor_before} after={cursor_after} (posted messages cannot move it)")
    if record:
        log_lines, events = parse_log(Path(record["log"]).read_text(encoding="utf-8"))
        input_file = Path(record["input"])
        input_text = input_file.read_text(encoding="utf-8") if input_file.is_file() else ""
        start = events.get("start", [""])[0]
        check("start record matches process, window and log", record["instance"] == INSTANCE and record["pid"] == process.pid
              and int(record["hwnd"], 16) == hwnd and f"run={record['run_id']}" in start and record["run_id"] in Path(record["log"]).name,
              {"pid": record["pid"], "hwnd": record["hwnd"], "run_id": record["run_id"]})
        check("stop and auto_exit logged", "stop" in events and "auto_exit" in events, sorted(events))
        clicks = events.get("click", [])
        check("left click logged with coordinates", any("button=L;client=40,50" in c for c in clicks), clicks[:1])
        check("right click logged with coordinates", any("button=R;client=300,120" in c for c in clicks), clicks[1:2])
        check("middle click logged", any("button=M;client=10,10" in c for c in clicks), clicks[2:3])
        check("negative client coordinates keep their sign", any("button=L;client=-10,-10" in c for c in clicks), clicks[3:4])
        check("keydown logged", any("vk=0x0D" in k for k in events.get("keydown", [])), events.get("keydown"))
        chars = events.get("char", [])
        check("characters logged", all(any(f"U+{ord(ch):04X}" in c for c in chars) for ch in TYPED), chars[:6])
        check("surrogate pair logged as one code point", any("U+1F600" in c for c in chars), [c for c in chars if "1F600" in c])
        saves = events.get("save", [])
        check("save logged", any(s.startswith("ok;") for s in saves), saves)
        input_lines = [line for line in input_text.split("\n") if line]
        check("input file has the typed text without stray surrogates",
              any(line.endswith("|" + TYPED) for line in input_lines) and "�" not in input_text, input_lines)
        # The posted WM_KEYDOWN VK_RETURN is translated to WM_CHAR '\r' by the message loop (real keyboard path),
        # so it must produce a second, empty save after the typed text was already saved.
        check("Enter via WM_KEYDOWN also saves (TranslateMessage path)", len(saves) == 2 and saves[1].startswith("ok;chars=0;"), saves)
        stop = events["stop"][0] if events.get("stop") else ""
        fields = dict(part.split("=", 1) for part in stop.split(";") if "=" in part)
        counter, elapsed_ms = int(fields.get("counter", 0)), int(fields.get("elapsed_ms", 0))
        rate = counter * 1000 / elapsed_ms if elapsed_ms else 0.0
        check("counter rate >= 10 Hz", rate >= 10, f"{counter} ticks / {elapsed_ms} ms = {rate:.1f}/s")

    # Automatic-mode error paths must exit without a message box.
    error_file = exe.parent / "guiprobe-error.txt"
    error_runs = []
    for label, argv in (("bad --seconds", ["--seconds", "abc"]), ("negative --seconds", ["--seconds", "-1"]),
                        ("nested missing --dir", ["--seconds", "2", "--dir", str(run / "missing" / "deeper")])):
        try:
            done = subprocess.run([str(exe), *argv], timeout=15)
            error_runs.append({"case": label, "exit_code": done.returncode})
            check(f"{label} exits non-zero without hanging", done.returncode != 0, done.returncode)
        except subprocess.TimeoutExpired:
            error_runs.append({"case": label, "exit_code": "timeout"})
            check(f"{label} exits non-zero without hanging", False, "timeout (message box?)")
    check("error file written next to the executable", error_file.is_file() and "--seconds" in error_file.read_text(encoding="utf-8"),
          str(error_file))

    result = {
        "kind": "guiprobe.host-check",
        "started_at": started.isoformat(),
        "finished_at": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "exe": str(exe),
        "seconds": args.seconds,
        "host_cursor": {"before": cursor_before, "after": cursor_after, "note": "informational; a person may move the mouse"},
        "counter_rate_per_s": rate,
        "checks": checks,
        "notes": notes,
        "error_runs": error_runs,
        "log_lines": log_lines,
        "input_text": input_text,
        "limits": ["Messages are posted directly to the window: this validates the probe's logging, "
                   "not guest-side SendInput or viewer-less capture (P2-GUI-02/03).",
                   "On-screen rendering is not verified without a capture."],
    }
    (run / "guiprobe-check.json").write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    failed = [c["name"] for c in checks if not c["passed"]]
    print(f"{len(checks) - len(failed)}/{len(checks)} checks passed -> {run / 'guiprobe-check.json'}")
    for note in notes:
        print("NOTE " + note)
    return 0 if not failed else 1


if __name__ == "__main__":
    raise SystemExit(main())
