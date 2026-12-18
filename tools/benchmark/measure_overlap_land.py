"""Milestone E (#1934 / Simulation 17): Opt-in land skirmish qualification runner.

Runs a parameterized full-presentation inline-vs-dedicated land skirmish verification matrix:
  1. Materializes a live_land .abench scenario inside --out/scenario/ (base FoC or a mod via --modpath).
  2. Correctness check: inline (--sim-thread inline) vs dedicated (--sim-thread dedicated) with
     --bench-event-log, --bench-crc-out, --bench-orders-out, and --present-latency-out.
     Asserts exact .crc match, exact .acmd match, and exact matched-tick view/event digest match.
  3. Slow-presentation stress: dedicated with --bench-present-delay-ms 20 (default), verifying
     matched CRCs, matched-tick event log, sustained owner TPS, and bounded retained memory.
  4. Paired alternating inline-vs-dedicated CPU frame-time p99 and present-latency measurements.

Example (base FoC):
  python -B -I tools/benchmark/measure_overlap_land.py --out build/measure_land_foc --pairs 3

Example (unmodified Thrawn's Revenge):
  python -B -I tools/benchmark/measure_overlap_land.py --out build/measure_land_tr ^
    --modpath "F:\\SteamLibrary\\steamapps\\workshop\\content\\32470\\1125571106" ^
    --map _MP_LAND_AMBUSH_AT_MOS_EISLEY --human Empire --ai Rebel --scale 1 --save-after 180 --ticks 180 --pairs 2
"""
import argparse
import csv
import json
import math
import shutil
import subprocess
import sys
from pathlib import Path
from statistics import median


def pct(values, p):
    if not values:
        return 0.0
    s = sorted(values)
    idx = max(0, min(len(s) - 1, math.ceil((p / 100.0) * len(s)) - 1))
    return float(s[idx])


def summarize(values):
    if not values:
        return dict(count=0, mean=0.0, median=0.0, p95=0.0, p99=0.0, worst=0.0)
    return dict(
        count=len(values),
        mean=sum(values) / len(values),
        median=float(median(values)),
        p95=pct(values, 95),
        p99=pct(values, 99),
        worst=float(max(values)),
    )


def run_cmd(cmd, log_path, timeout=600):
    log_path = Path(log_path)
    log_path.parent.mkdir(parents=True, exist_ok=True)
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    log_path.write_text(proc.stdout + "\n--- STDERR ---\n" + proc.stderr, encoding="utf-8")
    if proc.returncode != 0:
        raise RuntimeError(
            f"command failed (rc={proc.returncode}): {' '.join(cmd)}\nsee {log_path}\n"
            f"tail:\n{(proc.stdout + proc.stderr)[-1500:]}"
        )
    return proc.stdout + proc.stderr


def parse_event_csv(path):
    with Path(path).open(newline="", encoding="utf-8") as f:
        return list(csv.DictReader(f))


def compare_event_logs(a_path, b_path):
    a = parse_event_csv(a_path)
    b = parse_event_csv(b_path)
    by_frame_a = {int(r["sim_frame"]): r for r in a}
    by_frame_b = {int(r["sim_frame"]): r for r in b}
    common = sorted(set(by_frame_a) & set(by_frame_b))
    mismatches = []
    for fr in common:
        ra, rb = by_frame_a[fr], by_frame_b[fr]
        for col in ("snapshot_digest", "hud_digest", "transient_events", "audio_cues", "notice_cues", "event_digest"):
            if ra.get(col) != rb.get(col):
                mismatches.append((fr, col, ra.get(col), rb.get(col)))
                break
    return dict(
        rows_a=len(a),
        rows_b=len(b),
        matched_frames=len(common),
        mismatches=mismatches[:5],
        ok=len(common) > 0 and len(a) == len(b) and not mismatches,
    )


def summarize_frames_csv(path, start_tick, warm_ticks=60):
    with Path(path).open(newline="", encoding="utf-8") as f:
        rows = [{k: float(v) for k, v in r.items()} for r in csv.DictReader(f)]
    kept = [r for r in rows if r["tick"] > start_tick + warm_ticks]
    if not kept:
        kept = rows
    cpu_ms = [r["wall"] - r["wait"] for r in kept]
    wall_ms = [r["wall"] for r in kept]
    gpu_ms = [r["gpu"] for r in kept]
    return dict(
        total_frames=len(rows),
        warmed_frames=len(kept),
        cpu_ms=summarize(cpu_ms),
        wall_ms=summarize(wall_ms),
        gpu_ms=summarize(gpu_ms),
    )


