#!/usr/bin/env python3
"""Compatibility grades G0-G4 for one mod or stack (docs/MODS.md "Compatibility grades").

The corpus runner (run_corpus.py) collects one *result* per setup: the load report summary of `alamo_mod_check` (v5) and
the outcome of each headless run and smoke. This module turns that into a grade, the blockers that keep it from the next
grade, and compares two sweeps (a grade drop is a regression). The rules live here once; the C++ load report supplies
only its static part (`grade.grade` G0 / G1 and `grade.g3_static` with its `blocking` list).

Grades (each includes the ones below it):
  G0 Refused  the load report has errors (the data does not load, a base-EaW mod, a stack cycle, a check error), or
              alamo_mod_check itself failed.
  G1 Loads    0 errors.
  G2 Runs     G1, and every headless run passed: space and land skirmish (3000 ticks, workers 0 and 4, CRC logs equal),
              one galactic campaign (9000 ticks): exit 0, no timeout, AI orders and decisions, no Lua error beyond the
              documented retail ones (ASan sweeps: no sanitizer report). A mod with no skirmish map of a kind has that
              run "n/a" (nothing to check, not a blocker).
  G3 Plays    G2, and the hidden smokes (skirmish, campaign) passed and the report's static G3 part holds
              (`grade.g3_static`: no honour gap, binding gap, missing reward or token, asset reject or unconfirmed
              salvage in the mod's own content).
  G4 Matches  G3, and the mod's parity harness scenario (corpus.json `parity_scenario`, tools/parity/scenarios.json)
              passed against the retail probe runs of that mod: `parity_harness.py run` exit 0 (#705). Only a sweep with the
              opt-in `parity` stage gives it; a mod with no scenario, or a scenario whose retail references are missing
              (exit 77), stays G3 with that as its blocker. A parity blocker is never accepted: G4 is the retail agreement
              itself.

Accepted blockers: corpus.json may list, per setup, blockers that are explained as retail-equivalent or as the mod's own
design (with a `why` and a reference, e.g. legacy docs/MODS.md §10.4 t44). A blocker matching one (regex search) is reported under
`accepted` and does not lower the grade.

Stages: a sweep that skipped the runs (--stages check) cannot give more than G1, one that skipped the smokes not more
than G2, one without the opt-in `parity` stage not more than G3 (the default stages are check, runs and smokes). A drop is counted against the previous grade capped the same way, so a quicker sweep is not a regression.

  python -I tools/modcorpus/grade.py --selftest
  python -I tools/modcorpus/grade.py RESULT.json [--corpus corpus.json]   grade one per-setup result file
"""
from __future__ import annotations

import argparse
import json
import os
import re
import sys

GRADES = ("G0", "G1", "G2", "G3", "G4")
RUNS = ("space", "land", "galactic")
SMOKES = ("smoke_skirmish", "smoke_campaign")
ALL_STAGES = ("check", "runs", "smokes", "parity")
DEFAULT_STAGES = ("check", "runs", "smokes")  # parity is opt-in: it needs the retail probe runs of each mod (#703)


def grade_index(g: str) -> int:
    return GRADES.index(g) if g in GRADES else -1


def stage_cap(stages) -> str:
    """The highest grade a sweep with these stages can give."""
    stages = set(stages or DEFAULT_STAGES)
    if "runs" not in stages:
        return "G1"
    if "smokes" not in stages:
        return "G2"
    if "parity" not in stages:
        return "G3"
    return "G4"


def _report_blockers(report: dict | None) -> list[str]:
    """Why the static check refuses the mod (G0)."""
    if report is None:
        return ["mod_check: no report"]
    out: list[str] = []
    if report.get("tool_error"):
        out.append("port: alamo_mod_check failed: " + report["tool_error"])  # a port failure, not the mod's (no load report)
    if report.get("no_data"):
        out.append("no Data folder: nothing to mount")
    for e in report.get("stack_errors", []):
        out.append("stack: " + e)
    if report.get("base_eaw"):
        out.append("base-EaW mod (D1)")
    if report.get("loaded") is False:
        out.append("load: " + (report.get("load_error") or "the data does not load"))
    for e in report.get("check_errors", []):
        out.append("check: " + e)
    if report.get("no_startable_campaign"):
        out.append("campaigns: no campaign has planets")
    errors = int(report.get("errors", 0) or 0)
    if errors and not out:
        out.append(f"mod_check: {errors} error(s)")
    return out


