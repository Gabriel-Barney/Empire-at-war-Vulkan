#!/usr/bin/env python3
"""Generate engine/lua/src/binding_table.inc from docs/re/lua_api.json and the engine source.

One row per Lua binding the original registers (143 globals + 323 wrapper methods). The table is
checked in; rerun after lua_api.json changes or after a binding's effect changes:

    toolchain\\venv\\Scripts\\python.exe -I engine\\lua\\tools\\gen_bindings.py

Row: { kind, owner class (methods) / impl class (globals), name, call sites in the RE corpora, effect, consumer, hooks }.
hooks: the bridge hooks ("Struct.hook", space separated) the binding reads, found from the code (binding_hook_reads);
src/bridge_hooks.inc lists every hook of the three hook structs with an is-set test.
Globals without a recovered class get the class whose methods they expose (GameRandom ->
LuaGameRandom, ...) or "" (a plain function / host-set value).

Effect column (docs/MODS.md "Binding effect ledger"), found from the code:
  recorded     the binding appends a lua::PresentationOp (its op_name() in src/presentation.cpp names it); consumer =
               the first alamo_game source (engine/apps/game, ui, render, audio, video; tests excluded) that handles
               that op (`PresentationOp::X`, `Op::X` or `P::X`, or a comment "binding-consumer: <Name or Class.Name>"
               where the host reads the op's results indirectly), "" when none does
  noop-retail / noop-gap / partial / full
               an annotation "// binding-effect: <Name or Class.Name> <state> <spec or reason>" in engine/lua/src;
               the consumer column then holds the spec or reason
  partial      also, without an annotation: a binding whose implementing function or the comment block right above it
               carries "[inferred]" (behaviour the port guessed; inferred_sites); consumer = "[inferred] <file:line>"
  full         every other binding (it does what retail does as far as the port knows)
A recorded binding with no consumer that is invisible by design takes the annotation state "recorded" with its reason;
its consumer column then reads "invisible: <reason>". tools/lint/check_tag_ledger.py checks that the committed table
matches the code (render()).
"""
import json
import os
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[3]
_LINT_DIR = str(ROOT / "tools" / "lint")
if _LINT_DIR not in sys.path:
    sys.path.insert(0, _LINT_DIR)
import repo_cache  # noqa: E402

SRC = ROOT / "docs" / "re" / "lua_api.json"
OUT = ROOT / "engine" / "lua" / "src" / "binding_table.inc"
LUA_SRC = ROOT / "engine" / "lua" / "src"
TYPES_OUT = LUA_SRC / "argument_types.inc"
PRESENTATION_HPP = ROOT / "engine" / "lua" / "include" / "alamo" / "lua" / "presentation.hpp"
PRESENTATION_CPP = LUA_SRC / "presentation.cpp"
GAME_DIRS = ["engine/apps/game", "engine/ui", "engine/render", "engine/audio", "engine/video"]
EFFECTS = {"full": "Full", "recorded": "Recorded", "noop-retail": "NoopRetail", "noop-gap": "NoopGap", "partial": "Partial"}
ANNOTATION = re.compile(r"binding-effect:\s*([A-Za-z0-9_]+(?:\.[A-Za-z0-9_]+)?)\s+(full|recorded|noop-retail|noop-gap|partial)"
                        r"\s+(.+)")

# Globals whose registration class was not recovered but whose methods are known (legacy docs/re/LUA_API.md).
GLOBAL_CLASS_OVERRIDES = {
    "GameRandom": "LuaGameRandom",
    "GetCurrentTime": "LuaGetTime",
    "ThreadValue": "ThreadValue",
}


def c_str(s: str) -> str:
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def table_rows(api=None):
    if api is None:
        api = json.loads(repo_cache.read_text(SRC, encoding="utf-8", errors="strict"))["api"]
    globals_ = [e for e in api if e["kind"] == "global"]
    methods = [e for e in api if e["kind"] == "method"]
    rows = []
    for e in sorted(globals_, key=lambda e: e["name"]):
        cls = e.get("class") or ""
        if cls in ("?",):
            cls = ""
        cls = GLOBAL_CLASS_OVERRIDES.get(e["name"], cls)
        rows.append(("Global", cls, e["name"], int(e.get("calls_total") or 0)))
    for e in sorted(methods, key=lambda e: (e["owner"], e["name"])):
        rows.append(("Method", e["owner"], e["name"], int(e.get("calls_total_any_receiver") or 0)))
    return rows, len(globals_), len(methods)


