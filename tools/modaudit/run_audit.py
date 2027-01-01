#!/usr/bin/env python3
"""The mod audit (docs/MODS.md "Audit"): where the port may differ from retail in meaning, ranked, without a retail run.

  python -I tools/modaudit/run_audit.py [--mod-check EXE] [--game DIR] [--out DIR] [--name NAME] <mod args>
      run alamo_mod_check on the mod (MODPATH= / STEAMMOD= arguments, as the game takes them) and audit its report
  python -I tools/modaudit/run_audit.py --setup KEY [--game DIR] [--out DIR] [--corpus-root DIR]
      the same for one corpus setup (a key of `run_corpus.py --list`, e.g. 1125571106 or 2083545253:subA): its stack is
      resolved as the corpus runner resolves it (alamo_mod_check --resolve). Coverage combines the newest corpus runs
      and directed sweeps (<corpus-root>/<date>/<setup>/, default logs/modcorpus), even on different dates
  python -I tools/modaudit/run_audit.py --report REPORT.json [--out DIR] [--name NAME]
      audit an alamo.mod_report document that already exists
  --coverage FILE|DIR (repeatable) gives the run coverage documents (alamo_headless --audit-out; a folder is searched for
      *.coverage.json) instead of the corpus sweep's; --sweep FILE|DIR (repeatable) the directed sweep documents
      (sweep.py; a folder is searched for *.sweep.json), with --setup by default the ones in its newest corpus folder
  python -I tools/modaudit/run_audit.py --all [--game DIR] [--corpus-root DIR]
      every installed setup (alamo_mod_check --list-mods, as the corpus runner finds them), each audited as --setup
      into build/modaudit/<name>/, then build/modaudit/corpus.md and corpus.json: per root-cause signature the setups
      that have it, leads several mods share first; a setup whose audit fails is listed with the reason
  --diff FILE compares the new audit or corpus against a saved baseline, writing diff.json and diff.md
  python -I tools/modaudit/run_audit.py --selftest [--mod-check EXE --fixture DIR --out DIR]
      the ranking on a canned report; with the exe, also the synthetic mod fixture end to end

Writes <out>/audit.json (schema alamo.mod_audit) and <out>/audit.md, beside the load report (report.json) and the check's
output (check.txt) when the tool ran the check. --out defaults to build/modaudit/<name>, <name> being --name, the
setup's corpus name, or the first mounted mod's name. The families that run the mod come first; each lists its findings
heaviest first, those that share a root cause as one (docs/MODS.md "Audit": order and grouping). A family the inputs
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
sys.path.insert(0, HERE)
import comparison  # noqa: E402
import run_coverage  # noqa: E402
import sweep  # noqa: E402
from sweep import installed_setups, norm_text, setup_argument  # noqa: E402

CORPUS = os.path.join(ROOT, "tools", "modcorpus", "corpus.json")
READER_TABLE = os.path.join(ROOT, "docs", "re", "field_reader_sites.tsv")
SETTLED = os.path.join(HERE, "settled.json")  # the settled-verdict ledger (docs/MODS.md "Audit": settled verdicts)
SETTLED_SCHEMA = "alamo.audit_settled"
VERDICTS = ("port_bug", "matches_retail", "mod_side")
OBJECT_TOOLS = os.path.join(ROOT, "engine", "objects", "tools")
SCHEMA, VERSION = "alamo.mod_audit", 1
MD_FINDINGS = 40  # per family in audit.md; audit.json holds all

# Quirk comments: how directly the comment kind speaks about retail's behaviour (mod_check_quirks.cpp orders its phrase
# table the same way). A comment in a script nothing loads weighs a tenth: below every comment in a loaded file.
QUIRK_WEIGHT = {"engine": 5, "workaround": 4, "hardcoded": 4, "failure": 3, "constraint": 2}
UNLOADED_SCALE = 0.1


class Context:
    """What the families read besides the load report, loaded on first use: retail's reader table and the port's
    consumer sites per (class, tag lower) (the tag ledger's scan of the engine source). Tests pass their own."""

    def __init__(self, reader_table: str = READER_TABLE, consumers: dict | None = None,
                 coverage: run_coverage.Coverage | None = None, sweeps: sweep.Sweeps | None = None,
                 settled: list[dict] | None = None):
        self.reader_table_path, self._table, self._consumers = reader_table, None, consumers
        self._settled = settled  # the ledger's entries (None: tools/modaudit/settled.json)
        self.coverage = coverage or run_coverage.Coverage()  # the run coverage documents (none: not measured)
        self.sweeps = sweeps or sweep.Sweeps()  # the directed sweep documents (none: not measured)

    def reader_table(self) -> dict:
        if self._table is None:
            sys.path.insert(0, OBJECT_TOOLS)
            import gen_reader_sites  # noqa: E402
            with open(self.reader_table_path, encoding="utf-8") as f:
                self._table = gen_reader_sites.parse_table(f.read())
        return self._table

    def settled(self) -> list[dict]:
        if self._settled is None:
            self._settled = load_settled(SETTLED)
        return self._settled

    def consumers(self) -> dict:
        if self._consumers is None:
            sys.path.insert(0, OBJECT_TOOLS)
            import gen_tag_ledger  # noqa: E402
            settled = frozenset(gen_tag_ledger.retail_unused_keys()) | frozenset(gen_tag_ledger.out_of_scope_keys())
            self._consumers = gen_tag_ledger.find_consumers(gen_tag_ledger.schema_rows(), settled, by_site=True)[0]
        return self._consumers


def quirk_family(report: dict, ctx: Context) -> dict:
    audit = report.get("audit") or {}
    if not audit.get("ran"):
        return {"family": "quirk_comments", "title": "Quirk comments", "measured": False,
                "summary": "not measured: the report has no audit section for a mounted mod", "findings": []}
    unloaded = unloaded_scripts(report, ctx)
    findings = []
    for q in audit.get("quirk_comments", []):
        loaded = run_coverage.norm(q["file"]) not in unloaded
        weight = QUIRK_WEIGHT.get(q["kind"], 1) + (0.5 if q.get("context") else 0)
        findings.append({"weight": weight * (1 if loaded else UNLOADED_SCALE), "file": q["file"],
                         "context": q.get("context", ""), "reachable": q.get("reachable", True),
                         "line": q["line"], "kind": q["kind"], "phrase": q["phrase"], "loaded": loaded,
                         "text": q["text"] if loaded else "(script nothing loads) " + q["text"]})
    findings.sort(key=lambda f: -f["weight"])  # stable: the report's file and line order within a weight
    idle = sum(1 for f in findings if not f["loaded"])
    return {"family": "quirk_comments", "title": "Quirk comments", "measured": True,
            "summary": f'{len(findings)} comments in {audit.get("files_scanned", 0)} mod files describe engine behaviour '
                       "the mod relies on" + (f"; {idle} of them in a script nothing loads, ranked last" if idle else ""),
            "findings": findings}


def unloaded_scripts(report: dict, ctx: Context) -> set[str]:
    """Unreferenced scripts with missing dependencies and orphan scripts with comments, unless a run loaded them."""
    unused = {run_coverage.norm(e["path"]) for e in (report.get("lua") or {}).get("unused_scripts", [])}
    unused.update(run_coverage.norm(q["file"]) for q in (report.get("audit") or {}).get("quirk_comments", [])
                  if not q.get("reachable", True))
    return unused - run_coverage.Reached(ctx.coverage.docs).lines.keys()


# Call shapes: a count the port rejects weighs most when retail's count accepts it, then one the port runs where retail
# stops the script, and a value retail returns that the port's nil makes the script index; an argument the port ignores
# that retail's count admits next, with a used value retail returns and the port does not, and an indexed value the
# port returns where retail's nil stops the script; then an indexed nil with no retail count, a count retail rejects too
# and a used value retail lacks; last a used nil with no retail count and a binding whose ranges differ.
CALL_SHAPE_WEIGHT = {("rejected", "accepts"): 5, ("retail_rejects", "rejects"): 5, ("ignored", "accepts"): 4,
                     ("literal_type", "rejects"): 4,
                     ("rejected", "unknown"): 3, ("rejected", "rejects"): 2, ("range_differs", "differs"): 1}
RESULT_WEIGHT = {("no_result", "returns", "indexed"): 5, ("no_result", "returns", "used"): 4,
                 ("extra_result", "none", "indexed"): 4, ("no_result", "unknown", "indexed"): 3,
                 ("extra_result", "none", "used"): 2, ("no_result", "unknown", "used"): 1}


def call_shape_weight(c: dict) -> int:
    if c["kind"] in ("no_result", "extra_result"):
        return RESULT_WEIGHT.get((c["kind"], c["retail"], c["use"]), 1)
    return CALL_SHAPE_WEIGHT.get((c["kind"], c["retail"]), 1)


def call_shapes_family(report: dict, ctx: Context | None = None) -> dict:
    shapes = (report.get("audit") or {}).get("call_shapes") or {}
    if not shapes.get("ran"):
        return {"family": "call_shapes", "title": "Call shapes", "measured": False,
                "summary": "not measured: the report has no call shapes for a mounted mod", "findings": []}
    findings = [{"weight": call_shape_weight(c), "file": c["file"], "line": c["line"], "kind": c["kind"], "binding": c["binding"],
                 "args": c["args"], "retail": c["retail"], "use": c["use"], "text": c["text"]} for c in shapes.get("findings", [])]
    findings.sort(key=lambda f: -f["weight"])
    return {"family": "call_shapes", "title": "Call shapes", "measured": True,
            "summary": f'{len(findings)} of {shapes.get("engine_calls", 0)} engine calls in {shapes.get("scripts", 0)} mod scripts '
                       "have a shape the port and retail's argument contract may treat differently",
            "findings": findings}


# Value census: a tag the base game never sets that the port consumes first (the port's code for it has never run on
# data), then how far the value is from anything the base game exercises; within a weight, the larger factor first.
CENSUS_WEIGHT = {"overflow": 4, "base_unused_token": 4, "shape": 3, "sign": 3, "zero": 2, "list_length": 2, "range": 2}
CONSUMED = ("consumed", "verified")


def census_weight(v: dict) -> int:
    if v["kind"] == "base_unused":
        return 5 if v["state"] in CONSUMED else 1
    return CENSUS_WEIGHT.get(v["kind"], 1)


def census_text(v: dict) -> str:
    # The class owns the shared descriptor row. Name the element holding this example when it is another one.
    element = v.get("element") or v["class"]  # a saved report can predate the key
    holder = f' in <{element}>' if element.lower() != v["class"].lower() else ""
    where = f'{v["class"]}.{v["tag"]} = {v["mod_value"]}{holder} on {v["type"]}'
    if v["kind"] == "base_unused":
        base = "the base game never sets it"
    elif v["kind"] == "base_unused_token":
        base = "the base game never uses this token for the field"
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


def census_family(report: dict, ctx: Context | None = None) -> dict:
    audit = report.get("audit") or {}
    if not audit.get("ran") or "value_census" not in audit:
        return {"family": "value_census", "title": "Value census", "measured": False,
                "summary": "not measured: the report has no value census for a mounted mod", "findings": []}
    findings = [{"weight": census_weight(v), "file": v["file"], "line": v["line"], "kind": v["kind"], "text": census_text(v),
                 "class": v["class"], "tag": v["tag"], "element": v.get("element", ""), "state": v["state"], "factor": v["factor"],
                 "type": v["type"], "values": v["values"]}
                for v in audit["value_census"]]
    findings.sort(key=lambda f: (-f["weight"], -f["factor"]))  # stable: the report's class and tag order last
    unused = sum(1 for f in findings if f["kind"] == "base_unused" and f["state"] in CONSUMED)
    return {"family": "value_census", "title": "Value census", "measured": True,
            "summary": f"{len(findings)} findings on values outside the base game's usage; {unused} of them the base game "
                       "never sets and the port consumes",
            "findings": findings}


READS_MORE = 3   # retail reader functions (H: gen_reader_sites.py) from which a gap to the port's consumer sites is worth a look
GAPS = ("unread", "stored")


def reader_family(report: dict, ctx: Context) -> dict:
    """The tags the mod sets, against retail's reader table (gen_reader_sites.py) and the port's consumer sites."""
    audit = report.get("audit") or {}
    family = {"family": "reader_sites", "title": "Retail reader sites", "measured": False, "findings": []}
    if not audit.get("ran") or "tags_set" not in audit:
        family["summary"] = "not measured: the report lists no tags the mod sets"
        return family
    if not os.path.isfile(ctx.reader_table_path):
        family["summary"] = f"not measured: no reader table ({os.path.relpath(ctx.reader_table_path, ROOT)})"
        return family
    table, consumers = ctx.reader_table(), ctx.consumers()
    findings, attributable = [], 0
    for t in audit["tags_set"]:
        row = table.get((t["class"], t["tag"].lower()))
        if not row or row["attribution"] != "attributable":
            continue
        attributable += 1
        ports = consumers.get((t["class"], t["tag"].lower()), ())
        readers, count = row["readers"], len(ports)
        name, sites = f'{t["class"]}.{t["tag"]}', ", ".join(row["reader_rvas"][:4]) or "none"
        base = {"file": t["first_file"], "line": 0, "tag": name, "retail_readers": readers,
                "port_files": len({path for path, _ in ports}), "port_sites": count}
        if t["state"] == "retail_unused" and row["h"]:
            findings.append({**base, "weight": 8, "kind": "re_conflict",
                             "text": f"{name} is settled as retail-unused, yet {row['h']} retail functions read it with high "
                                     f"confidence ({sites}): check the docs/re answer"})
        elif t["state"] in CONSUMED and readers >= READS_MORE and readers >= 2 * max(count, 1):
            findings.append({**base, "weight": 3 + min(readers / max(count, 1), 20) / 4, "kind": "retail_reads_more",
                             "text": f"{name}: retail reads it in {readers} functions with high confidence ({sites}), the port in {count} sites; "
                                     f"set {t['uses']} times (base and mod files)"})
        elif t["state"] in CONSUMED and readers == 0 and row["m"] == 0 and row["l"] == 0 and row["addr"] == 0 and row["absence"] == "ok":
            findings.append({**base, "weight": 2, "kind": "port_reads_unread",
                             "text": f"{name}: the port reads it ({count} sites) but no retail function reads it or takes its "
                                     f"address outside the parser, constructor and copy: an effect retail may not have"})
        elif t["state"] in GAPS and readers == 0 and row["m"] == 0 and row["l"] == 0 and row["addr"] == 0 and row["absence"] == "ok":
            findings.append({**base, "weight": 1, "kind": "gap_retail_unread",
                             "text": f"{name} ({t['state']}, an honour gap) has no retail reader either: a candidate for "
                                     f"retail-unused once docs/re confirms"})
    findings.sort(key=lambda f: (-f["weight"], f["tag"]))
    family.update(measured=True, findings=findings,
                  summary=f"{len(findings)} of {len(audit['tags_set'])} tags the mod sets differ from retail's readers "
                          f"({attributable} attributable in the reader table)")
    return family


def coverage_family(report: dict, ctx: Context) -> dict:
    return run_coverage.coverage_family(report, ctx.coverage)


def sweep_family(report: dict, ctx: Context) -> dict:
    return sweep.sweep_family(report, ctx.sweeps)


def runtime_family(report: dict, ctx: Context) -> dict:
    """Aggregate live observations independently of the static inventory, including standalone sweeps."""
    tables = {"binding_gaps": ("binding_gap", 4), "binding_rejections": ("binding_rejection", 4),
              "perception_failures": ("perception_failure", 3), "command_rejections": ("command_rejection", 2),
              "invariant_skips": ("invariant_skip", 1)}
    groups = {}
    measured = 0
    for doc in ctx.coverage.docs + ctx.sweeps.docs:
        if not ("compat_issues" in doc or any(key in doc for key in tables)):
            continue
        measured += 1
        for table, (kind, weight) in tables.items():
            for row in doc.get(table, []):
                reason = row.get("effect") or row.get("reason", "")
                if row.get("ability"):
                    reason += " (ability " + row["ability"] + ")"
                key = kind, row["name"], reason
                finding = groups.setdefault(key, dict(kind=kind, name=row["name"], reason=reason, hits=0,
                                                      weight=weight, file="", line=0))
                finding["hits"] += row["count"]
        for issue in doc.get("compat_issues", []):
            key = issue["kind"], issue["subject"], issue["source"]
            weight = 5 if issue["kind"] in ("script_error", "script_runaway") or issue["severity"] == "error" else 3
            if issue.get("retail_equivalent") or issue["severity"] == "info":
                weight = 1
            finding = groups.setdefault(key, dict(kind=issue["kind"], name=issue["subject"], file=issue["source"],
                                                  reason=issue["detail"], line=0, weight=weight, hits=0))
            finding["weight"] = max(finding["weight"], weight)
            finding["hits"] += issue["count"]
    findings = sorted(groups.values(), key=lambda x: (-x["weight"], -x["hits"], x["kind"], x["name"], x["file"], x["reason"]))
    for x in findings:
        why = f' ({x["reason"]})' if x["reason"] and x["reason"] != x["name"] else ""
        x["text"] = f'{x["name"]}{why}, {x["hits"]} occurrence(s)'
    summary = f"{len(findings)} live leads in {measured} run(s)" if measured else "not measured: no runtime telemetry"
    return dict(family="runtime_telemetry", title="Runtime telemetry", measured=bool(measured), findings=findings, summary=summary)


# One function per family: (report, Context) -> {family, title, measured, summary, findings [{weight, file, line, kind,
# text, ...}]}; line 0 = the finding names a file, not a line. In the order audit.json and audit.md list them: the
# families that ran the mod first (the directed sweep found the one real bug of #1857's TR audit), then the static ones,
# the call shapes (a call site whose result or count differs from retail's) before the value census, the reader sites
# and the quirk comments (none of whose TR findings was a port bug).
FAMILIES = {"sweep": sweep_family, "runtime_telemetry": runtime_family, "run_coverage": coverage_family,
            "call_shapes": call_shapes_family, "value_census": census_family, "reader_sites": reader_family,
            "quirk_comments": quirk_family}

# The directed sweep's tiers (#1860): Lua and load errors, then a type that crashed, threw, was not created or left the
# map, then the other invariants.
SWEEP_TIER = {"lua": 0, "script": 0, "story_lua": 0, "story_start": 1, "crash": 1, "exception": 1, "created": 1, "finite": 1}
SHOWN_SUBJECTS = 8  # limit: subjects a grouped finding's text names (audit.json lists them all)


def split_lua(x: dict) -> list[dict]:
    """A swept type's finding -> one finding per object-script error it raised (a signature of its own), and the
    type's other failed invariants, if any, as the type's finding."""
    lua = x.get("lua") or []
    if not lua:
        return [x]
    out = []
    for key in lua:
        script, stage, text = sweep.script_error(key)
        where = re.match(r"(.+?\.lua):(\d+):", text, re.I)
        out.append({"weight": sweep.SCRIPT_WEIGHT.get(stage, sweep.WEIGHT["lua"]), "kind": "lua", "file": where[1] if where else x["file"],
                    "line": int(where[2]) if where else x["line"], "name": x["name"], "sweep": x.get("sweep", ""),
                    "error": text, "text": f'{text} ({stage}): {x["name"]} ({x.get("sweep", "")}, script {script})'})
    remaining = [(f, text) for f, text in zip(x["failed"], x["diagnostics"]) if sweep.invariant(f) != "lua"]
    if remaining:
        rest, details = map(list, zip(*remaining))
        names = sorted({sweep.invariant(f) for f in rest}, key=lambda k: sweep.ORDER.get(k, len(sweep.ORDER)))
        out.append(dict(x, weight=max(sweep.WEIGHT.get(k, 1) for k in names), kind=names[0], failed=rest, diagnostics=details, lua=[],
                        text=f'{x["name"]} ({x.get("sweep", "")}): ' + "; ".join(details)
                        + (f' ({x["error"]})' if x.get("error") else "")))
    return out


def signature(family: str, x: dict) -> tuple | None:
    """The root cause a finding shares with others of its family, or None (the finding stands alone): the same error
    text (a sweep's Lua and load errors, a crash's message), the same binding, the same unreached function or event,
    the same comment, the same (class, tag)."""
    kind = x["kind"]
    if family == "sweep":
        if kind in ("lua", "script"):
            return ("lua", norm_text(x.get("error", "")))
        return (kind, norm_text(x["error"])) if x.get("error") else None
    if family == "call_shapes":
        return (kind, x["binding"], x["retail"])
    if family == "run_coverage":  # the runs of code lines of one function in one file
        return (kind, x["file"], x["name"]) if kind == "lines" and x.get("name") else None
    if family == "quirk_comments":
        return (kind, norm_text(x["text"]).lower())
    if family in ("value_census", "reader_sites"):
        return (kind, x.get("class", ""), x["tag"])
    return None


def subject(x: dict) -> str:
    """What one member of a group names: its type or binding, else its file and line."""
    if x.get("name") and x["kind"] != "lines":
        return x["name"]
    return f'{x["file"]}({x["line"]})' if x["line"] else x["file"]


def group_findings(family: dict) -> dict:
    """Findings that share a signature become the heaviest of them with `count` (members, 1 alone) and `subjects`
    (each member's subject, heaviest first). A group stands where its heaviest member stood; within the sweep the
    tiers of SWEEP_TIER lead, then the weight, then the larger group."""
    findings = family["findings"]
    if family["family"] == "sweep":
        findings = [y for x in findings for y in split_lua(x)]
        findings.sort(key=lambda x: (SWEEP_TIER.get(x["kind"], 2), -x["weight"], sweep.ORDER.get(x["kind"], len(sweep.ORDER)),
                                     x["name"].upper()))
    groups: dict = {}
    out = []
    for x in findings:
        key = signature(family["family"], x)
        g = groups.get(key) if key is not None else None
        if g is None:
            g = dict(x, count=0, subjects=[])
            out.append(g)
            if key is not None:
                groups[key] = g
        g["count"] += x.get("count", 1)
        for name in x.get("types") or x.get("events") or x.get("campaigns") or [subject(x)]:
            if name not in g["subjects"]:
                g["subjects"].append(name)
    for g in out:
        if g["count"] > 1:
            n = len(g["subjects"])
            shown = ", ".join(g["subjects"][:SHOWN_SUBJECTS]) + (f" and {n - SHOWN_SUBJECTS} more" if n > SHOWN_SUBJECTS else "")
            g["lead_text"] = g["text"]  # the heaviest member's own text (the ledger's and the corpus's subject)
            g["text"] = f'{g["text"]} [{g["count"]} findings with this cause, {n} subjects: {shown}]'
    if family["family"] == "sweep":
        out.sort(key=lambda x: (SWEEP_TIER.get(x["kind"], 2), -x["weight"], -x["count"]))
    return dict(family, findings=out, subject_count=sum(x["count"] for x in out))


def load_settled(path: str) -> list[dict]:
    """The ledger's entries, checked: a malformed entry stops the audit (ValueError naming it)."""
    with open(path, encoding="utf-8") as f:
        doc = json.load(f)
    if doc.get("schema") != SETTLED_SCHEMA or doc.get("version") != 1:
        raise ValueError(f"{path}: not an {SETTLED_SCHEMA} version 1 document")
    for i, e in enumerate(doc.get("entries", [])):
        where = f'{path}: entry {i + 1} ({e.get("subject", "?")})'
        missing = [k for k in ("family", "subject", "verdict", "evidence", "date") if not e.get(k)]
        if missing:
            raise ValueError(f"{where}: no {', '.join(missing)}")
        if e["family"] not in FAMILIES:
            raise ValueError(f'{where}: family {e["family"]} is not one of {", ".join(FAMILIES)}')
        if e["verdict"] not in VERDICTS:
            raise ValueError(f'{where}: verdict {e["verdict"]} is not one of {", ".join(VERDICTS)}')
        if (e["verdict"] == "port_bug") != isinstance(e.get("issue"), int):
            raise ValueError(f"{where}: a port_bug entry, and only one, names its issue number")
        if e.get("match", "exact") not in ("exact", "contains"):
            raise ValueError(f'{where}: match {e["match"]} is not exact or contains')
        if not isinstance(e.get("types", []), list):
            raise ValueError(f"{where}: types is not a list")
    return doc.get("entries", [])


def finding_subject(family: str, x: dict) -> str:
    """What a ledger entry's `subject` is compared with: the (class, tag) as Class.Tag, the binding, the unreached
    content's name, the error text of a sweep finding (else its type), a comment's text."""
    if family == "value_census":
        return f'{x["class"]}.{x["tag"]}'
    if family == "reader_sites":
        return x["tag"]
    if family == "call_shapes":
        return x["binding"]
    if family == "sweep":
        return x.get("error") or x.get("name", "")
    if family == "runtime_telemetry":
        return x["name"] + (f' ({x["reason"]})' if x["kind"] == "command_rejection" else "")
    if family == "run_coverage":
        if x["kind"] == "ability" and x.get("type"):
            return f'{x["type"]}.{x["name"]}'
        return x.get("name") or x["file"]
    return x.get("lead_text", x["text"]).removeprefix("(script nothing loads) ")  # the comment, as the mod wrote it


def settles(e: dict, family: str, x: dict, setup: str | None) -> bool:
    """A mod_side verdict is about the mods it was reached on: it settles findings of its own setups only. An entry with
    `types` settles a finding only when it names no other type (an error text many scripts can raise)."""
    if e["family"] != family or e.get("kind", x["kind"]) != x["kind"]:
        return False
    if e["verdict"] == "mod_side" and setup not in e.get("setups", []):
        return False
    if "types" in e and not set(x.get("subjects") or [x.get("name", "")]) <= set(e["types"]):
        return False
    subject = finding_subject(family, x)
    if e.get("match") == "contains":
        return norm_text(e["subject"]).lower() in norm_text(subject).lower()
    return e["subject"].lower() == subject.lower()


def apply_settled(families: list[dict], entries: list[dict], setup: str | None) -> list[dict]:
    """Ledger verdicts on the grouped findings: a matches_retail or mod_side finding leaves the ranked list for the
    family's `settled`; a port_bug one stays, with its issue. Returns the stale entries: those the audit of a setup they
    name, with their family measured, matched no finding of."""
    used = set()
    for f in families:
        ranked, settled = [], []
        for x in f["findings"]:
            i = next((i for i, e in enumerate(entries) if settles(e, f["family"], x, setup)), None)
            if i is None:
                ranked.append(x)
                continue
            used.add(i)
            e = entries[i]
            x = dict(x, settled={k: e[k] for k in ("verdict", "issue", "evidence", "date") if k in e})
            if e["verdict"] == "port_bug":
                ranked.append(dict(x, text=f'{x["text"]} (port bug #{e["issue"]})', lead_text=x.get("lead_text", x["text"])))
            else:
                settled.append(x)
        f["findings"], f["settled"] = ranked, settled
    measured = {f["family"] for f in families if f["measured"]}
    return [e for i, e in enumerate(entries)
            if i not in used and setup and setup in e.get("setups", []) and e["family"] in measured]


def family_of(audit: dict, name: str) -> dict:
    return next(f for f in audit["families"] if f["family"] == name)


def stale_inputs(report: dict, ctx: Context) -> list[dict]:
    """Warn on known mismatches only. Older documents without provenance remain usable."""
    warnings = []
    for family, docs in (("run_coverage", ctx.coverage.docs), ("sweep", ctx.sweeps.docs)):
        for doc in docs:
            mismatch = []
            for field, expected in (("build_id", report.get("build_id")),
                                    ("stack_fingerprint", (report.get("stack") or {}).get("fingerprint"))):
                if expected and doc.get(field) and expected != doc[field]:
                    mismatch.append(field)
            if "mods" in report and "mods" in doc:
                if [m["key"] for m in report["mods"]] != [m["key"] for m in doc["mods"]]:
                    mismatch.append("mod order or keys")
                else:
                    for current, saved in zip(report["mods"], doc["mods"]):
                        if (current.get("content_hash") and saved.get("content_hash")
                                and current["content_hash"] != saved["content_hash"]):
                            mismatch.append(f'{current["key"]} content_hash')
            if mismatch:
                warnings.append({"family": family, "run": doc.get("run", ""), "mismatches": mismatch})
    return warnings


def build_audit(report: dict, name: str, ctx: Context | None = None, setup: str | None = None) -> dict:
    """`setup`: the corpus key audited, for the ledger's stale entries (None: none is reported stale)."""
    ctx = ctx or Context()
    families = [group_findings(family(report, ctx)) for family in FAMILIES.values()]
    stale = apply_settled(families, ctx.settled(), setup)
    return {"schema": SCHEMA, "version": VERSION, "name": name, "game": report.get("game", ""), "args": report.get("args", []),
            "mods": [{"key": m.get("key", ""), "name": m.get("name", ""), "version": m.get("version", "")}
                     for m in report.get("mods", [])],
            "finding_count": sum(len(f["findings"]) for f in families),
            "subject_count": sum(f["subject_count"] for f in families),
            "settled_count": sum(len(f["settled"]) for f in families),
            "correlated_leads": comparison.leads(report, families, ctx.coverage.docs),
            "sweep_scope": comparison.sweep_scope(ctx.sweeps.docs),
            "sweep_state": comparison.sweep_state(ctx.sweeps.docs),
            "measurements": comparison.measurements(ctx.sweeps.docs),
            "stale_verdicts": stale,
            "stale_inputs": stale_inputs(report, ctx),
            "check_errors": (report.get("audit") or {}).get("check_errors", []),
            "families": families}


def markdown(audit: dict) -> str:
    lines = [f'# Mod audit: {audit["name"]}', "",
             "Leads where the port may differ from retail in meaning. They change no grade (docs/MODS.md \"Audit\").", "",
             "## Correlated leads", ""]
    for lead in audit["correlated_leads"][:MD_FINDINGS]:
        lines.append(f'- `{lead["subject"]}` — {", ".join(lead["signals"])} ({lead["hits"]} live hits)')
    if not audit["correlated_leads"]:
        lines.append("No overlapping signals.")
    lines += ["", "| Family | Findings | Summary |", "|---|---|---|"]
    for f in audit["families"]:
        n = len(f["findings"])
        shown = (f"{n} ({f['subject_count']} before grouping)" if f["subject_count"] != n else str(n)) if f["measured"] else "not measured"
        lines.append(f'| {f["title"]} | {shown} | {f["summary"]} |')
    if audit["check_errors"]:
        lines += ["", "**Audit checks that failed:** " + "; ".join(audit["check_errors"])]
    if audit["stale_inputs"]:
        lines += ["", "## Stale inputs", "", "These runs were included but differ from the load report.", ""]
        for warning in audit["stale_inputs"]:
            lines.append(f'- {warning["family"]} `{warning["run"]}` differs in {", ".join(warning["mismatches"])}')
    restarts: dict = {}
    for ctx, state in audit["sweep_state"].items():
        for swept, why in state["restarted"].items():
            restarts.setdefault((ctx, *why), []).append(swept)
    if restarts:
        lines += ["", "## Restarted sweeps", "", "These results did not come from the battle a continuous sweep has. A difference from "
                  "another audit is no regression or fix (docs/MODS.md \"Restarted sweeps\").", ""]
        for (ctx, reason, first, after), names in restarts.items():
            lines.append(f"- `{ctx}`: {sweep.RESTART_REASONS[reason]}" + (f" (`{after}`)" if after else "") + (f", from `{first}`" if first else "")
                         + f": {len(names)} result(s): {', '.join(names[:SHOWN_SUBJECTS])}"
                         + (f" and {len(names) - SHOWN_SUBJECTS} more" if len(names) > SHOWN_SUBJECTS else ""))
    for f in audit["families"]:
        if not f["findings"]:
            continue
        lines += ["", f'## {f["title"]}', ""]
        for x in f["findings"][:MD_FINDINGS]:
            where = f'{x["file"]}({x["line"]})' if x["line"] else x["file"]
            if x.get("context"):
                where += f' ({x["context"]})'
            lines.append(f'- **{x["kind"]}** `{where}`: {x["text"]}')
        if len(f["findings"]) > MD_FINDINGS:
            lines.append(f'- ... {len(f["findings"]) - MD_FINDINGS} more in audit.json')
    if audit["settled_count"]:
        lines += ["", "## Settled", "", "Findings the ledger (tools/modaudit/settled.json) settles; they are not ranked above.", ""]
        for f in audit["families"]:
            for x in f["settled"]:
                where = f'{x["file"]}({x["line"]})' if x["line"] else x["file"]
                lines.append(f'- {f["title"]}: **{x["settled"]["verdict"]}** `{where}`: {x["text"]} '
                             f'({x["settled"]["date"]}: {x["settled"]["evidence"]})')
    if audit["stale_verdicts"]:
        lines += ["", "## Stale ledger entries", "",
                  "Entries for this setup that no finding matches any more: the cause is gone, or the entry needs updating.", ""]
        for e in audit["stale_verdicts"]:
            lines.append(f'- {e["family"]} {e.get("kind", "any kind")} `{e["subject"]}`: {e["verdict"]} ({e["date"]})')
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


CORPUS_SCHEMA = "alamo.mod_audit_corpus"
CORPUS_MD_SIGNATURES = 60  # limit: signatures corpus.md lists (corpus.json holds all)


def audit_setup(setup: dict, exe: str, game: str, corpus_root: str, root: str, settled: list[dict]) -> dict:
    """One setup of --all: its audit written to <root>/<name>/, as --setup writes it (an earlier audit there is removed
    first, so a failure leaves none). Raises on failure."""
    name = setup_name(setup["key"]) or safe_name(setup["name"])
    out = os.path.join(root, name)
    for f in ("audit.json", "audit.md"):
        if os.path.exists(os.path.join(out, f)):
            os.remove(os.path.join(out, f))
    report = run_mod_check(exe, game, ["--resolve", setup["arg"], "--corpus-cache", os.path.join(root, ".cache")], out)
    if report is None:
        raise RuntimeError(f"alamo_mod_check wrote no report (see {os.path.join(out, 'check.txt')})")
    folder = sweep.setup_folder(setup["key"])
    ctx = Context(coverage=run_coverage.Coverage.from_corpus(corpus_root, folder), sweeps=sweep.Sweeps.from_corpus(corpus_root, folder),
                  settled=settled)
    audit = build_audit(report, name, ctx, setup["key"])
    write_audit(audit, out)
    return audit


def corpus_summary(results: list[dict]) -> dict:
    """results [{key, name, audit | why}] -> the alamo.mod_audit_corpus document: the setups, and per signature
    (family, kind, subject) the setups with a ranked finding of it, those several setups share first, then by weight."""
    sigs: dict = {}
    setups = []
    for r in results:
        audit = r.get("audit")
        entry = {"key": r["key"], "name": r["name"], "status": "ok" if audit else "failed"}
        if not audit:
            setups.append(dict(entry, why=r["why"]))
            continue
        setups.append(dict(entry, finding_count=audit["finding_count"], settled_count=audit["settled_count"],
                           stale=len(audit["stale_verdicts"]), **comparison.metrics(audit)))
        for f in audit["families"]:
            for x in f["findings"]:
                key = (f["family"], x["kind"], norm_text(finding_subject(f["family"], x)))
                g = sigs.setdefault(key, {"family": key[0], "kind": key[1], "subject": key[2], "weight": 0, "findings": 0,
                                          "setups": [], "example": ""})
                g["weight"] = max(g["weight"], x["weight"])
                g["findings"] += x.get("count", 1)
                if r["key"] not in g["setups"]:
                    g["setups"].append(r["key"])
                    g["example"] = g["example"] or f'{r["name"]}: {x["text"]}'
    order = {f: i for i, f in enumerate(FAMILIES)}
    ranked = sorted(sigs.values(), key=lambda g: (-len(g["setups"]), order[g["family"]], -g["weight"], -g["findings"], g["subject"]))
    return {"schema": CORPUS_SCHEMA, "version": 1, "setups": setups, "signatures": ranked}


def cell(text: str) -> str:
    """Text for a Markdown table cell."""
    return text.replace("|", "\\|")


def corpus_markdown(doc: dict) -> str:
    ok = [x for x in doc["setups"] if x["status"] == "ok"]
    failed = [x for x in doc["setups"] if x["status"] != "ok"]
    shared = [g for g in doc["signatures"] if len(g["setups"]) > 1]
    lines = ["# Mod audit: corpus", "",
             f"{len(ok)} setups audited, {len(failed)} failed; {len(doc['signatures'])} root-cause signatures, {len(shared)} "
             "of them in more than one setup (listed first). Each setup's own audit.md is in build/modaudit/<name>/ "
             '(docs/MODS.md "Audit": corpus mode).', "",
             "| Setup | Findings | Settled | Stale ledger entries |", "|---|---|---|---|"]
    lines += [f'| {cell(x["name"])} (`{x["key"]}`) | {x["finding_count"]} | {x["settled_count"]} | {x["stale"]} |' for x in ok]
    if failed:
        lines += ["", "**Audits that failed:**", ""] + [f'- {x["name"]} (`{x["key"]}`): {x["why"]}' for x in failed]
    lines += ["", "## Signatures", "", "| Setups | Family | Kind | Subject | Weight | Findings |", "|---|---|---|---|---|---|"]
    for g in doc["signatures"][:CORPUS_MD_SIGNATURES]:
        subject = cell(g["subject"][:120])
        lines.append(f'| {len(g["setups"])} | {g["family"]} | {g["kind"]} | `{subject}` | {g["weight"]:.3g} | {g["findings"]} |')
    if len(doc["signatures"]) > CORPUS_MD_SIGNATURES:
        lines.append(f'\n... {len(doc["signatures"]) - CORPUS_MD_SIGNATURES} more in corpus.json')
    return "\n".join(lines) + "\n"


def run_all(exe: str, game: str, corpus_root: str, root: str, previous: dict | None = None) -> int:
    os.makedirs(root, exist_ok=True)
    try:  # a malformed ledger or no mod list stops the run: every setup would fail the same way
        settled = load_settled(SETTLED)
        setups = installed_setups(exe, game, root)
    except (OSError, ValueError, RuntimeError, KeyError) as e:
        print(f"run_audit --all: {e}", file=sys.stderr)
        return 2
    results = []
    for i, setup in enumerate(setups, 1):
        print(f"run_audit --all: [{i}/{len(setups)}] {setup['key']} ({setup['name']})", flush=True)
        try:
            results.append(dict(setup, audit=audit_setup(setup, exe, game, corpus_root, root, settled)))
        except Exception as e:  # noqa: BLE001 - one setup's failure (an odd report included) is listed; the rest go on
            results.append(dict(setup, why=f"{type(e).__name__}: {e}"))
    doc = corpus_summary(results)
    if previous:
        comparison.write_diff(previous, doc, root, finding_subject)
    with open(os.path.join(root, "corpus.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(doc, f, indent=2, ensure_ascii=False)
        f.write("\n")
    with open(os.path.join(root, "corpus.md"), "w", encoding="utf-8", newline="\n") as f:
        f.write(corpus_markdown(doc))
    print(f"run_audit --all: {len(setups)} setups, {sum(1 for x in doc['setups'] if x['status'] != 'ok')} failed -> "
          f"{os.path.join(root, 'corpus.md')}")
    return 0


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
    report["audit"]["value_census"] += [
        dict(row("Behavior", "base_unused_token", "consumed"), mod_value="UNIT_AI"),
        row("Fire_Range_Distance", "shape", "consumed") | {"class": "HardPoint"},
        row("Fire_Range_Distance", "sign", "consumed") | {"class": "HardPoint", "values": 4}]
    expanded = census_family(report)["findings"]
    assert expanded[1]["kind"] == "base_unused_token" and "UNIT_AI" in expanded[1]["text"], expanded
    assert [(v["kind"], v["values"]) for v in expanded if v["class"] == "HardPoint"] == [("shape", 1), ("sign", 4)]
    held = dict(row("Damage_Range", "range", "consumed", 2, 9), **{"class": "Absorb_Blaster_Ability"})
    before, after, same = census_family({"audit": {"ran": True, "value_census": [
        held, dict(held, element="Force_Whirlwind_Ability"), dict(held, element="absorb_blaster_ability")]}})["findings"]
    assert "= 40 in <Force_Whirlwind_Ability> on U on U" in after["text"] and after["element"] == "Force_Whirlwind_Ability", after
    assert before["text"] == same["text"] and "<" not in before["text"], before  # no second name for the owner itself
    assert len({(signature("value_census", x), finding_subject("value_census", x)) for x in (before, after, same)}) == 1
    assert not census_family({"audit": {"ran": True}})["measured"]  # a report from before the family
    return family


def selftest(exe: str | None, fixture: str | None, out: str | None) -> int:
    report = {"game": "G", "args": ["MODPATH=M"], "mods": [{"key": "m", "name": "M od", "version": "1"}],
              "audit": {"ran": True, "files_scanned": 3, "check_errors": [], "quirk_comments": [
                  {"file": "A.XML", "line": 4, "kind": "constraint", "phrase": "must be", "text": "must be 1"},
                  {"file": "B.LUA", "line": 9, "kind": "engine", "phrase": "engine bug", "text": "engine bug here"},
                  {"file": "C.XML", "line": 2, "kind": "constraint", "phrase": "must not", "text": "must not be 0"}]}}
    no_tables = Context(reader_table=os.path.join(ROOT, "no such table.tsv"), consumers={})
    audit = build_audit(report, default_name(report), no_tables)
    family = family_of(audit, "quirk_comments")
    assert audit["schema"] == SCHEMA and audit["name"] == "M_od" and audit["finding_count"] == 3
    assert [(x["file"], x["line"]) for x in family["findings"]] == [("B.LUA", 9), ("A.XML", 4), ("C.XML", 2)], family
    assert "| Quirk comments | 3 |" in markdown(audit) and "**engine** `B.LUA(9)`: engine bug here" in markdown(audit)
    selftest_quirks(report, no_tables)
    selftest_grouping()
    selftest_story_groups()
    selftest_settled()
    selftest_corpus()
    selftest_comparison()
    selftest_restarts()
    unmeasured = build_audit({"audit": {"ran": False}}, "base", no_tables)["families"]
    assert not any(f["measured"] for f in unmeasured) and "not measured" in markdown(build_audit({}, "base", no_tables))
    assert "lists no tags" in family_of(audit, "reader_sites")["summary"] and not family_of(audit, "reader_sites")["measured"]
    no_table = family_of(build_audit({"audit": {"ran": True, "tags_set": []}}, "base", no_tables), "reader_sites")
    assert "no reader table" in no_table["summary"] and not no_table["measured"], no_table
    selftest_readers()
    failed = build_audit({"audit": {"ran": True, "check_errors": ["quirk comments: exception: x"]}}, "base", no_tables)
    assert "**Audit checks that failed:** quirk comments: exception: x" in markdown(failed)
    assert setup_name("1125571106") == "Thrawn_s_Revenge" and setup_name("no such setup") is None
    selftest_coverage()
    selftest_telemetry()
    sweep.selftest(None, None)
    census = census_selftest()
    assert [(x["tag"], x["weight"]) for x in census["findings"]] == [
        ("Shield_Points", 5), ("Max_Speed", 2), ("Tactical_Health", 2), ("Ignore_Me", 1)], census
    assert census["findings"][1]["text"] == "GameObjectType.Max_Speed = 40 on U on U: base 1 .. 4 over 9 values (x10) [consumed]"
    shaped = build_audit({"audit": {"ran": True, "call_shapes": {"ran": True, "scripts": 2, "engine_calls": 9, "findings": [
        {"file": "A.LUA", "line": 3, "kind": "range_differs", "binding": "X", "args": 0, "retail": "differs", "use": "dropped", "text": "x"},
        {"file": "A.LUA", "line": 5, "kind": "rejected", "binding": "Y", "args": 2, "retail": "rejects", "use": "dropped", "text": "y"},
        {"file": "A.LUA", "line": 7, "kind": "no_result", "binding": "N", "args": 1, "retail": "unknown", "use": "indexed", "text": "n"},
        {"file": "A.LUA", "line": 8, "kind": "no_result", "binding": "R", "args": 1, "retail": "returns", "use": "used", "text": "r"},
        {"file": "A.LUA", "line": 9, "kind": "extra_result", "binding": "E", "args": 0, "retail": "none", "use": "used", "text": "e"},
        {"file": "B.LUA", "line": 1, "kind": "rejected", "binding": "Z", "args": 3, "retail": "accepts", "use": "used", "text": "z"}]}}},
        "base", no_tables)
    shapes = family_of(shaped, "call_shapes")
    assert shapes["measured"] and [x["binding"] for x in shapes["findings"]] == ["Z", "R", "N", "Y", "E", "X"], shapes
    assert "| Call shapes | 6 | 6 of 9 engine calls in 2 mod scripts" in markdown(shaped)
    cases = [{"file": "PROBE.LUA", "line": i, "kind": k, "binding": b, "retail": "rejects", "use": "dropped",
              "args": n, "text": message} for i, (k, b, n, message) in enumerate([
                  ("rejected", "Add_Objective", 3, "at least 3 arguments"),
                  ("literal_type", "Find_Player", 1, "expected string"),
                  ("rejected", "GameObjectWrapper.Invade", 1, "expected no arguments")], 1)]
    checked = call_shapes_family({"audit": {"call_shapes": {"ran": True, "findings": cases}}})
    assert [(x["binding"], x["args"]) for x in checked["findings"]] == [
        ("Find_Player", 1), ("Add_Objective", 3), ("GameObjectWrapper.Invade", 1)]
    if exe:
        assert fixture and out, "--selftest with --mod-check needs --fixture and --out"
        game = os.path.join(os.path.abspath(fixture), "corruption")  # a relative MODPATH is relative to the game folder
        os.makedirs(out, exist_ok=True)
        local = setup_argument("FixtureMod", installed_setups(exe, game, out))
        assert local.startswith("MODPATH="), local
        assert sweep.check_report(exe, game, "FixtureMod")["stack"]["args"] == [local]
        report = run_mod_check(exe, game, ["--resolve", local], out)
        assert report is not None
        with tempfile.TemporaryDirectory(dir=out) as cache:
            for _ in range(2):  # first the miss, then the hit
                again = run_mod_check(exe, game, ["MODPATH=Mods\\FixtureMod", "--corpus-cache", cache], os.path.join(cache, "run"))
                assert again and again["audit"]["value_census"] == report["audit"]["value_census"]
            assert any(name.startswith("base_census_") for name in os.listdir(cache))
        fixture_table = os.path.join(HERE, "testdata", "reader_sites_fixture.tsv")
        # the port's consumer sites pinned (the real scan changes with the port): Tactical_Health at one site
        consumers = {("GameObjectType", "tactical_health"): {("engine/objects/src/game_object_types.cpp", 1)}}
        canned = run_coverage.Coverage.from_paths([os.path.join(HERE, "testdata", "fixture.coverage.json")])
        write_audit(build_audit(report, default_name(report), Context(reader_table=fixture_table, consumers=consumers,
                                                                       coverage=canned)), out)
        with open(os.path.join(out, "audit.json"), encoding="utf-8") as f:
            families = json.load(f)["families"]
        by_name = {f["family"]: f for f in families}
        found = by_name["quirk_comments"]["findings"]
        assert [x["kind"] for x in found] == ["workaround", "constraint"], found  # the fixture's two, heaviest first
        census = by_name["value_census"]["findings"]
        assert [(x["tag"], x["kind"], x["element"]) for x in census] == [
            ("Walker_Acceleration_Magic_Number", "base_unused", "SpaceUnit")], census
        # the fixture's test table: Tactical_Health read in 3 retail functions and 1 port site, Walker_Acceleration_Magic_Number
        # (stored) in none; Build_Cost_Credits not attributable.
        readers = {x["tag"]: x["kind"] for x in by_name["reader_sites"]["findings"]}
        assert readers == {"GameObjectType.Tactical_Health": "retail_reads_more",
                           "GameObjectType.Walker_Acceleration_Magic_Number": "gap_retail_unread"}, by_name["reader_sites"]
        # run coverage against the canned document (the fixture runs no skirmish): the planted never-called function and
        # never-fielded type, not the function and type the document reached
        cov = by_name["run_coverage"]
        unreached = {(x["kind"], x.get("name")) for x in cov["findings"]}
        assert cov["measured"] and ("function", "Fixture_Lib_Never_Called") in unreached, cov
        assert ("unit_type", "Mod_Unfielded_Frigate") in unreached, cov
        assert not {("function", "Fixture_Lib_Reached"), ("unit_type", "Mod_Corvette"), ("script", None)} & unreached, cov
        assert cov["figures"]["function"] == {"reached": 1, "total": 2} and cov["figures"]["unit_type"] == {"reached": 1, "total": 2}, cov
        assert cov["figures"]["script"] == {"reached": 2, "total": 2}, cov
        with open(os.path.join(out, "audit.md"), encoding="utf-8") as f:
            md = f.read()
        assert "# Mod audit: FixtureMod" in md and "| Quirk comments | 2 |" in md and "## Quirk comments" in md, md
        assert "| Value census | 1 |" in md and "## Value census" in md, md
        assert "| Retail reader sites | 2 |" in md and "## Retail reader sites" in md, md
        checks = run_mod_check(exe, game, ["MODPATH=" + os.path.join(game, "Mods", "FixtureChecks")], os.path.join(out, "checks"))
        assert checks is not None
        found = family_of(build_audit(checks, default_name(checks), no_tables), "call_shapes")["findings"]
        assert [(x["kind"], x["binding"], x["line"]) for x in found] == [
            ("rejected", "Add_Objective", 17), ("no_result", "_MessagePopup", 22)], found
        assert not by_name["sweep"]["measured"] and "no sweep document" in by_name["sweep"]["summary"], by_name["sweep"]
        assert "functions run 1 / 2" in md and "unit types fielded 1 / 2" in md and "## Run coverage" in md, md
    print("run_audit selftest: OK")
    return 0


def selftest_grouping() -> None:
    """#1860: findings with one cause become one, and the families run the mod first."""
    lua = "Data\\Scripts\\Lib.lua:153: bad argument ## to `lower' (string expected, got nil)"
    doc = {"schema": sweep.SWEEP_SCHEMA, "kind": "space", "types": [
        {"type": "A", "failed": ["lua"], "error": "", "lua_texts": [f"Script_One: load: {lua}"]},
        {"type": "B", "failed": ["moved", "lua"], "error": "", "lua_texts": [f"Script_Two: load: {lua}"]},
        {"type": "C", "failed": ["crash"], "error": "the process ended at 0x1234"},
        {"type": "D", "failed": ["fired:D/HP_1"], "error": ""}]}
    report = {"audit": {"ran": True, "quirk_comments": [
        {"file": "A.LUA", "line": 4, "kind": "failure", "phrase": "crash", "text": "this  crashes the game"},
        {"file": "B.LUA", "line": 8, "kind": "failure", "phrase": "crash", "text": "this crashes the game"}],
        "call_shapes": {"ran": True, "scripts": 2, "engine_calls": 4, "findings": [
            {"file": "A.LUA", "line": 3, "kind": "no_result", "binding": "S", "args": 0, "retail": "unknown", "use": "used", "text": "s"},
            {"file": "B.LUA", "line": 5, "kind": "no_result", "binding": "S", "args": 0, "retail": "unknown", "use": "indexed", "text": "s"}]}}}
    ctx = Context(reader_table=os.path.join(ROOT, "no such table.tsv"), consumers={}, sweeps=sweep.Sweeps([doc], "canned"))
    audit = build_audit(report, "grouped", ctx)
    assert [f["family"] for f in audit["families"]] == ["sweep", "runtime_telemetry", "run_coverage", "call_shapes", "value_census", "reader_sites",
                                                        "quirk_comments"], [f["family"] for f in audit["families"]]
    md = markdown(audit)
    assert md.index("| Directed sweep |") < md.index("| Run coverage |") < md.index("| Call shapes |") < md.index("| Quirk comments |")
    mixed = {"kind": "space", "types": [{"type": "D", "failed": ["lua", "fired:D/HP_1"],
             "lua_texts": [f"Script_One: load: {lua}"],
             "weapons": [{"type": "D", "weapon": "HP_1", "silence_reason": "out_of_arc"}]}]}
    assert "out_of_arc" in markdown(build_audit({}, "mixed", Context(sweeps=sweep.Sweeps([mixed]))))
    swept = family_of(audit, "sweep")
    # the Lua error of two scripts is one finding naming both types, ahead of the crash; B's other invariant stays B's
    assert [(x["kind"], x["count"], x["subjects"]) for x in swept["findings"]] == [
        ("lua", 2, ["A", "B"]), ("crash", 1, ["C"]), ("fired", 1, ["D"]), ("moved", 1, ["B"])], swept["findings"]
    first = swept["findings"][0]
    assert (first["file"], first["line"]) == ("Data\\Scripts\\Lib.lua", 153) and "2 subjects: A, B]" in first["text"], first
    assert first["weight"] == sweep.SCRIPT_WEIGHT["load"], first  # a load error weighs as the scripted sweep's does
    assert swept["subject_count"] == 5 and "| Directed sweep | 4 (5 before grouping) |" in md, md
    shapes, quirks = family_of(audit, "call_shapes"), family_of(audit, "quirk_comments")
    assert [(x["binding"], x["count"], x["weight"]) for x in shapes["findings"]] == [("S", 2, 3)], shapes  # the indexed one leads
    assert [(x["file"], x["count"], x["subjects"]) for x in quirks["findings"]] == [("A.LUA", 2, ["A.LUA(4)", "B.LUA(8)"])], quirks
    assert audit["finding_count"] == 6 and audit["subject_count"] == 9, (audit["finding_count"], audit["subject_count"])


def selftest_story_groups() -> None:
    docs = [{"kind": "story", "campaigns": [{"campaign": n, "error": "cannot start"} for n in ("C1", "C2")],
             "events": [{"event": n, "plot": "P", "campaign": "C", "fired": True,
                         "errors": ["story: missing planet", "bad  call at 0x1234"]} for n in ("E1", "E2")]},
            {"kind": "space", "scripts": [{"type": n, "errors": ["A: load: bad script"]} for n in ("U", "V")],
             "types": [{"type": "W", "failed": ["moved"]}]}]
    family = group_findings(sweep.sweep_family({}, sweep.Sweeps(docs, "canned")))
    groups = {x["kind"]: x for x in family["findings"]}
    assert family["subject_count"] == 9, groups
    for k, members in (("script", ["U", "V"]), ("story_start", ["C1", "C2"]), ("story_lua", ["E1", "E2"]),
                       ("story_reward", ["E1", "E2"])):
        assert groups[k]["count"] == 2 and groups[k]["subjects"] == members, groups[k]
    kinds = list(groups)
    assert max(kinds.index(k) for k in ("story_lua", "story_start")) < kinds.index("moved")
    for match, text in (("exact", "bad call at 0x#"), ("contains", "bad call")):
        assert settles(dict(family="sweep", verdict="matches_retail", subject=text, match=match), "sweep", groups["story_lua"], None)
    audits = [{"key": k, "name": k, "audit": dict(families=[family], finding_count=5, settled_count=0, stale_verdicts=[])}
              for k, family in (("one", family), ("two", dict(family, findings=[dict(groups["story_lua"], name="Other")])))]
    assert corpus_summary(audits)["signatures"][0]["subject"] == "bad call at 0x#"
    assert setup_argument("Local", [{"key": "Local", "arg": r"MODPATH=Mods\Local"}]) == r"MODPATH=Mods\Local"


def selftest_settled() -> None:
    """#1868: a settled finding leaves the ranked list, a port bug keeps its rank with its issue, an entry of the
    audited setup that matches nothing is stale, and the checked-in ledger is well formed."""
    report = {"audit": {"ran": True, "quirk_comments": [
        {"file": "A.LUA", "line": 4, "kind": "failure", "phrase": "crash", "text": "Find_Player on a missing faction crashes"},
        {"file": "B.LUA", "line": 8, "kind": "engine", "phrase": "engine bug", "text": "an engine bug nobody checked"}],
        "call_shapes": {"ran": True, "scripts": 1, "engine_calls": 2, "findings": [
            {"file": "A.LUA", "line": 3, "kind": "no_result", "binding": "S", "args": 0, "retail": "unknown", "use": "used", "text": "s"}]}}}
    day = {"evidence": "e", "date": "2026-12-17", "setups": ["1"]}
    ledger = [dict(day, family="quirk_comments", subject="find_player ON A MISSING", match="contains", verdict="mod_side"),
              dict(day, family="call_shapes", kind="no_result", subject="S", verdict="port_bug", issue=7),
              dict(day, family="quirk_comments", subject="a comment the mod dropped", verdict="matches_retail"),
              dict(day, family="sweep", subject="x", verdict="matches_retail")]  # sweep not measured: never stale
    ctx = Context(reader_table=os.path.join(ROOT, "no such table.tsv"), consumers={}, settled=ledger)
    audit = build_audit(report, "settled", ctx, setup="1")
    quirks, shapes = family_of(audit, "quirk_comments"), family_of(audit, "call_shapes")
    assert [x["file"] for x in quirks["findings"]] == ["B.LUA"] and quirks["settled"][0]["settled"]["verdict"] == "mod_side", quirks
    assert shapes["findings"][0]["text"] == "s (port bug #7)" and shapes["findings"][0]["settled"]["issue"] == 7, shapes
    assert [e["subject"] for e in audit["stale_verdicts"]] == ["a comment the mod dropped"], audit["stale_verdicts"]
    assert audit["finding_count"] == 2 and audit["settled_count"] == 1, audit
    md = markdown(audit)
    assert "## Settled" in md and "**mod_side** `A.LUA(4)`" in md and "## Stale ledger entries" in md, md
    other = build_audit(report, "other", ctx, setup="2")
    assert other["stale_verdicts"] == [] and other["settled_count"] == 0, other  # another setup: neither stale nor mod_side
    # Only the script-specific #2014 error is settled for Vermel. The generic filter error
    # also occurs in unrelated scripts (#2659) and must remain visible.
    raised = ["GenericGameObject: SCRIPT ERROR: FindAllObjectsOfType -- unknown filter parameter #.",
              "GenericGameObject: thread error: thread # (main): ...\\ability-ceasefire\\Ability_Ceasefire.lua:67: "
              "bad argument ## to `ipairs' (table expected, got nil)"]
    for types, ranked, settled in ((["Vermel_Ascian"], 1, 1), (["Vermel_Ascian", "Other"], 2, 0)):
        doc = {"schema": sweep.SWEEP_SCHEMA, "kind": "space", "types": [
            {"type": t, "failed": ["lua"], "error": "", "lua_texts": raised} for t in types]}
        fam = group_findings(sweep.sweep_family({}, sweep.Sweeps([doc], "canned")))
        apply_settled([fam], load_settled(SETTLED), "1125571106")
        assert (len(fam["findings"]), len(fam["settled"])) == (ranked, settled), fam
        assert any("unknown filter parameter" in x["error"] for x in fam["findings"]), fam
    bad = os.path.join(tempfile.mkdtemp(prefix="run_audit_settled_"), "settled.json")
    for entry, why in ((dict(day, family="sweep", subject="x", verdict="port_bug"), "names its issue number"),
                       (dict(day, family="nope", subject="x", verdict="mod_side"), "family nope"),
                       (dict(day, family="sweep", subject="x", verdict="fine"), "verdict fine")):
        with open(bad, "w", encoding="utf-8") as f:
            json.dump({"schema": SETTLED_SCHEMA, "version": 1, "entries": [entry]}, f)
        try:
            load_settled(bad)
            raise AssertionError(f"accepted {entry}")
        except ValueError as e:
            assert why in str(e), e
    shutil.rmtree(os.path.dirname(bad))
    assert load_settled(SETTLED), "the checked-in ledger has entries"


def selftest_comparison() -> None:
    report = {"audit": {"ran": True, "call_shapes": {"ran": True, "findings": [
        dict(file="A.lua", line=1, kind="no_result", binding="Foo", args=0, retail="returns", use="used", text="bad")]},
        "run_inventory": {"ran": True, "types": [dict(kind="unit", name="A", element="Ship", file="A.xml", line=1, refs=1)]}},
        "bindings": {"unconsumed": [dict(name="Object.Foo", first_script="A.lua"), dict(name="Bar", first_script="B.lua")]}}
    def example(name, speed, reached):
        doc = {"kind": "space", "types": [{"type": "A", "speed": {"measured": speed, "expected": 3}, "failed": [name]}]}
        cov = {"bindings": [{"name": "Object.Foo", "count": 1000}], "objects_created": [{"type": "A"}] if reached else []}
        ctx = Context(consumers={}, sweeps=sweep.Sweeps([doc]), coverage=run_coverage.Coverage([cov]), settled=[])
        return build_audit(report, "demo", ctx, "s")
    old, new = example("speed", 7, True), example("moved", 2, False)
    values = comparison.measurements([{"kind": "space", "map": m, "types": [{"type": "A", "speed": {"measured": i}}]}
                                      for i, m in enumerate(("arena", "skirmish"))])
    assert values == {"space/arena/A/speed": 0, "space/skirmish/A/speed": 1}
    absent = build_audit(report, "demo", Context(consumers={}, settled=[]))
    with tempfile.TemporaryDirectory() as folder:
        comparison.write_diff(old, absent, folder, finding_subject)
        with open(os.path.join(folder, "diff.json"), encoding="utf-8") as f:
            assert not json.load(f)["resolved"]
    for mode, unit in (("land", "A"), ("space", "B")):
        run = sweep.Sweeps([{"kind": mode, "types": [{"type": unit, "failed": []}]}])
        other = build_audit(report, "demo", Context(sweeps=run, settled=[]))
        with tempfile.TemporaryDirectory() as folder:
            comparison.write_diff(old, other, folder, finding_subject)
            with open(os.path.join(folder, "diff.json"), encoding="utf-8") as f:
                assert not json.load(f)["resolved"], (mode, unit)
    assert new["correlated_leads"][0]["hits"] == 1000
    assert not any(x["subject"] == "Foo" for x in new["correlated_leads"]), new["correlated_leads"]
    shots = comparison.measurements([{"kind": "land", "types": [
        {"type": "A", "speed": {"measured": 3, "least": 1}, "weapons": [
            {"type": "A", "weapon": "W", "sustained_interval": {"measured": 13}}]}]}])
    assert shots == {"land/A/speed": 3, "land/A/speed/least": 1, "land/A/A/W/sustained_interval": 13}, shots
    assert any(x["subject"] == "A" for x in new["correlated_leads"])
    assert "## Correlated leads" in markdown(new)
    gap = {"class": "Unit", "tag": "Speed", "type": "A"}
    sources = comparison.leads({"honour_gaps": [gap], "audit": {"value_census": [gap]}}, [
        {"family": "reader_sites", "findings": [dict(tag="Unit.Speed", subjects=[], weight=2)]},
        {"family": "runtime_telemetry", "findings": [dict(name="A", weight=4)]}],
        [{"objects_created": [{"type": "a", "count": 3}]}])
    assert {x["subject"]: x["hits"] for x in sources} == {"A": 3, "Unit.Speed": 3}
    assert any("runtime_telemetry" in x["signals"] for x in sources)
    new["stale_verdicts"].append(dict(family="sweep", subject="B"))
    for previous, current in ((old, new), (corpus_summary([dict(key="s", name="demo", audit=old)]),
                                          corpus_summary([dict(key="s", name="demo", audit=new)]))):
        with tempfile.TemporaryDirectory() as folder:
            comparison.write_diff(previous, current, folder, finding_subject)
            with open(os.path.join(folder, "diff.json"), encoding="utf-8") as f:
                delta = json.load(f)
            assert any(x["kind"] == "moved" for x in delta["new"])
            assert [x["kind"] for x in delta["resolved"]] == ["speed"]
            assert delta["coverage"][0]["reached"] == -1, delta
            assert delta["shifts"][0]["before"] == 7 and delta["shifts"][0]["after"] == 2
            assert delta["newly_stale"][0]["subject"] == "B"
            with open(os.path.join(folder, "diff.md"), encoding="utf-8") as f:
                assert "speed" in f.read()


def selftest_restarts() -> None:
    """#2560: a result from a restarted battle never reads as a regression or a fix, in an audit's diff or a corpus's."""
    def result(name, failed="", speed=3, lua=()):
        return {"type": name, "speed": {"measured": speed, "expected": 3}, "failed": [failed] if failed else [], "error": "", "lua_texts": list(lua)}

    def audit(types, reached=("Before", "Gun", "After"), **fields):
        doc = dict({"kind": "space", "map": "M", "batch": 25, "restarts": [], "types": types}, **fields)
        cov = {"objects_created": [{"type": t} for t in reached], "binding_rejections": [dict(name=f"Call_{len(reached)}", reason="refused", count=1)]}
        report = {"audit": {"ran": True, "run_inventory": {"ran": True, "types": [
            dict(kind="unit", name=t, element="Ship", file="A.xml", line=1, refs=1) for t in ("Before", "Gun", "After")]}}}
        return build_audit(report, "demo", Context(consumers={}, sweeps=sweep.Sweeps([doc]), coverage=run_coverage.Coverage([cov]), settled=[]), "s")

    def compare(before, after):
        out = []
        for previous, current in ((before, after), [corpus_summary([dict(key="s", name="demo", audit=x)]) for x in (before, after)]):
            with tempfile.TemporaryDirectory() as folder:
                comparison.write_diff(previous, current, folder, finding_subject)
                with open(os.path.join(folder, "diff.json"), encoding="utf-8") as f:
                    delta = json.load(f)
                with open(os.path.join(folder, "diff.md"), encoding="utf-8") as f:
                    delta["md"] = f.read()
                delta["new"], delta["resolved"] = ([(x["family"], x["subject"]) for x in delta[k]] for k in ("new", "resolved"))
                delta["shifts"] = [x["subject"] for x in delta["shifts"]]
                delta["not_comparable"] = sorted((x["change"], x.get("family", ""), x["subject"]) for x in delta["not_comparable"])
                out.append(delta)
        return out

    error = "Boom.lua:3: a nil value"
    lua = [f"Boom: load: {error}"]
    full = audit([result("Before"), result("Gun"), result("After", "moved"), result("Next")])
    crash = [{"reason": "crash", "first": "After", "after": "Gun", "affected": ["After"]}]
    changed = [result("Before", speed=2), result("Gun", "crash"), result("After", "speed", 1, lua), result("Next", "damage")]
    resumed = audit(changed, ("Before", "After"), restarts=crash)
    shared = audit([result("Before", "lua", lua=lua)] + changed[1:], restarts=crash)
    for delta in compare(full, resumed):
        assert ("sweep", "Next") in delta["new"] and ("sweep", "Gun") in delta["new"], delta  # the crash itself is evidence
        assert not any(s in ("After", error) for _, s in delta["new"] + delta["resolved"]), delta
        assert not any(f in ("run_coverage", "runtime_telemetry") for f, _ in delta["new"] + delta["resolved"]), delta
        assert {("new", "sweep", "After"), ("new", "sweep", error), ("resolved", "sweep", "After"),
                ("shift", "", "space/M/After/speed")} <= set(delta["not_comparable"]), delta
        assert any(x[:2] == ("new", "run_coverage") for x in delta["not_comparable"]), delta
        assert any(x[1] == "runtime_telemetry" for x in delta["not_comparable"]), delta
        assert delta["shifts"] == ["space/M/Before/speed"] and all(x["restarted"] for x in delta["coverage"]) and delta["coverage"], delta
        assert "## Not comparable" in delta["md"] and "(restarted sweep)" in delta["md"], delta["md"]
    assert all(("sweep", error) in d["new"] for d in compare(full, shared)), "a clean type raised it too"
    # a group that ended the process lost its other findings and its coverage, not fixed them
    last = audit([result("Before", "moved"), result("Gun")]), audit([result("Before", "crash"), result("Gun")], ("Gun",))
    for delta in compare(*last):
        assert delta["new"] == [("sweep", "Before")] and not delta["resolved"], delta
    for delta in compare(*reversed(last)):
        assert not delta["new"] and delta["resolved"] == [("sweep", "Before")], delta
    assert all(("sweep", error) not in d["resolved"] for d in compare(resumed, full))
    for delta in compare(resumed, audit(changed, ("Before", "After"), restarts=crash)):
        assert not delta["new"] and not delta["not_comparable"], delta
    # two sweeps that lost the same group met the same battles: what changed there is a change
    assert all(("sweep", "After") in d["resolved"] for d in compare(
        resumed, audit(changed[:2] + [result("After")] + changed[3:], restarts=crash)))
    for reason in ("inputs", "unrecorded"):  # nothing says what state those had, on either side
        mixed = [{"reason": reason, "first": "", "after": "", "affected": ["After"]}]
        assert all(("sweep", "After") not in d["resolved"] for d in compare(audit(changed, restarts=mixed), audit(changed[:2], restarts=mixed)))
    for delta in compare(full, audit(changed, batch=10)):  # another --sweep-batch: other battles for every type
        assert delta["new"] == [("sweep", "Gun")] and not delta["resolved"] and not delta["shifts"], delta
    md = markdown(resumed)
    assert "## Restarted sweeps" in md and "after a group ended the process (`Gun`), from `After`: 1 result(s): After" in md, md
    assert "Restarted sweeps" not in markdown(full)
    # documents from before `restarts`: a crash still tells which results met another battle
    old = {"kind": "space", "map": "M", "types": changed}
    assert comparison.sweep_state([old]) == {"space/M/types": {"batch": None, "crashed": ["Gun"], "restarted": {
        "After": ["unrecorded", "", ""], "Next": ["unrecorded", "", ""]}}}
    events = [dict(campaign=c, event=e, failed=f) for c, e, f in (("A", "One", []), ("A", "Two", ["crash"]), ("B", "Three", []))]
    assert set(comparison.sweep_state([{"kind": "story", "events": events}])["story/events"]["restarted"]) == {"One"}
    before = {k: v for k, v in full.items() if k != "sweep_state"}  # an audit from before it is taken as continuous
    assert all(("sweep", "Next") in d["new"] and ("sweep", "After") not in d["new"] for d in compare(before, resumed))


def selftest_corpus() -> None:
    """#1870: a signature two setups share ranks above one setup's, and a failed setup is listed with its reason."""
    def audit(*findings):
        fam = {"family": "value_census", "title": "Value census", "measured": True, "summary": "", "settled": [],
               "findings": [dict(x, file="F", line=1, text=x["tag"], count=1) for x in findings]}
        return {"finding_count": len(findings), "settled_count": 0, "stale_verdicts": [], "families": [fam]}
    heavy = {"weight": 5, "kind": "range", "class": "C", "tag": "Heavy"}
    shared = {"weight": 2, "kind": "range", "class": "C", "tag": "Shared"}
    doc = corpus_summary([{"key": "1", "name": "One | HD", "audit": audit(heavy, shared)},
                          {"key": "2", "name": "Two", "audit": audit(dict(shared, weight=3))},
                          {"key": "3", "name": "Three", "why": "RuntimeError: alamo_mod_check wrote no report"}])
    assert [(g["subject"], g["setups"], g["weight"]) for g in doc["signatures"]] == [
        ("C.Shared", ["1", "2"], 3), ("C.Heavy", ["1"], 5)], doc["signatures"]
    import track_shared
    track_shared.selftest()
    md = corpus_markdown(doc)
    assert "2 setups audited, 1 failed" in md and "- Three (`3`): RuntimeError: alamo_mod_check wrote no report" in md, md
    assert md.index("C.Shared") < md.index("C.Heavy") and "| One \\| HD (`1`) | 2 |" in md, md


def selftest_quirks(report: dict, ctx: Context) -> None:
    """A comment in a script no entry script names and no run loaded ranks below every comment in a loaded one."""
    unused = dict(report, lua={"unused_scripts": [{"path": "B.LUA"}]})
    family = quirk_family(unused, ctx)
    assert [(x["file"], x["loaded"]) for x in family["findings"]] == [("A.XML", True), ("C.XML", True), ("B.LUA", False)], family
    assert "1 of them in a script nothing loads" in family["summary"], family["summary"]
    ran = Context(reader_table=ctx.reader_table_path, consumers={}, coverage=run_coverage.Coverage(
        [{"schema": run_coverage.COVERAGE_SCHEMA, "scripts": [{"path": "b.lua", "lines": [1]}]}]))
    assert quirk_family(unused, ran)["findings"][0]["file"] == "B.LUA"  # a run loaded it
    comments = [dict(file="a.lua", line=1, kind="failure", phrase="bug", text="bug one"),
                dict(file="b.lua", line=2, kind="failure", phrase="bug", text="bug two", reachable=False, context="Find_Player")]
    backup = {"audit": {"ran": True, "quirk_comments": comments}}
    assert not quirk_family(backup, ctx)["findings"][1]["loaded"]
    assert quirk_family(backup, ran)["findings"][0]["context"] == "Find_Player"


def selftest_telemetry() -> None:
    doc = {"compat_issues": [{"kind": "script_runaway", "subject": "Loop", "severity": "warning", "source": "A.lua",
                              "detail": "budget exceeded", "count": 2}],
           "binding_gaps": [{"name": "Wrapper.Fire", "count": 8, "effect": "partial"}],
           "binding_rejections": [{"name": "Find_Player", "count": 1, "reason": "expected string"}],
           "perception_failures": [{"name": "Missing", "reason": "nil", "count": 3}]}
    swept = {"command_rejections": [{"name": "SetUnitAbilityMode", "reason": "not allowed", "ability": "7", "count": 1}]}
    ctx = Context(coverage=run_coverage.Coverage([doc, doc]), sweeps=sweep.Sweeps([swept]))
    audit = build_audit({}, "live", ctx)
    family = family_of(audit, "runtime_telemetry")
    assert family["measured"] and len(family["findings"]) == 5, family
    assert family["findings"][0]["kind"] == "script_runaway", family
    assert next(x for x in family["findings"] if x["name"] == "Wrapper.Fire")["hits"] == 16
    md = markdown(audit)
    assert "## Runtime telemetry" in md and "expected string" in md and "not allowed" in md, md
    assert not family_of(build_audit({}, "legacy", Context(coverage=run_coverage.Coverage([{}]))), "runtime_telemetry")["measured"]


def selftest_coverage() -> None:
    """The run coverage family on a canned inventory and documents: not measured without either, reached / total per
    kind, unreached items heaviest first, a line two functions share left out."""
    inv = {"ran": True, "scripts": [
        {"file": "DATA\\SCRIPTS\\A.LUA", "functions": [
            {"line": 0, "name": "(main chunk)", "lines": [1, 4, 8]},
            {"line": 2, "name": "Ran", "lines": [3, 4]},
            {"line": 5, "name": "Partly", "lines": [6, 7, 8]},  # 8: the main chunk's closure line
            {"line": 9, "name": "OneLine", "lines": [9]}]},
        {"file": "DATA\\SCRIPTS\\NEVER.LUA", "functions": [
            {"line": 0, "name": "(main chunk)", "lines": [1]}, {"line": 2, "name": "F", "lines": [3]}]}],
        "calls": [{"name": "Find_First_Object", "method": False, "sites": 4, "file": "DATA\\SCRIPTS\\A.LUA", "line": 3},
                  {"name": "Activate_Ability", "method": True, "sites": 2, "file": "DATA\\SCRIPTS\\A.LUA", "line": 6}],
        "types": [{"name": "Fielded", "element": "SpaceUnit", "kind": "unit", "file": "U.XML", "line": 2, "refs": 0,
                   "abilities": ["SPOILER"], "hardpoints": ["HP_A"]},
                  {"name": "Idle", "element": "SpaceUnit", "kind": "unit", "file": "U.XML", "line": 9, "refs": 3,
                   "abilities": ["SPOILER"], "hardpoints": []},
                  {"name": "Bolt", "element": "Projectile", "kind": "projectile", "file": "P.XML", "line": 1, "refs": 2,
                   "abilities": [], "hardpoints": []},
                  {"name": "HP_A", "element": "HardPoint", "kind": "hardpoint", "file": "H.XML", "line": 1, "refs": 1,
                   "abilities": [], "hardpoints": []}],
        "story_events": [{"plot": "STORY_A.XML", "event": "Start", "file": "S.XML", "line": 2},
                         {"plot": "STORY_A.XML", "event": "Never", "file": "S.XML", "line": 5}]}
    doc = {"schema": run_coverage.COVERAGE_SCHEMA, "scripts": [{"path": "Data\\Scripts\\a.lua", "lines": [1, 3, 4, 6, 8]}],
           "bindings": [{"name": "Find_First_Object", "count": 9}], "objects_created": [{"mode": "space", "type": "FIELDED", "count": 1}],
           "ability_events": [{"type": "FIELDED", "ability": "SPOILER", "event": "Activated", "count": 1}],
           "weapon_fires": [{"type": "FIELDED", "weapon": "HP_A", "count": 5}], "projectiles": [{"type": "Bolt", "count": 5}],
           "story_events": [{"plot": "Story_A.xml", "event": "Start", "event_type": "STORY_ELAPSED", "count": 1}]}
    report = {"audit": {"ran": True, "run_inventory": inv}}
    family = run_coverage.coverage_family(report, run_coverage.Coverage([doc], "canned"))
    figures = {k: (v["reached"], v["total"]) for k, v in family["figures"].items()}
    assert figures == {"script": (1, 2), "function": (2, 4), "lines": (5, 9), "binding": (1, 2), "unit_type": (1, 2),
                       "projectile": (1, 1), "ability": (1, 2), "hardpoint": (1, 1), "story_event": (1, 2)}, figures
    found = [(x["kind"], x.get("name")) for x in family["findings"]]
    assert found == [("script", None), ("unit_type", "Idle"), ("function", "OneLine"), ("ability", "SPOILER"),
                     ("binding", "Activate_Ability"), ("lines", "Partly"), ("story_event", "Never")], found
    assert family["findings"][5]["text"] == "lines 7-7 of Partly never ran (1 code lines)", family["findings"][5]
    assert "functions run 2 / 4" in family["summary"] and family["summary"].startswith("1 run(s) from canned: "), family
    assert finding_subject("run_coverage", family["findings"][3]) == "Idle.SPOILER"
    inv["scripts"].append(dict(file="Backup.lua", reachable=False, functions=[]))
    inv["calls"] += [dict(name=f"{cls}.Get_Name", method=True, file="a.lua", line=1, sites=1)
                     for cls in ("PlayerWrapper", "GameObjectWrapper")]
    doc["bindings"].append({"name": "PlayerWrapper.Get_Name", "count": 1})
    grouped = run_coverage.coverage_family(report, run_coverage.Coverage([doc]))
    assert grouped["orphan_scripts"] == ["Backup.lua"] and grouped["figures"]["script"]["total"] == 2
    assert [x["name"] for x in grouped["findings"] if x["kind"] == "binding"] == ["Activate_Ability", "GameObjectWrapper.Get_Name"]
    # not measured, never zero: no inventory, no documents, a sweep without the runs stage
    assert not run_coverage.coverage_family({"audit": {"ran": True}}, run_coverage.Coverage([doc]))["measured"]
    with tempfile.TemporaryDirectory() as d:
        os.makedirs(os.path.join(d, "2000-01-01", "KEY"))
        with open(os.path.join(d, "2000-01-01", "KEY", "report.json"), "w", encoding="utf-8") as f:
            f.write("{}")
        checked_only = run_coverage.coverage_family(report, run_coverage.Coverage.from_corpus(d, "KEY"))
        never_swept = run_coverage.coverage_family(report, run_coverage.Coverage.from_corpus(d, "OTHER"))
        for day, run in ((2, "check"), (1, "sweep space"), (1, "old"), (0, "sweep old")):
            folder = os.path.join(d, f"1999-12-{28 + day}", "KEY")
            os.makedirs(folder, exist_ok=True)
            with open(os.path.join(folder, run + ".coverage.json"), "w", encoding="utf-8") as f:
                json.dump({"schema": run_coverage.COVERAGE_SCHEMA, "run": run}, f)
        merged = run_coverage.Coverage.from_corpus(d, "KEY")
        assert [r["run"] for r in merged.docs] == ["check", "sweep space"], merged.docs
        before = {"mods": [{"key": "KEY", "content_hash": "abcd"}], "build_id": "a1"}
        after = {"mods": [{"key": "KEY", "content_hash": "dcba"}], "build_id": "a2"}
        ctx = Context(coverage=run_coverage.Coverage([doc, dict(before, run="skirmish-ai"), after]),
                      sweeps=sweep.Sweeps([dict(after, run="sweep space", build_id="a1")]))
        audit = build_audit(dict(report, **after), "changed", ctx)
        assert len(audit["stale_inputs"]) == 2, audit["stale_inputs"]
        md = markdown(audit)
        assert "Stale inputs" in md and "sweep space" in md and "skirmish-ai" in md and "content_hash" in md, md
    for fam in (checked_only, never_swept):
        assert not fam["measured"] and fam["summary"].startswith("not measured: ") and "figures" not in fam, fam
    assert "without the runs stage" in checked_only["summary"] and "no corpus sweep" in never_swept["summary"]


def selftest_readers() -> None:
    """The reader-site rules on a canned report, table and consumer map."""
    tags = [("Three", "consumed", 3, 1), ("Close", "consumed", 3, 2), ("Unused", "retail_unused", 2, 0),
            ("Nobody", "consumed", 0, 2), ("Gap", "stored", 0, 0), ("GapRead", "stored", 5, 0), ("Shared", "consumed", 9, 0),
            ("MidOnly", "consumed", 0, 2)]
    report = {"audit": {"ran": True, "tags_set": [
        {"class": "C", "tag": t, "state": s, "uses": 1, "entries": 1, "first_file": "X.XML"} for t, s, _, _ in tags]}}
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "table.tsv")
        with open(path, "w", encoding="utf-8") as f:
            f.write("owner\ttag\toffset\tattribution\treaders\th\tm\tl\twrites\taddr\tabsence\treader_rvas\n")
            for t, _, readers, _ in tags:
                attribution = "shared" if t == "Shared" else "attributable"
                m = 2 if t == "MidOnly" else 0  # medium-confidence readers: listed, not counted, yet not "no reader"
                f.write(f"C\t{t}\t0x1000\t{attribution}\t{readers}\t{readers}\t{m}\t0\t0\t0\tok\t{'0x10H' if readers else ''}\n")
        sys.path.insert(0, OBJECT_TOOLS)
        import gen_tag_ledger
        sources = [("engine/file.cpp", '\n'.join(f'read("{tag}");' for tag, _, _, n in tags for _ in range(n)))]
        consumers, _, _ = gen_tag_ledger.find_consumers([("C", t, 0) for t, _, _, _ in tags], sources=sources, by_site=True)
        assert consumers["C", "close"] == {("engine/file.cpp", 2), ("engine/file.cpp", 3)}
        ctx = Context(reader_table=path, consumers=consumers)
        family = reader_family(report, ctx)
    kinds = {x["tag"]: x["kind"] for x in family["findings"]}
    assert kinds == {"C.Three": "retail_reads_more", "C.Unused": "re_conflict", "C.Nobody": "port_reads_unread",
                     "C.Gap": "gap_retail_unread"}, kinds  # Close: 3 < 2 x 2; GapRead: a gap retail reads; Shared: not
    # attributable; MidOnly: only medium-confidence readers, which still say retail reads it
    assert family["findings"][0]["kind"] == "re_conflict"
    assert family["summary"].startswith("4 of 8 tags") and "(7 attributable" in family["summary"], family["summary"]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--mod-check", help="alamo_mod_check executable (default: build/bin)")
    ap.add_argument("--game", default=os.environ.get("ALAMO_FOC_DATA", ""), help="the FoC folder (default: ALAMO_FOC_DATA)")
    ap.add_argument("--diff", help="previous audit.json or (with --all) corpus.json")
    ap.add_argument("--setup", help="a corpus setup key (run_corpus.py --list): its stack, resolved")
    ap.add_argument("--all", action="store_true", help="every installed setup, and build/modaudit/corpus.md")
    ap.add_argument("--report", help="an existing alamo.mod_report JSON document")
    ap.add_argument("--coverage", action="append", default=[],
                    help="an alamo.run_coverage document or a folder of *.coverage.json (repeatable; default with --setup: "
                         "the newest corpus runs and newest directed sweeps)")
    ap.add_argument("--sweep", action="append", default=[],
                    help="an alamo.sweep document or a folder of *.sweep.json (repeatable; default with --setup: the "
                         "setup's newest corpus folder that has one)")
    ap.add_argument("--corpus-root", default=os.path.join(ROOT, "logs", "modcorpus"),
                    help="the corpus runner's out root, for --setup's coverage documents")
    ap.add_argument("--out", help="output folder (default: build/modaudit/<name>)")
    ap.add_argument("--name", help="the audit's name (default: the setup's corpus name or the first mounted mod's)")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--fixture", help="with --selftest: engine/apps/game/testdata/mod_fixture")
    ap.add_argument("mod_args", nargs="*", help="MODPATH=... / STEAMMOD=... arguments")
    a = ap.parse_args()
    if a.selftest:
        return selftest(a.mod_check, a.fixture, a.out)
    previous = None
    if a.diff:
        try:
            with open(a.diff, encoding="utf-8") as f:
                previous = json.load(f)
        except (OSError, ValueError) as e:
            ap.error(str(e))
        allowed = {CORPUS_SCHEMA} if a.all else {SCHEMA}
        if a.report:
            allowed.add(CORPUS_SCHEMA)
        if not isinstance(previous, dict) or previous.get("schema") not in allowed or previous.get("version") != 1:
            ap.error("--diff requires version 1 of " + " or ".join(sorted(allowed)))
    if a.all:
        if not a.game:
            print("run_audit: --all needs --game (or ALAMO_FOC_DATA)", file=sys.stderr)
            return 2
        return run_all(a.mod_check or os.path.join(ROOT, "build", "bin", "alamo_mod_check.exe"), a.game, a.corpus_root,
                       a.out or os.path.join(ROOT, "build", "modaudit"), previous)
    if a.report:
        with open(a.report, encoding="utf-8") as f:
            report = json.load(f)
        if previous and report.get("schema") in (SCHEMA, CORPUS_SCHEMA):
            if report["schema"] != previous["schema"] or report.get("version") != 1:
                ap.error("the two reports must use the same schema and version")
            comparison.write_diff(previous, report, a.out or os.path.join(ROOT, "build", "modaudit"), finding_subject)
            return 0
        if previous and previous["schema"] != SCHEMA:
            ap.error("a load report requires an audit.json baseline")
        name = a.name or default_name(report)
        out = a.out or os.path.join(ROOT, "build", "modaudit", name)
    else:
        mod_args = list(a.mod_args)
        if not a.game or not (a.setup or mod_args):
            ap.print_usage(sys.stderr)
            print("run_audit: needs --report, or --game (or ALAMO_FOC_DATA) and --setup or the mod arguments", file=sys.stderr)
            return 2
        exe = a.mod_check or os.path.join(ROOT, "build", "bin", "alamo_mod_check.exe")
        staging = a.out or tempfile.mkdtemp(prefix="run_audit_", dir=os.path.join(ROOT, "build"))
        if a.setup:
            os.makedirs(staging, exist_ok=True)
            try:
                mod_args = ["--resolve", setup_argument(a.setup, installed_setups(exe, a.game, staging))] + mod_args
            except RuntimeError as e:
                ap.error(str(e))
        report = run_mod_check(exe, a.game, mod_args, staging)
        if report is None:
            return 2
        name = a.name or (setup_name(a.setup) if a.setup else None) or default_name(report)
        out = a.out or os.path.join(ROOT, "build", "modaudit", name)
        if staging != out:  # the name is known only now: the report and the check's output join the audit
            os.makedirs(out, exist_ok=True)
            for f in os.listdir(staging):
                shutil.move(os.path.join(staging, f), os.path.join(out, f))
            os.rmdir(staging)
    if a.coverage:
        coverage = run_coverage.Coverage.from_paths(a.coverage)
    elif a.setup:  # the folder run_corpus.py writes the setup's per-run files to (its setup_file)
        coverage = run_coverage.Coverage.from_corpus(a.corpus_root, re.sub(r"[^A-Za-z0-9_.-]", "_", a.setup))
    else:
        coverage = None
    if a.sweep:
        sweeps = sweep.Sweeps.from_paths(a.sweep)
    elif a.setup:
        sweeps = sweep.Sweeps.from_corpus(a.corpus_root, re.sub(r"[^A-Za-z0-9_.-]", "_", a.setup))
    else:
        sweeps = None
    try:
        audit = build_audit(report, name, Context(coverage=coverage, sweeps=sweeps), a.setup)
    except ValueError as e:  # a malformed ledger entry
        print(f"run_audit: {e}", file=sys.stderr)
        return 2
    if previous:
        comparison.write_diff(previous, audit, out, finding_subject)
    write_audit(audit, out)
    for f in audit["families"]:
        print(f'{f["title"]}: {f["summary"]}')
    for error in audit["check_errors"]:
        print(f"run_audit: an audit check failed: {error}", file=sys.stderr)
    for e in audit["stale_verdicts"]:
        print(f'run_audit: stale ledger entry: {e["family"]} {e["subject"]}', file=sys.stderr)
    print(f"run_audit: {audit['finding_count']} findings, {audit['settled_count']} settled -> {os.path.join(out, 'audit.md')}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
