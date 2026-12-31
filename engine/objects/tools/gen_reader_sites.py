#!/usr/bin/env python3
"""Retail reader sites of the XML descriptor fields (docs/MODS.md "Audit", family reader_sites; #1669).

For each row of retail's descriptor tables (engine/objects/src/field_schema_table.inc: tag, type code, member offset,
segment owner) this lists the functions of the retail FoC binary that read the field, from the Ghidra export's
disassembly (`disassembly.asm`: a `; ==== FUN_<addr> @ <addr>` header per function, one instruction a line). The export
holds no type information. Match a member at [REG + offset] only with a compatible operand width and register class.
Stack and frame offsets are excluded. The GameConstants singleton uses resolved global addresses instead.
An offset below 0x100 or shared across owners needs corroboration through the same register to be attributable.

For an attributable row, each instruction with the operand is a read (the operand is a source, or the target of CMP /
TEST / COMISS ...), a write (the target of a MOV / CVT / STOS family store), a read-modify-write (the target of any
other instruction), or an address (LEA). Functions that touch BULK or more distinct descriptor offsets are the parser,
constructor, copy and destructor of a class and are left out, and so is a function touching BULK_SHARE or more of the
attributable offsets of a class too small to reach BULK. An indirect CALL / JMP through a displacement is a vtable slot
and never counts. Two more kinds of function are left out and listed at the table's end (`# excluded <rva> <reason>`,
those that would otherwise read an attributable row), so the exclusions can be reviewed:

  wide  it touches WIDE_OFFSETS or more attributable offsets that belong to WIDE_OWNERS or more owners: one function
        acting on one class touches that class's fields, so offsets of several classes at that breadth are
        displacements of some larger unrelated structure that happen to match (UI, dump and tooltip functions)
  ui    the port's sources cite its RVA as UI code: in more UI source files (engine/ui, engine/apps/game/app, and the
        game's HUD, panel, presentation, tooltip and menu files) than other engine source files (tests not counted)

A reading function's confidence:

  H  a direct global, or the same register in this function touches another offset >= 0x400 unique to this owner
     and no other owner has as much evidence
  M  no such evidence, but the offset is >= 0x1000
  L  neither: an unrelated structure with the same displacement is as likely (listed, never counted as a reader)

`readers` counts the H functions only: the functions that act on the field. `absence` says whether "no reader" means
something for the row: "ok" when the field is a scalar (bool, int, float: read in place, not through a helper given its address) and its owner shows a
reader for at least half its attributable rows (the scan misses helpers and indirect access), else "unknown". The table is generated on a machine that has the export and committed: the
audit reads only the table. A difference from a docs/re answer (a retail-unused tag with H readers, ...) is a lead for
an RE check, not a verdict.

    python -I engine/objects/tools/gen_reader_sites.py --export DIR      write docs/re/field_reader_sites.tsv
    python -I engine/objects/tools/gen_reader_sites.py --check       the committed table has every descriptor row
                                                                     (tag, offset, owner) and no other: exit 1 when stale
    python -I engine/objects/tools/gen_reader_sites.py --selftest
DIR is the export folder (corruption__StarWarsG.exe__07daeeaec9d1); default ALAMO_RE_EXPORT. Without it the tool says
so and exits 77 (skip).
"""
from __future__ import annotations

import argparse
import collections
import itertools
import os
import re
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
SCHEMA_INC = os.path.join(ROOT, "engine", "objects", "src", "field_schema_table.inc")
OUT = os.path.join(ROOT, "docs", "re", "field_reader_sites.tsv")
IMAGE_BASE = 0x140000000
BULK = 100           # limit: guard distinct descriptor offsets that make a function a parser / constructor / copy
BULK_MIN = 6         # limit: guard attributable rows a smaller class needs for the share rule below
BULK_SHARE = 0.6     # limit: guard share of a smaller class's attributable offsets that makes a function its bulk one
MIN_OFFSET = 0x100   # limit: guard smaller displacements need evidence
CO_OFFSET = 0x400    # limit: guard an offset this large and unique to one owner is evidence of that class
M_OFFSET = 0x1000    # limit: guard an attributable offset this large is a medium-confidence reader on its own
LISTED = 12          # limit: guard reader RVAs listed per row (the counts are complete)
WIDE_OFFSETS = 6     # limit: guard attributable offsets, of WIDE_OWNERS or more owners, that make a function wide
WIDE_OWNERS = 2      # limit: guard owners among a function's attributable offsets for the wide rule
OBSERVED = 0.5       # limit: guard share of an owner's attributable rows with a reader that makes its absences count
SCALARS = ("bool", "int", "float")