def presentation_ops():
    """{binding key ("Name" / "Class.Name"): PresentationOp enumerator}, from presentation.hpp and op_name()."""
    hpp = repo_cache.read_text(PRESENTATION_HPP, encoding="utf-8", errors="strict")
    body = hpp[hpp.index("enum class PresentationOp"):]
    body = body[body.index("{") + 1:body.index("Count")]
    body = re.sub(r"//[^\n]*", "", body)
    enums = [e.strip() for e in body.split(",") if e.strip()]
    cpp = repo_cache.read_text(PRESENTATION_CPP, encoding="utf-8", errors="strict")
    table = cpp[cpp.index("kNames[] = {"):]
    table = table[:table.index("};")]
    names = re.findall(r'"([^"]+)"', table)
    if len(names) != len(enums):
        raise SystemExit(f"op_name table has {len(names)} names, PresentationOp {len(enums)} enumerators")
    return dict(zip(names, enums))


def op_consumers(ops=None):
    """{PresentationOp enumerator: [alamo_game files handling it]}."""
    pat = re.compile(r"\b(?:PresentationOp|Op|P)::([A-Za-z0-9_]+)")
    note = re.compile(r"binding-consumer:\s*([A-Za-z0-9_]+(?:\.[A-Za-z0-9_]+)?)")
    if ops is None:
        ops = presentation_ops()
    out = {}
    for d in GAME_DIRS:
        for path in repo_cache.walk_files(ROOT, d, ("tests", "tools"), (".cpp", ".hpp", ".h")):
            text = repo_cache.read_text(path, encoding="utf-8", errors="replace")
            has_op = "Op::" in text or "P::" in text
            has_note = "binding-consumer:" in text
            if not has_op and not has_note:
                continue
            rel_path = path.relative_to(ROOT).as_posix()
            if has_op:
                for m in pat.finditer(text):
                    out.setdefault(m.group(1), set()).add(rel_path)
            if has_note:
                for m in note.finditer(text):  # an indirect consumer (a request list the host reads)
                    if m.group(1) in ops:
                        out.setdefault(ops[m.group(1)], set()).add(rel_path)
    return {k: sorted(v) for k, v in out.items()}


def _lua_sources():
    return {
        p.name: repo_cache.read_text(p, encoding="utf-8", errors="replace").splitlines()
        for p in sorted(LUA_SRC.glob("*.cpp"))
    }


def annotations(sources=None):
    if sources is None:
        sources = _lua_sources()
    out, problems = {}, []
    for name, lines in sources.items():
        for ln, line in enumerate(lines, 1):
            if "binding-effect:" not in line:
                continue
            m = ANNOTATION.search(line)
            if not m:
                problems.append(f"{name}:{ln}: malformed binding-effect annotation")
                continue
            out[m.group(1)] = (m.group(2), m.group(3).strip(), f"{name}:{ln}")
    return out, problems


REG_ENTRY = re.compile(r'\{\s*([GM])\s*,\s*(?:"([^"]*)"|([A-Za-z_]\w*))\s*,\s*"([A-Za-z0-9_]+)"\s*,\s*([A-Za-z_]\w*)\s*\}')
FUNC_DEF = re.compile(r"^(?:static\s+)?int\s+([A-Za-z_]\w*)\s*\(\s*Call\s*&")
CLASS_CONST = re.compile(r'constexpr\s+const\s+char\s*\*\s*([A-Za-z_]\w*)\s*=\s*"([^"]+)"')
MACRO_DEF = re.compile(r"#define\s+([A-Za-z_]\w*)\(K\)")


def registrations(lines):
    """Yield (name, function, classes) in source order. [None] is global, [] is an unresolved method."""
    text = "\n".join(lines)
    consts = dict(CLASS_CONST.findall(text))
    # Registration macros: the classes each one is instantiated with.
    macro_classes, macro_spans = {}, []
    for i, line in enumerate(lines):
        m = MACRO_DEF.search(line)
        if not m:
            continue
        end = i
        while end + 1 < len(lines) and lines[end].rstrip().endswith("\\"):
            end += 1
        macro_spans.append((i, end, m.group(1)))
        macro_classes[m.group(1)] = re.findall(re.escape(m.group(1)) + r'\("([^"]+)"\)', text)
    for i, line in enumerate(lines):
        for m in REG_ENTRY.finditer(line):
            kind, lit, const, name, fn = m.groups()
            if kind == "G":
                classes = [None]
            elif lit is not None:
                classes = [lit]
            elif const in consts:
                classes = [consts[const]]
            else:
                span = next((s for s in macro_spans if s[0] <= i <= s[1]), None)
                classes = macro_classes.get(span[2], []) if span else []
            yield name, fn, classes


