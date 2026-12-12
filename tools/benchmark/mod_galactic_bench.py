#!/usr/bin/env python3
"""Repeatable rendered + headless galactic benchmark for mods and large campaigns.

Builds a deterministic campaign save and .abench scenario under build/bench/<name>/
(keeping generated and mod-dependent artifacts out of git), then runs repeatable
alamo_game real-time benchmarks and alamo_headless sim-only benchmarks with profiling.

Examples:
    python tools/benchmark/mod_galactic_bench.py make
    python tools/benchmark/mod_galactic_bench.py make --name tr_fleet_battle --map _MP_SPACE_CORE --ships 200 --save-after 900

The galactic scenario answers every battle prompt with Auto-Resolve (recorded in the scenario, so every run stays on the
galactic map; --allow-battles turns that off). A --ships N battle gives each side N capital / frigate / corvette ships
(fighters are never counted as ships) and orders the human fleet onto the AI's, so the measured window is ship combat.
    python tools/benchmark/mod_galactic_bench.py run --runs 3
    python tools/benchmark/mod_galactic_bench.py run --mode fixed --preset bm-high
    python tools/benchmark/mod_galactic_bench.py run --headless
"""
from __future__ import annotations

import argparse
import json
import os
import re
import statistics
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_MOD = "STEAMMOD=1125571106"
DEFAULT_CAMPAIGN = "KnownLarge_Era_1_Empire"
DEFAULT_NAME = "tr_known_large"


def find_foc_dir(explicit: str | None) -> str:
    if explicit:
        return explicit
    env = os.environ.get("ALAMO_FOC_DATA")
    if env:
        return env
    local_cmd = ROOT / "dev.local.cmd"
    if local_cmd.is_file():
        text = local_cmd.read_text(encoding="utf-8", errors="replace")
        m = re.search(r'ALAMO_FOC_DATA=([^"\r\n]+)', text)
        if m:
            return m.group(1).strip()
    raise SystemExit("FoC folder not found: pass --game or set ALAMO_FOC_DATA (see docs/DEVELOPMENT.md).")


def exe_path(name: str, explicit: str | None = None) -> Path:
    p = Path(explicit) if explicit else ROOT / "build" / "bin" / name
    if not p.is_file():
        raise SystemExit(f"Executable not found: {p} (run .\\dev.cmd build {p.stem})")
    return p


def fps_of(ms: float) -> float:
    return 1000.0 / ms if ms > 0.0 else 0.0


def run_cmd(cmd: list[str], cwd: Path) -> subprocess.CompletedProcess[str]:
    print("$", " ".join(f'"{c}"' if " " in c else c for c in cmd), flush=True)
    return subprocess.run(cmd, cwd=str(cwd), text=True, capture_output=True)


