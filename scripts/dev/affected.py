"""Which tests can a change touch?  python scripts/dev/affected.py makes the map, python scripts/dev/test.py affected uses it.

To make the map, every test runs once in a program that notes which functions of src it runs. A test is left out later only if
  - it ran none of the functions that have changed since, and
  - its own code in tests, with everything that code uses, has the text it had then.
A change that is not plainly inside functions counts for the whole .cpp file: every test that ran anything of it. All tests run
when that is not enough to know: a header, an assembler file, CMakeLists.txt or a script changed, a file is new or gone, the
changed file holds data that other files read (extern), or the change is in what runs at the start of every program. A test that
failed while the map was made, or that reads the sources itself, always runs. What the map cannot know: a test that took another way that day, for instance because the PC was
slow. So before a push all tests run, not these.
"""
import difflib, hashlib, json, os, re, shutil, struct, subprocess, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))

ROOT = Path(__file__).resolve().parents[2]
DEV, TRACE = ROOT / "build/dev", ROOT / "build/trace"
MAP = DEV / "affected.json"


def digest(p):
    return hashlib.sha256(p.read_bytes().replace(b"\r\n", b"\n")).hexdigest()


def sources():
    """All that the test program is made of, except the tests' own code, which suite.py cuts into tests."""
    import build
    return {p.relative_to(ROOT).as_posix(): digest(p) for p in build.files() if p.suffix != ".inc" and p.name != "test_suite.cpp"}


def records(p, magic):
    """(tag, data) of a .gcno or .gcda file of gcc."""
    data = p.read_bytes()
    if data[:4] != magic: raise SystemExit(f"affected.py: cannot read {p}")
    at = 16                                                 # after the magic number, the version, the stamp and the checksum
    if magic == b"oncg":                                    # a .gcno file goes on with the folder and a number
        at += 8 + struct.unpack_from("<I", data, at)[0]
    while at + 8 <= len(data):
        tag, length = struct.unpack_from("<Ii", data, at)
        at += 8
        yield tag, data[at:at + max(length, 0)]             # below zero: that many bytes of zeros, left out
        at += max(length, 0)


def source_of(name):
    m = re.search(r"Dev(?:Test)?Core\.dir/(src/.*\.cpp)(?:\.obj)?\.gc\w+$", name.as_posix())
    return m and m[1]


def own_functions():
    """{source file: {function: (first line, last line)}}, without those that it has from headers: the linker keeps one copy of such a function for
    all, in whichever file comes first."""
    own = {}
    for p in (TRACE / "CMakeFiles").rglob("*.gcno"):
        name = source_of(p)
        if not name: continue
        for tag, data in records(p, b"oncg"):
            if tag != 0x01000000: continue
            n = struct.unpack_from("<I", data, 12)[0]       # the length of its name
            k = struct.unpack_from("<I", data, 20 + n)[0]   # and of the file it is written in
            if data[24 + n:24 + n + k].rstrip(b"\0").decode().replace("\\", "/").endswith(name):
                first, _, last = struct.unpack_from("<3I", data, 24 + n + k)
                own.setdefault(name, {})[data[:4]] = (first, last)
    return own


def functions_run(folder, own):
    """{source file: the functions of it that ran}, from the .gcda files of one run."""
    ran = {}
    for p in folder.rglob("*.gcda"):
        name, function = source_of(p), None
        if not name: continue
        for tag, data in records(p, b"adcg"):
            if tag == 0x01000000 and data: function = data[:4]
            if tag == 0x01a10000 and any(data) and function in own.get(name, {}): ran.setdefault(name, set()).add(function)
    return ran


def holds_shared_data(name):
    """Data that other files read without running anything of this one."""
    shared = {w for p in (ROOT / "src").rglob("*.hpp") for w in re.findall(r"^\s*extern\s[^;({\"]*?(\w+)(?:\[\w*\])?;", p.read_text(encoding="utf-8"), re.M)}
    text = (ROOT / name).read_text(encoding="utf-8")
    return any(re.search(rf"^\S[^\n(]*\b{w}\b", text, re.M) for w in shared)