def _run_blockers(name: str, run: dict | None, asan: bool = False) -> tuple[list[str], list[str]]:
    """(blockers, notes) of one headless run."""
    if run is None:
        return [f"{name}: not run"], []
    st = run.get("status")
    if st == "n/a":
        return [], [f"{name}: n/a ({run.get('why', 'nothing to run')})"]
    if st == "timeout":
        return [f"{name}: timeout after {run.get('seconds', '?')} s"], []
    out: list[str] = []
    if st not in ("ok", "failed"):
        out.append(f"{name}: {st or 'no status'}")
    if run.get("exit") not in (0, None):
        out.append(f"{name}: exit {run.get('exit')}" + (f" ({run['error']})" if run.get("error") else ""))
    if asan and run.get("sanitizer"):
        out.append(f"{name}: sanitizer report: {run['sanitizer']}")
    if run.get("parsed") is False:
        reason = "no summary line" if name in ("galactic", "asan galactic") else "missing or invalid skirmish JSON"
        out.append(f"{name}: {reason}")
        return out, []
    if name != "galactic" and run.get("deterministic") is False:
        out.append(f"{name}: workers 0 vs 4 differ" + (f": {run['compare']}" if run.get("compare") else ""))
    if int(run.get("orders", 0) or 0) == 0:
        out.append(f"{name}: no AI orders")
    if int(run.get("decisions", 0) or 0) == 0:
        out.append(f"{name}: no AI decisions")
    def lua_count(w: dict) -> int:
        return int(w.get("lua_errors", 0) or 0) - int(w.get("retail_lua_errors", 0) or 0)

    # The summary repeats the last worker. An error exclusive to worker 0 must still block.
    lua = lua_count(run)
    if any(lua_count(w) != lua for w in run.get("workers", {}).values()):
        out.append(f"{name}: workers 0 vs 4 differ in Lua error count")
    if lua > 0:
        out.append(f"{name}: {lua} Lua error(s)" + (f": {run['first_lua_error']}" if run.get("first_lua_error") else ""))
    return out, []


def _smoke_blockers(name: str, smoke: dict | None) -> list[str]:
    if smoke is None:
        return [f"{name}: not run"]
    st = smoke.get("status")
    if st == "ok":
        return []
    if st == "timeout":
        return [f"{name}: timeout after {smoke.get('seconds', '?')} s"]
    detail = smoke.get("error") or ""
    return [f"{name}: {st or 'failed'} (exit {smoke.get('exit')})" + (f": {detail}" if detail else "")]


def _parity_blockers(parity: dict | None) -> list[str]:
    """What keeps a G3 mod from G4: its parity harness scenario's result (run_corpus.Runner.parity)."""
    if parity is None:
        return ["parity: not run"]
    st = parity.get("status")
    if st == "ok":
        return []
    if st == "n/a":
        return ["parity: no harness scenario (corpus.json parity_scenario, #704)"]
    if st == "skipped":
        return [f"parity: {parity.get('scenario', '?')} skipped: " + (parity.get("error") or "no retail references (#703)")]
    if st == "timeout":
        return [f"parity: {parity.get('scenario', '?')} timeout after {parity.get('seconds', '?')} s"]
    detail = parity.get("error") or ""
    return [f"parity: {parity.get('scenario', '?')} {st or 'failed'} (exit {parity.get('exit')})" + (f": {detail}" if detail else "")]


def _only_lua_error(run: dict, text: str) -> bool:
    """Require identical evidence from both normal skirmish runs, including on a cache hit."""
    workers = run.get("workers", {})
    count = run.get("lua_errors", 0)
    return count > 0 and set(workers) == {"0", "4"} and all(
        w.get("lua_errors") == count and w.get("retail_lua_errors") == 0 and w.get("lua_counts") == {text: count}
        for w in workers.values())


def _accept(blockers: list[str], accepts: list[dict], runs: dict | None = None) -> tuple[list[str], list[dict]]:
    kept, accepted = [], []
    for b in blockers:
        run = (runs or {}).get(b.partition(":")[0], {})
        hit = next((a for a in accepts if re.search(a.get("blocker", "^$"), b)
                    and ("lua_text" not in a or _only_lua_error(run, a["lua_text"]))), None)
        if hit:
            accepted.append({"blocker": b, "why": hit.get("why", ""), "ref": hit.get("ref", "")})
        else:
            kept.append(b)
    return kept, accepted