def inferred_sites(sources, entries):
    """{binding key ("Name" / "Class.Name"): "file:line"} of the bindings whose implementing function, or the comment block
    right above it, carries an "[inferred]" marker (behaviour the port guessed, docs/MODS.md "Binding effect ledger": partial).
    Registration entries {G|M, class, name, fn}; a class given as a constant or as the K of a registration macro is
    resolved from the same file. An entry whose class is not resolved counts for the name's rows no explicit entry claims."""
    out, unresolved = {}, {}
    claimed = set()
    # Topic sources sharing a private binding header use one namespace. Other families may reuse a name.
    header = re.compile(r'^\s*#\s*include\s+"(bind_\w+_internal\.hpp)"')
    family = {}
    marks_by_family = {}
    for file, lines in sources.items():
        family[file] = next((match.group(1) for line in lines if (match := header.match(line))), file)
        # Function spans: definition line to the first column-0 "}" (or the same line for a one-line body), with the
        # comment lines directly above.
        marks = marks_by_family.setdefault(family[file], {})
        for i, line in enumerate(lines):
            m = FUNC_DEF.match(line)
            if not m:
                continue
            start = i
            while start > 0 and lines[start - 1].lstrip().startswith("//"):
                start -= 1
            end = i
            if line.count("{") == 0 or line.count("{") != line.count("}"):
                while end + 1 < len(lines) and lines[end].rstrip() != "}":
                    end += 1
            for j in range(start, end + 1):
                if "[inferred]" in lines[j]:
                    marks[m.group(1)] = f"{file}:{j + 1}"
                    break
    for file, rows in entries.items():
        marks = marks_by_family[family[file]]
        for name, fn, classes in rows:
            for cls in classes or [""]:
                if cls == "":
                    if fn in marks:
                        unresolved.setdefault(name, marks[fn])
                    continue
                key = name if cls is None else f"{cls}.{name}"
                claimed.add(key)
                if fn in marks:
                    out.setdefault(key, marks[fn])
    return out, unresolved, claimed


# ---- the bridge hooks each binding reads ----------------------------------------------------------------------
# The hook structs between the bindings and the sim (nullable std::function members): ObjectBridge, and the domain structs
# ScriptHooks aggregates (#825, script_hooks.hpp; their is-set tests take the ScriptHooks). A binding row names the hooks
# its implementing function, or a lua/src function it calls (BINDING_HOOK_DEPTH levels down), reads as `->hook` / `.hook`;
# hook names are unique across the structs. bridge_hooks.inc lists every hook with a "is it set" test, which the host test
# (alamo_sim_battle_story_tests) uses against the real story, AI and object-script bridges.
INCLUDE = ROOT / "engine" / "lua" / "include" / "alamo" / "lua"
HOOKS_OUT = ROOT / "engine" / "lua" / "src" / "bridge_hooks.inc"
HOOK_DOMAINS = ("ScriptWeaponHooks", "ScriptMovementHooks", "ScriptCombatHooks", "ScriptEnvironmentHooks", "ScriptBuildPadHooks",
                "ScriptStrikeHooks", "ScriptGalacticHooks")
HOOK_STRUCTS = (("ObjectBridge", "object_bridge.hpp", "class ObjectBridge {"),) + tuple(
    (d, "script_hooks.hpp", f"struct {d} {{") for d in HOOK_DOMAINS)
BINDING_HOOK_DEPTH = 1
FUNC_HEAD = re.compile(r"^(?:static\s+|inline\s+)?[A-Za-z_][\w:<>,\s\*&]*?\b([A-Za-z_]\w*)\s*\([^;]*$")


def _strip(text):
    text = re.sub(r"//[^\n]*", "", text)
    return re.sub(r'"(?:\\.|[^"\\])*"', '""', text)


def bridge_hooks():
    """[(struct, hook, optional)] in declaration order; raises on a name declared twice. A member whose comment block (the
    lines since the previous declaration, or its own line) says "hook-optional: <why>" has a retail-correct path without
    the hook (a speed-up, an AI-lane-only write, a fallback the binding's own effect states): binding rows leave it out. A
    name that is also a std::function member of another engine/lua header (FogScriptHooks.lane_write, ...) is ambiguous by
    name and is not attributed to a binding either."""
    out, seen = [], {}
    for struct, header, opener in HOOK_STRUCTS:
        text = repo_cache.read_text(INCLUDE / header, encoding="utf-8", errors="strict")
        i = text.index(opener) + len(opener)
        depth, j = 1, i
        while depth:
            depth += {"{": 1, "}": -1}.get(text[j], 0)
            j += 1
        raw = text[i:j - 1]
        body = re.sub(r"//[^\n]*", lambda m: " " * len(m.group(0)), raw)  # same offsets, comments blanked
        last = 0
        for m in re.finditer(r"std::function<", body):
            k, depth = m.end(), 1
            while depth:
                depth += {"<": 1, ">": -1}.get(body[k], 0)
                k += 1
            name = re.match(r"\s*([A-Za-z_]\w*)\s*;", body[k:])
            if not name:
                continue
            end = k + name.end()
            start = max(body.rfind(";", 0, m.start()), body.rfind("{", 0, m.start()), body.rfind("}", 0, m.start()), last)
            line_end = raw.find("\n", end)
            optional = "hook-optional:" in raw[start:line_end if line_end >= 0 else len(raw)]
            last = end
            if name.group(1) in seen:
                raise SystemExit(f"hook {name.group(1)} declared in {seen[name.group(1)]} and {struct}")
            seen[name.group(1)] = struct
            out.append((struct, name.group(1), optional))
    return out