ROW = re.compile(r'\{"([^"]*)", (0x[0-9a-fA-F]+), (0x[0-9a-fA-F]+), "([^"]*)", (\d+), "([^"]*)"')
CONSTANTS = 0x140b15800  # docs/re/XML_READER_SITES.md
OPERAND = re.compile(r"(?:(\w+) ptr )?\[(?:([A-Z0-9]+) \+ )?0x([0-9a-f]+)\]")
STORES = ("MOV", "CVT", "STOS")
UI_DIRS = ("engine/ui/", "engine/apps/game/app/")
UI_NAME = re.compile(r"hud|panel|present|overlay|tooltip|encyclopedia|radar|info_state|game_info|summary|picker|menu")
CITED = re.compile(r"\b0x([0-9a-f]{5,6})\b")
COMPARES = {"CMP", "TEST", "COMISS", "COMISD", "UCOMISS", "UCOMISD", "BT", "PUSH"}


def schema_rows(path: str = SCHEMA_INC) -> list[tuple[str, int, int, str, str]]:
    """(tag, code, offset, owner, sample value kind) per descriptor row."""
    rows = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            m = ROW.match(line)
            if m:
                rows.append((m[1], int(m[2], 16), int(m[3], 16), m[4], m[6]))
    return rows


def access_kind(mnemonic: str, operands: str) -> str | None:
    if mnemonic == "LEA":
        return "addr"
    if mnemonic.startswith(("CALL", "JMP")):
        return None  # an indirect call through a vtable slot: the displacement is a slot, not a field
    if "[" not in operands.split(",", 1)[0]:
        return "read"
    if mnemonic.startswith(STORES) or mnemonic.startswith("SET"):
        return "write"
    return "read" if mnemonic in COMPARES else "rmw"


def compatible(code, width, scalar):
    # Descriptor codes, not sample spellings: a float field often has an integer XML default.
    if scalar and code in (0, 2, 3, 4, 5, 6, 0x17, 0x1f):
        return False
    expected = {0: "byte", 5: "dword", 6: "dword", 8: "dword", 0x17: "qword", 0x1f: "qword"}
    return not width or width == expected.get(code, width)


def scan(asm_lines, rows):
    """Index typed accesses by offset and keep independent evidence for each function and base register."""
    codes = collections.defaultdict(set)
    for _, code, offset, owner, _ in rows:
        codes[offset, owner == "GameConstants"].add(code)
    hits = collections.defaultdict(set)
    touched = collections.defaultdict(set)
    function = None
    pending = None
    for line in itertools.chain(asm_lines, ("",)):  # flush a final pending load
        if pending:
            offset, dest, reg, load = pending
            pending = None
            if f" + 0x{offset:x}]," in line and line.rstrip().endswith("," + dest):
                store = OPERAND.search(line)
                if store and store[2] != reg and line.split(None, 3)[2].startswith("MOV"):
                    continue  # adjacent load/store of the same member between objects: a copy, not a consumer
            for code in load:
                hits[offset, code].add((function, reg, "read"))
                touched[function, reg].add(offset)
        if line.startswith("; ===="):
            function = line.split()[-1]
        if function is None or ("+ 0x" not in line and "[0x" not in line):
            continue
        m = OPERAND.search(line)
        if not m or m[2] in ("RSP", "RBP"):
            continue
        width, reg = m[1], m[2]
        offset = int(m[3], 16) - (0 if reg else CONSTANTS)
        candidates = codes.get((offset, reg is None))
        if not candidates:
            continue
        _, _, mnemonic, operands = line.split(None, 3)
        kind = access_kind(mnemonic, operands)
        if not kind:
            continue
        scalar = "XMM" in operands and mnemonic.endswith(("SS", "SD"))
        matches = [code for code in candidates if kind == "addr" or compatible(code, width, scalar)]
        if reg and kind == "read" and mnemonic.startswith("MOV"):
            pending = offset, operands.split(",")[0], reg, matches
            continue
        for code in matches:
            hits[offset, code].add((function, reg, kind))
            touched[function, reg].add(offset)
    return hits, touched


