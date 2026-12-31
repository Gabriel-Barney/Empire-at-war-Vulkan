#!/usr/bin/env python3
"""Retail return counts of the Lua bindings (docs/MODS.md "Binding effect ledger"; #1861).

A retail binding (the call operator of a LuaUserVar subclass, or a wrapper's member function) answers Lua with a result
table: FUN_14024a250 makes one, each push (the vector append whose slow path is FUN_140144900(table + 0x10, ...)) adds a
value, and the function returns the table, or 0 for no values. This reads each `impl_rva` of docs/re/lua_api.json in the
Ghidra export's decompile (`decompiled.c`: a `/* Address: 14<rva> */` header per function) and writes the entry's
`returns`: how many values its fullest path pushes, or null with `returns_note` saying why it is not known.

  a return of 0 (or a function with none)            no values on that path
  return V, V = FUN_14024a250()                      the pushes into V after the call that made it (the most of any
                                                     call that made V: branches that each make a table count once)
  return V, V = FUN_x(...), or return FUN_x(...)     FUN_x's count, followed to depth MAX_DEPTH (a result helper such
                                                     as FUN_140256d40, which wraps one value)
  a function Ghidra types void                       a tail call: the last call before each return decides
  anything else (a member read, a parameter, ...)    unknown, with the expression in returns_note

The fullest path counts: a binding that answers nil on its error paths and a value otherwise returns 1. The count is
what a Lua caller receives; the audit's call shapes compare it with whether the port's binding returns a value
(BindingInfo::returns). An entry without impl_rva, or whose function the decompile lacks, is unknown.

    python -I engine/lua/tools/gen_retail_returns.py --export DIR     write the counts into docs/re/lua_api.json
    python -I engine/lua/tools/gen_retail_returns.py --selftest
DIR is the export folder (corruption__StarWarsG.exe__07daeeaec9d1); default ALAMO_RE_EXPORT. Without it the tool says
so and exits 77 (skip). Rerun engine/lua/tools/gen_bindings.py afterwards: the binding table carries the counts.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
API = os.path.join(ROOT, "docs", "re", "lua_api.json")
IMAGE_BASE = 0x140000000
NEW_TABLE = "14024a250"   # LuaTable constructor: the result table
PUSH = "140144900"        # the result vector's slow-path append (table + 0x10)
MAX_DEPTH = 3             # limit: guard callee levels followed for a returned call's value

HEADER = re.compile(r"^/\* Address: (14[0-9a-f]{7}) \*/", re.M)
COMMENT = re.compile(r"/\*.*?\*/", re.S)
RETURN = re.compile(r"\breturn\b\s*([^;]*);")
ZERO = re.compile(r"^(?:\([^()]*\)\s*)?(?:0|0x0|false|'\\0')$")
CALL = re.compile(r"^(?:\([^()]*\)\s*)?FUN_(14[0-9a-f]{7})\(")
NAME = re.compile(r"^(?:\([^()]*\)\s*)?([A-Za-z_]\w*)$")
TAIL = re.compile(r"^\s*FUN_(14[0-9a-f]{7})\([^;]*\);\s*(?:return;|\}\s*\Z)", re.M)


def whole_call(expr: str) -> re.Match | None:
    """The CALL match of an expression that is one call and nothing after it (`FUN_x(a) == 0` is not)."""
    m = CALL.match(expr)
    if not m:
        return None
    depth = 0
    for i in range(m.end() - 1, len(expr)):
        depth += {"(": 1, ")": -1}.get(expr[i], 0)
        if depth == 0:
            return m if not expr[i + 1:].strip() else None
    return None


def split_functions(text: str) -> dict[str, str]:
    """Function address (lower-case hex, as the headers write it) -> its decompiled text, comments removed."""
    heads = list(HEADER.finditer(text))
    return {m[1]: COMMENT.sub("", text[m.end():n.start() if n else len(text)])
            for m, n in zip(heads, heads[1:] + [None])}


class Counter:
    def __init__(self, functions: dict[str, str]):
        self.functions = functions

    def count(self, address: str, depth: int = 0) -> tuple[int | None, str]:
        """(values the fullest path returns, or None; why not known)."""
        body = self.functions.get(address)
        if body is None:
            return None, f"no function 0x{int(address, 16) - IMAGE_BASE:x} in the decompile"
        if re.search(r"^void\s+(?!\*)", body.split("{", 1)[0], re.M):  # not `void *`, a pointer
            most = 0
            for callee in TAIL.findall(body, body.index("{")):
                n, why = self.callee(callee, depth)
                if n is None:
                    return None, why
                most = max(most, n)
            return most, ""
        most = 0
        for expr in (e.strip() for e in RETURN.findall(body)):
            if not expr or ZERO.match(expr):
                continue
            call, name = whole_call(expr), NAME.match(expr)
            if call:
                n, why = self.callee(call[1], depth)
            elif name:
                n, why = self.variable(body, name[1], depth)
            else:
                return None, f"returns {' '.join(expr.split())[:60]}"
            if n is None:
                return None, why
            most = max(most, n)
        return most, ""

    def variable(self, body: str, var: str, depth: int) -> tuple[int | None, str]:
        """A returned variable: the most of the whole calls assigned to it (Ghidra reuses a variable for other values
        too, a member read or a copy, on paths that end elsewhere: those are not followed)."""
        v = re.escape(var)
        sources = {c[1] for c in (whole_call(e.strip()) for e in re.findall(rf"(?<![\w.>*])\b{v} = ([^;]*);", body)) if c}
        if not sources:
            if re.search(rf"\b{v} = ", body) and not re.search(rf"\b{v} = (?!(?:\([^()]*\))?(?:0|0x0);)", body):
                return 0, ""  # only ever set to 0
            return None, f"returns {var}, not a call's result"
        most = 0
        for src in sorted(sources):
            if src == NEW_TABLE:
                starts = [m.start() for m in re.finditer(rf"\b{v} = (?:\([^()]*\))?FUN_{NEW_TABLE}\(", body)] + [len(body)]
                push = re.compile(rf"FUN_{PUSH}\(\s*(?:\([^()]*\)\s*)?{v}\s*\+")
                n = max(len(push.findall(body, a, b)) for a, b in zip(starts, starts[1:]))
                if not n:
                    return None, f"a result table {var} with no push seen"
            else:
                n, why = self.callee(src, depth)
                if n is None:
                    return None, why
            most = max(most, n)
        return most, ""

    def callee(self, address: str, depth: int) -> tuple[int | None, str]:
        if address == NEW_TABLE:
            return None, "returns a result table it does not fill"
        if depth >= MAX_DEPTH:
            return None, f"returns FUN_{address}'s value (deeper than {MAX_DEPTH} calls)"
        return self.count(address, depth + 1)


def annotate(api: list[dict], counter: Counter) -> dict:
    """Set each entry's return count and explain unknown counts or results supplied by overrides."""
    tally: dict = {}
    for e in api:
        e.pop("returns_note", None)
        if not e.get("impl_rva"):
            n, why = None, "no implementing function recovered" + (f" ({e['impl_note']})" if e.get("impl_note") else "")
        else:
            n, why = counter.count(f"{IMAGE_BASE + int(e['impl_rva'], 16):x}")
            # Withdraw_Units (#1881): both overrides reuse lVar4 for the player lookup before replacing
            # it with the result table. The counter follows both assignments and cannot separate them.
            if e["impl_rva"] == "0x5fdd50" and e.get("overrides") == {
                "LandTaskForceClass": "0x6ec2b0", "SpaceTaskForceClass": "0x6e77e0"
            }:
                n = 1
                e["returns_note"] = ("Base 0x5fdd50 returns nothing. Land 0x6ec2b0 and space 0x6e77e0 each "
                                     "push one boolean, true on a retreat request and false on refusal.")
        e["returns"] = n
        if n is None:
            e["returns_note"] = why
        tally[n] = tally.get(n, 0) + 1
    return tally


