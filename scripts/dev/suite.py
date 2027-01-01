"""Cuts tests/test_suite.cpp and its .inc files into parts that compile side by side, and names the units the runner can start.

One part per file that holds test groups (those of test_suite.cpp itself are spread over a few). A part holds its groups and
whatever they use, nothing else, so an edit rebuilds only the parts that hold the edited piece. Nothing is rewritten inside a
test; only the lists of tests ("testFixesI() { testA(); testB(); }") get a switch in front of each call.

If a rule here does not fit new code, the compiler or this script stops: what is not understood is kept in every part.
"""
import hashlib, json, re, zlib
from pathlib import Path

MAIN_PARTS = 6
SHARED = {                       # one of these for the whole program: definition in the main part, "extern" in the others
    "std::atomic<int> g_oversizedAllocs{0};": "extern std::atomic<int> g_oversizedAllocs;",
    "int g_passed = 0;": "extern int g_passed;",
    "int g_failed = 0;": "extern int g_failed;",
}
WORD = re.compile(r"[A-Za-z_]\w*")
FUNC = re.compile(r"^(?:\[\[\w+\]\]\s*)?(?:template\s*<[^>]*>\s*)?(?!struct\b|class\b|enum\b|union\b|namespace\b|using\b|typedef\b|extern\b|#)[A-Za-z_][^=;(]*?([\w:~]+)\s*\(.*\{\s*$")
FUNC1 = re.compile(r"^(?:\[\[\w+\]\]\s*)?(?:template\s*<[^>]*>\s*)?(?!struct\b|class\b|enum\b|union\b|namespace\b|using\b|typedef\b|extern\b|#)[A-Za-z_][^=;(]*?([\w:~]+)\s*\(.*\)[^;]*\{.*\}\s*$")
TYPE = re.compile(r"^(?:struct|class|enum class|enum|union)\s+(\w+)[^;]*\{\s*$")
DATA = re.compile(r"^(?:static |inline )?(?:const|constexpr)\b[^(){]*?(\w+)\s*(?:\[\w*\])?\s*=?\s*\{\s*$")
DECL = re.compile(r"^(?:static )?[A-Za-z_][\w:<>&*, ]*[ &*](\w+)\([^{]*\);")
VAR = re.compile(r"^(?!using|extern|namespace|struct|class|enum|typedef|static|const|template|return)[\w:<>, ]+ \w+(?: = [^{]*)?;")
CALL = re.compile(r"^\s+([\w:]+)\((.*)\);\s*$")

STEP = """
#include <string>
#include <set>
#include <vector>
// The tests named on the command line, as "group" or "group/test"; none: all
struct DevStep {
    static inline std::string path;
    static bool wanted(const std::string& p);
    size_t was = path.size();
    bool on;
    explicit DevStep(const char* name) { path += (was ? "/" : "") + std::string(name); on = wanted(path); }
    ~DevStep() { left(); path.resize(was); }
    static void left();
    explicit operator bool() const { return on; }
};
"""
STEP_MAIN = """
static std::vector<std::string> devPick;
void DevStep::left() {   // in a run of everything: how many checks there were so far, to compare it with the runs side by side
    if (devPick.empty()) std::cerr << "[COUNT] " << path << " " << g_passed << std::endl;
}
static std::set<std::string> devRan;
bool DevStep::wanted(const std::string& p) {
    if (devPick.empty()) return true;
    bool yes = false;
    for (const auto& s : devPick) {
        const bool inside = p == s || (p.size() > s.size() && p.compare(0, s.size() + 1, s + "/") == 0);
        if (inside) devRan.insert(s);
        yes = yes || inside || (s.size() > p.size() && s.compare(0, p.size() + 1, p + "/") == 0);
    }
    return yes;
}
"""


def words(line):
    return set(WORD.findall(re.sub(r"//.*", "", re.sub(r'"(\\.|[^"\\])*"', '""', line))))


class Item:
    def __init__(self, names, lines):
        self.names, self.lines = names, lines
        self.words = set().union(*(words(t) for _, _, t in lines))
        self.asserts = any("TEST_ASSERT" in t or "__LINE__" in t for _, _, t in lines)


def flatten(path, root, out):
    for n, text in enumerate(path.read_text(encoding="utf-8").split("\n"), 1):
        m = re.match(r'#include "(\w+\.inc)"', text)
        if m:
            flatten(root / m[1], root, out)
        else:
            out.append((path.name, n, text))
    return out


def on_windows(cond):
    expr = re.sub(r"defined\s*\(\s*(\w+)\s*\)", lambda m: str(m[1] in ("_WIN32", "__x86_64__", "CPPDESK_SOURCE_DIR")), cond)
    expr = expr.replace("||", " or ").replace("&&", " and ").replace("!", " not ")
    if not re.fullmatch(r"[\s()]*((True|False|or|and|not)[\s()]*)+", expr):
        raise SystemExit(f"suite.py: cannot read the condition of a list of tests: {cond}")
    return eval(expr)   # nothing but True, False, or, and, not and brackets, see above