def ambiguous_hook_names():
    """Hook names that are also std::function members declared outside the hook structs (any engine/lua header)."""
    counts = {}
    for path in sorted(INCLUDE.glob("*.hpp")):
        text = re.sub(r"//[^\n]*", "", repo_cache.read_text(path, encoding="utf-8", errors="strict"))
        for m in re.finditer(r"std::function<", text):
            k, depth = m.end(), 1
            while depth and k < len(text):
                depth += {"<": 1, ">": -1}.get(text[k], 0)
                k += 1
            name = re.match(r"\s*([A-Za-z_]\w*)\s*;", text[k:])
            if name:
                counts[name.group(1)] = counts.get(name.group(1), 0) + 1
    return {n for n, c in counts.items() if c > 1}


def lua_functions(sources):
    """{(file name, function name): body text} of the top-level functions in engine/lua/src (comments and strings blanked)."""
    funcs = {}
    for file, lines in sources.items():
        i = 0
        while i < len(lines):
            line = lines[i]
            m = FUNC_HEAD.match(line)
            if m and not line.startswith((" ", "\t", "}", "#", "/")) and m.group(1) not in ("if", "for", "while", "switch", "return"):
                j = i
                while j < len(lines) and "{" not in lines[j] and not lines[j].rstrip().endswith(";"):
                    j += 1
                if j < len(lines) and "{" in lines[j] and not lines[j].rstrip().endswith(";"):
                    end = j
                    if not (lines[j].count("{") == lines[j].count("}") and lines[j].rstrip().endswith("}")):
                        while end + 1 < len(lines) and lines[end].rstrip() != "}":
                            end += 1
                    key = (file, m.group(1))
                    funcs[key] = funcs.get(key, "") + _strip("\n".join(lines[i:end + 1]))
                    i = end + 1
                    continue
            i += 1
    return funcs


def binding_hook_reads(sources, entries):
    """{binding key ("Name" / "Class.Name"): sorted ["Struct.hook"]}: the hooks each registered binding reads."""
    ambiguous = ambiguous_hook_names()
    hooks = {h: s for s, h, optional in bridge_hooks() if not optional and h not in ambiguous}
    funcs = lua_functions(sources)
    access = re.compile(r"(?:->|\.)\s*([A-Za-z_]\w*)\b")
    called = re.compile(r"\b([A-Za-z_]\w*)\s*\(")
    files_of = {}
    for f, name in funcs:
        files_of.setdefault(name, []).append(f)

    def resolve(f, name):
        """A call from file `f`: that file's own definition (an anonymous-namespace helper), else every other file's."""
        if (f, name) in funcs:
            return [(f, name)]
        return [(g, name) for g in files_of.get(name, [])]

    direct, calls = {}, {}
    for (f, name), body in funcs.items():
        direct[(f, name)] = {m.group(1) for m in access.finditer(body) if m.group(1) in hooks}
        calls[(f, name)] = {k for m in called.finditer(body) if m.group(1) != name for k in resolve(f, m.group(1))}

    def reads(fn):
        seen, frontier, out = {fn}, [fn], set(direct.get(fn, ()))
        for _ in range(BINDING_HOOK_DEPTH):
            nxt = []
            for f in frontier:
                for g in sorted(calls.get(f, ())):
                    if g not in seen:
                        seen.add(g)
                        nxt.append(g)
                        out |= direct.get(g, set())
            frontier = nxt
        return out

    out = {}
    for file, rows in entries.items():
        for name, fn, classes in rows:
            hs = set()
            for k in resolve(file, fn):
                hs |= reads(k)
            if not hs:
                continue
            for cls in classes:
                key = name if cls is None else f"{cls}.{name}"
                out.setdefault(key, set()).update(f"{hooks[h]}.{h}" for h in hs)
    return {k: sorted(v) for k, v in out.items()}