def write_api(doc: dict, path: str) -> None:
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(json.dumps(doc, indent=1, ensure_ascii=False))  # the file's own format: indent 1, no final newline


def generate(export: str, path: str = API) -> int:
    with open(os.path.join(export, "decompiled.c"), encoding="latin-1") as f:
        counter = Counter(split_functions(f.read()))
    with open(path, encoding="utf-8") as f:
        doc = json.load(f)
    tally = annotate(doc["api"], counter)
    write_api(doc, path)
    print("gen_retail_returns: " + ", ".join(f"{k if k is not None else 'unknown'}: {v}"
                                             for k, v in sorted(tally.items(), key=lambda kv: (kv[0] is None, kv[0] or 0)))
          + f" -> {path}")
    return 0


SELFTEST_C = """
/* Address: 140001000 */
/* Function: FUN_140001000 */
longlong * FUN_140001000(longlong param_1)
{
  if (param_1 == 0) {
    return (longlong *)0x0;
  }
  plVar2 = (longlong *)FUN_14024a250();
  if (puVar4 == (undefined8 *)plVar2[4]) {
    FUN_140144900(plVar2 + 2,puVar4,&local);
  }
  FUN_140144900(plVar2 + 2,puVar4,&local);
  FUN_140144900(plVar2 + 2,puVar4,&local);
  return plVar2;
}
/* Address: 140002000 */
/* Function: FUN_140002000 */
longlong FUN_140002000(undefined8 param_1,longlong *param_2)
{
  if (param_2 == (longlong *)0x0) {
    return 0;
  }
  lVar2 = FUN_14024a250();
  if (puVar1 == *(undefined8 **)(lVar2 + 0x20)) {
    FUN_140144900(lVar2 + 0x10,puVar1,&local_res10);
  }
  return lVar2;
}
/* Address: 140003000 */
/* Function: FUN_140003000 */
undefined8 FUN_140003000(longlong param_1)
{
  if (bad) {
    FUN_140248190(param_2,"Expected 1 parameters, got %d");   /* return value */
    return 0;
  }
  plVar3 = (longlong *)FUN_140002000(param_1,puVar5);
  return plVar3;
}
/* Address: 140004000 */
/* Function: FUN_140004000 */
void FUN_140004000(undefined8 param_1)
{
  if (iVar1 != 0) {
    FUN_140001000(param_1);
    return;
  }
  FUN_140005000();
  return;
}
/* Address: 140005000 */
/* Function: FUN_140005000 */
undefined8 FUN_140005000(void)
{
  FUN_140248190(param_2,"only in a tactical game");
  return 0;
}
/* Address: 140006000 */
/* Function: FUN_140006000 */
undefined8 FUN_140006000(longlong param_1)
{
  return *(undefined8 *)(param_1 + 0x60);
}
/* Address: 140007000 */
/* Function: FUN_140007000 */
longlong * FUN_140007000(longlong param_1)
{
  if (a) {
    plVar3 = (longlong *)FUN_14024a250();
    FUN_140144900(plVar3 + 2,puVar5,&local_res8);
    return plVar3;
  }
  plVar3 = (longlong *)FUN_14024a250();
  FUN_140144900(plVar3 + 2,puVar5,&local_res8);
  return plVar3;
}
/* Address: 140008000 */
/* Function: FUN_140008000 */
void * FUN_140008000(longlong param_1)
{
  if (a) {
    return FUN_140001000(param_1) == 0;
  }
  pvVar1 = *(void **)(param_1 + 8);
  return pvVar1;
}
"""


