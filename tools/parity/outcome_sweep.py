"""AI-vs-AI outcome sweeps: one skirmish scenario over seeds 1..N, judged by the share of seeds, not by one seed.

Standard library only; `parity_harness.py outcome` is the command line, this module the reader and the judge (2026-11-19). Before, every "battle ends" ctest in engine/apps/CMakeLists.txt was pinned to one hand-picked seed and
re-pinned whenever a sim change moved that seed's battle (21 re-pins in two weeks); a random-driven outcome is tier 2
(docs/SIMULATION.md "Parity tiers"): its distribution over seeds is what must hold. Determinism is proved by the CRC
golden runs (one fixed seed each), not here.

A scenario (tools/parity/outcomes.json) is the alamo_headless arguments without --seed, the seed count and what must
hold over those seeds:

  min_end_share   the share of seeds whose battle ends with a winner before the tick limit (default 0: no end needed);
  end_frames      [lo, hi]: the end frame of every ended seed lies in this range;
  count_by        a frame: the report also counts the seeds that ended by it (never judged, like the median end frame);
  max_lua_seeds   seeds allowed to log a Lua error that is not one of retail's documented errors (default 0;
                  skirmish_run.cpp kRetailLuaErrors, docs/SIMULATION.md "Retail Lua errors in outcome tests");
  fielded         [{"label", "types", "min_seeds", "why"} (+ "min_walked", default 1)]: --report-fielded adds unit rows
                  to the skirmish JSON. At least min_seeds seeds must field one of `types` (unit type names, any
                  case, either slot) whose units walk min_walked or more in all (2-D distance summed over those types), so a
                  movement scenario keeps the unit kinds it was made for (Walk_Transition walkers, Destroyer droids);
  known_lua       [{"text", "group", "why"}]: a Lua error containing text is a known port bug that the open roadmap
                  group owns: reported with its group, not counted against max_lua_seeds; drop the entry when the
                  group lands its fix (any other non-retail error still fails);
  retail          [[run, end frame or null], ...]: the skai exit test (docs/SIMULATION.md "skai exit
                  test", formerly tools/probe_mod/q2_traces/analysis/skai_exit.py): the port's end rate
                  against retail's by a two-sided Fisher exact test (pass while p >= 0.05), and, when both sides have
                  ended games, the median port end frame >= retail's earliest end frame - 3000 (one-sided: the tick cap
                  cuts the late side, and a port that ends too late ends too rarely, which the rate test sees).

Every seed must also run to its end without a crash, and a seed whose run fails one of alamo_headless's own checks
(--expect-battle-end's station-retreat and proposed-goal checks) for any reason but "not ended" or a Lua error fails
the scenario.
"""
import math
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from skirmish_result import prepare_result, read_result  # noqa: E402

ALPHA = 0.05
FRAME_MARGIN = 3000
KEYS = {"args", "seeds", "why", "min_end_share", "end_frames", "count_by", "max_lua_seeds", "known_lua", "retail", "fielded"}
FIELDED_KEYS = {"label", "types", "min_seeds", "why", "min_walked"}

def ticks_of(args):
    return int(args[args.index("--ticks") + 1]) if "--ticks" in args else None


def from_result(doc, ticks, rc):
    if doc is None:
        return dict(rc=rc, ran=False, ended=False, frame=None, winner="-", victory="-", lua_total=0,
                    lua_retail=0, lua_other=0, lua_texts=[], fielded={})
    b = doc["battle"] or {}
    winner, frame = b.get("winner"), b.get("frames")
    ended = doc.get("ended", winner is not None and (ticks is None or frame < ticks))
    fielded = {}
    for unit, count, distance in doc["fielded"]:
        acc = fielded.setdefault(unit.upper(), [0, 0])
        acc[0] += count
        acc[1] += distance
    return dict(rc=rc, ran=True, ended=ended, frame=frame if ended else None, winner=winner if winner is not None else "-",
                victory=b.get("victory", "-"), lua_total=doc["lua_errors"], lua_retail=doc["retail_lua_errors"],
                lua_other=doc["lua_errors"] - doc["retail_lua_errors"], lua_texts=doc["lua_texts"], fielded=fielded)