def grade(result: dict, accepts: list[dict] | None = None) -> dict:
    """{grade, blocking (what keeps it from the next grade, first = first blocker), accepted, notes, cap}."""
    # Parent settings reach submods. A reviewed stack must match even on a cache hit.
    accepts = [a for a in accepts or [] if "fingerprint" not in a or
               (result.get("fingerprint") and result["fingerprint"] == a["fingerprint"])]
    stages = result.get("stages") or list(DEFAULT_STAGES)
    cap = stage_cap(stages)
    report = result.get("report")
    notes: list[str] = []
    accepted: list[dict] = []

    g0 = _report_blockers(report)
    g0, acc = _accept(g0, accepts)
    accepted += acc
    if g0:
        return {"grade": "G0", "blocking": g0, "accepted": accepted, "notes": notes, "cap": cap}
    if cap == "G1":
        notes.append("runs not in this sweep: G1 at most")
        return {"grade": "G1", "blocking": [], "accepted": accepted, "notes": notes, "cap": cap}

    runs = result.get("runs") or {}
    asan = bool(result.get("asan_mode"))
    g1: list[str] = []
    for name in RUNS:
        b, n = _run_blockers(name, runs.get(name), asan)
        g1 += b
        notes += n
    for name, run in sorted((result.get("asan") or {}).items()):  # --asan: the same runs under the ASan build
        b, n = _run_blockers("asan " + name, run, True)
        g1 += b
        notes += n
    g1, acc = _accept(g1, accepts, runs)
    accepted += acc
    if g1:
        return {"grade": "G1", "blocking": g1, "accepted": accepted, "notes": notes, "cap": cap}
    if cap == "G2":
        notes.append("smokes not in this sweep: G2 at most")
        return {"grade": "G2", "blocking": [], "accepted": accepted, "notes": notes, "cap": cap}

    g2: list[str] = []
    for name in SMOKES:
        g2 += _smoke_blockers(name, (result.get("smokes") or {}).get(name))
    rg = (report or {}).get("grade") or {}
    if not rg.get("g3_static", False):
        g2 += ["static: " + b for b in rg.get("blocking", [])] or ["static: G3 part open"]
    g2, acc = _accept(g2, accepts)
    accepted += acc
    if g2:
        return {"grade": "G2", "blocking": g2, "accepted": accepted, "notes": notes, "cap": cap}
    if cap == "G3":
        return {"grade": "G3", "blocking": [], "accepted": accepted, "notes": notes, "cap": cap}

    g3 = _parity_blockers(result.get("parity"))  # never accepted: G4 is the retail agreement itself
    if g3:
        return {"grade": "G3", "blocking": g3, "accepted": accepted, "notes": notes, "cap": cap}
    return {"grade": "G4", "blocking": [], "accepted": accepted, "notes": notes, "cap": cap}


def _norm_blocker(b: str) -> str:
    """A blocker without its counts, so '3 Lua error(s)' and '4 Lua error(s)' are the same blocker."""
    return re.sub(r"\d+", "N", b.split(": ", 2)[0] + ": " + (b.split(": ", 2)[1] if ": " in b else ""))


def _entry(e: dict) -> tuple[str, list[str]]:
    """(grade, blocking) of a matrix entry: run_corpus writes {"grade": {"grade", "blocking", ...}}, a flat
    {"grade": "G1", "blocking": [...]} is read too."""
    g = e.get("grade", "G0")
    if isinstance(g, dict):
        return g.get("grade", "G0"), list(g.get("blocking", []))
    return g, list(e.get("blocking", []))