def cut(lines):
    """Top level pieces: Item for what may be left out of a part, (file, line, text) for what every part gets."""
    out, i = [], 0
    while i < len(lines):
        begin = i
        if re.match(r"^template\s*<.*>\s*$", lines[i][2]): i += 1   # the template line belongs to what follows
        f, n, t = lines[i]
        t = re.sub(r"\s*//.*", "", t)
        last = i                                               # a signature over several lines
        while re.match(r"^[A-Za-z_][^;{]*\(", t) and t.rstrip().endswith(",") and last - i < 5:
            last += 1
            t = t.rstrip() + " " + lines[last][2].strip()
        one = FUNC1.match(t)
        m = one or FUNC.match(t) or TYPE.match(t) or DATA.match(t)
        if not m or "operator" in t.split("(")[0] and not t.startswith("void"):
            out += lines[begin:i + 1]; i += 1; continue
        j = last
        if not one:
            j += 1
            while lines[j][0] == f and not lines[j][2].startswith("}"): j += 1
            if lines[j][0] != f: raise SystemExit(f"suite.py: no end found for {f}:{n}")
        out.append(Item(set(WORD.findall(m[1])), lines[begin:j + 1]))
        i = j + 1
    return out


def generate(root, out_dir):
    tests = root / "tests"
    lines = flatten(tests / "test_suite.cpp", tests, [])
    first = next(i for i, l in enumerate(lines) if l[2] == "namespace {")
    head, body = lines[:first], lines[first:]
    pieces = cut(body)
    main = next(p for p in pieces if isinstance(p, Item) and "main" in p.names)
    pieces.remove(main)
    seen = [t for _, _, t in body if t in SHARED]
    if sorted(seen) != sorted(SHARED): raise SystemExit("suite.py: the counters of test_suite.cpp have changed, see SHARED")

    by_name = {}
    for p in pieces:
        if isinstance(p, Item):
            for w in p.names: by_name.setdefault(w, []).append(p)

    # The lists of tests: a body of nothing but calls of tests and simple statements around them
    lists = {}
    def steps_of(item):
        if id(item) in lists: return lists[id(item)]
        steps, simple = {}, not any("TEST_ASSERT" in t or "{" in t for _, _, t in item.lines[1:])
        count = {}
        live = [True]
        for k, (_, _, t) in enumerate(item.lines[1:-1], 1):
            s = t.strip()
            if s.startswith("#if"): live.append(live[-1] and (on_windows(s[3:]) if simple else True)); continue
            if s.startswith("#else"): live[-1] = live[-2] and not live[-1]; continue
            if s.startswith("#endif"): live.pop(); continue
            m = CALL.match(re.sub(r"\s*//.*$", "", t))
            name = m and m[1].split("::")[-1]
            if m and name in by_name and all(p.lines[0][2].startswith(("void ", "static void ")) for p in by_name[name]):
                count[name] = count.get(name, 0) + 1
                steps[k] = (name + (f"#{count[name]}" if count[name] > 1 else ""), name, live[-1])
        lists[id(item)] = steps if simple and len(steps) > 1 else {}
        return lists[id(item)]

    def units(path, name, around=()):
        """[(path, the names its code uses, the text of the lists it is in)]"""
        inner = []
        for p in by_name[name]:
            steps = steps_of(p)
            if not any(live for _, _, live in steps.values()): continue
            frame = [t for k, (_, _, t) in enumerate(p.lines) if k and k not in steps]
            for k, (label, callee, live) in steps.items():
                if live: inner += units(f"{path}/{label}", callee, (*around, *frame, p.lines[k][2]))
        return inner or [(path, {name}.union(*map(words, around)), around)]

    # What lies outside every unnamed namespace would be there once per part, so it becomes static
    inside = []                                        # the open namespaces: is it an unnamed one?
    for k, p in enumerate(pieces):
        is_item = isinstance(p, Item)
        t = p.lines[0][2] if is_item else p[2]
        if not is_item and re.match(r"namespace[\w ]*\{\s*$", t): inside.append(t.startswith("namespace {"))
        elif not is_item and t.startswith("}"):
            if not inside: raise SystemExit(f"suite.py: a closing bracket too many at {p[0]}:{p[1]}")
            inside.pop()
        elif not any(inside) and is_item and re.match(r"(?!static|inline|template|struct|class|enum|const|[^(]*(::\w+\(|operator))", t):
            f, n, _ = p.lines[0]
            p.lines[0] = (f, n, "static " + t)
        elif not any(inside) and not is_item and (DECL.match(t) or VAR.match(t)) and not t.startswith("static"):
            pieces[k] = (p[0], p[1], "static " + t)

    always = set()
    for p in pieces:
        if not isinstance(p, Item):
            m = DECL.match(p[2])                       # to declare a function is not to use it
            always |= words(p[2]) - ({m[1]} if m else set())
    def closure(words):
        kept, todo = set(), list(words | always)
        while todo:
            for p in by_name.get(todo.pop(), []):
                if id(p) not in kept:
                    kept.add(id(p)); todo += p.words
        return kept

    def emit(items_kept, is_main):
        text, at, where = [], None, []         # at: the place the compiler believes the next line has, None: not told
        def put(line, src=None):
            text.append(line); where.append(src)
        for p in pieces:
            if isinstance(p, Item):
                replaced = p.lines[0][2].startswith(("void* operator", "void operator"))
                if not (is_main if replaced else id(p) in items_kept): continue
                steps = steps_of(p)
                if p.asserts: put(f'#line {p.lines[0][1]} "{(tests / p.lines[0][0]).as_posix()}"')
                for k, (f, n, t) in enumerate(p.lines):
                    put(re.sub(r"^\s+", f'    if (DevStep devStep{{"{steps[k][0]}"}}) ', t) if k in steps else t, (f, n))
                if p.asserts: put(f"#line {len(text) + 2} \"{out_name}\"")
            elif p[2] in SHARED:
                pass
            elif p[2].strip() and not p[2].lstrip().startswith("//"):
                put(p[2], (p[0], p[1]))
        return text, where

    head_text = "\n".join(re.sub(r'#include "(\.\./src/|)', lambda m: '#include "' + (root / ("src" if m[1] else "tests")).as_posix() + "/", t) for _, _, t in head)
    out_dir.mkdir(parents=True, exist_ok=True)
    files = {"head.hpp": "#pragma once\n" + head_text + "\n" + STEP + "\n".join(SHARED.values()) + "\n"}

    live, groups = [True], []                  # the groups in the order of main
    main_text = []
    for f, n, t in main.lines:
        s = t.strip()
        if s.startswith("#if"): live.append(live[-1] and on_windows(s[3:]))
        elif s.startswith("#else"): live[-1] = live[-2] and not live[-1]
        elif s.startswith("#endif"): live.pop()
        def call(m):
            if m[1] not in by_name: return m[0]
            if live[-1] and m[1] not in groups: groups.append(m[1])
            return f'if (DevStep devStep{{"{m[1]}"}}) run_{m[1]}();' if live[-1] else m[0]
        main_text.append(re.sub(r"\b(test\w+)\(\);", call, t) if t.startswith("        ") else t)
    begin = next(i for i, t in enumerate(main_text) if "playsClaudeCode()" in t)
    main_text.insert(begin + 1, "    devPick.assign(argv + 1, argv + argc);\n"
                     "    { WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa); }   // a group may run without the ones that start an engine")
    end = next(i for i, t in enumerate(main_text) if '"Assertions Passed: "' in t and i > max(j for j, x in enumerate(main_text) if "run_test" in x))
    main_text.insert(end, '        for (const auto& s : devPick) if (!devRan.count(s)) { std::cerr << "[FAIL] no such test: " << s << "\\n"; return 4; }')

    parts = {}
    for g in groups:
        f = by_name[g][-1].lines[0][0]
        part = f"part_{f[:-4]}" if f.endswith(".inc") else f"part_main{zlib.crc32(g.encode()) % MAIN_PARTS}"
        parts.setdefault(part, []).append(g)
    wheres = {}
    main_words = {w for t in main_text for w in WORD.findall(t) if w not in groups}
    for part, names in {**parts, "part_main": []}.items():
        out_name = part + ".cpp"
        if names:
            text, where = emit(closure(set(names)), False)
            text += [f"void run_{g}() {{ {g}(); }}" for g in names]
        else:
            text, where = emit(closure(main_words), True)
            text = [re.sub("^extern ", "", v) if "atomic" not in v else "std::atomic<int> g_oversizedAllocs{0};" for v in SHARED.values()] + text
            text += STEP_MAIN.split("\n") + [f"void run_{g}();" for g in groups] + main_text
        files[out_name] = '#include "head.hpp"\n' + "\n".join(text) + "\n"
        wheres[out_name] = where
    all_units = [u for g in groups for u in units(g, g)]
    files["units.txt"] = "".join(path + "\n" for path, _, _ in all_units)

    def digest(texts):
        return hashlib.sha256("\n".join(texts).encode()).hexdigest()
    def own(names, around):                                # None: it reads the source files itself
        kept = closure(names)
        used = [p for p in pieces if isinstance(p, Item) and id(p) in kept]
        if any("CPPDESK_SOURCE_DIR" in p.words for p in used): return None
        return digest([*around, *(t for p in used for _, _, t in p.lines)])
    plain = [p[2] for p in pieces if not isinstance(p, Item) and p[2].strip() and not p[2].lstrip().startswith("//")]
    hashes = {path: own(names, around) for path, names, around in all_units}
    files["units.json"] = json.dumps({"": digest([head_text, *plain, *(t for t in main_text if "run_test" not in t)]), **hashes}, indent=0)

    for old in out_dir.glob("part_*.cpp"):
        if old.name not in files: old.unlink()
    for name, text in files.items():
        p = out_dir / name
        if not p.exists() or p.read_text(encoding="utf-8") != text: p.write_text(text, encoding="utf-8", newline="\n")
    return sorted(n for n in files if n.endswith(".cpp")), wheres


if __name__ == "__main__":
    import sys
    root = Path(__file__).resolve().parents[2]
    parts, _ = generate(root, Path(sys.argv[1]))
    for p in parts: print(p, len((Path(sys.argv[1]) / p).read_text(encoding="utf-8").split("\n")))