def cmd_make(args: argparse.Namespace) -> int:
    foc = find_foc_dir(args.game)
    game_exe = exe_path("alamo_game.exe", args.game_exe)
    out_dir = Path(args.out_dir) if args.out_dir else ROOT / "build" / "bench" / args.name
    out_dir.mkdir(parents=True, exist_ok=True)

    raw_save = out_dir / f"{args.name}_seed.alsv"
    scenario = out_dir / f"{args.name}.abench"
    make_report = out_dir / f"{args.name}_make_report.json"

    save_cmd = [
        str(game_exe),
        "--game", foc,
        *args.mod_arg,
        "--bench-new-save", str(raw_save),
        "--bench-save-after", str(args.save_after),
        "--bench-seed", str(args.seed),
    ]
    if args.map:
        save_cmd += [
            "--bench-map", args.map,
            "--bench-human", args.human,
            "--bench-ai", args.ai,
        ]
        save_cmd += ["--bench-ships", str(args.ships)] if args.ships else ["--bench-scale", str(args.scale)]
    else:
        save_cmd += [
            "--bench-campaign", args.campaign,
            "--bench-difficulty", str(args.difficulty),
        ]
        if args.faction:
            save_cmd += ["--bench-faction", args.faction]
    if args.workers is not None:
        save_cmd += ["--workers", str(args.workers)]

    res = run_cmd(save_cmd, ROOT)
    if res.stdout:
        print(res.stdout, end="")
    if res.returncode != 0:
        if res.stderr:
            print(res.stderr, file=sys.stderr, end="")
        return res.returncode

    # Write a format-2 recipe with a smooth camera pan if no scenario exists yet.
    if not scenario.exists() or args.overwrite_recipe:
        if args.map:
            forces = f"{args.ships} ships a side" if args.ships else f"x{args.scale}"
            force_arg = f"--bench-ships {args.ships}" if args.ships else f"--bench-scale {args.scale}"
            recipe_lines = [
                "ALAMO_BENCH 2",
                f"name {args.name}",
                f"description Tactical space benchmark: {args.map} {args.human} vs {args.ai} {forces} ({' '.join(args.mod_arg) or 'base FoC'}), saved at tick {args.save_after}, {args.ticks} measured ticks",
                f"make --bench-map {args.map} --bench-human {args.human} --bench-ai {args.ai} {force_arg} --bench-save-after {args.save_after} --bench-seed {args.seed}",
                "host game",
                f"mode {args.mode}",
                f"preset {args.preset}",
                f"ticks {args.ticks}",
                f"frames_per_tick {args.frames_per_tick}",
                "camera_anchor start",
                "camera 0 0 -2500 0 210 38 3000",
                f"camera {args.ticks // 3} -300 -4200 0 245 32 2400",
                f"camera {(2 * args.ticks) // 3} 350 -3600 0 180 35 2800",
                f"camera {args.ticks} 0 -2500 0 210 38 3000",
            ]
        else:
            recipe_lines = [
                "ALAMO_BENCH 2",
                f"name {args.name}",
                f"description Galactic benchmark: {args.campaign} ({' '.join(args.mod_arg) or 'base FoC'}), saved at tick {args.save_after}, {args.ticks} measured ticks",
                f"make --bench-campaign {args.campaign} --bench-save-after {args.save_after} --bench-seed {args.seed} --bench-difficulty {args.difficulty}"
                + (f" --bench-faction {args.faction}" if args.faction else ""),
                "host game",
                f"mode {args.mode}",
                f"preset {args.preset}",
                f"ticks {args.ticks}",
                f"frames_per_tick {args.frames_per_tick}",
                "camera_anchor start",
                "camera 0 0 0 0 270 55 1000",
                f"camera {args.ticks // 3} 180 60 0 270 55 900",
                f"camera {(2 * args.ticks) // 3} -180 -60 0 270 55 1100",
                f"camera {args.ticks} 0 0 0 270 55 1000",
            ]
        scenario.write_text("\n".join(recipe_lines) + "\n", encoding="utf-8")

    make_cmd = [
        str(game_exe),
        "--game", foc,
        *args.mod_arg,
        "--bench-make", str(scenario),
        "--bench-save", str(raw_save),
        "--benchmark", args.mode,
        "--bench-preset", args.preset,
        "--bench-ticks", str(args.ticks),
        "--bench-frames-per-tick", str(args.frames_per_tick),
        "--bench-report", str(make_report),
    ]
    if args.auto_resolve or (not args.map and not args.allow_battles):
        make_cmd.append("--bench-auto-resolve")  # recorded in the scenario: every run of it auto-resolves too
    if args.no_verify:
        make_cmd.append("--bench-no-verify")
    if args.hidden:
        make_cmd.append("--hidden")
    if args.width and args.height:
        make_cmd += ["--width", str(args.width), "--height", str(args.height)]
    if args.workers is not None:
        make_cmd += ["--workers", str(args.workers)]

    res = run_cmd(make_cmd, ROOT)
    if res.stdout:
        print(res.stdout, end="")
    if res.returncode != 0:
        if res.stderr:
            print(res.stderr, file=sys.stderr, end="")
        return res.returncode

    print(f"\nScenario ready: {scenario}")
    return 0


def summarize_game_report(report: dict) -> str:
    fm = report.get("frame_ms", {})
    rm = report.get("render_ms", {})
    sm = report.get("sim_ms", {})
    lines = [
        f"  Result: {report.get('result')}  screen={report.get('screen')}  "
        f"res={report.get('width')}x{report.get('height')}  preset={report.get('preset')}  "
        f"mode={report.get('mode')}  frames={report.get('frames')}  ticks={report.get('ticks')}",
        f"  FPS:    median={fps_of(fm.get('median', 0)):6.1f}  99th%={fps_of(fm.get('p99', 0)):6.1f}  "
        f"worst={fps_of(fm.get('worst', 0)):6.1f}  (mean frame={fm.get('mean', 0):.3f} ms)",
        f"  Frame:  median={fm.get('median', 0):6.3f} ms  p99={fm.get('p99', 0):6.3f} ms  worst={fm.get('worst', 0):6.3f} ms",
        f"  Render: median={rm.get('median', 0):6.3f} ms  p99={rm.get('p99', 0):6.3f} ms  worst={rm.get('worst', 0):6.3f} ms",
        f"  Sim:    median={sm.get('median', 0):6.3f} ms  p99={sm.get('p99', 0):6.3f} ms  worst={sm.get('worst', 0):6.3f} ms",
        f"  Load:   {report.get('load_ms', 0):.1f} ms   Hitches (>{report.get('hitch_threshold_ms', 0):.1f} ms): {report.get('hitch_count', 0)}",
    ]
    gpu = report.get("gpu_ms", {})
    if isinstance(gpu, dict) and gpu:
        parts = [f"{k}: med={v.get('median', 0):.2f} p99={v.get('p99', 0):.2f}" for k, v in gpu.items()]
        lines.append("  GPU ms: " + " | ".join(parts))
    return "\n".join(lines)


