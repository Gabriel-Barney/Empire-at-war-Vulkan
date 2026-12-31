"""Mod audit family "run_coverage" (docs/MODS.md "Audit"): the mod's own content no corpus run reached.

The load report's `audit.run_inventory` lists what a run can reach (mod_check_inventory.cpp); the alamo.run_coverage
documents of the setup's corpus runs (alamo_headless --audit-out, run_corpus.py) say what the runs did. Merged, they give
per item kind a reached / total figure and the unreached items, the ones more of the mod depends on first.
"""
from __future__ import annotations

import glob
import json
import os
import re

COVERAGE_SCHEMA = "alamo.run_coverage"
# The item kinds in report order: (kind, title, weight of a finding). A script that never loaded and a type never fielded
# weigh most: everything in them is unexercised.
KINDS = (("script", "scripts loaded", 5), ("function", "functions run", 4), ("lines", "code lines run", 2),
         ("binding", "bindings called", 3), ("unit_type", "unit types fielded", 5), ("projectile", "projectile types spawned", 3),
         ("ability", "abilities used", 4), ("hardpoint", "hardpoints fired", 3), ("story_event", "story events fired", 2))


# The ability events that show an ability was used (AbilityEventKind, ability_host.hpp): switched on, a targeted one
# issued or applied, or its effect on (an autofire or passive ability the run never switches on by hand).
USED = frozenset(("Activated", "TargetIssued", "PendingFired", "EffectOn"))


def norm(path: str) -> str:
    return path.replace("/", "\\").upper()


def load_documents(paths: list[str]) -> list[dict]:
    """The alamo.run_coverage documents among `paths` (files, or folders searched for *.coverage.json)."""
    docs = []
    for p in paths:
        files = sorted(glob.glob(os.path.join(p, "**", "*.coverage.json"), recursive=True)) if os.path.isdir(p) else [p]
        for f in files:
            try:
                with open(f, encoding="utf-8") as fh:
                    doc = json.load(fh)
            except (OSError, ValueError):
                continue
            if doc.get("schema") == COVERAGE_SCHEMA:
                docs.append(doc)
    return docs


class Coverage:
    """The run coverage documents the family reads, where they came from, and why there are none."""

    def __init__(self, docs: list[dict] | None = None, source: str = "",
                 why: str = "no run coverage document (give --coverage, or --setup after a corpus sweep with the runs stage)"):
        self.docs, self.source, self.why = docs or [], source, why

    @classmethod
    def from_paths(cls, paths: list[str]) -> "Coverage":
        docs = load_documents(paths)
        return cls(docs, ", ".join(paths), f"no alamo.run_coverage document in {', '.join(paths)}")

    @classmethod
    def from_corpus(cls, out_root: str, setup_folder: str) -> "Coverage":
        """The newest corpus runs and newest directed sweeps, which may be on different dates."""
        dates = sorted((d for d in os.listdir(out_root) if re.fullmatch(r"\d{4}-\d{2}-\d{2}", d)), reverse=True) \
            if os.path.isdir(out_root) else []
        sources, selected = [], []
        needed = {"run", "sweep"}
        checked = False
        for date in dates:
            folder = os.path.join(out_root, date, setup_folder)
            if not os.path.isdir(folder):
                continue
            checked = True
            found = set()
            for doc in load_documents([folder]):
                kind = "sweep" if doc.get("run", "").startswith("sweep ") else "run"
                if kind in needed:
                    found.add(kind)
                    selected.append(doc)
            if found:
                sources.append(folder)
                needed -= found
            if not needed:
                break
        if selected:
            return cls(selected, ", ".join(sources))
        if checked:
            return cls(why="no run coverage document: swept without the runs stage, or no run started")
        return cls(why=f"no corpus sweep of the setup under {out_root}")


class Reached:
    """The union of the documents."""

    def __init__(self, docs: list[dict]):
        self.lines: dict[str, set[int]] = {}
        self.bindings: set[str] = set()
        self.methods: set[str] = set()  # fallback only when the inventory cannot infer the receiver
        self.created: set[str] = set()
        self.activated: set[tuple[str, str]] = set()
        self.hardpoints: set[str] = set()
        self.projectiles: set[str] = set()
        self.story: set[tuple[str, str]] = set()
        for d in docs:
            for s in d.get("scripts", []):
                self.lines.setdefault(norm(s["path"]), set()).update(s["lines"])
            for binding in d.get("bindings", []):
                name = binding["name"].upper()
                self.bindings.add(name)
                if "." in name:
                    self.methods.add(name.rsplit(".", 1)[1])
            self.created.update(o["type"].upper() for o in d.get("objects_created", []))
            self.activated.update((a["type"].upper(), a["ability"].upper()) for a in d.get("ability_events", []) if a["event"] in USED)
            self.hardpoints.update(w["weapon"].upper() for w in d.get("weapon_fires", []))
            self.projectiles.update(p["type"].upper() for p in d.get("projectiles", []))
            self.story.update((os.path.basename(norm(e["plot"])), e["event"].upper()) for e in d.get("story_events", []))


def unreached_runs(code: list[int], ran: set[int]) -> list[tuple[int, int, int]]:
    """The runs of consecutive code lines (in code-line order) none of which ran: (first, last, count)."""
    runs: list[tuple[int, int, int]] = []
    current: list[int] = []
    for line in code:
        if line in ran:
            if current:
                runs.append((current[0], current[-1], len(current)))
            current = []
        else:
            current.append(line)
    if current:
        runs.append((current[0], current[-1], len(current)))
    return runs