# ---- argument counts and results ---------------------------------------------------------------------------------
# Each row carries the argument range the port accepts, the highest argument it reads, whether it returns a value, and
# retail's range from lua_api.json's arg_contract (docs/MODS.md "Audit": call shapes). Port side, from the implementing
# function and the Call& helpers it passes its Call to (ARGS_DEPTH levels, a literal argument bound to the helper's
# parameter): an `if (<count test>) <error>` rejects the counts the test holds for, where <error> is the guard's first
# statement and a script error / warning, `return 0` / `return false` or raise; only ||-parts that test nothing but the
# count are read. A data-driven check (a count from a table or a macro) is stated by an annotation
# "// binding-args: <Name or Class.Name> <min> <max or any>" in engine/lua/src, which wins.
ARGS_ANY = 255
ARGS_PROBE = 16  # counts tried; accepting the last one means "no upper bound"
RETURNS_UNKNOWN = 127  # BindingInfo::retail_returns when lua_api.json has no count (kRetailReturnsUnknown)
ARGS_DEPTH = 2
ARGS_NOTE = re.compile(r"binding-args:\s*([A-Za-z0-9_]+(?:\.[A-Za-z0-9_]+)?)\s+(\d+)\s+(\d+|any)\b")
CALL_FUNC = re.compile(r"(?m)^[ \t]*(?:static\s+|inline\s+)?[A-Za-z_][\w:<>]*[\s\*&]+(?:[\w:]+::)?([A-Za-z_]\w*)\s*\(([^()]*)\)\s*"
                       r"(?:const\s*)?(?:noexcept\s*)?\{")
ARG_ACCESSORS = r"(?:has|is_number|is_string|number|string|idx|userdata)"
ERROR_STATEMENT = re.compile(r"^(?:return\s+)?(?:[\w:]+(?:\.|->))?(?:script_error_stop|script_warning|raise)\s*\(|^return\s+(?:0|false)\s*;")


def _matching(text, i, open_ch, close_ch):
    """text[i] == open_ch -> index after its match."""
    depth = 0
    for j in range(i, len(text)):
        if text[j] == open_ch:
            depth += 1
        elif text[j] == close_ch:
            depth -= 1
            if depth == 0:
                return j + 1
    return len(text)


def _split_top(text, sep):
    parts, depth, start, i = [], 0, 0, 0
    while i < len(text):
        if text[i] in "([{":
            depth += 1
        elif text[i] in ")]}":
            depth -= 1
        elif depth == 0 and text.startswith(sep, i):
            parts.append(text[start:i].strip())
            i += len(sep)
            start = i
            continue
        i += 1
    parts.append(text[start:].strip())
    return parts


def call_functions(sources):
    """{name: [(file, parameter names, the Call& parameter, body)]} of the functions in engine/lua/src that take a Call&
    (comments and strings blanked)."""
    out = {}
    for file, lines in sources.items():
        text = _strip("\n".join(lines))
        for m in CALL_FUNC.finditer(text):
            params = [p.strip() for p in m.group(2).split(",") if p.strip()]
            call = next((re.search(r"\bCall\s*&\s*(\w*)", p) for p in params if re.search(r"\bCall\s*&", p)), None)
            if call is None or m.group(1) in ("if", "for", "while", "switch", "return"):
                continue
            names = [re.sub(r"\s*=.*$", "", p).split()[-1].lstrip("*&") for p in params]
            body = text[m.end() - 1:_matching(text, m.end() - 1, "{", "}")]
            # an unnamed Call& (`int bad_player(Call&, const char*) { return 0; }`): its body cannot use the call
            out.setdefault(m.group(1), []).append((file, names, call.group(1) or "unnamed_call_", body))
    return out