def walked(r, types):
    """Units fielded and distance walked of `types` in one run (outcome)."""
    n = d = 0
    for t in types:
        n, d = n + r["fielded"].get(t.upper(), [0, 0])[0], d + r["fielded"].get(t.upper(), [0, 0])[1]
    return n, d


def fisher_two_sided(a, n1, b, n2):
    """p of a two-sided Fisher exact test on a/n1 against b/n2 (sum of tables no more likely than the observed one)."""
    k = a + b
    n = n1 + n2

    def pmf(x):
        return math.comb(n1, x) * math.comb(n2, k - x) / math.comb(n, k)

    obs = pmf(a)
    lo, hi = max(0, k - n2), min(k, n1)
    return min(1.0, sum(pmf(x) for x in range(lo, hi + 1) if pmf(x) <= obs * (1 + 1e-9)))


def median(v):
    s = sorted(v)
    m = len(s) // 2
    return s[m] if len(s) % 2 else (s[m - 1] + s[m]) / 2


def known_count(scen, r):
    """Non-retail Lua errors of a run that are a known port bug of the scenario (known_lua)."""
    texts = [k["text"] for k in scen.get("known_lua", [])]
    return sum(1 for t in r["lua_texts"] if any(k in t for k in texts))


def seed_text(seed, r, fielded=()):
    if not r["ran"]:
        return "seed %d: missing or invalid skirmish JSON (exit %s)" % (seed, r["rc"])
    t = "seed %d: %s" % (seed, ("ended %d, winner %s, victory %s" % (r["frame"], r["winner"], r["victory"]))
                         if r["ended"] else "no end")
    if r.get("fielded") and fielded:
        parts = []
        for f in fielded:
            n, d = walked(r, f["types"])
            if n:
                parts.append("%s x%d walked %d" % (f["label"], n, d))
        t += ", fielded: " + ("; ".join(parts) if parts else "none")
    if r["lua_total"]:
        t += ", Lua errors %d (%d retail)" % (r["lua_total"], r["lua_retail"])
    return t


def judge(sid, scen, runs):
    """runs: [(seed, outcome)]. Returns (ok, report lines)."""
    n = len(runs)
    expect_end = "--expect-battle-end" in scen["args"]
    ended = [(s, r["frame"]) for s, r in runs if r["ended"]]
    crashed = [s for s, r in runs if not r["ran"] or r["rc"] not in (0, 1)]
    known_seeds = [s for s, r in runs if known_count(scen, r)]
    lua_seeds = [s for s, r in runs if r["lua_other"] > known_count(scen, r)]
    # rc 1 with nothing that explains it: one of the host's own checks failed (station retreat, proposed goals).
    other = [s for s, r in runs if r["ran"] and r["rc"] == 1 and not r["lua_other"] and (r["ended"] or not expect_end)]
    lines = ["outcome %s: %d seeds (%d..%d), %s" % (sid, n, runs[0][0], runs[-1][0], " ".join(scen["args"]))]
    ok = True

    def verdict(cond, text):
        nonlocal ok
        ok = ok and cond
        lines.append("  %-5s %s" % ("pass" if cond else "FAIL", text))

    verdict(not crashed, "every seed runs to its end (crashed: %s)" % (crashed or "none"))
    need = float(scen.get("min_end_share", 0))
    share = len(ended) / n if n else 0.0
    verdict(share >= need - 1e-9, "ended %d/%d = %.0f%% (need >= %.0f%%)" % (len(ended), n, 100 * share, 100 * need))
    if "end_frames" in scen and ended:
        lo, hi = scen["end_frames"]
        out = [s for s, f in ended if not lo <= f <= hi]
        verdict(not out, "end frames %d..%d (need %d..%d; outside: %s)" % (
            min(f for _, f in ended), max(f for _, f in ended), lo, hi, out or "none"))
    if ended:
        by = " ended by frame %d: %d of %d," % (scen["count_by"], sum(f <= scen["count_by"] for _, f in ended), n) if "count_by" in scen else ""
        lines.append("  note %s median end frame %g" % (by, median([f for _, f in ended])))
    allowed = int(scen.get("max_lua_seeds", 0))
    verdict(len(lua_seeds) <= allowed, "seeds with a non-retail Lua error: %s (allowed %d)" % (lua_seeds or "none", allowed))
    for k in scen.get("known_lua", []):
        hit = [s for s, r in runs if any(k["text"] in t for t in r["lua_texts"])]
        lines.append("  known %s, port bug of %s: seeds %s" % (k["text"][:70], k["group"], hit or "none"))
    verdict(not other, "seeds failing another check of the run: %s" % (other or "none"))
    for f in scen.get("fielded", []):
        need_walk = int(f.get("min_walked", 1))
        hit = [s for s, r in runs if r["ran"] and walked(r, f["types"])[1] >= need_walk]
        verdict(len(hit) >= int(f["min_seeds"]), "fielded %s (%s, walked >= %d): seeds %s (need >= %d)" % (
            f["label"], "/".join(f["types"]), need_walk, hit or "none", int(f["min_seeds"])))
    if "retail" in scen:
        retail = [f for _, f in scen["retail"]]
        r_end = [f for f in retail if f is not None]
        p = fisher_two_sided(len(ended), n, len(r_end), len(retail))
        verdict(p >= ALPHA, "retail rate: port %d/%d, retail %d/%d %s, Fisher p = %.3f (need >= %g)" % (
            len(ended), n, len(r_end), len(retail), sorted(r_end), p, ALPHA))
        if r_end and ended:
            floor = min(r_end) - FRAME_MARGIN
            med = median([f for _, f in ended])
            verdict(med >= floor, "retail frames: port median %g >= retail earliest %d - %d = %d" % (
                med, min(r_end), FRAME_MARGIN, floor))
        else:
            lines.append("  n/a   retail frames (no ended game on one side)")
    lines += ["    " + seed_text(s, r, scen.get("fielded", [])) for s, r in runs]
    lines.append("outcome %s: %s" % (sid, "PASS" if ok else "FAIL"))
    return ok, lines


