#!/usr/bin/env python3
"""Mod audit family "sweep" and its driver (docs/MODS.md "Directed sweep"): what a directed sweep of every unit type,
and of every scripted object type, found.

  python -I tools/modaudit/sweep.py --kind space|land [--scripts] [--exe EXE] [--game DIR] [--map NAME]
                                    [--types A,B*,*C,*D*] [--limit N] [--workers N] --out FILE <mod args>
      runs alamo_headless --sweep with --sweep-out FILE and, when the process ends early (a crash while a group was
      fielded, or no progress for --stall seconds: it is killed), again with --sweep-resume: that type is recorded as
      failed "crash" and the sweep goes on after it. --scripts sweeps the scripted object types (--sweep-scripts)
  python -I tools/modaudit/sweep.py --kind space|land --setup KEY [--corpus-root DIR] [--mod-check EXE] [...]
      the same for one corpus setup (a key of run_corpus.py --list): its stack resolved by alamo_mod_check, its corpus
      map (corpus.json space_map / land_map, else the first skirmish map of the kind the stack mounts, as the corpus
      runner picks) and, without --out, <kind>[.scripts].sweep.json in its newest corpus folder (<corpus-root>/<date>/
      <setup>/, today's when there is none), where run_audit.py --setup reads it
  python -I tools/modaudit/sweep.py --selftest [--exe EXE --out DIR]
      the family on canned documents; with the exe, the synthetic sweep end to end through a crash and its resume

The audit (run_audit.py) reads the alamo.sweep documents from --sweep FILE|DIR, or with --setup from the setup's newest
corpus folder (*.sweep.json). Each type with a failed invariant is one finding; its weight is its heaviest invariant's.
Each distinct object-script error of a scripted-object sweep is one finding, with the scripts and types that raised it.
"""
from __future__ import annotations

import argparse
import datetime
import glob
import json
import os
import re
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CORPUS = os.path.join(ROOT, "tools", "modcorpus", "corpus.json")
SWEEP_SCHEMA = "alamo.sweep"
# The invariants (sweep_run / battle_sweep.hpp) in report order: (invariant, title, weight of a finding). A type that
# brings the process down or cannot be fielded weighs most; one that never fired a weapon or dealt damage next.
INVARIANTS = (("crash", "process ended", 5), ("exception", "exception", 5), ("created", "not created", 5),
              ("finite", "non-finite position", 5), ("fired", "weapon never fired", 4), ("damage", "no damage dealt", 4),
              ("shot_damage", "shot damage off its data", 4), ("fire_rate", "fires faster than its data", 4),
              ("range", "fires beyond its range", 4), ("speed", "speed off its data", 3),
              ("destroyed", "survived the kill", 4), ("moved", "did not move", 3), ("stuck", "stuck", 3),
              ("lua", "Lua errors", 3), ("ability", "ability not used", 3),
              ("ability_effect", "ability effect off its data", 3), ("ability_duration", "ability duration off its data", 3),
              ("ability_recharge", "ability recharge off its data", 3))
WEIGHT = {k: w for k, _, w in INVARIANTS}
ORDER = {k: i for i, (k, _, _) in enumerate(INVARIANTS)}
# #1858: an object-script error as ObjectScriptHost::error_counts keys it, "<script>: <stage>: <text>". A script that does
# not load or whose Base_Definitions fails runs without its behaviour (weight 4); a thread error or a SCRIPT ERROR message
# (no stage) stops part of it (3); the release's Flush_G / Base_Definitions only matter for a pooled instance's next use (2).
SCRIPT_STAGES = (("load", "load", 4), ("Base_Definitions", "Base_Definitions", 4), ("type # Base_Definitions", "Base_Definitions", 4),
                 ("Base_Definitions (release)", "release", 2), ("Flush_G", "release", 2))
SCRIPT_STAGE_RE = re.compile(r"(?P<script>[^:]+): (?:(?P<stage>" + "|".join(re.escape(k) for k, _, _ in SCRIPT_STAGES)
                             + r")|thread error: thread # \([^)]*\)): (?P<text>.*)", re.S)