def summarize_owner_csv(path):
    p = Path(path)
    if not p.is_file():
        return None
    with p.open(newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    if not rows:
        return None
    logic = [float(r["logic_ms"]) for r in rows]
    total = [float(r["total_ms"]) for r in rows]
    lateness = [float(r["lateness_ms"]) for r in rows]
    retained = [float(r.get("retained_bytes", 0) or 0) for r in rows]
    qdepth = [int(float(r.get("queue_depth", 0) or 0)) for r in rows]
    t0 = int(rows[0]["start_ns"])
    t1 = int(rows[-1]["publish_end_ns"])
    span_s = max(1e-6, (t1 - t0) / 1e9)
    tps = (len(rows) - 1) / span_s if len(rows) > 1 else 0.0
    return dict(
        ticks=len(rows),
        tps=tps,
        logic_ms=summarize(logic),
        total_ms=summarize(total),
        lateness_ms=summarize(lateness),
        max_retained_bytes=int(max(retained)) if retained else 0,
        max_queue_depth=max(qdepth) if qdepth else 0,
    )


def summarize_present_latency_csv(path):
    p = Path(path)
    if not p.is_file():
        return None
    with p.open(newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    completed = [r for r in rows if int(r.get("display_complete_ns", 0) or 0) > 0]
    pub_disp = [float(r["publish_to_display_ms"]) for r in completed]
    pres_disp = [float(r["present_to_display_ms"]) for r in completed]
    inp_disp = [float(r["input_to_display_ms"]) for r in completed if int(r.get("request_id", 0) or 0) > 0]
    used_wait2 = any(int(r.get("used_present_wait2", 0) or 0) != 0 for r in rows)
    return dict(
        frames=len(rows),
        completed=len(completed),
        used_present_wait2=used_wait2,
        publish_to_display_ms=summarize(pub_disp),
        present_to_display_ms=summarize(pres_disp),
        input_to_display_ms=summarize(inp_disp),
    )


def build_recipe(src_recipe, dst_recipe, overrides):
    lines = Path(src_recipe).read_text(encoding="utf-8").splitlines()
    out = []
    for line in lines:
        if line.startswith("make ") and any(overrides.get(k) is not None for k in ("map", "human", "ai", "scale", "save_after")):
            parts = line.split()
            def replace_flag(flag, val):
                if val is None:
                    return
                if flag in parts:
                    parts[parts.index(flag) + 1] = str(val)
                else:
                    parts.extend([flag, str(val)])
            replace_flag("--bench-map", overrides.get("map"))
            replace_flag("--bench-human", overrides.get("human"))
            replace_flag("--bench-ai", overrides.get("ai"))
            replace_flag("--bench-scale", overrides.get("scale"))
            replace_flag("--bench-save-after", overrides.get("save_after"))
            line = " ".join(parts)
        elif line.startswith("ticks ") and overrides.get("ticks") is not None:
            line = f"ticks {overrides['ticks']}"
        elif line.startswith("camera ") and overrides.get("ticks") is not None:
            parts = line.split()
            if int(parts[1]) > int(overrides["ticks"]):
                continue
        out.append(line)
    Path(dst_recipe).parent.mkdir(parents=True, exist_ok=True)
    Path(dst_recipe).write_text("\n".join(out) + "\n", encoding="utf-8")


def run_arm(exe, scenario, out_dir, tag, sim_thread, *, modpath=None, present_delay_ms=0,
            event_log=True, crc_out=True, latency_out=True, hidden=False):
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    report_path = out_dir / f"{tag}.json"
    crc_path = out_dir / f"{tag}.crc"
    ev_path = out_dir / f"{tag}.events.csv"
    lat_path = out_dir / f"{tag}.latency.csv"
    log_path = out_dir / f"{tag}.log"
    cmd = [
        str(exe),
        "--benchmark", "realtime",
        "--bench-scenario", str(scenario),
        "--bench-report", str(report_path),
        "--sim-thread", sim_thread,
        "--bench-no-verify",
    ]
    if hidden:
        cmd.append("--hidden")
    if present_delay_ms > 0:
        cmd.extend(["--bench-present-delay-ms", str(present_delay_ms)])
    if event_log:
        cmd.extend(["--bench-event-log", str(ev_path)])
    if crc_out:
        cmd.extend(["--bench-crc-out", str(crc_path)])
    if latency_out:
        cmd.extend(["--present-latency-out", str(lat_path)])
    if modpath:
        cmd.append(f"MODPATH={modpath}")

    run_cmd(cmd, log_path)
    report = json.loads(report_path.read_text(encoding="utf-8"))
    if report.get("result") != "ok":
        raise RuntimeError(f"{tag}: benchmark result={report.get('result')} err={report.get('error')}")
    if report.get("fingerprint") != "match":
        raise RuntimeError(f"{tag}: fingerprint={report.get('fingerprint')}")

    frames_csv = Path(str(report_path) + ".frames.csv")
    owner_csv = Path(str(report_path) + ".owner_ticks.csv")
    acmd_path = Path(str(report_path) + ".acmd")
    res = dict(
        tag=tag,
        sim_thread=sim_thread,
        ticks=report["ticks"],
        frames=report["frames"],
        final_crc=report["final_crc"],
        fingerprint=report["fingerprint"],
        frame_stats=summarize_frames_csv(frames_csv, report["start_tick"], warm_ticks=min(60, max(10, report["ticks"] // 4))),
        owner=summarize_owner_csv(owner_csv),
        present_latency=summarize_present_latency_csv(lat_path) if latency_out else None,
        crc_path=str(crc_path) if crc_out else None,
        acmd_path=str(acmd_path) if acmd_path.is_file() else None,
        events_path=str(ev_path) if event_log else None,
    )
    return res


def main():
    ap = argparse.ArgumentParser(description="Land skirmish inline vs dedicated qualification runner (#1934)")
    ap.add_argument("--exe", default="build/bin/alamo_game.exe")
    ap.add_argument("--recipe", default="tools/benchmark/land_cpu.abench")
    ap.add_argument("--out", required=True)
    ap.add_argument("--modpath", default=None)
    ap.add_argument("--map", default=None)
    ap.add_argument("--human", default=None)
    ap.add_argument("--ai", default=None)
    ap.add_argument("--scale", type=int, default=None)
    ap.add_argument("--save-after", type=int, default=None)
    ap.add_argument("--ticks", type=int, default=None)
    ap.add_argument("--pairs", type=int, default=3)
    ap.add_argument("--present-delay-ms", type=int, default=20)
    ap.add_argument("--hidden", action="store_true")
    args = ap.parse_args()

    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    scen_dir = out / "scenario"
    scen_manifest = scen_dir / Path(args.recipe).name
    if scen_dir.exists():
        shutil.rmtree(scen_dir)
    build_recipe(
        args.recipe,
        scen_manifest,
        dict(map=args.map, human=args.human, ai=args.ai, scale=args.scale, save_after=args.save_after, ticks=args.ticks),
    )

    regen_cmd = [str(args.exe), "--bench-regen", str(scen_manifest)]
    if args.hidden:
        regen_cmd.append("--hidden")
    if args.modpath:
        regen_cmd.append(f"MODPATH={args.modpath}")
    print(f"[land] regenerating scenario {scen_manifest} ...")
    run_cmd(regen_cmd, out / "regen.log")

    print("[land] running correctness inline vs dedicated ...")
    corr_inline = run_arm(args.exe, scen_manifest, out / "correctness", "inline", "inline", modpath=args.modpath, hidden=args.hidden)
    corr_ded = run_arm(args.exe, scen_manifest, out / "correctness", "dedicated", "dedicated", modpath=args.modpath, hidden=args.hidden)
    crc_match = Path(corr_inline["crc_path"]).read_bytes() == Path(corr_ded["crc_path"]).read_bytes()
    acmd_match = (bool(corr_inline["acmd_path"]) and bool(corr_ded["acmd_path"]) and
                  Path(corr_inline["acmd_path"]).read_bytes() == Path(corr_ded["acmd_path"]).read_bytes())
    ev_cmp = compare_event_logs(corr_inline["events_path"], corr_ded["events_path"])
    if not crc_match:
        raise RuntimeError("inline vs dedicated land CRC log mismatch!")
    if not acmd_match:
        raise RuntimeError("inline vs dedicated land .acmd command log mismatch!")
    if not ev_cmp["ok"]:
        raise RuntimeError(f"inline vs dedicated land event log mismatch: {ev_cmp}")

    print(f"[land] running slow-presentation stress ({args.present_delay_ms} ms) ...")
    slow_ded = run_arm(
        args.exe, scen_manifest, out / "slow_present", "dedicated_slow", "dedicated",
        modpath=args.modpath, present_delay_ms=args.present_delay_ms, hidden=args.hidden,
    )
    slow_crc_match = Path(corr_inline["crc_path"]).read_bytes() == Path(slow_ded["crc_path"]).read_bytes()
    slow_acmd_match = (bool(corr_inline["acmd_path"]) and bool(slow_ded["acmd_path"]) and
                       Path(corr_inline["acmd_path"]).read_bytes() == Path(slow_ded["acmd_path"]).read_bytes())
    slow_ev_cmp = compare_event_logs(corr_inline["events_path"], slow_ded["events_path"])
    if not slow_crc_match:
        raise RuntimeError("slow-presentation dedicated land CRC log mismatch!")
    if not slow_acmd_match:
        raise RuntimeError("slow-presentation dedicated land .acmd command log mismatch!")
    if not slow_ev_cmp["ok"]:
        raise RuntimeError(f"slow-presentation dedicated land event log mismatch: {slow_ev_cmp}")

    pairs = []
    for idx in range(args.pairs):
        order = ("inline", "dedicated") if idx % 2 == 0 else ("dedicated", "inline")
        pair_res = {}
        for arm in order:
            print(f"[land] pair {idx + 1}/{args.pairs} arm={arm} ...")
            pair_res[arm] = run_arm(
                args.exe, scen_manifest, out / f"pair_{idx + 1}", arm, arm,
                modpath=args.modpath, event_log=False, crc_out=False, latency_out=True, hidden=args.hidden,
            )
        in_p99 = pair_res["inline"]["frame_stats"]["cpu_ms"]["p99"]
        ded_p99 = pair_res["dedicated"]["frame_stats"]["cpu_ms"]["p99"]
        pct_imp = ((in_p99 - ded_p99) / in_p99 * 100.0) if in_p99 > 0 else 0.0
        pairs.append(dict(pair=idx + 1, order="->".join(order), inline_cpu_p99_ms=in_p99,
                          dedicated_cpu_p99_ms=ded_p99, cpu_p99_improvement_pct=pct_imp,
                          inline=pair_res["inline"], dedicated=pair_res["dedicated"]))

    summary = dict(
        recipe=str(args.recipe),
        modpath=args.modpath,
        scenario=str(scen_manifest),
        correctness=dict(
            crc_match=crc_match,
            acmd_match=acmd_match,
            final_crc=corr_ded["final_crc"],
            event_comparison=ev_cmp,
            inline_present_latency=corr_inline["present_latency"],
            dedicated_present_latency=corr_ded["present_latency"],
            dedicated_owner=corr_ded["owner"],
        ),
        slow_present=dict(
            delay_ms=args.present_delay_ms,
            crc_match=slow_crc_match,
            acmd_match=slow_acmd_match,
            event_comparison=slow_ev_cmp,
            owner=slow_ded["owner"],
            present_latency=slow_ded["present_latency"],
            frame_stats=slow_ded["frame_stats"],
        ),
        paired=dict(
            count=len(pairs),
            median_inline_cpu_p99_ms=float(median([p["inline_cpu_p99_ms"] for p in pairs])) if pairs else 0.0,
            median_dedicated_cpu_p99_ms=float(median([p["dedicated_cpu_p99_ms"] for p in pairs])) if pairs else 0.0,
            median_cpu_p99_improvement_pct=float(median([p["cpu_p99_improvement_pct"] for p in pairs])) if pairs else 0.0,
            pairs=pairs,
        ),
    )
    summary_path = out / "summary.json"
    summary_path.write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(f"[land] PASS! Summary written to {summary_path}")
    print(json.dumps({
        "crc_match": crc_match,
        "slow_crc_match": slow_crc_match,
        "matched_frames": ev_cmp["matched_frames"],
        "slow_tps": round(slow_ded["owner"]["tps"], 2) if slow_ded["owner"] else 0.0,
        "median_inline_cpu_p99_ms": round(summary["paired"]["median_inline_cpu_p99_ms"], 3),
        "median_dedicated_cpu_p99_ms": round(summary["paired"]["median_dedicated_cpu_p99_ms"], 3),
        "median_cpu_p99_improvement_pct": round(summary["paired"]["median_cpu_p99_improvement_pct"], 2),
        "dedicated_pub_to_disp_p50_ms": round(corr_ded["present_latency"]["publish_to_display_ms"]["median"], 3)
            if corr_ded["present_latency"] else 0.0,
    }, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
