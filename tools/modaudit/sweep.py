#!/usr/bin/env python3
"""Mod audit family "sweep" and its driver (docs/MODS.md "Directed sweep"): what a directed sweep of every unit type found.

  python -I tools/modaudit/sweep.py --kind space|land [--exe EXE] [--game DIR] [--map NAME] [--types A,B*] [--limit N]
                                    [--workers N] --out FILE <mod args>
      runs alamo_headless --sweep with --sweep-out FILE and, when the process ends early (a crash while a group was
      fielded, or no progress for --stall seconds: it is killed), again with --sweep-resume: that type is recorded as
      failed "crash" and the sweep goes on after it
  python -I tools/modaudit/sweep.py --selftest [--exe EXE --out DIR]
      the family on canned documents; with the exe, the synthetic sweep end to end through a crash and its resume

The audit (run_audit.py) reads the alamo.sweep documents from --sweep FILE|DIR, or with --setup from the setup's newest
corpus folder (*.sweep.json). Each type with a failed invariant is one finding; its weight is its heaviest invariant's.
"""
from __future__ import annotations

import argparse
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
SWEEP_SCHEMA = "alamo.sweep"
# The invariants (sweep_run / battle_sweep.hpp) in report order: (invariant, title, weight of a finding). A type that
# brings the process down or cannot be fielded weighs most; one that never fired a weapon or dealt damage next.
INVARIANTS = (("crash", "process ended", 5), ("exception", "exception", 5), ("created", "not created", 5),
              ("finite", "non-finite position", 5), ("fired", "weapon never fired", 4), ("damage", "no damage dealt", 4),
              ("destroyed", "survived the kill", 4), ("moved", "did not move", 3), ("stuck", "stuck", 3),
              ("lua", "Lua errors", 3), ("ability", "ability not used", 3))
WEIGHT = {k: w for k, _, w in INVARIANTS}
ORDER = {k: i for i, (k, _, _) in enumerate(INVARIANTS)}


def invariant(failed: str) -> str:
    """"fired:TYPE/WEAPON" -> "fired"."""
    return failed.split(":", 1)[0]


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


def sweep_family(report: dict, sweeps: Sweeps) -> dict:
    family = {"family": "sweep", "title": "Directed sweep", "measured": bool(sweeps.docs), "findings": []}
    if not sweeps.docs:
        return dict(family, summary=sweeps.why)
    where = {t["name"].upper(): (t.get("file", ""), t.get("line", 0))
             for t in ((report.get("audit") or {}).get("run_inventory") or {}).get("types", [])}
    counts = {k: 0 for k, _, _ in INVARIANTS}
    findings, swept, kinds = [], 0, []
    for doc in sweeps.docs:
        kinds.append(doc.get("kind", "?"))
        for t in doc.get("types", []):
            swept += 1
            failed = t.get("failed") or []
            names = sorted({invariant(f) for f in failed}, key=lambda k: ORDER.get(k, len(ORDER)))
            for k in names:
                counts[k] = counts.get(k, 0) + 1
            if not names:
                continue
            file, line = where.get(t["type"].upper(), ("", 0))
            text = "; ".join(failed) + (f' ({t["error"]})' if t.get("error") else "") \
                + (f' Lua: {" | ".join(t["lua_texts"])}' if t.get("lua_texts") else "")
            findings.append({"weight": max(WEIGHT.get(k, 1) for k in names), "kind": names[0], "file": file, "line": line,
                             "name": t["type"], "sweep": doc.get("kind", ""), "failed": failed, "text": f'{t["type"]} ({doc.get("kind")}): {text}'})
    findings.sort(key=lambda x: (-x["weight"], ORDER.get(x["kind"], len(ORDER)), x["name"]))
    parts = [f"{n} {title}" for (k, title, _), n in ((i, counts[i[0]]) for i in INVARIANTS) if n]
    summary = (f"{len(sweeps.docs)} sweep(s) ({', '.join(kinds)}) from {sweeps.source or 'given documents'}: {swept} types, "
               f"{len(findings)} with failed invariants" + (": " + ", ".join(parts) if parts else ""))
    return dict(family, summary=summary, figures={"types": swept, "failed": len(findings), "invariants": counts}, findings=findings)


# ------------------------------------------------------------------------------------------------------------ the driver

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


def sweep(exe: str, kind: str, out: str, extra: list[str], exit_at: str | None = None, log=print, stall: float = 900.0) -> int:
    """alamo_headless --sweep KIND --sweep-out OUT, resumed after each early end (a crash, or no progress for `stall`
    seconds). `exit_at` (tests) ends the first run while that type is fielded. Returns the last run's exit code (0: the
    document is written)."""
    progress = out + ".progress"
    if os.path.exists(progress):
        os.remove(progress)
    cmd = [os.path.abspath(exe), "--sweep", kind, "--sweep-out", out, "--quiet"] + extra
    rc, text = run_once(cmd + (["--sweep-exit-at", exit_at] if exit_at else []), progress, stall)
    for attempt in range(10000):  # each early end costs one type: bounded by the types
        if rc in (0, 2) or not os.path.exists(progress):
            break
        log(f"sweep {kind}: the run ended early (exit {rc}); resuming ({attempt + 1})")
        rc, text = run_once(cmd + ["--sweep-resume"], progress, stall)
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
    if exe:
        assert out, "--selftest with --exe needs --out"
        os.makedirs(out, exist_ok=True)
        path = os.path.join(out, "synthetic.sweep.json")
        if os.path.exists(path):
            os.remove(path)
        rc = sweep(exe, "synthetic", path, ["--workers", "4"], exit_at="SWP_Corvette", log=lambda s: None)
        assert rc == 0 and os.path.isfile(path), rc
        got = sweep_family({}, Sweeps.from_paths([out]))
        assert [(x["name"], x["kind"]) for x in got["findings"]] == [
            ("SWP_Corvette", "crash"), ("SWP_Dud_Frigate", "fired"), ("SWP_Stalled_Frigate", "moved")], got
        assert got["figures"]["types"] == 5, got
    print("sweep selftest: OK")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--kind", choices=("space", "land", "synthetic"))
    ap.add_argument("--exe", default=os.path.join(ROOT, "build", "bin", "alamo_headless.exe"))
    ap.add_argument("--game", default=os.environ.get("ALAMO_FOC_DATA", ""))
    ap.add_argument("--map")
    ap.add_argument("--factions")
    ap.add_argument("--types", help="NAME,PREFIX*,... (case-insensitive)")
    ap.add_argument("--limit", type=int)
    ap.add_argument("--workers", type=int, default=4)
    ap.add_argument("--stall", type=float, default=900.0, help="seconds without progress before a run is killed")
    ap.add_argument("--out", help="the alamo.sweep document (with --selftest: a folder)")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("mod_args", nargs="*", help="MODPATH=... / STEAMMOD=... arguments")
    a = ap.parse_args()
    if a.selftest:
        return selftest(a.exe if os.path.isfile(a.exe) and a.out else None, a.out)
    if not a.kind or not a.out:
        ap.error("--kind and --out are needed")
    extra = ["--workers", str(a.workers)] + (["--game", a.game] if a.game else []) + (["--map", a.map] if a.map else []) \
        + (["--factions", a.factions] if a.factions else []) + (["--sweep-types", a.types] if a.types else []) \
        + (["--sweep-limit", str(a.limit)] if a.limit else []) + list(a.mod_args)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    return sweep(a.exe, a.kind, a.out, extra, stall=a.stall)


if __name__ == "__main__":
    sys.exit(main())
