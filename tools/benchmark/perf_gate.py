#!/usr/bin/env python3
"""Perf gate: is the simulation slower with this change than without it? (docs/DECISIONS.md "Optimizations are guarded")

    dev.cmd perf-gate [--base EXE] [--scenes a,b] [--pairs N] [--median-pct P] [--p99-pct P] [--json FILE]
    dev.cmd perf-gate snapshot

Times this build's alamo_headless (build\\bin\\alamo_headless.exe) against a base build on every sim-only bench scene
(tests\\benchmark\\*.abench without "host game"), in interleaved pairs: pair 1 runs base then new, pair 2 new then base,
and so on, so machine drift over minutes (up to ~8 % here) falls on both sides. Each run is one process
`alamo_headless --bench SCENE --runs 1 --warmup 0 --quiet --bench-allow-changed --bench-json OUT`; a run that other
processes slowed ("noisy") is retried after a pause. The gate holds every test slot (tools\\test_slots.py) while it runs,
so tests started elsewhere wait instead of skewing the timings.

Base, first found: --base EXE; build\\bin\\alamo_headless_base.exe (made by `dev.cmd perf-gate snapshot`, which copies
this tree's alamo_headless.exe; take it before the change); the main checkout's build\\bin\\alamo_headless.exe when this
is another worktree (dev.cmd sync keeps that at origin/main). The report names the commit each side was built from.

Per scene and side: the median over runs of each run's tick median, p99 and worst tick. A scene fails when, against its
base, the tick median is slower by more than --median-pct (default 5) or the p99 by more than --p99-pct (default 10),
each also by more than --min-ms (default 0.02 ms, below timer noise), or when it crosses a tick budget the base stayed
under (docs/SIMULATION.md "Latency budgets"): p99 at 16.7 ms, the worst tick at 16.7 ms (the every-tick goal) or at
33.3 ms (the hard limit). A scene whose runs stayed noisy after the retries is inconclusive.

Exit 0 passed; 1 a scene failed; 2 cannot run (no exe, base, scenes or game data); 3 inconclusive (noisy machine).
The last line is a 'Perf:' line for the pull request description (tools/landing_gate.py).
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import statistics
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))
import worker_sweep  # noqa: E402

TICK_GOAL_MS = 16.7   # one 60 fps frame: the p99 budget and the every-tick goal
HARD_LIMIT_MS = 33.3  # no tick above this
EXE = "alamo_headless.exe"
BASE_EXE = "alamo_headless_base.exe"


class CannotRun(Exception):
    pass


def headless_scenes(recipes: str = worker_sweep.RECIPES) -> list[str]:
    """The sim-only bench scenes: recipes without a 'host game' line (those need a window and a GPU)."""
    names = []
    for f in sorted(os.listdir(recipes)):
        if f.endswith(".abench"):
            with open(os.path.join(recipes, f), encoding="utf-8") as fh:
                if not any(line.split() == ["host", "game"] for line in fh):
                    names.append(f[:-len(".abench")])
    return names


def main_checkout() -> str | None:
    """The first worktree git lists (the main checkout), or None."""
    try:
        out = subprocess.run(["git", "worktree", "list", "--porcelain"], cwd=ROOT, capture_output=True, text=True).stdout
    except OSError:
        return None
    for line in out.splitlines():
        if line.startswith("worktree "):
            return os.path.normpath(line[len("worktree "):])
    return None


def find_base(bin_dir: str, explicit: str | None, main_root: str | None) -> str:
    if explicit:
        if not os.path.isfile(explicit):
            raise CannotRun(f"--base {explicit} does not exist")
        return explicit
    snap = os.path.join(bin_dir, BASE_EXE)
    if os.path.isfile(snap):
        return snap
    if main_root:
        other = os.path.join(main_root, "build", "bin", EXE)
        if os.path.isfile(other) and not os.path.samefile(other, os.path.join(bin_dir, EXE)):
            return other
    raise CannotRun("no base build: run `dev.cmd perf-gate snapshot` on the base commit before the change, pass "
                    "--base EXE, or run from a worktree whose main checkout has build\\bin\\alamo_headless.exe "
                    "(dev.cmd sync keeps it at origin/main)")


def side_stats(results: list[dict]) -> dict:
    """The median over runs of each run's tick median / p99 / worst, the build commit and the noisy count."""
    runs = [r for d in results for r in d.get("runs", [])]

    def med(key: str) -> float | None:
        v = [r[key] for r in runs if isinstance(r.get(key), (int, float))]
        return statistics.median(v) if v else None

    return {"runs": len(runs), "median_ms": med("median_ms"), "p99_ms": med("p99_ms"), "worst_ms": med("worst_ms"),
            "noisy": sum(1 for d in results if d.get("summary", {}).get("noisy")),
            "git": sorted({str(d.get("build", {}).get("git")) for d in results if d.get("build")}),
            "comparable": all(d.get("comparable", False) for d in results)}