def check_scenarios(scens):
    """Problems with outcomes.json (unknown keys, missing fields); [] when it is well formed."""
    bad = []
    for sid, s in scens.items():
        if sid.startswith("_"):
            continue
        for k in set(s) - KEYS:
            bad.append("%s: unknown key %s" % (sid, k))
        for k in ("args", "seeds", "why"):
            if k not in s:
                bad.append("%s: no %s" % (sid, k))
        if "--seed" in s.get("args", []):
            bad.append("%s: --seed in args (the sweep adds it)" % sid)
        if ticks_of(s.get("args", [])) is None:
            bad.append("%s: no --ticks" % sid)
        for k in s.get("known_lua", []):
            if set(k) != {"text", "group", "why"}:
                bad.append("%s: known_lua entry needs text, group and why" % sid)
        for f in s.get("fielded", []):
            if set(f) - FIELDED_KEYS or not {"label", "types", "min_seeds", "why"} <= set(f):
                bad.append("%s: fielded entry needs label, types, min_seeds and why (min_walked optional)" % sid)
        if s.get("fielded") and "--report-fielded" not in s.get("args", []):
            bad.append("%s: fielded needs --report-fielded in args" % sid)
    return bad


def run_seed(exe, out_dir, scen, seed, reuse=False):
    """Run one seed or reuse its seed_<s>.out.json result and seed_<s>.out.rc exit code."""
    log = os.path.join(out_dir, "seed_%d.out" % seed)
    rc_path = log + ".rc"
    result_path = log + ".json"
    cached = reuse and os.path.exists(rc_path)
    if not cached:
        cmd = [exe] + list(scen["args"]) + ["--seed", str(seed)] + prepare_result(result_path)
        with open(log, "w", encoding="utf-8", errors="replace") as fh:
            rc = subprocess.run(cmd, stdout=fh, stderr=subprocess.STDOUT).returncode
        with open(rc_path, "w") as fh:
            fh.write("%d\n" % rc)
    with open(rc_path) as fh:
        rc = int(fh.read().strip() or "0")
    ticks = ticks_of(scen["args"])
    return seed, from_result(read_result(result_path), ticks, rc)