def function_offsets(touched):
    merged = collections.defaultdict(set)
    for (function, _), offsets in touched.items():
        merged[function].update(offsets)
    return merged


def rva(function: str) -> str:
    return f"0x{int(function, 16) - IMAGE_BASE:x}"


def owner_evidence(offsets: set[int], offset: int, owner: str, unique: dict[int, str]) -> bool:
    """True when the register touches another large offset only `owner` has, and `owner` has the most such offsets."""
    per_owner = collections.Counter(unique[o] for o in offsets if o >= CO_OFFSET and o in unique and o != offset)
    return per_owner[owner] > max((n for k, n in per_owner.items() if k != owner), default=0)


def unique_owners(rows) -> dict[int, str]:
    """Offset -> owner, for the offsets only one owner has."""
    owners = collections.defaultdict(set)
    for _, _, offset, owner, _ in rows:
        owners[offset].add(owner)
    return {o: next(iter(w)) for o, w in owners.items() if len(w) == 1}


def ui_functions(root: str = ROOT) -> dict[str, str]:
    """Function address (as the disassembly's headers write it) -> a UI source file citing it: the RVAs cited in more UI
    source files than other engine source files."""
    ui, other, first = collections.Counter(), collections.Counter(), {}
    for folder, dirs, files in os.walk(os.path.join(root, "engine")):
        dirs[:] = [d for d in dirs if d != "tests"]
        for name in files:
            if not name.endswith((".cpp", ".hpp", ".h", ".inc")):
                continue
            path = os.path.join(folder, name)
            rel = os.path.relpath(path, root).replace("\\", "/")
            is_ui = rel.startswith(UI_DIRS) or (rel.startswith("engine/apps/game/") and UI_NAME.search(name) is not None)
            with open(path, encoding="utf-8", errors="replace") as f:
                cited = {int(m[1], 16) for m in CITED.finditer(f.read())}
            for r in cited:
                (ui if is_ui else other)[r] += 1
                if is_ui:
                    first.setdefault(r, rel)
    return {f"{IMAGE_BASE + r:x}": first[r] for r in ui if ui[r] > other[r]}


def excluded_functions(rows, touched, ui: dict[str, str]) -> dict[str, str]:
    """Function -> why it is left out (wide, or ui), for the functions the bulk rule keeps."""
    unique = unique_owners(rows)
    out = {}
    for f, offs in function_offsets(touched).items():
        if len(offs) >= BULK:
            continue
        per_owner = collections.Counter(unique[o] for o in offs if o >= MIN_OFFSET and o in unique)
        if len(per_owner) >= WIDE_OWNERS and sum(per_owner.values()) >= WIDE_OFFSETS:
            out[f] = "wide: " + ", ".join(f"{owner} {n}" for owner, n in sorted(per_owner.items()))
        elif f in ui:
            out[f] = "ui: " + ui[f]
    return out