def changed_lines(before, after, functions):
    """The functions (first and last line, as the map knows them) that hold all of the change; None: it is not only in functions."""
    a, b = before.split("\n"), after.split("\n")
    hit = set()
    for what, i, k, m, n in difflib.SequenceMatcher(None, a, b, autojunk=False).get_opcodes():
        if what == "equal": continue
        if any(re.match(r"\S|\s*#", t) for t in a[i:k] + b[m:n]): return None      # a signature, a closing bracket, a macro
        inside = [f for f in functions if f[0] <= i and k < f[1]]                  # the lines i + 1 to k, without its first and last
        # What is worked out while compiling, or gives another function its type, matters where it does not run
        if not inside or any(re.search(r"\b(constexpr|consteval|constinit|auto\s+[\w:]+\()", a[f[0] - 1]) for f in inside): return None
        hit |= set(inside)
    return hit


def pick(units, hashes):
    """The units to run, and why."""
    if not MAP.exists(): return units, "there is no map yet (python scripts/dev/affected.py makes it)"
    old, now = json.loads(MAP.read_text()), sources()
    changed = sorted(n for n in {*old["files"], *now} if old["files"].get(n) != now.get(n))
    for n in changed:
        if n not in now or n not in old["files"]: return units, f"{n} is new or gone since the map was made"
        if not (n.startswith("src/") and n.endswith(".cpp")): return units, f"{n} has changed"
        if holds_shared_data(n): return units, f"{n} has changed, which holds data for other files"
    if old["always"] != hashes[""]: return units, "what all tests use has changed"
    known, said, touched = old["units"], [], {}             # touched: for each file the functions, by number, whose tests run
    for n in changed:
        functions = [tuple(f) for f in old["functions"][n]]
        hit = changed_lines(old["texts"][n], (ROOT / n).read_text(encoding="utf-8"), functions)
        touched[n] = {i for i, f in enumerate(functions) if hit is None or f in hit}
        if touched[n] & set(old["start"].get(n, [])): return units, f"{n} has changed in what every program runs at its start"
        said.append(n if hit is None else f"{n} ({len(hit)} of {len(functions)} functions)")
    picked = [u for u in units if u not in known or hashes[u] is None or known[u]["own"] != hashes[u]
              or any(touched[n] & set(known[u]["ran"].get(n, [])) for n in changed)]
    return picked, f"changed: {', '.join(said) or 'no source file'}"


def make():
    env = {**os.environ, "DEV_OUT": str(TRACE), "DBG": "-O0 --coverage"}   # -O0: no function disappears into another
    if subprocess.run([sys.executable, str(ROOT / "scripts/dev/build.py"), "suite"], env=env).returncode: return 1
    import test
    files, hashes = sources(), json.loads((TRACE / "parts/units.json").read_text())
    cover = TRACE / "cover"
    shutil.rmtree(cover, ignore_errors=True)
    os.environ["GCOV_PREFIX_STRIP"] = str(len((TRACE / "CMakeFiles").parts) - 1)
    test.COVER = cover
    # Windows asks about the network once for every path of a program, so this one takes the place of the usual one meanwhile
    usual, kept = DEV / "DevSuite.exe", DEV / "DevSuite.kept"
    if usual.exists(): usual.replace(kept)
    try:
        shutil.copy2(TRACE / "DevSuite.exe", usual)
        shutil.copy2(TRACE / "parts/units.txt", DEV / "parts/units.txt")
        test.run("no such test")                            # what runs without any test: nobody's
        test.main([])
    finally:
        usual.unlink(missing_ok=True)
        if kept.exists(): kept.replace(usual)
    results = {r["unit"]: r for r in json.loads((DEV / "results.json").read_text())}
    own = own_functions()
    without = functions_run(cover / "no such test", own)
    number = {n: {f: i for i, f in enumerate(fs)} for n, fs in own.items()}
    def numbers(ran): return {n: sorted(number[n][f] for f in fs) for n, fs in ran.items()}
    known = {}
    for u, r in results.items():
        ran = functions_run(cover / test.folder_name(u), own)
        if r["ok"] and ran: known[u] = {"own": hashes[u], "ran": numbers(ran)}
    if files != sources(): print("a source file changed meanwhile: no map"); return 1
    shutil.rmtree(cover, ignore_errors=True)
    cpp = [n for n in files if n.startswith("src/") and n.endswith(".cpp")]
    MAP.write_text(json.dumps({"files": files, "always": hashes[""], "units": known, "start": numbers(without),
                               "functions": {n: list(own.get(n, {}).values()) for n in cpp},
                               "texts": {n: (ROOT / n).read_text(encoding="utf-8") for n in cpp}}))
    print(f"the map knows {len(known)} of {len(hashes) - 1} tests; the others always run")
    return 0


if __name__ == "__main__":
    sys.exit(make())