def selftest(check):
    """Synthetic outputs only (no game data). check(cond, what) records a failure."""
    check(abs(fisher_two_sided(10, 10, 3, 5) - 0.0952) < 1e-3, "outcome: Fisher p of 10/10 vs 3/5")
    check(fisher_two_sided(1, 10, 1, 4) > 0.5 and fisher_two_sided(5, 10, 0, 1) == 1.0, "outcome: Fisher p near 1")
    check(fisher_two_sided(10, 10, 0, 5) < 0.001, "outcome: Fisher p of 10/10 vs 0/5")
    doc = dict(battle=dict(winner="Empire", victory="14", frames=18429, starbase_lost=False),
               fielded=[["X", 1, 15], ["x", 2, 20]], lua_errors=3, retail_lua_errors=2, lua_texts=["bad"])
    import json
    import tempfile
    from pathlib import Path

    doc.update(schema="alamo.skirmish", version=1, ticks=18429, orders=3, rejected=0, decisions=10, final_crc="0123456789abcdef")
    with tempfile.TemporaryDirectory() as directory:
        log = Path(directory) / "seed_1.out"
        log.write_text("skirmish-ai synthetic workers 0: 10 ticks (1 ms), 0 Lua errors, final CRC abcd\n")
        Path(str(log) + ".rc").write_text("0")
        scenario = {"args": ["--ticks", "36000"]}
        _, missing = run_seed(None, directory, scenario, 1, reuse=True)
        check(not missing["ran"], "outcome: no verdict from a cached log")
        check("missing or invalid skirmish JSON" in seed_text(1, missing), "outcome: identify missing result")
        log.unlink()  # Reusing a result needs no console log.
        path = Path(str(log) + ".json")
        path.write_text(json.dumps(doc))
        _, typed = run_seed(None, directory, scenario, 1, reuse=True)
        check(prepare_result(path) == ["--skirmish-result", str(path)] and not path.exists(), "outcome: remove stale result")
        path.write_text(json.dumps(dict(doc, battle=None, ended=False)))
        check(not from_result(read_result(path), 36000, 0)["ended"], "outcome: unfinished battle")
        for invalid in (dict(version=2), dict(schema="other"), dict(battle=None, ended=True), dict(retail_lua_errors=4),
                        dict(final_crc="abc"), dict(final_crc="0123456789abcdeg")):
            path.write_text(json.dumps(dict(doc, **invalid)))
            check(read_result(path) is None, f"outcome: reject malformed document with {invalid}")
    check(typed["ended"] and typed["frame"] == 18429 and typed["lua_other"] == 1 and typed["fielded"] == {"X": [3, 35]},
          "outcome: typed result and counters")
    check(not from_result(dict(doc, ended=False), 36000, 1)["ended"], "outcome: explicit verdict takes precedence")
    check(not from_result(doc, 18429, 0)["ended"], "outcome: frame limit excludes equal frames")
    check(not from_result(None, 36000, 0)["ran"], "outcome: a missing document fails the run")
    check(not from_result(dict(doc, battle=dict(doc["battle"], winner=None)), 36000, 0)["ended"], "outcome: no winner")
    check(from_result(dict(doc, battle=dict(doc["battle"], winner="none")), 36000, 0)["ended"], "outcome: faction named none")
    check(typed["winner"] == "Empire" and typed["lua_retail"] == 2, "outcome: faction and documented Lua errors")

    def runs(frames, lua=(), rc=None):
        out = []
        for i, f in enumerate(frames, 1):
            entry = dict(doc, battle=dict(doc["battle"], frames=f) if f else None, fielded=[],
                         lua_errors=int(i in lua), retail_lua_errors=0, lua_texts=[])
            out.append((i, from_result(entry, 36000, (rc or {}).get(i, 1 if i in lua else 0))))
        return out
    sc = {"args": ["--ticks", "36000"], "seeds": 4, "why": "t", "min_end_share": 0.5, "end_frames": [10000, 35999]}
    check(judge("x", sc, runs([12000, None, 15000, None]))[0], "outcome: 2/4 ended passes at 50%")
    check(not judge("x", sc, runs([12000, None, None, None]))[0], "outcome: 1/4 ended fails at 50%")
    check("  note  ended by frame 14400: 1 of 4, median end frame 13500" in judge("x", dict(sc, count_by=14400), runs([12000, None, 15000, None]))[1],
          "outcome: count_by and the median are reported")
    check(not judge("x", sc, runs([5000, 12000, None, None]))[0], "outcome: an end before the range fails")
    check(not judge("x", sc, runs([12000, 13000, None, None], lua=(3,)))[0], "outcome: a non-retail Lua error fails")
    check(judge("x", dict(sc, max_lua_seeds=1), runs([12000, 13000, None, None], lua=(3,)))[0],
          "outcome: max_lua_seeds allows one")
    check(not judge("x", sc, runs([12000, 13000, None, None], rc={1: 1}))[0], "outcome: an unexplained exit 1 fails")
    mdu = "AI_PLAN_X: SCRIPT ERROR: GameObjectWrapper::Build -- Object U is not a valid build location."
    kr = runs([12000, 13000, None, None], lua=(3,))
    kr[2][1]["lua_texts"] = [mdu]
    kn = dict(sc, known_lua=[{"text": "is not a valid build location", "group": "mdu1", "why": "w"}])
    check(judge("x", kn, kr)[0] and not judge("x", sc, kr)[0], "outcome: a known_lua error is reported, not failed")
    kr[3][1].update(lua_other=1, lua_total=1, rc=1, lua_texts=[mdu.replace("valid build location", "valid target")])
    check(not judge("x", kn, kr)[0], "outcome: another non-retail error still fails beside a known one")
    check(not judge("x", sc, runs([12000, 13000, None, None], rc={2: 3}))[0], "outcome: a crash exit fails")
    ex = dict(sc, args=["--ticks", "36000", "--expect-battle-end"])
    check(judge("x", ex, runs([12000, 13000, None, None], rc={3: 1, 4: 1}))[0],
          "outcome: exit 1 of a seed that did not end is its no-end, not another failure")
    # The skai exit judgement (formerly skai_exit.py's selftest): Empire AI, retail 5 of 7 ended from 22544 on.
    rt = [["a", None], ["b", 25707], ["c", None], ["d", 23746], ["e", 26522], ["f", 28196], ["g", 22544]]
    sk = {"args": ["--ticks", "36000"], "seeds": 10, "why": "t", "retail": rt}
    check(not judge("x", sk, runs([18000] * 10))[0], "outcome: retail frames - every port end too early fails")
    check(judge("x", sk, runs([24000] * 6 + [None] * 4))[0], "outcome: retail rate and frames pass")
    fl = [["AT_ST_WALKER", 2, 950], ["Destroyer_Droid", 3, 40]]
    r = from_result(dict(doc, fielded=fl), 36000, 0)
    check(r["fielded"] == {"AT_ST_WALKER": [2, 950], "DESTROYER_DROID": [3, 40]}, "outcome: fielded units")
    check(walked(r, ["at_st_walker", "AT_AA_WALKER"]) == (2, 950), "outcome: fielded types any case, summed")
    fs = dict(sc, args=["--ticks", "36000", "--report-fielded"],
              fielded=[{"label": "walkers", "types": ["AT_ST_WALKER"], "min_seeds": 1, "min_walked": 100, "why": "w"},
                       {"label": "droids", "types": ["DESTROYER_DROID"], "min_seeds": 1, "min_walked": 100, "why": "w"}])
    fr = runs([12000, 13000, None, None])
    fr[0][1]["fielded"] = r["fielded"]
    check(not judge("x", fs, fr)[0], "outcome: droids walking 40 < 100 fail the fielded check")
    fr[1][1]["fielded"] = dict(r["fielded"], DESTROYER_DROID=[3, 400])
    ok_f, fl_lines = judge("x", fs, fr)
    check(ok_f and any("fielded: walkers x2 walked 950; droids x3 walked 400" in ln for ln in fl_lines),
          "outcome: one seed each passes, seed lines list the fielded types")
    check(check_scenarios({"a": dict(fs, seeds=4)}) == [], "outcome: a good fielded scenario")
    check(len(check_scenarios({"a": dict(fs, args=["--ticks", "1"])})) == 1, "outcome: fielded without --report-fielded")
    check(check_scenarios({"a": {"args": ["--ticks", "1"], "seeds": 1, "why": "w"}}) == [], "outcome: a good scenario")
    check(len(check_scenarios({"a": {"args": ["--seed", "1"], "seeds": 1, "bogus": 1}})) == 4,
          "outcome: unknown key, no why, --seed, no --ticks")