def build_table(rows, hits, touched, excluded: dict[str, str] | None = None, listed: dict[str, str] | None = None) -> list[dict]:
    excluded = excluded or {}
    unique = unique_owners(rows)
    owned = collections.Counter(unique.values())
    functions = function_offsets(touched)
    bulk = {f for f, offs in functions.items() if len(offs) >= BULK}
    # a class too small to reach BULK: a function touching most of its own offsets is its parser / constructor / copy
    small_bulk = {(f, owner) for f, offs in functions.items()
                  for owner, n in collections.Counter(unique[o] for o in offs if o in unique).items()
                  if BULK_MIN <= owned[owner] < BULK and n >= BULK_SHARE * owned[owner]}
    table = []
    for tag, code, offset, owner, sample in rows:
        row = {"owner": owner, "tag": tag, "code": code, "offset": offset, "sample": sample, "attribution": "attributable",
               "readers": 0, "h": 0, "m": 0, "l": 0, "writes": 0, "addr": 0, "rvas": [], "absence": "unknown"}
        direct = owner == "GameConstants"
        if not direct:
            if offset < MIN_OFFSET:
                row["attribution"] = "small"
            elif offset not in unique:
                row["attribution"] = "shared"
        needs_proof = row["attribution"] != "attributable"
        kinds = collections.defaultdict(set)
        proven = set()
        for function, reg, kind in hits[offset, code]:
            if direct != (reg is None) or function in bulk or (function, owner) in small_bulk:
                continue
            evidence = direct or owner_evidence(touched[function, reg], offset, owner, unique)
            if needs_proof and not evidence:
                continue
            if function in excluded:
                if listed is not None and kind in ("read", "rmw"):
                    listed[function] = excluded[function]
                continue
            row["attribution"] = "attributable"
            kinds[kind].add(function)
            if evidence and kind in ("read", "rmw"):
                proven.add(function)
        graded = []
        for function in sorted(kinds["read"] | kinds["rmw"]):
            grade = "H" if function in proven else ("M" if offset >= M_OFFSET else "L")
            row[grade.lower()] += 1
            if grade != "L":
                graded.append((grade, function))
        row["readers"] = row["h"]
        row["writes"] = len(kinds["write"] | kinds["rmw"])
        row["addr"] = len(kinds["addr"])
        row["rvas"] = [f"{rva(f)}{g}" for g, f in sorted(graded)[:LISTED]]
        table.append(row)
    seen, read = collections.Counter(), collections.Counter()
    for r in table:
        if r["attribution"] == "attributable":
            seen[r["owner"]] += 1
            read[r["owner"]] += 1 if r["readers"] else 0
    for r in table:
        if r["attribution"] == "attributable" and r["sample"] in SCALARS and read[r["owner"]] >= OBSERVED * seen[r["owner"]]:
            r["absence"] = "ok"
    return table


HEADER = ("owner", "tag", "offset", "attribution", "readers", "h", "m", "l", "writes", "addr", "absence", "reader_rvas")


def render(table: list[dict], source: str, excluded: dict[str, str] | None = None) -> str:
    counts = collections.Counter(r["attribution"] for r in table)
    read = sum(1 for r in table if r["attribution"] == "attributable" and r["readers"])
    lines = [
        "# GENERATED by engine/objects/tools/gen_reader_sites.py (its docstring defines every column); do not edit.",
        f"# Source: the Ghidra export {source} (disassembly.asm). RVAs are relative to 0x{IMAGE_BASE:x};",
        "# a reader RVA ends in its confidence (H: direct global or same-register evidence; M: a",
        "# large offset alone). readers = H functions; m and l are listed, not counted; writes and addr count functions;",
        "# parser / constructor / copy functions are left out, and so are the wide and UI functions listed at the end.",
        f"# {len(table)} rows: {counts['attributable']} attributable ({read} with a reader), {counts['shared']} shared"
        f" offsets, {counts['small']} below 0x{MIN_OFFSET:x}: the last two are not attributable from the disassembly.",
        "\t".join(HEADER)]
    for r in table:
        lines.append("\t".join([r["owner"], r["tag"], f"0x{r['offset']:x}", r["attribution"], str(r["readers"]), str(r["h"]),
                                str(r["m"]), str(r["l"]), str(r["writes"]), str(r["addr"]), r["absence"], ",".join(r["rvas"])]))
    for f, why in sorted((excluded or {}).items(), key=lambda kv: int(kv[0], 16)):
        lines.append(f"# excluded\t{rva(f)}\t{why}")
    return "\n".join(lines) + "\n"


def table_rows(text: str) -> list[dict]:
    """The rows of a table render() wrote, in order."""
    lines = [l for l in text.splitlines() if l and not l.startswith("#")]
    head, rows = lines[0].split("\t"), []
    for line in lines[1:]:
        r = dict(zip(head, line.split("\t")))
        for k in ("readers", "h", "m", "l", "writes", "addr"):
            r[k] = int(r[k])
        r["reader_rvas"] = [x for x in r.get("reader_rvas", "").split(",") if x]
        rows.append(r)
    return rows


def parse_table(text: str) -> dict[tuple[str, str], dict]:
    """The table by (owner, tag lower), the key the tag ledger uses. A tag an owner lists at more than one offset (the
    descriptor tables of several ability classes share one segment owner) keeps its most informative row: an
    attributable one first, then the one with the most readers."""
    out = {}
    for r in table_rows(text):
        key = (r["owner"], r["tag"].lower())
        rank = (r["attribution"] == "attributable", r["readers"], r["l"])
        if key not in out or rank > (out[key]["attribution"] == "attributable", out[key]["readers"], out[key]["l"]):
            out[key] = r
    return out