def count_shape(funcs, file, name, literals=None, depth=0, _cache=None):
    """(rejected counts, highest argument read or ARGS_ANY, returns a value: True / False) of Call& function `name`
    resolved from `file` (its own definition first, else the one shape all files' definitions agree on), with `literals`
    {parameter: integer} bound; None if not found."""
    cache_key = None
    if _cache is not None:
        lit_key = tuple(sorted(literals.items())) if literals else ()
        cache_key = (file, name, lit_key, depth)
        if cache_key in _cache:
            return _cache[cache_key]
    defs = funcs.get(name, [])
    d = next((x for x in defs if x[0] == file), defs[0] if len(defs) == 1 else None)
    if d is None:
        shapes = [count_shape(funcs, x[0], name, literals, depth, _cache) for x in defs]  # file-local copies (push_num)
        res = shapes[0] if shapes and all(s == shapes[0] for s in shapes) else None
        if cache_key is not None:
            _cache[cache_key] = res
        return res
    _, names, c, body = d
    for p, v in (literals or {}).items():
        body = re.sub(r"\b" + re.escape(p) + r"\b", str(v), body)
    cq = re.escape(c)
    checks = []  # the counts each guard rejects
    for m in re.finditer(r"\bif\s*\(", body):
        end = _matching(body, m.end() - 1, "(", ")")
        cond = body[m.end():end - 1]
        if c + ".nargs" not in cond.replace(" ", ""):
            continue
        guard = body[end:].lstrip()
        if guard.startswith("{"):
            guard = guard[1:].lstrip()
        if not ERROR_STATEMENT.search(guard):
            continue
        rejects = set()
        for part in _split_top(cond, "||"):
            expr = re.sub(cq + r"\s*\.\s*nargs", "N", part)
            if re.search(r"[A-Za-z_]", expr.replace("N", "")) or "?" in expr:
                continue
            expr = expr.replace("&&", " and ").replace("||", " or ").replace("!", " not ").replace(" not =", "!=")
            try:
                rejects |= {n for n in range(ARGS_PROBE) if eval(expr, {"__builtins__": {}}, {"N": n})}
            except SyntaxError:
                continue
        if rejects:
            checks.append(rejects)
    read = 0
    for m in re.finditer(cq + r"\s*\.\s*" + ARG_ACCESSORS + r"\s*\(\s*([^,)]+)", body):
        read = max(read, int(m.group(1))) if m.group(1).strip().isdigit() else ARGS_ANY
    if re.search(r"<=?\s*" + cq + r"\s*\.\s*nargs", body):  # a loop over the arguments
        read = ARGS_ANY
    for m in re.finditer(r"\b(\w+)\s*\(\s*" + cq + r"\s*,\s*([^,()]+?)\s*[,)]", body):  # helper(c, <argument index>, ...)
        if m.group(2).isdigit() and not m.group(1).startswith("push_"):  # push_num(c, 1) pushes a value
            read = max(read, int(m.group(2)))
    helpers = {}  # call text start -> the helper's shape (None: not followed)
    for m in re.finditer(r"(?:[\w:]+::)?(\w+)\s*\(\s*" + cq + r"\s*[,)]", body):
        if m.group(1) == name or m.group(1) not in funcs:
            continue
        sub = None
        if depth < ARGS_DEPTH:
            args = body[m.end(1):_matching(body, m.end(1), "(", ")")]
            sub = count_shape(funcs, file, m.group(1), _literals(funcs, file, m.group(1), args), depth + 1, _cache)
        helpers[m.start()] = sub
        if sub is None:
            read = ARGS_ANY
            continue
        if sub[0]:
            checks.append(sub[0])
        read = max(read, sub[1])
    returns = False
    for m in re.finditer(r"\breturn\b\s*([^;]*);", body):
        x = m.group(1).strip()
        if x in ("0", "false", "true") or re.match(r"(?:[\w:]+(?:\.|->))?(?:script_error_stop|script_warning)\s*\(", x):
            continue
        sub = helpers.get(m.start(1), "unknown")  # `return helper(c, ...)`: the helper's answer
        if sub not in ("unknown", None) and not sub[2]:
            continue
        returns = True
    rejected = set().union(*checks)
    if len(rejected) == ARGS_PROBE:  # the guards sit on exclusive branches (one per mode): any branch's count is accepted
        rejected = set(range(ARGS_PROBE)) - set().union(*(set(range(ARGS_PROBE)) - r for r in checks))
    res = (rejected, read, returns)
    if cache_key is not None:
        _cache[cache_key] = res
    return res


def _literals(funcs, file, name, args):
    """{parameter: integer} for the integer literals of call arguments `args` ("(c, 2, x)") to helper `name`."""
    defs = funcs.get(name, [])
    d = next((x for x in defs if x[0] == file), defs[0] if len(defs) == 1 else None)
    if d is None:
        return {}
    values = _split_top(args.strip()[1:-1], ",")
    return {p: int(v) for p, v in zip(d[1], values) if re.fullmatch(r"-?\d+", v)}


def args_range(rejected):
    """(min, max) of the counts not rejected; max ARGS_ANY when the last probed count is accepted."""
    accepted = [n for n in range(ARGS_PROBE) if n not in rejected]
    if not accepted:
        return 0, 0
    return accepted[0], ARGS_ANY if accepted[-1] == ARGS_PROBE - 1 else accepted[-1]


