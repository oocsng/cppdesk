"""Proves that build.py never uses a stale object: every change below must be seen, and undoing it must give the same programs
again. Takes a few minutes; run it after a change to build.py, suite.py or dev.cmake."""
import hashlib, os, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEV = ROOT / "build" / "dev"


def build(**env):
    r = subprocess.run([sys.executable, str(ROOT / "scripts/dev/build.py")], capture_output=True, text=True, env={**os.environ, **env})
    log = (DEV / "build.log").read_text(errors="replace")
    return r.returncode, r.stdout, sum(l.startswith("[") and " Building " in l for l in log.split("\n"))


def programs():
    # not the exe files: the linker writes the time into them
    return {str(p.relative_to(DEV)): hashlib.sha256(p.read_bytes()).hexdigest() for p in (DEV / "CMakeFiles").glob("*.dir/**/*.obj")}


def expect(what, ok, detail=""):
    print(("ok    " if ok else "WRONG ") + what, detail, flush=True)
    if not ok: expect.bad = True


expect.bad = False
code, out, _ = build()
if code: sys.exit(out)
before = programs()

def broken(what, file, line, old_time=False, new=False):
    p = ROOT / file
    was = None if new else (p.read_bytes(), p.stat())
    if new and p.exists(): sys.exit(f"{file} is there already")
    try:
        p.write_bytes((was[0] if was else b"") + b"\n" + line + b"\n")
        if old_time: os.utime(p, (1500000000, 1500000000))
        code, out, _ = build()
        expect(what, code != 0 and "stale_check" in (DEV / "build.log").read_text(errors="replace"))
    finally:
        if was: p.write_bytes(was[0])
        else: p.unlink()

def gone(what, file):
    p = ROOT / file
    was = p.read_bytes()
    p.unlink()
    try:
        r = subprocess.run([sys.executable, str(ROOT / "scripts/dev/build.py")], capture_output=True, text=True)
        expect(what, r.returncode != 0)
    finally:
        p.write_bytes(was)

broken("a changed source file", "src/core/totp_manager.cpp", b"#error stale_check")
broken("a changed header", "src/core/totp_manager.hpp", b"#error stale_check")
broken("a changed .inc", "tests/fix_tests_h.inc", b"#error stale_check")
broken("a changed line in test_suite.cpp", "tests/test_suite.cpp", b"#error stale_check")
broken("a changed .S", "src/simd/simd_kernels.S", b".error \"stale_check\"")
broken("a file put back with an old time", "src/core/qr_matrix.cpp", b"#error stale_check", old_time=True)
broken("a new header found before the old one", "src/zstd.h", b"#error stale_check", new=True)
gone("a deleted source file", "src/core/totp_manager.cpp")
gone("a deleted header", "src/core/totp_manager.hpp")
gone("a deleted .inc", "tests/fix_tests_h.inc")

code, out, _ = build()
expect("all undone: builds, with the same objects", code == 0 and programs() == before, out.strip()[-200:])
font = ROOT / "assets/fonts/InterVariable.ttf"
was = font.read_bytes()
try:
    font.write_bytes(was + b"\0")
    code, _, n = build()
    changed = {k for k, v in programs().items() if before.get(k) != v}
    expect("a changed font: its object", code == 0 and any("ui_font" in k for k in changed), str(changed))
finally:
    font.write_bytes(was)
times = {p: p.stat().st_mtime_ns for p in (ROOT / "build/dev/CMakeFiles").rglob("*.cpp.obj")}
code, _, n = build(DBG="-O1 -DSTALE_CHECK")
kept = [p.name for p, t in times.items() if p.exists() and p.stat().st_mtime_ns == t]
expect("a changed flag: every C++ object", code == 0 and times and not kept, f"{len(times)} objects, not made again: {kept}")
code, _, _ = build()
expect("flag undone: the same objects", code == 0 and programs() == before)
code, _, n = build()
expect("nothing changed: nothing built", code == 0 and n == 0)
sys.exit(1 if expect.bad else 0)