def cmd_run(args: argparse.Namespace) -> int:
    foc = find_foc_dir(args.game)
    out_dir = Path(args.out_dir) if args.out_dir else ROOT / "build" / "bench" / args.name
    scenario = Path(args.scenario) if args.scenario else out_dir / f"{args.name}.abench"
    save_file = Path(args.save) if args.save else out_dir / f"{args.name}_seed.alsv"
    use_scenario = scenario.is_file() and not args.save

    if not use_scenario and not save_file.is_file():
        raise SystemExit(f"Neither scenario {scenario} nor save {save_file} exists. Run 'make' first.")

    tag = args.tag or "run"
    results_dir = out_dir / "results"
    results_dir.mkdir(parents=True, exist_ok=True)

    if args.headless:
        headless_exe = exe_path("alamo_headless.exe", args.headless_exe)
        h_out = results_dir / f"{tag}_headless.json"
        if not use_scenario:
            raise SystemExit("--headless requires a .abench scenario (run 'make' first).")
        h_cmd = [
            str(headless_exe),
            "--game", foc,
            *args.mod_arg,
            "--bench", str(scenario),
            "--runs", str(args.runs),
            "--ticks", str(args.ticks),
            "--bench-json", str(h_out),
        ]
        if args.workers is not None:
            h_cmd += ["--workers", str(args.workers)]
        res = run_cmd(h_cmd, ROOT)
        if res.stdout:
            print(res.stdout, end="")
        if res.returncode != 0:
            if res.stderr:
                print(res.stderr, file=sys.stderr, end="")
            return res.returncode
        print(f"Headless report written to: {h_out}")
        return 0

    game_exe = exe_path("alamo_game.exe", args.game_exe)
    reports: list[dict] = []
    for r in range(1, args.runs + 1):
        rep_path = results_dir / f"{tag}_r{r}.json"
        prof_path = results_dir / f"{tag}_r{r}.profile.txt"
        cmd = [
            str(game_exe),
            "--game", foc,
            *args.mod_arg,
        ]
        if use_scenario:
            cmd += ["--bench-scenario", str(scenario)]
        else:
            cmd += ["--bench-save", str(save_file)]
        cmd += [
            "--benchmark", args.mode,
            "--bench-preset", args.preset,
            "--bench-ticks", str(args.ticks),
            "--bench-report", str(rep_path),
            "--bench-no-verify",
        ]
        if args.auto_resolve:
            cmd.append("--bench-auto-resolve")
        if args.mode == "fixed":
            cmd += ["--bench-frames-per-tick", str(args.frames_per_tick)]
        if args.profile:
            cmd += ["--profile", "--profile-out", str(prof_path)]
        if args.hidden:
            cmd.append("--hidden")
        if args.width and args.height:
            cmd += ["--width", str(args.width), "--height", str(args.height)]
        if args.workers is not None:
            cmd += ["--workers", str(args.workers)]

        print(f"\n=== Run {r}/{args.runs} ({tag}) ===", flush=True)
        res = run_cmd(cmd, ROOT)
        if res.returncode != 0:
            if res.stdout:
                print(res.stdout, end="")
            if res.stderr:
                print(res.stderr, file=sys.stderr, end="")
            return res.returncode

        data = json.loads(rep_path.read_text(encoding="utf-8"))
        reports.append(data)
        print(summarize_game_report(data))
        if args.profile and prof_path.is_file():
            print(f"  Profile: {prof_path}")

    if len(reports) > 1:
        p99_ms = [d["frame_ms"]["p99"] for d in reports]
        med_ms = [d["frame_ms"]["median"] for d in reports]
        sim_p99 = [d["sim_ms"]["p99"] for d in reports]
        ren_p99 = [d["render_ms"]["p99"] for d in reports]
        print(f"\n=== Median across {len(reports)} runs ({tag}) ===")
        print(f"  99th% FPS:  {fps_of(statistics.median(p99_ms)):.1f}  (frame p99 = {statistics.median(p99_ms):.3f} ms)")
        print(f"  Median FPS: {fps_of(statistics.median(med_ms)):.1f}  (frame p50 = {statistics.median(med_ms):.3f} ms)")
        print(f"  Render p99: {statistics.median(ren_p99):.3f} ms   Sim p99: {statistics.median(sim_p99):.3f} ms")
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    def add_common(sp: argparse.ArgumentParser) -> None:
        sp.add_argument("--name", default=DEFAULT_NAME, help="Benchmark folder/scenario name under build/bench/")
        sp.add_argument("--out-dir", help="Override output directory (default: build/bench/<name>)")
        sp.add_argument("--game", help="FoC corruption folder (defaults to ALAMO_FOC_DATA or dev.local.cmd)")
        sp.add_argument("--game-exe", help="Path to alamo_game.exe")
        sp.add_argument("--mod-arg", action="append", default=[], help="Mod VFS argument (default: STEAMMOD=1125571106; pass --no-default-mod for vanilla)")
        sp.add_argument("--no-default-mod", action="store_true", help="Do not add the default Thrawn's Revenge STEAMMOD argument")
        sp.add_argument("--mode", choices=["realtime", "fixed"], default="realtime")
        sp.add_argument("--preset", default="bm-high")
        sp.add_argument("--ticks", type=int, default=1800, help="Measured sim ticks (1800 = 60 s)")
        sp.add_argument("--frames-per-tick", type=int, default=2)
        sp.add_argument("--auto-resolve", action="store_true", help="Auto-resolve galactic battle prompts so galactic benchmarks stay on the galactic map")
        sp.add_argument("--width", type=int)
        sp.add_argument("--height", type=int)
        sp.add_argument("--workers", type=int)
        sp.add_argument("--hidden", action="store_true", help="Run with a hidden window")

    sp_make = sub.add_parser("make", help="Create the campaign save and .abench scenario")
    add_common(sp_make)
    sp_make.add_argument("--campaign", default=DEFAULT_CAMPAIGN)
    sp_make.add_argument("--map", default="", help="Skirmish map name (e.g. _MP_SPACE_CORE); switches from campaign to tactical battle")
    sp_make.add_argument("--human", default="Empire", help="Human faction for tactical skirmish benchmark")
    sp_make.add_argument("--ai", default="Rebel", help="AI faction for tactical skirmish benchmark")
    sp_make.add_argument("--scale", type=int, default=16, help="Force multiplier (1..16) for tactical skirmish benchmark")
    sp_make.add_argument("--ships", type=int, default=0, help="Tactical space: N capital/frigate/corvette ships a side, fleets ordered to engage (replaces --scale)")
    sp_make.add_argument("--allow-battles", action="store_true", help="Galactic: answer battle prompts with Begin (default: Auto-Resolve, stay on the galactic map)")
    sp_make.add_argument("--faction", default="")
    sp_make.add_argument("--difficulty", type=int, default=1)
    sp_make.add_argument("--save-after", type=int, default=600, help="Sim ticks to advance before saving")
    sp_make.add_argument("--seed", type=int, default=1)
    sp_make.add_argument("--no-verify", action="store_true", help="Skip presentation on/off replay verification during make")
    sp_make.add_argument("--overwrite-recipe", action="store_true")

    sp_run = sub.add_parser("run", help="Run the benchmark and print FPS / frame-time stats")
    add_common(sp_run)
    sp_run.add_argument("--scenario", help="Explicit .abench scenario path")
    sp_run.add_argument("--save", help="Run directly from a .alsv save instead of a .abench scenario")
    sp_run.add_argument("--runs", type=int, default=1)
    sp_run.add_argument("--tag", default="run", help="Filename prefix for saved reports")
    sp_run.add_argument("--profile", action="store_true", help="Enable alamo_game --profile output")
    sp_run.add_argument("--headless", action="store_true", help="Run alamo_headless --bench sim-only profiling")
    sp_run.add_argument("--headless-exe", help="Path to alamo_headless.exe")
    return p


def main() -> int:
    args = build_parser().parse_args()
    if not args.mod_arg and not args.no_default_mod:
        args.mod_arg = [DEFAULT_MOD]
    if args.cmd == "make":
        return cmd_make(args)
    return cmd_run(args)


if __name__ == "__main__":
    raise SystemExit(main())