def selftest() -> int:
    c = Counter(split_functions(SELFTEST_C))
    # three pushes into one table (Get_XYZ's shape); one value, or nil on the error path (FUN_140256d40's shape)
    assert c.count("140001000") == (3, ""), c.count("140001000")
    assert c.count("140002000") == (1, ""), c.count("140002000")
    assert c.count("140003000") == (1, ""), c.count("140003000")  # a helper's value; the comment's "return" is not code
    assert c.count("140004000") == (3, ""), c.count("140004000")  # void: the tail calls decide
    assert c.count("140005000") == (0, "")
    assert c.count("140006000") == (None, "returns *(undefined8 *)(param_1 + 0x60)"), c.count("140006000")
    assert c.count("140007000") == (1, ""), c.count("140007000")  # a table made on each branch counts once
    # `void *` returns a pointer (not a void tail-calling function), and a compared call's value is not the call's
    assert c.count("140008000") == (None, "returns FUN_140001000(param_1) == 0"), c.count("140008000")
    assert c.count("140009000")[0] is None and "no function 0x9000" in c.count("140009000")[1]
    api = [{"name": "A", "impl_rva": "0x1000"}, {"name": "B", "impl_rva": None, "impl_note": "no call slot"}]
    assert annotate(api, c) == {3: 1, None: 1}
    assert api[0]["returns"] == 3 and "returns_note" not in api[0]
    assert api[1]["returns"] is None and api[1]["returns_note"] == "no implementing function recovered (no call slot)"
    # Withdraw_Units: a base method returns nothing, but the tactical overrides return a boolean.
    virtual = [{"impl_rva": "0x5fdd50", "overrides": {"SpaceTaskForceClass": "0x6e77e0", "LandTaskForceClass": "0x6ec2b0"}}]
    assert annotate(virtual, c) == {1: 1} and "boolean" in virtual[0]["returns_note"]
    print("gen_retail_returns selftest: OK")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--export", default=os.environ.get("ALAMO_RE_EXPORT", ""), help="the Ghidra export folder")
    ap.add_argument("--api", default=API)
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    if not a.export or not os.path.isfile(os.path.join(a.export, "decompiled.c")):
        print("SKIP gen_retail_returns: no Ghidra export (--export DIR or ALAMO_RE_EXPORT naming a folder with "
              "decompiled.c); docs/re/lua_api.json is unchanged")
        return 77
    return generate(a.export, a.api)


if __name__ == "__main__":
    sys.exit(main())
