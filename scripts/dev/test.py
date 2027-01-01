"""Runs the tests of the program that build.py made, many at once: python scripts/dev/test.py [group or group/test ...]
(default: all). affected: only what the changes since the last map can touch, see affected.py. P=<n>: how many at once.
--keep: keep the folders of the runs.

Every test runs in a process of its own with a folder of its own for its temporary files and for what CppDesk keeps for the user
(Windows builds the paths of AppData and the desktop from USERPROFILE), so none sees another's files or the user's.
A test that did not run, ended in an error, ran out of time or counted no checks is a failure.
While a Windows dialog darkens the screen the testFps tests cannot run: they are listed as not run, and the result is not GREEN.
"""
import contextlib, ctypes, json, os, re, shutil, subprocess, sys, threading, time
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import affected

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "build" / "dev"
RUN = OUT / "run"
TIMES = OUT / "times.json"
EXE = Path(os.environ.get("EXE", OUT / "DevSuite.exe"))
LIMIT = 900   # seconds for one test
COVER = None  # affected.py: where each run notes the functions it ran


LANES = {"testFps": threading.Lock()}   # groups whose tests take turns: they look at one place of the screen
# Tests that hold a real time against a limit, which a full CPU can break: when all others are done, few at a time
QUIET = {"testDeskpalFiles/testDeskpalSafety/testSafetyJpegScans", "testDeskpalFiles/testDeskpalSafety/testSafetyStopReading",
         "testDeskpalFiles/testDeskpalSafety/testSafetyOfficeTime", "testFixesK/testRecorderStopsQuicklyK", "testTour/testTourKeepsGlideHome", "testGlideHome", "testFixesH/fixH_PressDuringRevoke", "testFixesL/fixL_DisconnectSaysGoodbye",
         "testAskAiClaudeCode/testCodeFaults", "testAskAiClaudeCode/testCodeEnds", "testAskAiClaudeCode/testCodePlanUsageTiming"}


def screen_covered():
    """The tests of screen capture read colours off the screen. Windows darkens it for a question such as the firewall's."""
    ctypes.windll.kernel32.SetThreadExecutionState(0x80000003)        # until this program ends it stays on
    dim = ctypes.windll.user32.FindWindowW("Shell_SystemDim", None)
    return bool(dim and ctypes.windll.user32.IsWindowVisible(dim))


def windows_path(p):
    return str(p).replace("/", "\\")


def cpu_seconds(process):
    t = [ctypes.c_ulonglong() for _ in range(4)]
    ctypes.windll.kernel32.GetProcessTimes(ctypes.c_void_p(int(process._handle)), *map(ctypes.byref, t))
    return (t[2].value + t[3].value) / 1e7


def folder_name(unit):
    return unit.replace("/", "-").replace("#", "-")


def run(unit, keep=False):
    home = RUN / folder_name(unit)
    tmp = home / "tmp"
    for d in (tmp, home / "AppData/Roaming", home / "AppData/Local", home / "Desktop"): d.mkdir(parents=True, exist_ok=True)
    env = {**os.environ, "PATH": f"C:\\msys64\\ucrt64\\bin;{os.environ['PATH']}", "TEMP": windows_path(tmp), "TMP": windows_path(tmp),
           "USERPROFILE": windows_path(home), "APPDATA": windows_path(home / "AppData/Roaming"), "LOCALAPPDATA": windows_path(home / "AppData/Local")}
    if COVER: env["GCOV_PREFIX"] = windows_path(COVER / home.name)
    log = RUN / (home.name + ".log")
    lane = LANES.get(unit.split("/")[0]) or contextlib.nullcontext()
    with lane, open(log, "wb") as f:
        start = time.time()
        p = subprocess.Popen([str(EXE), unit], cwd=home, env=env, stdin=subprocess.DEVNULL, stdout=f, stderr=f)
        try:
            code = p.wait(LIMIT)
        except subprocess.TimeoutExpired:
            subprocess.run(["taskkill", "/F", "/T", "/PID", str(p.pid)], capture_output=True)
            p.wait(); code = "too long"
        took = time.time() - start
    cpu = cpu_seconds(p)
    text = log.read_text(encoding="utf-8", errors="replace")
    waits = [int(ms) for ms in re.findall(r"\[CLIPBOARD\] waited (\d+) ms", text)]     # for its turn at the one clipboard there is
    m = re.search(r"Assertions Passed: (\d+) \| Failed: (\d+)", text)
    passed = int(m[1]) if m else 0
    if not keep: shutil.rmtree(home, ignore_errors=True)
    return {"unit": unit, "ok": code == 0 and passed > 0 and m[2] == "0", "code": code, "passed": passed, "time": took - sum(waits) / 1000, "clipboard": bool(waits), "cpu": cpu, "log": str(log)}