def compare(previous: dict, current: dict) -> dict:
    """Compare two matrices ({"stages": [...], "mods": {key: {"grade": ..., "blocking": [...]}}}).

    Returns {"drops": [{key, before, after, first_new_blocker}], "raised": [...], "new": [keys], "gone": [keys]}. A previous
    grade above what the current stages can give is capped first (a quicker sweep is not a drop)."""
    prev_mods, cur_mods = previous.get("mods", {}), current.get("mods", {})
    cap = stage_cap(current.get("stages"))
    out = {"drops": [], "raised": [], "new": sorted(set(cur_mods) - set(prev_mods)), "gone": sorted(set(prev_mods) - set(cur_mods))}
    for key in sorted(set(prev_mods) & set(cur_mods)):
        (before, old_blocking), (after, blockers) = _entry(prev_mods[key]), _entry(cur_mods[key])
        before_capped = GRADES[min(grade_index(before), grade_index(cap))] if grade_index(before) >= 0 else before
        if grade_index(after) < grade_index(before_capped):
            old = {_norm_blocker(b) for b in old_blocking}
            new = [b for b in blockers if _norm_blocker(b) not in old]
            out["drops"].append({"key": key, "before": before, "after": after,
                                 "first_new_blocker": (new or blockers or ["(none listed)"])[0]})
        elif grade_index(after) > grade_index(before):
            out["raised"].append({"key": key, "before": before, "after": after})
    return out


def accepts_for(corpus: dict, key: str) -> list[dict]:
    return list((corpus.get("mods", {}).get(key) or {}).get("accept", [])) + list(corpus.get("accept_all", []))


# ---------------------------------------------------------------------------------------------------------------- selftest

def _ok_run(**kw) -> dict:
    r = {"status": "ok", "exit": 0, "orders": 10, "decisions": 20, "lua_errors": 0, "retail_lua_errors": 0, "deterministic": True}
    r.update(kw)
    return r


def _full(**kw) -> dict:
    res = {"stages": list(DEFAULT_STAGES),
           "report": {"errors": 0, "loaded": True, "grade": {"grade": "G1", "g3_static": True, "blocking": []}},
           "runs": {"space": _ok_run(), "land": _ok_run(), "galactic": _ok_run()},
           "smokes": {"smoke_skirmish": {"status": "ok", "exit": 0}, "smoke_campaign": {"status": "ok", "exit": 0}}}
    res.update(kw)
    return res