SCRIPT_WEIGHT = dict({name: w for _, name, w in SCRIPT_STAGES}, thread=3, message=3)


def invariant(failed: str) -> str:
    """"fired:TYPE/WEAPON" -> "fired"."""
    return failed.split(":", 1)[0]


MEASURES = {"speed": None, "shot_damage": "shot_damage", "fire_rate": "interval", "range": "range"}
ABILITY_MEASURES = {"ability_duration": "duration", "ability_recharge": "recharge"}


def measured_text(t: dict, failed: str) -> str:
    """#1866 / #1867: a failed measured invariant with its values, "speed (measured 6, data 3)"; else `failed`."""
    k = invariant(failed)
    name = failed.split(":", 1)[1] if ":" in failed else ""
    if k in MEASURES:
        m = t.get("speed")
        if MEASURES[k]:
            m = next((w.get(MEASURES[k]) for w in t.get("weapons", []) if f'{w["type"]}/{w["weapon"]}' == name), None)
    elif k in ABILITY_MEASURES or k == "ability_effect":
        ability, _, stat = name.partition("/")
        a = next((a for a in t.get("abilities", []) if a["ability"] == ability), {})
        m = a.get(ABILITY_MEASURES[k]) if k in ABILITY_MEASURES else \
            next((x["change"] for x in a.get("stats", []) if x["stat"] == stat), None)
    else:
        return failed
    return f'{failed} (measured {m["measured"]:g}, data {m["expected"]:g})' if m else failed


def load_documents(paths: list[str]) -> list[dict]:
    """The alamo.sweep documents among `paths` (files, or folders searched for *.sweep.json)."""
    docs = []
    for p in paths:
        files = sorted(glob.glob(os.path.join(p, "**", "*.sweep.json"), recursive=True)) if os.path.isdir(p) else [p]
        for f in files:
            try:
                with open(f, encoding="utf-8") as fh:
                    doc = json.load(fh)
            except (OSError, ValueError):
                continue
            if doc.get("schema") == SWEEP_SCHEMA:
                docs.append(doc)
    return docs


class Sweeps:
    """The sweep documents the family reads, where they came from, and why there are none."""

    def __init__(self, docs: list[dict] | None = None, source: str = "",
                 why: str = "no sweep document (give --sweep, or --setup with *.sweep.json in its newest corpus folder)"):
        self.docs, self.source, self.why = docs or [], source, why

    @classmethod
    def from_paths(cls, paths: list[str]) -> "Sweeps":
        return cls(load_documents(paths), ", ".join(paths), f"no alamo.sweep document in {', '.join(paths)}")

    @classmethod
    def from_corpus(cls, out_root: str, setup_folder: str) -> "Sweeps":
        """The documents in the setup's newest corpus folder (<out_root>/<date>/<setup>/) that has any."""
        dates = sorted((d for d in os.listdir(out_root) if re.fullmatch(r"\d{4}-\d{2}-\d{2}", d)), reverse=True) \
            if os.path.isdir(out_root) else []
        for date in dates:
            folder = os.path.join(out_root, date, setup_folder)
            docs = load_documents([folder]) if os.path.isdir(folder) else []
            if docs:
                return cls(docs, folder)
        return cls(why=f"no *.sweep.json of the setup under {out_root} (sweep.py --out <corpus folder>/space.sweep.json)")


def script_error(key: str) -> tuple[str, str, str]:
    """An object-script error key -> (script, stage, text): stage is load, Base_Definitions, release, thread (a thread's
    runtime error) or message (a SCRIPT ERROR line)."""
    m = SCRIPT_STAGE_RE.fullmatch(key)
    if m:
        stage = next((name for k, name, _ in SCRIPT_STAGES if k == m["stage"]), "thread")
        return m["script"], stage, m["text"]
    script, _, text = key.partition(": ")
    return script, "message", text