def pct(base: float | None, new: float | None) -> float | None:
    return None if not base or new is None else (new - base) / base * 100.0


def judge(base: dict, new: dict, median_pct: float, p99_pct: float, min_ms: float) -> tuple[str, list[str]]:
    """('pass' | 'fail' | 'inconclusive', reasons) for one scene."""
    reasons = []
    for key, limit, label in (("median_ms", median_pct, "tick median"), ("p99_ms", p99_pct, "tick p99")):
        c = pct(base[key], new[key])
        if c is not None and c > limit and new[key] - base[key] > min_ms:
            reasons.append(f"{label} {base[key]:.3f} -> {new[key]:.3f} ms ({c:+.1f} %, limit {limit:g} %)")
    for key, line, label in (("p99_ms", TICK_GOAL_MS, "p99 budget"), ("worst_ms", TICK_GOAL_MS, "every-tick goal"),
                             ("worst_ms", HARD_LIMIT_MS, "hard limit")):
        if base[key] is not None and new[key] is not None and base[key] < line <= new[key]:
            reasons.append(f"{label}: {key[:-3]} {base[key]:.2f} -> {new[key]:.2f} ms crosses {line} ms")
    if reasons:
        return "fail", reasons
    if base["noisy"] * 2 > base["runs"] or new["noisy"] * 2 > new["runs"]:
        return "inconclusive", ["most runs were noisy (other processes used the CPU); close builds and tests, then rerun"]
    return "pass", []


def bench_once(runner, exe: str, scene: str, out: str, retries: int, sleep) -> dict:
    """One bench process; a noisy result is retried after a pause and the last one is kept."""
    cmd = [exe, "--bench", scene, "--runs", "1", "--warmup", "0", "--quiet", "--bench-allow-changed", "--bench-json", out]
    for attempt in range(retries + 1):
        rc, text = runner(cmd)
        if rc != 0 or not os.path.isfile(out):
            raise CannotRun(f"{os.path.basename(exe)} {os.path.basename(scene)} failed (exit {rc}): {text[-400:]}")
        with open(out, encoding="utf-8") as f:
            d = json.load(f)
        if not d.get("summary", {}).get("noisy") or attempt == retries:
            return d
        sleep(10)
    raise AssertionError("unreachable")


def fmt(v) -> str:
    return f"{v:.3f}" if isinstance(v, (int, float)) else "-"


def report(scenes: dict, verdict: str, base_exe: str, pairs: int) -> list[str]:
    lines = [f"perf-gate: {pairs} interleaved pairs per scene, base {base_exe}", "",
             f"{'scene':<18} {'side':<5} {'median':>8} {'p99':>8} {'worst':>8} {'noisy':>6}  build"]
    for name, s in scenes.items():
        for side in ("base", "new"):
            st = s[side]
            lines.append(f"{name if side == 'base' else '':<18} {side:<5} {fmt(st['median_ms']):>8} {fmt(st['p99_ms']):>8} "
                         f"{fmt(st['worst_ms']):>8} {st['noisy']:>3}/{st['runs']:<2}  {','.join(st['git'])}")
        mc, pc = pct(s["base"]["median_ms"], s["new"]["median_ms"]), pct(s["base"]["p99_ms"], s["new"]["p99_ms"])
        lines.append(f"{'':<18} {'':<5} {fmt_pct(mc):>8} {fmt_pct(pc):>8}  {s['verdict']}")
        lines += [f"{'':<18} - {r}" for r in s["reasons"]]
    lines.append("")
    lines.append("perf-gate: " + {"pass": "PASSED", "fail": "FAILED", "inconclusive": "INCONCLUSIVE"}[verdict])
    return lines


def fmt_pct(c: float | None) -> str:
    return "-" if c is None else f"{c:+.1f}%"


def perf_line(scenes: dict, verdict: str) -> str:
    """The pull request's 'Perf:' line: the verdict, both builds and each scene's median / p99 change."""
    gits = sorted({g for s in scenes.values() for side in ("base", "new") for g in s[side]["git"]})
    parts = [f"{n} {fmt_pct(pct(s['base']['median_ms'], s['new']['median_ms']))}"
             f"/{fmt_pct(pct(s['base']['p99_ms'], s['new']['p99_ms']))}" for n, s in scenes.items()]
    word = {"pass": "passed", "fail": "FAILED", "inconclusive": "inconclusive"}[verdict]
    return f"Perf: dev.cmd perf-gate {word} (builds {' vs '.join(gits)}; median/p99: {', '.join(parts)})"


