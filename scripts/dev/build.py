"""Fast local build of the tests and the app: python scripts/dev/build.py [suite|app]   (default: both)

Everything goes to build/dev of the worktree this file is in. CMakeLists.txt says what is built and how; ninja decides what
is stale by the time and the dependencies of each file, and what ninja cannot see is checked here (see freshen).
"""
import json, os, re, subprocess, sys, time
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import suite

ROOT = Path(__file__).resolve().parents[2]
OUT = Path(os.environ.get("DEV_OUT", ROOT / "build" / "dev"))
BIN = Path("C:/msys64/ucrt64/bin")
FLAGS = os.environ.get("DBG", "-O1")
ENV = {**os.environ, "PATH": f"{BIN}{os.pathsep}{os.environ['PATH']}"}
INCLUDE = re.compile(r'^\s*#\s*include\s*["<]([^">]+)[">]', re.M)


def write(path, text):
    if not path.exists() or path.read_text(encoding="utf-8") != text: path.write_text(text, encoding="utf-8", newline="\n")


def files():
    return [p for d in ("src", "tests", "assets", "scripts/dev") for p in (ROOT / d).rglob("*")
            if p.is_file() and "ui_goldens" not in p.parts and "__pycache__" not in p.parts] + [ROOT / "CMakeLists.txt"]


def freshen(sources):
    """What the clock does not tell ninja: a file put back with its old time (a copy, an archive), a new header that is found
    before the one used so far, another compiler."""
    state_file = OUT / "state.json"
    old = json.loads(state_file.read_text()) if state_file.exists() else {}
    now = {str(p): p.stat().st_mtime_ns for p in sources}
    names = sorted({m.split("/")[-1] for p in sources if p.suffix in (".cpp", ".hpp", ".inc", ".S", ".h") for m in INCLUDE.findall(p.read_text(encoding="utf-8"))})
    tools = [f"{t} {(BIN / t).stat().st_mtime_ns} {(BIN / t).stat().st_size}" for t in ("g++.exe", "as.exe", "ld.exe", "windres.exe")]
    was = old.get("files", {})
    new_headers = {Path(p).name for p in now if p not in was and not p.endswith(".cpp")}
    if was and (old.get("tools") != tools or new_headers & set(old.get("names", []))):
        print("the compiler or the place of a header has changed: everything again")
        subprocess.run(["ninja", "-C", str(OUT), "-t", "clean"], env=ENV, stdout=subprocess.DEVNULL)
    for p, t in now.items():
        if p in was and t < was[p]:
            os.utime(p)                                    # older than before, so it is another content: new for ninja
            now[p] = os.stat(p).st_mtime_ns
    return state_file, json.dumps({"files": now, "names": names, "tools": tools})


def test_only(sources):
    """The .cpp files that see CPPDESK_TESTS, in themselves or in a header they include."""
    texts = {p: p.read_text(encoding="utf-8") for p in sources if p.suffix in (".cpp", ".hpp") and (ROOT / "src") in p.parents}
    marked = {p for p, t in texts.items() if re.search(r"CPPDESK_(TESTS|SOURCE_DIR)", t)}
    includes = {p: {n.split("/")[-1] for n in INCLUDE.findall(t)} for p, t in texts.items()}
    while True:
        names = {p.name for p in marked}
        more = {p for p, inc in includes.items() if p not in marked and inc & names}
        if not more: break
        marked |= more
    return sorted(p.relative_to(ROOT).as_posix() for p in marked if p.suffix == ".cpp")


def main(what):
    start = time.time()
    OUT.mkdir(parents=True, exist_ok=True)
    sources = files()
    state_file, state = freshen(sources)
    parts, wheres = suite.generate(ROOT, OUT / "parts")
    write(OUT / "parts" / "list.txt", "\n".join(parts) + "\n")
    write(OUT / "parts" / "test_only.txt", "\n".join(test_only(sources)) + "\n")
    configure = ["cmake", "-S", str(ROOT), "-B", str(OUT), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Debug", f"-DCMAKE_CXX_FLAGS_DEBUG={FLAGS}",
                 f"-DCMAKE_CXX_COMPILER={(BIN / 'g++.exe').as_posix()}", f"-DCMAKE_C_COMPILER={(BIN / 'gcc.exe').as_posix()}",
                 f"-DCMAKE_PROJECT_CppDesk_INCLUDE={(ROOT / 'scripts/dev/dev.cmake').as_posix()}"]
    shape = json.dumps([configure, parts, (OUT / "parts" / "test_only.txt").read_text()])
    shape_file = OUT / "configured.json"
    if not (OUT / "build.ninja").exists() or not shape_file.exists() or shape_file.read_text() != shape:
        shape_file.unlink(missing_ok=True)
        r = subprocess.run(configure, env=ENV, capture_output=True, text=True, encoding="utf-8", errors="replace")
        if r.returncode: print(r.stdout[-3000:], r.stderr[-3000:]); return r.returncode
        shape_file.write_text(shape)
    targets = {"suite": ["DevSuite"], "app": ["CppDesk"], "both": ["DevSuite", "CppDesk"]}[what]
    with open(OUT / "build.log", "w", encoding="utf-8") as log:
        code = subprocess.run(["ninja", "-C", str(OUT), "-j", os.environ.get("J", str(os.cpu_count())), *targets], env=ENV, stdout=log, stderr=log).returncode
    if code:
        def place(m):                                      # a line of a part is a line of a test file
            where = wheres.get(m[1], [])
            k = int(m[2]) - 2
            return f"tests/{where[k][0]}:{where[k][1]}" if 0 <= k < len(where) and where[k] else m[0]
        shown = re.sub(r"(?m)^(?:[A-Za-z]:)?[^:\n]*?(part_\w+\.cpp):(\d+)", place, (OUT / "build.log").read_text(encoding="utf-8", errors="replace"))
        bad = [l for l in shown.split("\n") if re.search(r"error|undefined reference|FAILED", l)]
        print("\n".join(bad[:20]) + f"\nBUILD FAILED, all of it: {OUT / 'build.log'}")
        return code
    state_file.write_text(state)
    print(f"built in {time.time() - start:.1f} s")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else "both"))