def script_findings(docs: list[dict]) -> tuple[list[dict], dict, str]:
    """#1858: the scripted-object entries of the documents -> (findings, figures, summary part). One finding per distinct
    error text (any script, any stage, any sweep), naming the scripts and the types that raised it; one per type that
    crashed the process or threw."""
    groups: dict[str, dict] = {}
    findings, types, broken, not_created = [], set(), 0, []
    for doc in docs:
        for t in doc.get("scripts") or []:
            types.add(t["type"])
            failed = t.get("failed") or []
            if "crash" in failed or "exception" in failed:
                k = "crash" if "crash" in failed else "exception"
                broken += 1
                findings.append({"weight": WEIGHT[k], "kind": k, "file": "", "line": 0, "name": t["type"], "sweep": doc.get("kind", ""),
                                 "failed": failed, "text": f'{t["type"]} (script {t.get("script", "")}, {doc.get("kind")}): {k}'
                                 + (f' ({t["error"]})' if t.get("error") else "")})
            if not t.get("created", True):
                not_created.append(t["type"])
            for key in t.get("errors") or []:
                script, stage, text = script_error(key)
                g = groups.setdefault(text, {"scripts": set(), "types": set(), "stages": set(), "sweeps": set()})
                g["scripts"].add(script)
                g["types"].add(t["type"])
                g["stages"].add(stage)
                g["sweeps"].add(doc.get("kind", ""))
    for text, g in groups.items():
        where = re.match(r"(.+?\.lua):(\d+):", text, re.I)
        scripts, names = sorted(g["scripts"], key=str.upper), sorted(g["types"], key=str.upper)
        shown = ", ".join(names[:8]) + (f" and {len(names) - 8} more" if len(names) > 8 else "")
        findings.append({"weight": max(SCRIPT_WEIGHT[s] for s in g["stages"]), "kind": "script", "file": where[1] if where else "",
                         "line": int(where[2]) if where else 0, "name": scripts[0], "sweep": ", ".join(sorted(g["sweeps"])),
                         "scripts": scripts, "types": names, "stages": sorted(g["stages"]), "count": len(names),
                         "text": f'{text} ({", ".join(sorted(g["stages"]))}; {len(names)} type(s), script(s) {", ".join(scripts)}): {shown}'})
    hit = {n for g in groups.values() for n in g["types"]}
    figures = {"scripted_types": len(types), "script_errors": len(groups), "types_with_errors": len(hit),
               "not_created": len(not_created), "crashed": broken}
    summary = (f"{len(types)} scripted types, {len(groups)} distinct script errors in {len(hit)} types"
               + (f", {broken} crashed or threw" if broken else "") + (f", {len(not_created)} not created" if not_created else ""))
    return findings, figures, summary


def sweep_family(report: dict, sweeps: Sweeps) -> dict:
    family = {"family": "sweep", "title": "Directed sweep", "measured": bool(sweeps.docs), "findings": []}
    if not sweeps.docs:
        return dict(family, summary=sweeps.why)
    where = {t["name"].upper(): (t.get("file", ""), t.get("line", 0))
             for t in ((report.get("audit") or {}).get("run_inventory") or {}).get("types", [])}
    counts = {k: 0 for k, _, _ in INVARIANTS}
    findings, swept, kinds = [], 0, []
    for doc in sweeps.docs:
        kinds.append(doc.get("kind", "?") + (" scripts" if doc.get("scripts") else ""))
        for t in doc.get("types", []):
            swept += 1
            failed = t.get("failed") or []
            names = sorted({invariant(f) for f in failed}, key=lambda k: ORDER.get(k, len(ORDER)))
            for k in names:
                counts[k] = counts.get(k, 0) + 1
            if not names:
                continue
            file, line = where.get(t["type"].upper(), ("", 0))
            text = "; ".join(measured_text(t, f) for f in failed) + (f' ({t["error"]})' if t.get("error") else "") \
                + (f' Lua: {" | ".join(t["lua_texts"])}' if t.get("lua_texts") else "")
            findings.append({"weight": max(WEIGHT.get(k, 1) for k in names), "kind": names[0], "file": file, "line": line,
                             "name": t["type"], "sweep": doc.get("kind", ""), "failed": failed, "text": f'{t["type"]} ({doc.get("kind")}): {text}'})
    failed_types = len(findings)
    scripted, script_figures, script_summary = script_findings(sweeps.docs)
    findings += scripted
    findings.sort(key=lambda x: (-x["weight"], ORDER.get(x["kind"], len(ORDER)), -x.get("count", 0), x["name"]))
    parts = [f"{n} {title}" for (k, title, _), n in ((i, counts[i[0]]) for i in INVARIANTS) if n]
    summary = (f"{len(sweeps.docs)} sweep(s) ({', '.join(kinds)}) from {sweeps.source or 'given documents'}: {swept} types, "
               f"{failed_types} with failed invariants" + (": " + ", ".join(parts) if parts else "")
               + (f"; {script_summary}" if script_figures["scripted_types"] else ""))
    figures = {"types": swept, "failed": failed_types, "invariants": counts}
    if script_figures["scripted_types"]:
        figures["scripts"] = script_figures
    return dict(family, summary=summary, figures=figures, findings=findings)