def run_gate(a, runner, sleep, say=print) -> int:
    bin_dir = os.path.abspath(a.bin)
    new_exe = os.path.join(bin_dir, EXE)
    if not os.path.isfile(new_exe):
        raise CannotRun(f"{new_exe} is missing: dev.cmd build alamo_headless")
    if not os.environ.get("ALAMO_FOC_DATA"):
        raise CannotRun("ALAMO_FOC_DATA is not set (the bench scenes need Forces of Corruption; dev.local.cmd)")
    base_exe = find_base(bin_dir, a.base, main_checkout())
    names = headless_scenes()
    if a.scenes:
        wanted = [n.strip() for n in a.scenes.split(",") if n.strip()]
        unknown = sorted(set(wanted) - set(names))
        if unknown:
            raise CannotRun(f"not sim-only bench scenes: {', '.join(unknown)} (known: {', '.join(names)})")
        names = wanted
    scenes_dir = os.path.abspath(a.scenes_dir or os.path.join(os.path.dirname(bin_dir), "bench_scenarios"))
    missing = [n for n in names if not os.path.isfile(os.path.join(scenes_dir, n + ".abench"))]
    if missing:
        say(f"perf-gate: making {', '.join(missing)} in {scenes_dir}", flush=True)
        try:
            worker_sweep.make_scenes(missing, os.path.dirname(bin_dir), scenes_dir)
        except RuntimeError as e:
            raise CannotRun(str(e))
    out_dir = os.path.abspath(a.out or os.path.join(os.path.dirname(bin_dir), "perf_gate"))
    os.makedirs(out_dir, exist_ok=True)

    scenes: dict = {}
    for name in names:
        scene = os.path.join(scenes_dir, name + ".abench")
        got: dict[str, list[dict]] = {"base": [], "new": []}
        for i in range(a.pairs):
            for side in (("base", "new") if i % 2 == 0 else ("new", "base")):
                exe = base_exe if side == "base" else new_exe
                d = bench_once(runner, exe, scene, os.path.join(out_dir, f"{name}_{side}_{i}.json"), a.retries, sleep)
                got[side].append(d)
                say(f"  {name} pair {i + 1} {side}: median {fmt(d.get('summary', {}).get('median_ms'))} ms", flush=True)
        st = {side: side_stats(got[side]) for side in got}
        verdict, reasons = judge(st["base"], st["new"], a.median_pct, a.p99_pct, a.min_ms)
        scenes[name] = {**st, "verdict": verdict, "reasons": reasons}

    verdicts = {s["verdict"] for s in scenes.values()}
    verdict = "fail" if "fail" in verdicts else "inconclusive" if "inconclusive" in verdicts else "pass"
    say("\n".join(report(scenes, verdict, base_exe, a.pairs)))
    line = perf_line(scenes, verdict)
    say(line)
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            json.dump({"verdict": verdict, "base": base_exe, "new": new_exe, "pairs": a.pairs, "scenes": scenes,
                       "perf_line": line}, f, indent=1)
    return {"pass": 0, "fail": 1, "inconclusive": 3}[verdict]


def snapshot(bin_dir: str, say=print) -> int:
    src = os.path.join(bin_dir, EXE)
    if not os.path.isfile(src):
        raise CannotRun(f"{src} is missing: dev.cmd build alamo_headless")
    dest = os.path.join(bin_dir, BASE_EXE)
    shutil.copy2(src, dest)
    say(f"perf-gate: copied {EXE} to {dest} (the base for later perf-gate runs; delete it to use the main checkout's)")
    return 0


def run_cmd(cmd: list[str]) -> tuple[int, str]:
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def main(argv: list[str], runner=run_cmd, sleep=time.sleep) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog=__doc__)
    ap.add_argument("action", nargs="?", choices=["run", "snapshot"], default="run")
    ap.add_argument("--bin", default=os.path.join(ROOT, "build", "bin"), help="this build's bin folder")
    ap.add_argument("--base", help="the base alamo_headless.exe (it needs its DLLs beside it)")
    ap.add_argument("--scenes", help="comma-separated scene names (default: every sim-only scene)")
    ap.add_argument("--scenes-dir", help="made scenes (default: build\\bench_scenarios, made there when missing)")
    ap.add_argument("--pairs", type=int, default=3)
    ap.add_argument("--retries", type=int, default=2, help="reruns of a noisy run")
    ap.add_argument("--median-pct", type=float, default=5.0)
    ap.add_argument("--p99-pct", type=float, default=10.0)
    ap.add_argument("--min-ms", type=float, default=0.02)
    ap.add_argument("--out", help="result files (default: build\\perf_gate)")
    ap.add_argument("--json", help="write the verdict and every number here")
    a = ap.parse_args(argv)
    try:
        if a.action == "snapshot":
            return snapshot(os.path.abspath(a.bin))
        if a.pairs < 1:
            raise CannotRun("--pairs must be at least 1")
        return run_gate(a, runner, sleep)
    except CannotRun as e:
        print(f"perf-gate: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