def retail_args(contract):
    """(min, max) from retail's argument-count messages (arg_contract), or None when no message states a count. Several
    messages widen the range (another mode's or another class's check)."""
    lo, hi = None, None
    for s in contract or []:
        t = s.lower()
        if not re.search(r"param|needed", t):
            continue
        r = None
        if m := re.search(r"(?:at least|needed)\s+(\d+)", t):
            r = int(m.group(1)), ARGS_ANY
        elif m := re.search(r"%d should be (\d+)", t):
            r = int(m.group(1)), int(m.group(1))
        elif m := re.search(r"\bexp\w*ted (\d+)(?: or (\d+))?(?: \w+)?(?: parameters|,| got|\.|$)", t):
            if "parameter " + m.group(1) in t[m.start():m.end() + 12]:
                continue  # "Expected float parameter 1": a type message
            r = int(m.group(1)), int(m.group(2) or m.group(1))
        if r:
            lo = r[0] if lo is None else min(lo, r[0])
            hi = r[1] if hi is None else max(hi, r[1])
    return None if lo is None else (lo, hi)


def api_key(entry):
    """A lua_api.json entry's binding key: "Name" or "Class.Name"."""
    return entry["name"] if entry["kind"] == "global" else f'{entry["owner"]}.{entry["name"]}'


def retail_entry_args(entry):
    """Retail's range of a lua_api.json entry: its `arg_count` {min, max (null: no bound), check} where the count test was
    read in the decompile (a message can be stale: "Expected 8 parameters" over a test `count < 8`), else retail_args of
    its messages."""
    if "arg_count" in entry:
        a = entry["arg_count"]
        return a["min"], ARGS_ANY if a["max"] is None else a["max"]
    return retail_args(entry.get("arg_contract"))


def literal_types(messages):
    """Unambiguous parameter positions only. Skip alternatives and conflicting diagnostics."""
    types = {}

    def add(position, kind):
        types.setdefault(int(position), set()).add({"bool": "boolean", "float": "number"}.get(kind, kind))

    kind = r"(string|bool(?:ean)?|float|number|table)\b"
    for message in messages:
        s = message.lower()
        if " or " in s:
            continue
        for i, t in re.findall(r"\bparameter (\d+)(?:[.,;] (?:expected|should be)| (?:must be|is not)) "
                               r"(?:an? )?(?:valid |positive |lua |text id )?" + kind, s):
            add(i, t)
        for t, i in re.findall(r"\b" + kind + r" (?:for )?param(?:eter)? (\d+)\b", s):
            add(i, t)
        if "expected two string parameters" in s:
            add(1, "string")
            add(2, "string")
        if "expected 3 float parameters" in s:
            for i in range(1, 4):
                add(i, "number")
    return [(i, next(iter(t))) for i, t in sorted(types.items()) if len(t) == 1]


def render_types():
    api = json.loads(repo_cache.read_text(SRC, encoding="utf-8", errors="strict"))["api"]
    lines = ["// GENERATED by engine/lua/tools/gen_bindings.py from lua_api.json. Binding, position (1-based), literal type."]
    for entry in sorted(api, key=api_key):
        for i, kind in literal_types(entry.get("arg_contract") or []):
            lines.append(f"{{{c_str(api_key(entry))}, {i}, {c_str(kind)}}},")
    return "\n".join(lines) + "\n"


def args_notes(sources=None):
    if sources is None:
        sources = _lua_sources()
    out, problems = {}, []
    for name, lines in sources.items():
        for ln, line in enumerate(lines, 1):
            if "binding-args:" not in line:
                continue
            m = ARGS_NOTE.search(line)
            if not m:
                problems.append(f"{name}:{ln}: malformed binding-args annotation")
                continue
            out[m.group(1)] = (int(m.group(2)), ARGS_ANY if m.group(3) == "any" else int(m.group(3)), f"{name}:{ln}")
    return out, problems


def binding_shapes(sources, entries):
    """{binding key: (min, max, highest argument read, returns a value)} of the registered bindings the code resolves."""
    funcs = call_functions(sources)
    cache = {}
    out = {}
    for file, rows in entries.items():
        for name, fn, classes in rows:
            shape = count_shape(funcs, file, fn, _cache=cache)
            if shape is None:
                continue
            lo, hi = args_range(shape[0])
            for cls in classes:
                out[name if cls is None else f"{cls}.{name}"] = (lo, hi, shape[1], shape[2])
    return out


def render_hooks():
    lines = ["// GENERATED by engine/lua/tools/gen_bindings.py from the hook structs (object_bridge.hpp, script_hooks.hpp) - do",
             "// not edit. Row: struct, hook, is-set test (the argument points at an ObjectBridge, else at a ScriptHooks)."]
    for struct, hook, _ in bridge_hooks():
        owner = struct if struct == "ObjectBridge" else "ScriptHooks"
        lines.append(f"{{{c_str(struct)}, {c_str(hook)}, [](const void* p) {{ return static_cast<bool>(static_cast<const {owner}*>(p)->{hook}); }}}},")
    return "\n".join(lines) + "\n"