def selftest() -> int:
    fails = 0

    def check(name, got, want):
        nonlocal fails
        if got != want:
            fails += 1
            print(f"FAIL {name}: got {got!r}, want {want!r}")

    check("full G3", grade(_full())["grade"], "G3")
    check("no report", grade({"stages": ["check"]})["grade"], "G0")
    check("no Data", grade({"stages": ["check"], "report": {"no_data": True}})["blocking"], ["no Data folder: nothing to mount"])
    check("tool crash is a port failure", grade({"stages": ["check"], "report": {"tool_error": "exit -1073741819"}})["blocking"],
          ["port: alamo_mod_check failed: exit -1073741819"])
    r = grade(_full(report={"errors": 1, "loaded": False, "load_error": "GameConstants.xml unparsable"}))
    check("load error G0", (r["grade"], r["blocking"][0]), ("G0", "load: GameConstants.xml unparsable"))
    check("base-EaW G0", grade(_full(report={"errors": 1, "base_eaw": True}))["blocking"], ["base-EaW mod (D1)"])
    check("stack cycle G0", grade(_full(report={"errors": 1, "stack_errors": ["cycle: A -> B -> A"]}))["blocking"],
          ["stack: cycle: A -> B -> A"])
    check("bare error count", grade(_full(report={"errors": 3}))["blocking"], ["mod_check: 3 error(s)"])
    check("check stage cap", grade(_full(stages=["check"]))["grade"], "G1")
    check("runs stage cap", grade(_full(stages=["check", "runs"]))["grade"], "G2")
    res = _full()
    res["runs"]["space"] = _ok_run(deterministic=False, compare="tick 12 differs")
    r = grade(res)
    check("nondeterministic G1", (r["grade"], r["blocking"]), ("G1", ["space: workers 0 vs 4 differ: tick 12 differs"]))
    res = _full()
    res["runs"]["land"] = {"status": "n/a", "why": "no land skirmish map"}
    check("n/a land is no blocker", grade(res)["grade"], "G3")
    res = _full()
    res["runs"]["galactic"] = _ok_run(orders=0, lua_errors=2, retail_lua_errors=1)
    check("galactic blockers", grade(res)["blocking"], ["galactic: no AI orders", "galactic: 1 Lua error(s)"])
    check("retail lua allowed", grade(_full(runs={"space": _ok_run(lua_errors=2, retail_lua_errors=2), "land": _ok_run(),
                                                  "galactic": _ok_run()}))["grade"], "G3")
    res = _full()
    res["runs"]["space"] = {"status": "timeout", "seconds": 900}
    check("timeout", grade(res)["blocking"], ["space: timeout after 900 s"])
    res = _full()
    res["runs"]["space"] = _ok_run(parsed=False)
    res["runs"]["galactic"] = _ok_run(parsed=False)
    check("missing run results", grade(res)["blocking"], ["space: missing or invalid skirmish JSON", "galactic: no summary line"])
    res = _full()
    res["runs"]["space"] = _ok_run(status="failed", exit=3221225477, error="crash")
    check("crash", grade(res)["blocking"][0], "space: exit 3221225477 (crash)")
    res = _full()
    res["runs"]["galactic"] = _ok_run(orders=0)
    acc = [{"blocker": r"^galactic: no AI orders$", "why": "AI starts only after the human's popup", "ref": "legacy docs/MODS.md §10.4 t45"}]
    r = grade(res, acc)
    check("accepted blocker", (r["grade"], len(r["accepted"])), ("G3", 1))
    res = _full()
    workers = {w: {"lua_errors": 2, "retail_lua_errors": 0, "lua_counts": {"known": 2}} for w in ("0", "4")}
    acc = [{"blocker": r"^space: 2 Lua error\(s\)$", "lua_text": "known", "why": "mod data", "ref": "fixture"}]
    res["runs"]["space"] = _ok_run(workers={"0": workers["0"], "4": _ok_run(lua_counts={})})
    check("worker 0 errors still block a clean worker 4", grade(res, acc)["grade"], "G1")
    res["runs"]["space"] = _ok_run(lua_errors=2, workers={"0": _ok_run(lua_errors=3), "4": workers["4"]})
    count_only = [{"blocker": acc[0]["blocker"]}]
    check("worker 0 mismatch blocks a count-only exception for worker 4", grade(res, count_only)["grade"], "G1")
    res["runs"]["space"] = _ok_run(lua_errors=2, workers=workers)
    check("same Lua error on both workers", grade(res, acc)["grade"], "G3")
    for w in workers:
        workers[w]["lua_counts"] = {"known": 1, "unexpected": 1}
        check(f"same count but new error on worker {w}", grade(res, acc)["grade"], "G1")
        workers[w]["lua_counts"] = {"known": 2}
    del workers["0"]["lua_counts"]
    check("missing Lua evidence", grade(res, acc)["grade"], "G1")
    del workers["0"]
    check("missing worker", grade(res, acc)["grade"], "G1")
    res = _full(smokes={"smoke_skirmish": {"status": "failed", "exit": 1, "error": "step 12 of 91"}})
    r = grade(res)
    check("smoke failed", r["blocking"], ["smoke_skirmish: failed (exit 1): step 12 of 91", "smoke_campaign: not run"])
    res = _full()
    res["report"]["grade"] = {"grade": "G1", "g3_static": False, "blocking": ["honour_gap Foo.Bar"]}
    check("static open", grade(res)["blocking"], ["static: honour_gap Foo.Bar"])
    pinned = [{"blocker": r"^static: honour_gap Foo\.Bar$", "fingerprint": "abc", "why": "reviewed stack", "ref": "fixture"}]
    check("missing stack fingerprint", grade(res, pinned)["grade"], "G2")
    check("different stack", grade(dict(res, fingerprint="def"), pinned)["grade"], "G2")
    res["fingerprint"] = "abc"
    check("reviewed stack", grade(res, pinned)["grade"], "G3")
    res["report"]["grade"]["blocking"].append("honour_gap Foo.Baz")
    check("new finding still blocks", grade(res, pinned)["blocking"], ["static: honour_gap Foo.Baz"])
    res = _full(asan_mode=True, asan={"space": _ok_run(sanitizer="heap-use-after-free")})
    check("asan report", grade(res)["blocking"], ["asan space: sanitizer report: heap-use-after-free"])
    # G4 (#705): only with the parity stage, and only when the mod's harness scenario passed
    par = list(ALL_STAGES)
    check("parity cap", stage_cap(par), "G4")
    check("default stages cap G3", stage_cap(None), "G3")
    check("parity ok G4", grade(_full(stages=par, parity={"status": "ok", "exit": 0, "scenario": "tr_space"}))["grade"], "G4")
    r = grade(_full(stages=par))
    check("parity not run", (r["grade"], r["blocking"]), ("G3", ["parity: not run"]))
    r = grade(_full(stages=par, parity={"status": "n/a"}))
    check("no scenario", (r["grade"], r["blocking"]), ("G3", ["parity: no harness scenario (corpus.json parity_scenario, #704)"]))
    r = grade(_full(stages=par, parity={"status": "skipped", "exit": 77, "scenario": "tr_space"}))
    check("no retail references", r["blocking"], ["parity: tr_space skipped: no retail references (#703)"])
    r = grade(_full(stages=par, parity={"status": "failed", "exit": 1, "scenario": "tr_space", "error": "3 metric(s) FAIL"}),
              [{"blocker": "^parity", "why": "x"}])
    check("parity failure never accepted", (r["grade"], r["blocking"]), ("G3", ["parity: tr_space failed (exit 1): 3 metric(s) FAIL"]))
    res = _full(stages=par, parity={"status": "ok", "exit": 0})
    res["report"]["grade"] = {"grade": "G1", "g3_static": False, "blocking": ["honour_gap Foo.Bar"]}
    check("G2 mod not lifted by parity", grade(res)["grade"], "G2")

    prev = {"stages": list(DEFAULT_STAGES), "mods": {"A": {"grade": "G2", "blocking": ["smoke_campaign: failed (exit 1)"]},
                                                 "B": {"grade": "G1", "blocking": ["space: 3 Lua error(s)"]},
                                                 "C": {"grade": "G3", "blocking": []}, "D": {"grade": "G1", "blocking": []}}}
    cur = {"stages": list(DEFAULT_STAGES), "mods": {"A": {"grade": "G0", "blocking": ["load: bad XML"]},
                                                "B": {"grade": "G1", "blocking": ["space: 5 Lua error(s)"]},
                                                "C": {"grade": "G3", "blocking": []}, "E": {"grade": "G1", "blocking": []}}}
    c = compare(prev, cur)
    check("drop", c["drops"], [{"key": "A", "before": "G2", "after": "G0", "first_new_blocker": "load: bad XML"}])
    check("new / gone", (c["new"], c["gone"]), (["E"], ["D"]))
    quick = {"stages": ["check"], "mods": {"C": {"grade": "G1", "blocking": []}}}
    check("capped previous is no drop", compare(prev, quick)["drops"], [])
    check("raise", compare(cur, prev)["raised"], [{"key": "A", "before": "G0", "after": "G2"}])
    nested = {"stages": list(DEFAULT_STAGES), "mods": {"A": {"grade": {"grade": "G0", "blocking": ["load: bad XML"]}}}}
    check("nested matrix entries", compare(prev, nested)["drops"][0]["after"], "G0")
    g4prev = {"stages": list(ALL_STAGES), "mods": {"T": {"grade": "G4", "blocking": []}}}
    check("G4 capped to G3 by a default sweep", compare(g4prev, {"stages": list(DEFAULT_STAGES), "mods": {"T": {"grade": "G3", "blocking": []}}})["drops"], [])
    check("G4 -> G3 with parity is a drop", [d["first_new_blocker"] for d in compare(g4prev, {"stages": list(ALL_STAGES), "mods": {
        "T": {"grade": "G3", "blocking": ["parity: tr_space failed (exit 1)"]}}})["drops"]], ["parity: tr_space failed (exit 1)"])
    check("norm blocker", _norm_blocker("space: 3 Lua error(s): x"), _norm_blocker("space: 4 Lua error(s): y"))

    print(f"grade selftest: {'FAILED, ' + str(fails) + ' case(s)' if fails else 'ok'}")
    return 1 if fails else 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("result", nargs="?")
    ap.add_argument("--corpus", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "corpus.json"))
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    if not a.result:
        ap.error("RESULT.json or --selftest")
    with open(a.result, encoding="utf-8") as f:
        res = json.load(f)
    corpus = {}
    if os.path.isfile(a.corpus):
        with open(a.corpus, encoding="utf-8") as f:
            corpus = json.load(f)
    print(json.dumps(grade(res, accepts_for(corpus, res.get("key", ""))), indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