# ------------------------------------------------------------------------------------------------------------ the driver

def setup_folder(key: str) -> str:
    """A setup's folder name in the corpus runner's out root (run_corpus.py setup_file)."""
    return re.sub(r"[^A-Za-z0-9_.-]", "_", key)


def corpus_folder(out_root: str, key: str, today: str) -> str:
    """The setup's newest corpus folder (<out_root>/<date>/<setup>/), else today's: where run_audit.py --setup looks."""
    dates = sorted((d for d in os.listdir(out_root) if re.fullmatch(r"\d{4}-\d{2}-\d{2}", d)), reverse=True) \
        if os.path.isdir(out_root) else []
    for date in dates:
        if os.path.isdir(os.path.join(out_root, date, setup_folder(key))):
            return os.path.join(out_root, date, setup_folder(key))
    return os.path.join(out_root, today, setup_folder(key))


def setup_plan(key: str, kind: str, report: dict, corpus: dict) -> tuple[list[str], str | None]:
    """A setup's mod arguments (its resolved stack) and the map of `kind`: the corpus entry's <kind>_map when the stack
    mounts it, else the corpus runner's pick (the Official tab first, the mod's own maps first)."""
    if os.path.join(ROOT, "tools", "modcorpus") not in sys.path:
        sys.path.insert(0, os.path.join(ROOT, "tools", "modcorpus"))
    import run_corpus  # noqa: E402  (the corpus runner's own map choice and settings merge)
    stack = report.get("stack") or {}
    settings = run_corpus.merged_settings(corpus, key, [m.get("key") for m in stack.get("mods", [])] or [key])
    return stack.get("args") or ["STEAMMOD=" + key], run_corpus.Runner.pick_map(report, kind, settings.get(kind + "_map"))


def check_report(mod_check: str, game: str, key: str) -> dict:
    """The setup's load report (alamo_mod_check --resolve --json STEAMMOD=KEY, as run_audit.py --setup runs it)."""
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "report.json")
        r = subprocess.run([mod_check, "--game", game, "--resolve", "--json", path, "STEAMMOD=" + key],
                           capture_output=True, text=True, errors="replace")
        if r.returncode not in (0, 1) or not os.path.isfile(path):
            raise SystemExit(f"sweep: alamo_mod_check failed for setup {key} (exit {r.returncode}): {(r.stdout + r.stderr)[-400:]}")
        with open(path, encoding="utf-8", errors="replace") as f:
            return json.load(f)


def run_once(cmd: list[str], progress: str, stall: float) -> tuple[int, str]:
    """One alamo_headless run; killed (exit -1) when its progress file has not changed for `stall` seconds: a group that
    hangs is ended like one that crashes."""
    with tempfile.TemporaryFile("w+", encoding="utf-8", errors="replace") as log_file:
        p = subprocess.Popen(cmd, stdout=log_file, stderr=subprocess.STDOUT, text=True)
        last = time.monotonic()
        seen = None
        while p.poll() is None:
            time.sleep(1.0)
            stamp = os.path.getmtime(progress) if os.path.exists(progress) else None
            if stamp != seen:
                seen, last = stamp, time.monotonic()
            elif time.monotonic() - last > stall:
                p.kill()
                p.wait()
                return -1, f"no progress for {stall:.0f} s: killed"
        log_file.seek(0)
        return p.returncode, log_file.read()