def check(path: str = OUT) -> int:
    """The committed table against the descriptor rows: a regenerated field schema needs a regenerated table."""
    with open(path, encoding="utf-8") as f:
        rows = table_rows(f.read())
    committed = {(r["owner"], r["tag"], int(r["offset"], 16)) for r in rows}
    schema = {(owner, tag, offset) for tag, _, offset, owner, _ in schema_rows()}
    # docs/re/unused_fields.md: only the type copy reads +0x22d8, so the scan must find no reader of it
    anchor = [r for r in rows if r["tag"] == "Ignore_For_Reoptimization" and r["offset"] == "0x22d8"]
    if not anchor or anchor[0]["attribution"] != "attributable" or anchor[0]["readers"] or anchor[0]["l"]:
        print("gen_reader_sites --check: GameObjectType.Ignore_For_Reoptimization (0x22d8) must be attributable with no "
              f"reader (docs/re/unused_fields.md): {anchor}")
        return 1
    if committed == schema:
        print(f"gen_reader_sites --check: OK ({len(schema)} rows)")
        return 0
    for owner, tag, offset in sorted(schema - committed)[:10]:
        print(f"gen_reader_sites --check: {owner}.{tag} (0x{offset:x}) is missing from {os.path.relpath(path, ROOT)}")
    for owner, tag, offset in sorted(committed - schema)[:10]:
        print(f"gen_reader_sites --check: {owner}.{tag} (0x{offset:x}) is no descriptor row")
    print("gen_reader_sites --check: regenerate the table on a machine with the Ghidra export (--export DIR)")
    return 1


def generate(export: str, out: str) -> int:
    asm = os.path.join(export, "disassembly.asm")
    rows = schema_rows()
    with open(asm, encoding="latin-1") as f:
        hits, touched = scan(f, rows)
    excluded = excluded_functions(rows, touched, ui_functions())
    listed = {}
    table = build_table(rows, hits, touched, excluded, listed)
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write(render(table, os.path.basename(os.path.normpath(export)), listed))
    attributable = [r for r in table if r["attribution"] == "attributable"]
    print(f"gen_reader_sites: {len(table)} rows, {len(attributable)} attributable, "
          f"{sum(1 for r in attributable if r['readers'])} with a reader -> {out}")
    return 0


SELFTEST_ASM = """
140000ff0  00  MOV EAX,dword ptr [RCX + 0x1d50]
; ==== FUN_140001000 @ 140001000
140001000  00  MOVSS XMM0,dword ptr [RCX + 0x1d50]
140001008  00  MOV EAX,dword ptr [RCX + 0x86c]
14000100c  00  CMP dword ptr [RDX + 0x2124],0x0
; ==== FUN_140002000 @ 140002000
140002000  00  MOV dword ptr [RCX + 0x2124],EAX
140002004  00  LEA RCX,[RCX + 0x2124]
140002008  00  ADD dword ptr [RBX + 0x200],0x1
; ==== FUN_140004000 @ 140004000
140004000  00  MOV EAX,dword ptr [RSI + 0x2124]
140004004  00  MOV EAX,dword ptr [RSI + 0x4100]
140004008  00  MOV EAX,dword ptr [RSI + 0x4104]
; ==== FUN_140005000 @ 140005000
140005000  00  CALL qword ptr [RAX + 0x86c]
140005004  00  MOV dword ptr [RCX + 0x2124],EAX
; ==== FUN_140006000 @ 140006000
140006000  00  MOV EAX,dword ptr [RCX + 0x5000]
140006004  00  MOV EAX,dword ptr [RCX + 0x5004]
140006008  00  MOV EAX,dword ptr [RCX + 0x5008]
14000600c  00  MOV EAX,dword ptr [RCX + 0x500c]
140006010  00  MOV EAX,dword ptr [RCX + 0x5010]
; ==== FUN_140007000 @ 140007000
140007000  00  MOV EAX,dword ptr [RCX + 0x5000]
140007004  00  MOV EAX,dword ptr [RCX + 0x5004]
; ==== FUN_140008000 @ 140008000
140008000  00  MOV EAX,dword ptr [RCX + 0x86c]
140008004  00  MOV EAX,dword ptr [RCX + 0x1d50]
140008008  00  MOV EAX,dword ptr [RCX + 0x2124]
14000800c  00  MOV RAX,qword ptr [RCX + 0x1f00]
140008010  00  MOV EAX,dword ptr [RCX + 0x4100]
140008014  00  MOV EAX,dword ptr [RCX + 0x4104]
; ==== FUN_140009000 @ 140009000
140009000  00  MOV EAX,dword ptr [RDX + 0x86c]
140009004  00  MOV EAX,dword ptr [RDX + 0x1d50]
; ==== FUN_140003000 @ 140003000
140003000  00  MOV EAX,dword ptr [RSI + 0x200]
140003004  00  MOV EAX,dword ptr [RSI + 0x18]
140003008  00  MOV EAX,dword ptr [RSI + 0x300]
"""