def report(r):
    text = Path(r["log"]).read_text(encoding="utf-8", errors="replace")
    lines = [l for l in text.split("\n") if re.search(r"\[FAIL\]|EXCEPTION|golden mismatch|got:", l)]
    print(f"FAILED {r['unit']} (exit {r['code']}, {r['passed']} checks passed): {r['log']}")
    print("".join(f"    {l.strip()}\n" for l in lines[:8]), end="", flush=True)


def main(args):
    keep = "--keep" in args
    args = [a for a in args if a != "--keep"]
    every = (OUT / "parts/units.txt").read_text().split()
    if args == ["affected"]:
        args, why = affected.pick(every, json.loads((OUT / "parts/units.json").read_text()))
        print(f"{len(args)} of {len(every)} tests; {why}")
        if not args: return 0
    units = [u for u in every if not args or any(u == a or u.startswith(a + "/") for a in args)]
    wrong = [a for a in args if not any(u == a or u.startswith(a + "/") for u in every)]
    if wrong or not units: sys.exit(f"no such test: {' '.join(wrong)}")
    times = json.loads(TIMES.read_text()) if TIMES.exists() else {}
    units.sort(key=lambda u: -times.get(u, 1e9))        # the longest first, the unknown before them
    clip = set(times.get("clipboard", []))
    shutil.rmtree(RUN, ignore_errors=True)
    if RUN.exists(): sys.exit(f"{RUN} is in use: a program that a test started is still running, or a window shows that folder")
    RUN.mkdir(parents=True)
    not_run = [u for u in units if u.split("/")[0] == "testFps"] if screen_covered() else []
    for u in not_run:
        units.remove(u)
        print(f"NOT RUN {u}: the screen is covered by a Windows question (the firewall's about a new program?)")
    if not units: return 1
    at_once = int(os.environ.get("P", 24))
    start = time.time()
    results = []

    def collect(pools):
        for f in as_completed([pool.submit(run, u, keep) for pool, some in pools for u in some]):
            r = f.result()
            results.append(r)
            if not r["ok"]: report(r)

    # The tests that need the clipboard take turns, so only a few of them wait at a time and the others have the rest
    with ThreadPoolExecutor(4) as few, ThreadPoolExecutor(at_once) as many, ThreadPoolExecutor(3) as quiet:
        rest = [u for u in units if u not in QUIET]
        collect([(few if at_once > 4 else many, [u for u in rest if u in clip]), (many, [u for u in rest if u not in clip])])
        collect([(quiet, [u for u in units if u in QUIET])])
    side = time.time() - start
    bad = [r for r in results if not r["ok"]]
    for r in bad:                                       # it stays a failure; this says of which kind
        again = run_alone(r["unit"])
        print(f"{r['unit']}: {'passes alone, so another test or the load gets in its way' if again['ok'] else 'fails alone too'}")
    for r in results:
        if r["ok"]: times[r["unit"]] = round(r["time"], 2)
    times["clipboard"] = sorted((clip | {r["unit"] for r in results if r["clipboard"]}) - {r["unit"] for r in results if not r["clipboard"]})
    TIMES.write_text(json.dumps(times, indent=0, sort_keys=True))
    (OUT / "results.json").write_text(json.dumps(results, indent=0))
    longest = max(results, key=lambda r: r["time"])
    print(f"{len(results)} of {len(units)} tests in {side:.1f} s ({at_once} at once; the longest {longest['time']:.1f} s: {longest['unit']}), "
          f"checks passed: {sum(r['passed'] for r in results)}, failed tests: {len(bad)}, not run: {len(not_run)}, "
          f"result: {'RED' if bad else 'INCOMPLETE' if not_run else 'GREEN'}")
    return 1 if bad or not_run else 0


def run_alone(unit):
    shutil.rmtree(RUN / folder_name(unit), ignore_errors=True)
    log = RUN / (folder_name(unit) + ".log")
    log.replace(log.with_suffix(".first.log"))
    return run(unit)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