def render():
    """(binding_table.inc text, annotation problems), computed from lua_api.json and the code."""
    api = json.loads(repo_cache.read_text(SRC, encoding="utf-8", errors="strict"))["api"]
    rows, n_globals, n_methods = table_rows(api)
    ops = presentation_ops()
    consumers = op_consumers(ops)
    sources = _lua_sources()
    notes, problems = annotations(sources)
    entries = {file: list(registrations(lines)) for file, lines in sources.items()}
    inferred, inferred_by_name, claimed = inferred_sites(sources, entries)
    hook_reads = binding_hook_reads(sources, entries)
    shapes = binding_shapes(sources, entries)
    arg_notes, arg_problems = args_notes(sources)
    problems += arg_problems
    retail = {api_key(e): retail_entry_args(e) for e in api}
    retail_returns = {}  # key -> retail's return count, None = unknown (gen_retail_returns.py)
    for e in api:
        if "returns" not in e or (e["returns"] is None and not e.get("returns_note")):
            problems.append(f"docs/re/lua_api.json: {api_key(e)} has no retail return count or reason (run "
                            "engine/lua/tools/gen_retail_returns.py)")
        elif e["returns"] is not None and not 0 <= e["returns"] < RETURNS_UNKNOWN:
            problems.append(f"docs/re/lua_api.json: {api_key(e)} returns {e['returns']}, outside 0..{RETURNS_UNKNOWN - 1}")
        retail_returns[api_key(e)] = e.get("returns")
    keys = set()
    lines = [
        "// GENERATED by engine/lua/tools/gen_bindings.py from docs/re/lua_api.json and the engine source - do not edit.",
        f"// {n_globals} globals + {n_methods} methods. Row: kind, port {{min, max}} arguments, highest argument read, returns a",
        "// value, its code traced, retail {min, max}, has a retail count (255 = any), retail's return count (127 = unknown),",
        "// class, name, RE call sites, effect, consumer, hooks read.",
    ]
    for kind, cls, name, calls in rows:
        key = name if kind == "Global" else f"{cls}.{name}"
        keys.add(key)
        effect, consumer = "full", ""
        op = ops.get(key)
        if op is not None:
            effect = "recorded"
            files = consumers.get(op, [])
            consumer = files[0] if files else ""
        else:
            site = inferred.get(key)
            if site is None and kind == "Method" and key not in claimed:
                site = inferred_by_name.get(name)
            if site is not None:
                effect, consumer = "partial", "[inferred] " + site
        note = notes.get(key)
        if note is not None:
            effect = note[0]
            if effect == "recorded":
                if not consumer:
                    consumer = "invisible: " + note[1]
            else:
                consumer = note[1]
        hooks = " ".join(hook_reads.get(key, []))
        traced = key in shapes
        lo, hi, read, returns = shapes.get(key, (0, ARGS_ANY, ARGS_ANY, True))
        if key in arg_notes:
            lo, hi = arg_notes[key][:2]
        r = retail.get(key)
        lines.append(f"{{BindingKind::{kind}, {{{lo}, {hi}}}, {read}, {str(returns).lower()}, {str(traced).lower()}, "
                     f"{{{r[0] if r else 0}, {r[1] if r else ARGS_ANY}}}, {str(r is not None).lower()}, "
                     f"{RETURNS_UNKNOWN if retail_returns.get(key) is None else retail_returns[key]}, "
                     f"{c_str(cls)}, {c_str(name)}, {calls}, BindingEffect::{EFFECTS[effect]}, {c_str(consumer)}, {c_str(hooks)}}},")
    for key, (_, _, where) in sorted(notes.items()):
        if key not in keys:
            problems.append(f"{where}: binding-effect names {key}, which is not in the binding table")
    for key, (_, _, where) in sorted(arg_notes.items()):
        if key not in keys:
            problems.append(f"{where}: binding-args names {key}, which is not in the binding table")
    return "\n".join(lines) + "\n", problems


def main() -> int:
    text, problems = render()
    for p in problems:
        print("annotation:", p)
    if problems:
        return 1
    OUT.write_text(text, encoding="utf-8", newline="\n")
    HOOKS_OUT.write_text(render_hooks(), encoding="utf-8", newline="\n")
    TYPES_OUT.write_text(render_types(), encoding="utf-8", newline="\n")
    print(f"wrote {OUT}, {HOOKS_OUT} and {TYPES_OUT}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