def selftest() -> int:
    sample = [("Flag", 0, 0x20, "A", "bool"), ("Shared", 6, 0x200, "A", "int"),
              ("Other", 6, 0x200, "B", "int"), ("Anchor", 6, 0x700, "A", "int"),
              ("Rate", 8, 0x710, "A", "float"), ("Event", 0x1f, 0x720, "A", "name/string"),
              ("Global", 8, 0x20, "GameConstants", "float")]
    asm = """
; ==== FUN_140001010 @ 140001010
140001010  00  MOV EAX,dword ptr [RSI + 0x700]
140001011  00  MOV EAX,dword ptr [RSI + 0x200]
140001012  00  CMP byte ptr [RSI + 0x20],0
140001013  00  MOVSS XMM0,dword ptr [RDI + 0x710]
140001014  00  MOV AL,byte ptr [RSI + 0x710]
140001015  00  MULSS XMM1,dword ptr [RSI + 0x720]
140001016  00  MOVSS XMM0,dword ptr [0x140b15820]
140001017  00  MOV EAX,dword ptr [RSP + 0x700]
140001018  00  MOV RAX,qword ptr [RBP + 0x720]
140001019  00  MOV EAX,dword ptr [RSI + 0x710]
14000101a  00  MOV dword ptr [RCX + 0x710],EAX
"""
    hits, touched = scan(asm.splitlines(), sample)
    assert not {base for _, base in touched} & {"RSP", "RBP"}
    test = {r["tag"]: r for r in build_table(sample, hits, touched)}
    assert [k for k in test if test[k]["h"]] == ["Flag", "Shared", "Global"], test
    assert test["Event"]["l"] == 0 and test["Rate"]["l"] == 1, test
    rows = [("Walker", 0x8, 0x1d50, "GameObjectType", "float"), ("Cost", 0x6, 0x86c, "GameObjectType", "int"),
            ("Pop", 0x6, 0x2124, "GameObjectType", "int"), ("Low", 0x6, 0x200, "GameObjectType", "int"),
            ("Tiny", 0x6, 0x18, "GameObjectType", "int"), ("SharedA", 0x6, 0x300, "Faction", "int"),
            ("SharedB", 0x6, 0x300, "Campaign", "int"), ("K1", 0x6, 0x4100, "OtherOwner", "int"),
            ("K2", 0x6, 0x4104, "OtherOwner", "int"), ("Unseen", 0x6, 0x4200, "OtherOwner", "int"),
            ("Unseen2", 0x6, 0x4204, "OtherOwner", "int"), ("Unseen3", 0x6, 0x4208, "OtherOwner", "int"),
            ("Name", 0x17, 0x1f00, "GameObjectType", "name/string")] + [
            (f"Hp{i}", 0x6, 0x5000 + 4 * i, "HardPoint", "int") for i in range(6)]
    hits, touched = scan(SELFTEST_ASM.splitlines(), rows)
    # FUN_8000 touches 6 attributable offsets of 2 owners (wide); FUN_9000 is cited as UI code; both would read Cost
    excluded = excluded_functions(rows, touched, {"140009000": "engine/ui/src/x.cpp"})
    assert excluded == {"140008000": "wide: GameObjectType 4, OtherOwner 2", "140009000": "ui: engine/ui/src/x.cpp"}, excluded
    listed = {}
    t = {r["tag"]: r for r in build_table(rows, hits, touched, excluded, listed)}
    assert t["Cost"]["h"] == 1 and t["Cost"]["rvas"] == ["0x1000H"], t["Cost"]
    assert "# excluded\t0x8000\twide: GameObjectType 4, OtherOwner 2" in render([], "s", listed)
    # the line before the first header is no function's; FUN_5000's CALL is a vtable slot, its MOV a write;
    # FUN_6000 touches 5 of HardPoint's 6 offsets (its bulk function), FUN_7000 2 of them (a reader).
    assert t["Cost"]["readers"] == 1 and t["Pop"]["writes"] == 2, (t["Cost"], t["Pop"])
    assert t["Hp0"]["h"] == 1 and t["Hp0"]["rvas"] == ["0x7000H"] and t["Hp2"]["readers"] == 0, (t["Hp0"], t["Hp2"])
    # FUN_1000 reads two offsets through RCX. The third through RDX has no corroboration.
    assert t["Walker"]["h"] == 1 and t["Walker"]["readers"] == 1 and t["Walker"]["rvas"] == ["0x1000H"], t["Walker"]
    assert t["Pop"]["h"] == 0 and t["Pop"]["addr"] == 1, t["Pop"]  # CMP reads, MOV writes
    # FUN_4000 reads 0x2124 among two OtherOwner-only offsets: OtherOwner dominates, so 0x2124 there is M (>= 0x1000),
    # K1 / K2 tie on the remaining evidence, so are M too.
    assert t["Pop"]["m"] == 2 and t["K1"]["m"] == 1 and t["K2"]["m"] == 1, (t["Pop"], t["K1"])
    assert t["Pop"]["readers"] == 0, t["Pop"]  # readers counts H only: FUN_4000's M read is listed, not counted
    # 0x200 alone in FUN_3000 (0x18 is below CO_OFFSET): L, not counted; FUN_2000's ADD is a read-modify-write through a different register.
    assert t["Low"]["l"] == 2 and t["Low"]["h"] == 0 and t["Low"]["readers"] == 0 and t["Low"]["writes"] == 1, t["Low"]
    assert t["Tiny"]["attribution"] == "small" and t["SharedA"]["attribution"] == "shared"
    # GameObjectType shows readers for 2 of 5: its absences do not count, a name's never does;
    # OtherOwner shows none: its absences do not count.
    assert t["Walker"]["absence"] == "unknown" and t["Name"]["absence"] == "unknown" and t["Unseen"]["absence"] == "unknown"
    assert access_kind("MOVSS", "dword ptr [RAX + 0x10],XMM0") == "write" and access_kind("SUB", "RAX,qword ptr [RAX + 0x10]") == "read"
    text = render(list(t.values()), "selftest")
    parsed = parse_table(text)
    assert parsed[("GameObjectType", "walker")]["reader_rvas"] == ["0x1000H"] and parsed[("Faction", "shareda")]["readers"] == 0
    with tempfile.TemporaryDirectory() as d:  # the real rows over a tiny export
        with open(os.path.join(d, "disassembly.asm"), "w", encoding="latin-1") as f:
            f.write(SELFTEST_ASM)
        out = os.path.join(d, "table.tsv")
        generate(d, out)
        with open(out, encoding="utf-8") as f:
            real = parse_table(f.read())
        # 0x1d50 is Walker_Acceleration_Magic_Number. Against the real rows FUN_8000 is not wide (0x4100 / 0x4104 are no
        # OtherOwner offsets there) and no source cites 0x9000 as UI code: all three functions read it.
        walker = real[("GameObjectType", "walker_acceleration_magic_number")]
        assert walker["reader_rvas"] == ["0x1000H", "0x8000H", "0x9000H"], walker
    print("gen_reader_sites selftest: OK")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--export", default=os.environ.get("ALAMO_RE_EXPORT", ""), help="the Ghidra export folder")
    ap.add_argument("--out", default=OUT)
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    if a.check:
        return check(a.out)
    if not a.export or not os.path.isfile(os.path.join(a.export, "disassembly.asm")):
        print("SKIP gen_reader_sites: no Ghidra export (--export DIR or ALAMO_RE_EXPORT naming a folder with "
              "disassembly.asm); the committed docs/re/field_reader_sites.tsv is unchanged")
        return 77
    return generate(a.export, a.out)


if __name__ == "__main__":
    sys.exit(main())