def coverage_path(out: str, attempt: int) -> str:
    """#1865: the alamo.run_coverage document of one run of the sweep, beside its document (OUT without .json, then
    .coverage.json; a resumed run's .resume<N>.coverage.json), where the run coverage family reads *.coverage.json."""
    base = out[:-5] if out.lower().endswith(".json") else out
    return f"{base}.coverage.json" if attempt == 0 else f"{base}.resume{attempt}.coverage.json"


def sweep(exe: str, kind: str, out: str, extra: list[str], exit_at: str | None = None, log=print, stall: float = 900.0) -> int:
    """alamo_headless --sweep KIND --sweep-out OUT, resumed after each early end (a crash, or no progress for `stall`
    seconds). `exit_at` (tests) ends the first run while that type is fielded. Each run writes its run coverage
    (coverage_path; a run that ends early writes none). Returns the last run's exit code (0: the document is written)."""
    progress = out + ".progress"
    for stale in [progress] + glob.glob(glob.escape(coverage_path(out, 0)[:-len(".coverage.json")]) + "*.coverage.json"):
        if os.path.exists(stale):
            os.remove(stale)
    cmd = [os.path.abspath(exe), "--sweep", kind, "--sweep-out", out, "--quiet"] + extra
    rc, text = run_once(cmd + ["--audit-out", coverage_path(out, 0)] + (["--sweep-exit-at", exit_at] if exit_at else []), progress, stall)
    for attempt in range(10000):  # each early end costs one type: bounded by the types
        if rc in (0, 2) or not os.path.exists(progress):
            break
        log(f"sweep {kind}: the run ended early (exit {rc}); resuming ({attempt + 1})")
        rc, text = run_once(cmd + ["--sweep-resume", "--audit-out", coverage_path(out, attempt + 1)], progress, stall)
    for line in [x for x in text.splitlines() if x.startswith("sweep ") or "error" in x.lower()][-3:]:
        log(line)
    return rc


