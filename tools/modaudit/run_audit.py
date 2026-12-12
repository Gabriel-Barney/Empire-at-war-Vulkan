#!/usr/bin/env python3
"""The mod audit (docs/MODS.md "Audit"): where the port may differ from retail in meaning, ranked, without a retail run.

  python -I tools/modaudit/run_audit.py [--mod-check EXE] [--game DIR] [--out DIR] [--name NAME] <mod args>
      run alamo_mod_check on the mod (MODPATH= / STEAMMOD= arguments, as the game takes them) and audit its report
  python -I tools/modaudit/run_audit.py --setup KEY [--game DIR] [--out DIR]
      the same for one corpus setup (a key of `run_corpus.py --list`, e.g. 1125571106 or 2083545253:subA): its stack is
      resolved as the corpus runner resolves it (alamo_mod_check --resolve)
  python -I tools/modaudit/run_audit.py --report REPORT.json [--out DIR] [--name NAME]
      audit an alamo.mod_report document that already exists
  python -I tools/modaudit/run_audit.py --selftest [--mod-check EXE --fixture DIR --out DIR]
      the ranking on a canned report; with the exe, also the synthetic mod fixture end to end

Writes <out>/audit.json (schema alamo.mod_audit) and <out>/audit.md, beside the load report (report.json) and the check's
output (check.txt) when the tool ran the check. --out defaults to build/modaudit/<name>, <name> being --name, the
setup's corpus name, or the first mounted mod's name. Each family lists its findings heaviest first. A family the inputs
do not cover is "measured": false, never an empty list. The findings are leads for a reader: they change no grade.
Exit codes: 0 written, 2 usage or no usable report.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CORPUS = os.path.join(ROOT, "tools", "modcorpus", "corpus.json")
SCHEMA, VERSION = "alamo.mod_audit", 1
MD_FINDINGS = 40  # per family in audit.md; audit.json holds all

# Quirk comments: how directly the comment kind speaks about retail's behaviour (mod_check_quirks.cpp orders its phrase
# table the same way).
QUIRK_WEIGHT = {"engine": 5, "workaround": 4, "hardcoded": 4, "failure": 3, "constraint": 2}


def quirk_family(report: dict) -> dict:
    audit = report.get("audit") or {}
    if not audit.get("ran"):
        return {"family": "quirk_comments", "title": "Quirk comments", "measured": False,
                "summary": "not measured: the report has no audit section for a mounted mod", "findings": []}
    findings = [{"weight": QUIRK_WEIGHT.get(q["kind"], 1), "file": q["file"], "line": q["line"], "kind": q["kind"],
                 "phrase": q["phrase"], "text": q["text"]} for q in audit.get("quirk_comments", [])]
    findings.sort(key=lambda f: -f["weight"])  # stable: the report's file and line order within a weight
    return {"family": "quirk_comments", "title": "Quirk comments", "measured": True,
            "summary": f'{len(findings)} comments in {audit.get("files_scanned", 0)} mod files describe engine behaviour '
                       "the mod relies on",
            "findings": findings}


# Value census: a tag the base game never sets that the port consumes first (the port's code for it has never run on
# data), then how far the value is from anything the base game exercises; within a weight, the larger factor first.
CENSUS_WEIGHT = {"overflow": 4, "shape": 3, "sign": 3, "zero": 2, "list_length": 2, "range": 2}
CONSUMED = ("consumed", "verified")


def census_weight(v: dict) -> int:
    if v["kind"] == "base_unused":
        return 5 if v["state"] in CONSUMED else 1
    return CENSUS_WEIGHT.get(v["kind"], 1)


def census_text(v: dict) -> str:
    where = f'{v["class"]}.{v["tag"]} = {v["mod_value"]} on {v["type"]}'
    if v["kind"] == "base_unused":
        base = "the base game never sets it"
    elif v["kind"] == "list_length":
        base = f'{v["mod_items"]} items, the base game at most {v["base_max_items"]} (x{v["factor"]:.3g})'
    elif v["base_numbers"]:
        base = f'base {v["base_min"]:g} .. {v["base_max"]:g} over {v["base_numbers"]} values'
        if v["kind"] == "range":
            base += f' (x{v["factor"]:.3g})'
    else:
        base = f'base shapes {v["base_shapes"]} over {v["base_values"]} values'
    extra = f'; {v["values"]} mod values leave the base' if v["values"] > 1 else ""
    return f'{where}: {base}{extra} [{v["state"] or "no ledger row"}]'


def census_family(report: dict) -> dict:
    audit = report.get("audit") or {}
    if not audit.get("ran") or "value_census" not in audit:
        return {"family": "value_census", "title": "Value census", "measured": False,
                "summary": "not measured: the report has no value census for a mounted mod", "findings": []}
    findings = [{"weight": census_weight(v), "file": v["file"], "line": v["line"], "kind": v["kind"], "text": census_text(v),
                 "class": v["class"], "tag": v["tag"], "state": v["state"], "factor": v["factor"]}
                for v in audit["value_census"]]
    findings.sort(key=lambda f: (-f["weight"], -f["factor"]))  # stable: the report's class and tag order last
    unused = sum(1 for f in findings if f["kind"] == "base_unused" and f["state"] in CONSUMED)
    return {"family": "value_census", "title": "Value census", "measured": True,
            "summary": f"{len(findings)} tags whose mod values leave the base game's; {unused} of them the base game "
                       "never sets and the port consumes",
            "findings": findings}


# One function per family: report -> {family, title, measured, summary, findings [{weight, file, line, kind, text, ...}]}.
FAMILIES = (quirk_family, census_family)


def build_audit(report: dict, name: str) -> dict:
    families = [family(report) for family in FAMILIES]
    return {"schema": SCHEMA, "version": VERSION, "name": name, "game": report.get("game", ""), "args": report.get("args", []),
            "mods": [{"key": m.get("key", ""), "name": m.get("name", ""), "version": m.get("version", "")}
                     for m in report.get("mods", [])],
            "finding_count": sum(len(f["findings"]) for f in families),
            "check_errors": (report.get("audit") or {}).get("check_errors", []),
            "families": families}


def markdown(audit: dict) -> str:
    lines = [f'# Mod audit: {audit["name"]}', "",
             "Leads where the port may differ from retail in meaning. They change no grade (docs/MODS.md \"Audit\").", "",
             "| Family | Findings | Summary |", "|---|---|---|"]
    for f in audit["families"]:
        lines.append(f'| {f["title"]} | {len(f["findings"]) if f["measured"] else "not measured"} | {f["summary"]} |')
    if audit["check_errors"]:
        lines += ["", "**Audit checks that failed:** " + "; ".join(audit["check_errors"])]
    for f in audit["families"]:
        if not f["findings"]:
            continue
        lines += ["", f'## {f["title"]}', ""]
        for x in f["findings"][:MD_FINDINGS]:
            lines.append(f'- **{x["kind"]}** `{x["file"]}({x["line"]})`: {x["text"]}')
        if len(f["findings"]) > MD_FINDINGS:
            lines.append(f'- ... {len(f["findings"]) - MD_FINDINGS} more in audit.json')
    return "\n".join(lines) + "\n"


def write_audit(audit: dict, out: str) -> None:
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "audit.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(audit, f, indent=2, ensure_ascii=False)
        f.write("\n")
    with open(os.path.join(out, "audit.md"), "w", encoding="utf-8", newline="\n") as f:
        f.write(markdown(audit))


def run_mod_check(exe: str, game: str, mod_args: list[str], out: str) -> dict | None:
    """The load report of the mod in out/report.json (its output in out/check.txt); the asset and shader passes are
    skipped (no audit family reads them)."""
    os.makedirs(out, exist_ok=True)
    path = os.path.join(out, "report.json")
    if os.path.exists(path):
        os.remove(path)
    cmd = [os.path.abspath(exe), "--game", game, "--json", path, "--no-assets", "--no-shaders"] + mod_args
    with open(os.path.join(out, "check.txt"), "w", encoding="utf-8", errors="replace") as log:
        code = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT).returncode
    if not os.path.exists(path):  # the exit code alone says little: a report with errors is still audited
        print(f"run_audit: alamo_mod_check wrote no report (exit {code}); see {os.path.join(out, 'check.txt')}", file=sys.stderr)
        return None
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def safe_name(name: str) -> str:
    return re.sub(r"[^A-Za-z0-9._-]+", "_", name).strip("_") or "mod"


def default_name(report: dict) -> str:
    mods = report.get("mods") or []
    return safe_name((mods[0].get("name") or mods[0].get("key") or "mod") if mods else "base")


def setup_name(key: str) -> str | None:
    """The corpus name of a setup (tools/modcorpus/corpus.json), or None."""
    try:
        with open(CORPUS, encoding="utf-8") as f:
            entry = json.load(f).get("mods", {}).get(key)
    except OSError:
        return None
    return safe_name(entry["name"]) if entry and entry.get("name") else None


def census_selftest() -> dict:
    """The value census family on a canned report: consumed base-unused first, then the larger range factor."""
    def row(tag, kind, state, factor=0.0, numbers=0):
        return {"class": "GameObjectType", "tag": tag, "kind": kind, "state": state, "values": 1, "base_values": numbers,
                "base_numbers": numbers, "base_min": 1, "base_max": 4, "base_shapes": "number", "base_max_items": 1,
                "mod_value": "40", "mod_items": 1, "factor": factor, "type": "U on U", "file": "U.XML", "line": 3}
    report = {"audit": {"ran": True, "value_census": [
        row("Ignore_Me", "base_unused", "stored"), row("Max_Speed", "range", "consumed", 10, 9),
        row("Shield_Points", "base_unused", "consumed"), row("Tactical_Health", "range", "consumed", 2, 9)]}}
    family = census_family(report)
    assert family["measured"] and "1 of them the base game never sets and the port consumes" in family["summary"], family
    assert not census_family({"audit": {"ran": True}})["measured"]  # a report from before the family
    return family


def selftest(exe: str | None, fixture: str | None, out: str | None) -> int:
    report = {"game": "G", "args": ["MODPATH=M"], "mods": [{"key": "m", "name": "M od", "version": "1"}],
              "audit": {"ran": True, "files_scanned": 3, "check_errors": [], "quirk_comments": [
                  {"file": "A.XML", "line": 4, "kind": "constraint", "phrase": "must be", "text": "must be 1"},
                  {"file": "B.LUA", "line": 9, "kind": "engine", "phrase": "engine bug", "text": "engine bug here"},
                  {"file": "C.XML", "line": 2, "kind": "constraint", "phrase": "must not", "text": "must not be 0"}]}}
    audit = build_audit(report, default_name(report))
    family = audit["families"][0]
    assert audit["schema"] == SCHEMA and audit["name"] == "M_od" and audit["finding_count"] == 3
    assert [(x["file"], x["line"]) for x in family["findings"]] == [("B.LUA", 9), ("A.XML", 4), ("C.XML", 2)], family
    assert "| Quirk comments | 3 |" in markdown(audit) and "**engine** `B.LUA(9)`: engine bug here" in markdown(audit)
    unmeasured = build_audit({"audit": {"ran": False}}, "base")["families"][0]
    assert not unmeasured["measured"] and "not measured" in markdown(build_audit({}, "base"))
    failed = build_audit({"audit": {"ran": True, "check_errors": ["quirk comments: exception: x"]}}, "base")
    assert "**Audit checks that failed:** quirk comments: exception: x" in markdown(failed)
    assert setup_name("1125571106") == "Thrawn_s_Revenge" and setup_name("no such setup") is None
    census = census_selftest()
    assert [(x["tag"], x["weight"]) for x in census["findings"]] == [
        ("Shield_Points", 5), ("Max_Speed", 2), ("Tactical_Health", 2), ("Ignore_Me", 1)], census
    assert census["findings"][1]["text"] == "GameObjectType.Max_Speed = 40 on U on U: base 1 .. 4 over 9 values (x10) [consumed]"
    if exe:
        assert fixture and out, "--selftest with --mod-check needs --fixture and --out"
        game = os.path.join(os.path.abspath(fixture), "corruption")  # a relative MODPATH is relative to the game folder
        report = run_mod_check(exe, game, ["MODPATH=" + os.path.join(game, "Mods", "FixtureMod")], out)
        assert report is not None
        write_audit(build_audit(report, default_name(report)), out)
        with open(os.path.join(out, "audit.json"), encoding="utf-8") as f:
            found = json.load(f)["families"][0]["findings"]
        assert [x["kind"] for x in found] == ["workaround", "constraint"], found  # the fixture's two, heaviest first
        with open(os.path.join(out, "audit.json"), encoding="utf-8") as f:
            census = json.load(f)["families"][1]["findings"]
        assert [(x["tag"], x["kind"]) for x in census] == [("Walker_Acceleration_Magic_Number", "base_unused")], census
        with open(os.path.join(out, "audit.md"), encoding="utf-8") as f:
            md = f.read()
        assert "# Mod audit: FixtureMod" in md and "| Quirk comments | 2 |" in md and "## Quirk comments" in md, md
        assert "| Value census | 1 |" in md and "## Value census" in md, md
    print("run_audit selftest: OK")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--mod-check", help="alamo_mod_check executable (default: build/bin)")
    ap.add_argument("--game", default=os.environ.get("ALAMO_FOC_DATA", ""), help="the FoC folder (default: ALAMO_FOC_DATA)")
    ap.add_argument("--setup", help="a corpus setup key (run_corpus.py --list): its stack, resolved")
    ap.add_argument("--report", help="an existing alamo.mod_report JSON document")
    ap.add_argument("--out", help="output folder (default: build/modaudit/<name>)")
    ap.add_argument("--name", help="the audit's name (default: the setup's corpus name or the first mounted mod's)")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--fixture", help="with --selftest: engine/apps/game/testdata/mod_fixture")
    ap.add_argument("mod_args", nargs="*", help="MODPATH=... / STEAMMOD=... arguments")
    a = ap.parse_args()
    if a.selftest:
        return selftest(a.mod_check, a.fixture, a.out)
    if a.report:
        with open(a.report, encoding="utf-8") as f:
            report = json.load(f)
        name = a.name or default_name(report)
        out = a.out or os.path.join(ROOT, "build", "modaudit", name)
    else:
        mod_args = list(a.mod_args)
        if a.setup:  # as run_corpus.py's check stage: the setup's own argument, its stack resolved by the check
            mod_args = ["--resolve", "STEAMMOD=" + a.setup] + mod_args
        if not a.game or not mod_args:
            ap.print_usage(sys.stderr)
            print("run_audit: needs --report, or --game (or ALAMO_FOC_DATA) and --setup or the mod arguments", file=sys.stderr)
            return 2
        exe = a.mod_check or os.path.join(ROOT, "build", "bin", "alamo_mod_check.exe")
        staging = a.out or tempfile.mkdtemp(prefix="run_audit_", dir=os.path.join(ROOT, "build"))
        report = run_mod_check(exe, a.game, mod_args, staging)
        if report is None:
            return 2
        name = a.name or (setup_name(a.setup) if a.setup else None) or default_name(report)
        out = a.out or os.path.join(ROOT, "build", "modaudit", name)
        if staging != out:  # the name is known only now: the report and the check's output join the audit
            os.makedirs(out, exist_ok=True)
            for f in ("report.json", "check.txt"):
                shutil.move(os.path.join(staging, f), os.path.join(out, f))
            os.rmdir(staging)
    audit = build_audit(report, name)
    write_audit(audit, out)
    for f in audit["families"]:
        print(f'{f["title"]}: {f["summary"]}')
    for error in audit["check_errors"]:
        print(f"run_audit: an audit check failed: {error}", file=sys.stderr)
    print(f"run_audit: {audit['finding_count']} findings -> {os.path.join(out, 'audit.md')}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