def coverage_family(report: dict, cov: Coverage) -> dict:
    """The family from the report's run inventory and the coverage documents; "measured": false without either (never a
    reached figure of zero)."""
    base = {"family": "run_coverage", "title": "Run coverage"}
    inv = (report.get("audit") or {}).get("run_inventory") or {}
    if not inv.get("ran"):
        return dict(base, measured=False, summary="not measured: the report has no run inventory for a mounted mod", findings=[])
    if not cov.docs:
        return dict(base, measured=False, summary=f"not measured: {cov.why}", findings=[])
    docs, source = cov.docs, cov.source
    got = Reached(docs)
    totals = {k: [0, 0] for k, _, _ in KINDS}
    weight = {k: w for k, _, w in KINDS}
    findings: list[dict] = []
    shared: dict[tuple[str, int], int] = {}  # (script, line) -> how many of its functions have code there
    for sc in inv.get("scripts", []):
        for f in sc["functions"]:
            for line in f["lines"]:
                shared[(sc["file"], line)] = shared.get((sc["file"], line), 0) + 1

    def item(kind: str, reached: bool, size: int, file: str, line: int, text: str, **extra) -> None:
        totals[kind][1] += 1
        if reached:
            totals[kind][0] += 1
            return
        findings.append(dict({"weight": weight[kind], "kind": kind, "size": size, "file": file, "line": line, "text": text}, **extra))

    orphans = []
    for s in inv.get("scripts", []):
        if not s.get("reachable", True) and norm(s["file"]) not in got.lines:
            orphans.append(s["file"])
            continue
        ran = got.lines.get(norm(s["file"]), set())
        code = sorted({l for f in s["functions"] for l in f["lines"]})
        named = [f for f in s["functions"] if f["line"]]  # not the main chunk
        item("script", bool(ran), len(code), s["file"], 1, f"never loaded ({len(code)} code lines, {len(named)} functions)")
        totals["lines"][0] += len(ran.intersection(code))
        totals["lines"][1] += len(code)
        if not ran:  # the script finding covers its functions and lines
            totals["function"][1] += len(named)
            continue
        for f in s["functions"]:
            # A line two functions share (the enclosing function creates a closure on the line of its `end`) says
            # nothing about which ran: a function is judged on its own lines; one without any is left out.
            own = [l for l in f["lines"] if shared[(s["file"], l)] == 1] if f["lines"] else []
            if not own:
                continue
            hit = ran.intersection(own)
            if f["line"]:
                item("function", bool(hit), len(f["lines"]), s["file"], f["line"],
                     f'{f["name"]} never ran (lines {f["lines"][0]}-{f["lines"][-1]}, {len(f["lines"])} code lines)', name=f["name"])
                if not hit:
                    continue  # the function finding covers its lines
            for first, last, n in unreached_runs(own, ran):
                findings.append({"weight": weight["lines"], "kind": "lines", "size": n, "file": s["file"], "line": first,
                                 "text": f'lines {first}-{last} of {f["name"]} never ran ({n} code lines)', "name": f["name"]})
    for c in inv.get("calls", []):
        name = c["name"].upper()
        reached = name in got.methods if c["method"] and "." not in name else name in got.bindings
        item("binding", reached, c["sites"], c["file"], c["line"],
             f'{"method " if c["method"] else ""}{c["name"]} never called ({c["sites"]} call sites)', name=c["name"])
    users: dict[str, list[str]] = {}  # ability / hardpoint (upper) -> the unit types that have it
    for t in inv.get("types", []):
        for a in t.get("abilities", []):
            users.setdefault("A:" + a.upper(), []).append(t["name"])
        for h in t.get("hardpoints", []):
            users.setdefault("H:" + h.upper(), []).append(t["name"])
    for t in inv.get("types", []):
        name = t["name"].upper()
        if t["kind"] == "unit":
            item("unit_type", name in got.created, t["refs"] + 1, t["file"], t["line"],
                 f'{t["element"]} {t["name"]} never fielded ({t["refs"]} references in the mod)', name=t["name"])
            for a in t.get("abilities", []):
                n = len(users["A:" + a.upper()])
                item("ability", (name, a.upper()) in got.activated, n, t["file"], t["line"],
                     f'{a} never used by {t["name"]} ({n} unit types have it)', name=a, type=t["name"])
        elif t["kind"] == "projectile":
            item("projectile", name in got.projectiles, t["refs"] + 1, t["file"], t["line"],
                 f'{t["name"]} never spawned ({t["refs"]} references in the mod)', name=t["name"])
        elif t["kind"] == "hardpoint":
            n = len(users.get("H:" + name, []))
            item("hardpoint", name in got.hardpoints, n, t["file"], t["line"],
                 f'{t["name"]} never fired ({n} unit types have it)', name=t["name"])
    for e in inv.get("story_events", []):
        item("story_event", (e["plot"].upper(), e["event"].upper()) in got.story, 1, e["file"], e["line"],
             f'{e["event"]} of {e["plot"]} never fired', name=e["event"])
    order = {k: i for i, (k, _, _) in enumerate(KINDS)}
    findings.sort(key=lambda f: (-f["weight"], order[f["kind"]], -f["size"]))  # stable: inventory order last
    figures = {k: {"reached": r, "total": n} for k, (r, n) in totals.items()}
    summary = "; ".join(f"{title} {totals[k][0]} / {totals[k][1]}" for k, title, _ in KINDS)
    return dict(base, measured=True, summary=f"{len(docs)} run(s){(' from ' + source) if source else ''}: {summary}",
                figures=figures, findings=findings, orphan_scripts=orphans)