def selftest(exe: str | None, out: str | None) -> int:
    doc = {"schema": SWEEP_SCHEMA, "kind": "space", "types": [
        {"type": "Good", "failed": [], "error": ""},
        {"type": "Mute", "failed": ["fired:Mute/HP_A", "damage"], "error": ""},
        {"type": "Boom", "failed": ["crash"], "error": "the process ended while the group was fielded"},
        {"type": "Slow", "failed": ["stuck"], "error": ""}]}
    report = {"audit": {"run_inventory": {"types": [{"name": "MUTE", "file": "Data\\XML\\Units.xml", "line": 7}]}}}
    fam = sweep_family(report, Sweeps([doc], "canned"))
    assert fam["measured"] and [x["name"] for x in fam["findings"]] == ["Boom", "Mute", "Slow"], fam
    mute = fam["findings"][1]
    assert (mute["kind"], mute["weight"], mute["file"], mute["line"]) == ("fired", 4, "Data\\XML\\Units.xml", 7), mute
    assert fam["figures"] == {"types": 4, "failed": 3, "invariants": dict(
        {k: 0 for k, _, _ in INVARIANTS}, crash=1, fired=1, damage=1, stuck=1)}, fam["figures"]
    assert "4 types, 3 with failed invariants: 1 process ended, 1 weapon never fired, 1 no damage dealt, 1 stuck" in fam["summary"]
    none = sweep_family(report, Sweeps())
    assert not none["measured"] and not none["findings"] and "no sweep document" in none["summary"], none
    # #1858: one finding per distinct script error, whatever script, stage or sweep raised it
    lower = "Data\\Scripts\\Library\\Loader.lua:153: bad argument ## to `lower' (string expected, got nil)"
    scripted = {"schema": SWEEP_SCHEMA, "kind": "space", "types": [], "scripts": [
        {"type": "Hero_A", "script": "Survivor", "created": True, "errors": [f"Survivor: load: {lower}"], "failed": ["lua"]},
        {"type": "Pirate", "script": "Pirate", "created": True, "errors": [f"Pirate: load: {lower}"], "failed": ["lua"]},
        {"type": "Spawner", "script": "Spawner", "created": True, "failed": ["lua"], "errors": [
            "Spawner: SCRIPT ERROR: LuaSpawnUnitCommandClass -- Invalid parameter for player.",
            "Spawner: thread error: thread # (main): Data\\Scripts\\GameObject\\Spawner.lua:9: attempt to call nil"]},
        {"type": "Quiet", "script": "Quiet", "created": True, "errors": [], "failed": []},
        {"type": "Boom2", "script": "Boom2", "created": False, "errors": [], "failed": ["crash"], "error": "ended"}]}
    land = {"schema": SWEEP_SCHEMA, "kind": "land", "types": [], "scripts": [
        {"type": "Hero_B", "script": "Survivor", "created": True, "failed": ["lua"], "errors": [
            f"Survivor: load: {lower}", "Survivor: Base_Definitions (release): Data\\Scripts\\GameObject\\Survivor.lua:4: x"]}]}
    fam = sweep_family(report, Sweeps([scripted, land], "canned"))
    got = [(x["kind"], x["weight"], x.get("count"), x["file"], x["line"]) for x in fam["findings"]]
    assert got == [("crash", 5, None, "", 0), ("script", 4, 3, "Data\\Scripts\\Library\\Loader.lua", 153),
                   ("script", 3, 1, "", 0), ("script", 3, 1, "Data\\Scripts\\GameObject\\Spawner.lua", 9),
                   ("script", 2, 1, "Data\\Scripts\\GameObject\\Survivor.lua", 4)], got
    loader = fam["findings"][1]
    assert (loader["scripts"], loader["types"], loader["stages"], loader["sweep"]) == (
        ["Pirate", "Survivor"], ["Hero_A", "Hero_B", "Pirate"], ["load"], "land, space"), loader
    assert fam["figures"]["scripts"] == {"scripted_types": 6, "script_errors": 4, "types_with_errors": 4, "not_created": 1,
                                         "crashed": 1}, fam["figures"]
    assert "6 scripted types, 4 distinct script errors in 4 types, 1 crashed or threw, 1 not created" in fam["summary"], fam
    if exe:
        assert out, "--selftest with --exe needs --out"
        os.makedirs(out, exist_ok=True)
        path = os.path.join(out, "synthetic.sweep.json")
        if os.path.exists(path):
            os.remove(path)
        rc = sweep(exe, "synthetic", path, ["--workers", "4"], exit_at="SWP_Corvette", log=lambda s: None)
        assert rc == 0 and os.path.isfile(path), rc
        got = sweep_family({}, Sweeps.from_paths([path]))
        assert [(x["name"], x["kind"]) for x in got["findings"]] == [
            ("SWP_Corvette", "crash"), ("SWP_Dud_Frigate", "fired"), ("SWP_Misread_Corvette", "speed"),
            ("SWP_Stalled_Frigate", "moved"), ("SWP_Misread_Turbo_Corvette", "ability_effect")], got
        misread = next(x for x in got["findings"] if x["name"] == "SWP_Misread_Corvette")
        assert "speed (measured " in misread["text"] and ", data 3)" in misread["text"], misread
        turbo = next(x for x in got["findings"] if x["name"] == "SWP_Misread_Turbo_Corvette")
        assert turbo["failed"] == ["ability_effect:TURBO/SPEED", "ability_duration:TURBO"], turbo
        assert "SPEED (measured 1.5, data 0.75)" in turbo["text"] and "TURBO (measured 59, data 30)" in turbo["text"], turbo
        assert got["figures"]["types"] == 8, got
        # #1865: the killed first run wrote no run coverage; its resume wrote what it ran (SWP_Dud_Frigate, after the crash)
        assert not os.path.exists(coverage_path(path, 0)), path
        resumed = load_coverage(coverage_path(path, 1))
        assert resumed["schema"] == "alamo.run_coverage" and {"mode": "space", "type": "SWP_Dud_Frigate"} in [
            {k: c[k] for k in ("mode", "type")} for c in resumed["objects_created"]], resumed["objects_created"]
        # #1858: the scripted-object sweep of the synthetic markers. SWP_Scoring_Reader's top level reads a GlobalValue the
        # scoring script set: while #1855 is open the loader runs it before the session's GlobalValues are attached and it
        # fails to load (the planted finding; once #1855 is fixed it loads and this list loses its entry).
        scripts = os.path.join(out, "synthetic.scripts.sweep.json")
        rc = sweep(exe, "synthetic", scripts, ["--workers", "4", "--sweep-scripts"], log=lambda s: None)
        assert rc == 0 and os.path.isfile(scripts), rc
        got = sweep_family({}, Sweeps.from_paths([scripts]))
        assert [(x["name"], x["stages"], x["types"]) for x in got["findings"]] == [
            ("SWP_Base_Error", ["Base_Definitions", "release"], ["SWP_Base_Error_A", "SWP_Base_Error_B"]),
            ("SWP_Scoring_Reader", ["load"], ["SWP_Scoring_Reader"]),
            ("SWP_Resume_Error", ["thread"], ["SWP_Resume_Error"])], got["findings"]
        assert got["figures"]["scripts"]["scripted_types"] == 5 and "got nil" in got["findings"][1]["text"], got
        ran = load_coverage(coverage_path(scripts, 0))  # #1865: the scripts the sweep ran are in its run coverage
        assert any(x["path"].endswith("SWP_Clean.lua") for x in ran["scripts"]), ran["scripts"]
        # #1864: --sweep-types takes NAME, PREFIX*, *SUFFIX and *INFIX*; a pattern that names no type is an error
        picked = os.path.join(out, "picked.sweep.json")
        rc = sweep(exe, "synthetic", picked, ["--sweep-scripts", "--sweep-types", "*error_b,*SCORING*,SWP_Clean"], log=lambda s: None)
        with open(picked, encoding="utf-8") as f:
            names = [t["type"] for t in json.load(f)["scripts"]]
        assert rc == 0 and names == ["SWP_Scoring_Reader", "SWP_Base_Error_B", "SWP_Clean"], (rc, names)
        os.remove(picked)
        lines: list[str] = []
        rc = sweep(exe, "synthetic", picked, ["--sweep-scripts", "--sweep-types", "SWP_Base*,*Boarding_Shuttle"], log=lines.append)
        assert rc == 2 and not os.path.exists(picked) and any("*Boarding_Shuttle names no scripted space type" in x for x in lines), (rc, lines)
    setup_selftest()
    print("sweep selftest: OK")
    return 0


def load_coverage(path: str) -> dict:
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def setup_selftest() -> None:
    """#1864: --setup's map choice, mod arguments and output folder on a canned report and corpus."""
    report = {"stack": {"args": ["STEAMMOD=1", "STEAMMOD=2"], "mods": [{"key": "2"}, {"key": "1"}]}, "content": {"skirmish_maps": [
        {"map": "_MP_SPACE_CUSTOM", "kind": "space", "in_mod": True, "custom": True},
        {"map": "_MP_SPACE_KUAT", "kind": "space", "in_mod": False, "custom": False},
        {"map": "_MP_SPACE_FIERY", "kind": "space", "in_mod": True, "custom": False},
        {"map": "_MP_LAND_BLOOD_GULCH", "kind": "land", "in_mod": True, "custom": False}]}}
    corpus = {"mods": {"1": {"space_map": "_MP_SPACE_KUAT", "land_map": "_MP_LAND_NOT_MOUNTED"}}}
    assert setup_plan("2", "space", report, corpus) == (["STEAMMOD=1", "STEAMMOD=2"], "_MP_SPACE_KUAT")  # the base mod's entry
    assert setup_plan("2", "land", report, corpus)[1] == "_MP_LAND_BLOOD_GULCH"  # a corpus map the stack lacks: the pick
    assert setup_plan("3", "space", {"content": report["content"]}, {})[1] == "_MP_SPACE_FIERY"  # Official tab, mod's own
    assert setup_plan("3", "space", {}, {}) == (["STEAMMOD=3"], None)
    with tempfile.TemporaryDirectory() as root:
        assert corpus_folder(root, "1:a b", "2026-12-17") == os.path.join(root, "2026-12-17", "1_a_b")
        for date in ("2026-12-01", "2026-12-09", "2026-12-12"):
            os.makedirs(os.path.join(root, date, "1_a_b" if date != "2026-12-12" else "other"))
        assert corpus_folder(root, "1:a b", "2026-12-17") == os.path.join(root, "2026-12-09", "1_a_b")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--kind", choices=("space", "land", "synthetic"))
    ap.add_argument("--scripts", action="store_true", help="sweep the scripted object types (--sweep-scripts)")
    ap.add_argument("--exe", default=os.path.join(ROOT, "build", "bin", "alamo_headless.exe"))
    ap.add_argument("--game", default=os.environ.get("ALAMO_FOC_DATA", ""))
    ap.add_argument("--map")
    ap.add_argument("--factions")
    ap.add_argument("--types", help="NAME,PREFIX*,*SUFFIX,*INFIX*,... (case-insensitive; a pattern that names no type is an error)")
    ap.add_argument("--limit", type=int)
    ap.add_argument("--workers", type=int, default=4)
    ap.add_argument("--stall", type=float, default=900.0, help="seconds without progress before a run is killed")
    ap.add_argument("--out", help="the alamo.sweep document (with --selftest: a folder; with --setup: default the setup's corpus folder)")
    ap.add_argument("--setup", help="a corpus setup key (run_corpus.py --list): its stack, corpus map and corpus folder")
    ap.add_argument("--corpus-root", default=os.path.join(ROOT, "logs", "modcorpus"), help="the corpus runner's out root")
    ap.add_argument("--mod-check", help="alamo_mod_check.exe for --setup (default: beside --exe)")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("mod_args", nargs="*", help="MODPATH=... / STEAMMOD=... arguments")
    a = ap.parse_args()
    if a.selftest:
        return selftest(a.exe if os.path.isfile(a.exe) and a.out else None, a.out)
    if not a.kind or not (a.out or a.setup):
        ap.error("--kind and --out (or --setup) are needed")
    mod_args = list(a.mod_args)
    if a.setup:
        if a.kind == "synthetic" or mod_args or not a.game:
            ap.error("--setup takes --kind space|land, --game (or ALAMO_FOC_DATA) and no mod arguments")
        with open(CORPUS, encoding="utf-8") as f:
            corpus = json.load(f)
        report = check_report(a.mod_check or os.path.join(os.path.dirname(os.path.abspath(a.exe)), "alamo_mod_check.exe"), a.game, a.setup)
        mod_args, picked = setup_plan(a.setup, a.kind, report, corpus)
        a.map = a.map or picked
        if not a.map:
            ap.error(f"setup {a.setup} mounts no {a.kind} skirmish map: give --map")
        a.out = a.out or os.path.join(corpus_folder(a.corpus_root, a.setup, datetime.date.today().isoformat()),
                                      f'{a.kind}{".scripts" if a.scripts else ""}.sweep.json')
        print(f"sweep {a.kind}: setup {a.setup} ({' '.join(mod_args)}) on {a.map} -> {a.out}")
    extra = ["--workers", str(a.workers)] + (["--game", a.game] if a.game else []) + (["--map", a.map] if a.map else []) \
        + (["--factions", a.factions] if a.factions else []) + (["--sweep-types", a.types] if a.types else []) \
        + (["--sweep-limit", str(a.limit)] if a.limit else []) + (["--sweep-scripts"] if a.scripts else []) + mod_args
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    return sweep(a.exe, a.kind, a.out, extra, stall=a.stall)


if __name__ == "__main__":
    sys.exit(main())
