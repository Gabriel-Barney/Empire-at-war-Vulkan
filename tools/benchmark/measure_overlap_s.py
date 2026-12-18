"""Decision S (#1910 / Simulation 11a): Reduced space replay correctness matrix, held-tick camera
responsiveness check, reduced-presentation noise calibration, and paired overlap measurements.

Run from the repository root against the retained Milestone A reference1898 directory:
  python -B -I tools/benchmark/measure_overlap_s.py --reference "E:/Empire at war Vulkan/build/reference1898/final" --out build/measureS/decision
"""
import argparse
import csv
import json
import math
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path
from statistics import median

sys.path.insert(0, str(Path(__file__).parent))
import space_reference as ref


def read_json(path):
    return json.loads(path.read_bytes())


def interval(values):
    first, last = {10: (2, 9), 20: (5, 16)}[len(values)]
    ordered = sorted(values)
    return [ordered[first - 1], ordered[last - 1]]


def decision_s(percent, ms, noise):
    lo_pct, hi_pct = interval(percent)
    lo_ms, hi_ms = interval(ms)
    if lo_pct > noise and lo_ms > 0:
        return "pass"
    if hi_pct <= noise or hi_ms <= 0:
        return "miss"
    return "continue" if len(percent) == 10 else "inconclusive"


def stats(values):
    vals = sorted(values)
    if not vals:
        return dict(count=0, median=0.0, p99=0.0, worst=0.0, mean=0.0)
    return dict(
        count=len(vals),
        mean=sum(vals) / len(vals),
        median=median(vals),
        p99=vals[math.ceil(0.99 * len(vals)) - 1],
        worst=vals[-1],
    )


def summarize_frames(csv_path, report):
    with csv_path.open(newline="") as src:
        rows = [{k: float(v) for k, v in row.items()} for row in csv.DictReader(src)]
    start, end = report["start_tick"], report["end_tick"]
    if len(rows) != report["frames"] or report["gpu_frames"] != len(rows):
        raise ValueError(f"{csv_path}: frame count mismatch ({len(rows)} vs {report['frames']})")
    if any(b["frame"] != a["frame"] + 1 for a, b in zip(rows, rows[1:])):
        raise ValueError(f"{csv_path}: non-contiguous frame ids")
    if any(not all(map(math.isfinite, r.values())) or r["gpu"] <= 0 or not (0 <= r["wait"] < r["wall"]) for r in rows):
        raise ValueError(f"{csv_path}: invalid frame timings")
    kept = [r for r in rows if r["tick"] > start + ref.WARM_TICKS]
    if len(kept) < 100:
        raise ValueError(f"{csv_path}: too few warmed frames ({len(kept)})")
    cpu = [r["wall"] - r["wait"] for r in kept]
    ticks = [r for r in kept if r["ticked"]]
    draws = [r for r in kept if not r["ticked"]]
    ages = [(r["start_ns"] - r["pub_completed_ns"]) / 1e6
            for r in kept if r.get("start_ns", 0) > 0 and r.get("pub_completed_ns", 0) > 0
            and r["start_ns"] >= r["pub_completed_ns"]]
    skipped_views = sum(max(0, int(r["ticked"]) - 1) for r in kept)
    return dict(
        frames=len(kept),
        ticks_on_main=len(ticks),
        draws_only=len(draws),
        repeated_views=len(draws),
        skipped_views=skipped_views,
        snapshot_age_ms=stats(ages),
        cpu=stats(cpu),
        gpu=stats([r["gpu"] for r in kept]),
        wait=stats([r["wait"] for r in kept]),
        prepare=stats([r["prepare"] + r["draw_build"] + r["record"] for r in kept]),
        tick_cpu=stats([r["wall"] - r["wait"] for r in ticks]) if ticks else stats([]),
        draw_cpu=stats([r["wall"] - r["wait"] for r in draws]) if draws else stats([]),
        main_logic=stats([r["logic"] for r in ticks]) if ticks else stats([]),
        main_capture=stats([r["capture"] for r in ticks]) if ticks else stats([]),
        main_hud_copy=stats([r["hud_copy"] for r in ticks]) if ticks else stats([]),
        main_hud_bytes=sum(r["hud_bytes"] for r in ticks),
    )


def summarize_owner_ticks(csv_path, warm_ticks=ref.WARM_TICKS):
    with csv_path.open(newline="") as src:
        rows = [{k: float(v) for k, v in row.items()} for row in csv.DictReader(src)]
    kept = [r for r in rows if r["tick"] > warm_ticks and r["held"] == 0]
    if not kept:
        raise ValueError(f"{csv_path}: no warmed non-held owner ticks")
    span_s = (kept[-1]["publish_end_ns"] - kept[0]["start_ns"]) / 1e9
    sustained_tps = (len(kept) - 1) / span_s if span_s > 0 else 0.0
    return dict(
        total_ticks=len(rows),
        warmed_ticks=len(kept),
        held_ticks=sum(1 for r in rows if r["held"] != 0),
        sustained_tps=sustained_tps,
        logic_ms=stats([r["logic_ms"] for r in kept]),
        capture_ms=stats([r["capture_ms"] for r in kept]),
        hud_copy_ms=stats([r["hud_copy_ms"] for r in kept]),
        publish_ms=stats([r["publish_ms"] for r in kept]),
        total_ms=stats([r["total_ms"] for r in kept]),
        lateness_ms=stats([r["lateness_ms"] for r in kept]),
        copy_bytes=stats([r["copy_bytes"] for r in kept]),
        hud_alloc_bytes_total=sum(r["hud_alloc_bytes"] for r in kept),
        hud_retained_bytes=stats([r["hud_retained_bytes"] for r in kept]),
    )


def run_case(out, game, scene, label, binary, *, owner, policy, validate=False, workers=None,
             hold_tick=0, hold_ms=0, cache=None, full_ref_crc=None, ref_acmd=None):
    report_path = out / f"{label}.json"
    crc_path = out / f"{label}.crc"
    log_path = out / f"{label}.log"
    err_path = out / f"{label}.stderr"
    cadence = 1 if validate else 64
    cmd = [
        str(binary), "--hidden", "--game", str(game), "--cache-dir", str(cache or (out / "cache")),
        "--bench-scenario", str(scene), "--bench-reduced",
        "--bench-sim-owner", owner, "--bench-frame-policy", policy,
        "--bench-report", str(report_path), "--bench-crc-out", str(crc_path),
        "--crc-every", str(cadence), "--bench-settle", "60",
    ]
    if workers is not None:
        cmd += ["--workers", str(workers)]
    if hold_tick > 0:
        cmd += ["--bench-hold-tick", str(hold_tick), "--bench-hold-ms", str(hold_ms)]

    print(f"  run: {label} (owner={owner}, policy={policy}, workers={workers}, val={int(validate)})", flush=True)
    with log_path.open("wb") as sout, err_path.open("wb") as serr:
        sout.write((subprocess.list2cmdline(cmd) + "\n").encode())
        sout.flush()
        subprocess.run(cmd, stdout=sout, stderr=serr, check=True, timeout=600,
                       env=dict(os.environ, ALAMO_VK_VALIDATION=str(int(validate))))

    text = log_path.read_text(encoding="utf-8", errors="replace") + "\n" + err_path.read_text(encoding="utf-8", errors="replace")
    val_str = "on" if validate else "off"
    report = read_json(report_path)
    if (f", validation {val_str}" not in text or f"validation: {val_str}, 0 errors, 0 warnings" not in text
            or "EaW install not found" in text
            or report["result"] != "ok" or report["mode"] != "realtime" or report["screen"] != "battle"
            or report["presentation_check"] != "match" or report["fingerprint"] != "match"
            or report["excluded_frames"] != 0 or report["frame_cap"] != 0
            or report["present_mode"] != "immediate" or report["taa"]
            or report["ticks"] != report["target_ticks"] or report["warmup_frames"] < 60):
        raise ValueError(f"{label}: failed validation, settings or fingerprint check")

    if ref_acmd is not None and Path(str(report_path) + ".acmd").read_bytes() != ref_acmd:
        raise ValueError(f"{label}: admitted commands (.acmd) differ from reference")
    if full_ref_crc is not None:
        ref.check_crc(full_ref_crc, ref.crc_rows(crc_path), cadence)

    # Stream checks (sync fallback allowed only at 0 workers)
    loads = {k: list(map(int, vals)) for k, *vals in re.findall(
        r"stream (\w+) queued (\d+) complete (\d+) synchronous (\d+) worker (\d+)", text)}
    if len(loads) != 7:
        raise ValueError(f"{label}: missing stream summary")
    for kind, (queued, done, sync, on_worker) in loads.items():
        if queued != done:
            raise ValueError(f"{label}: stream {kind} did not drain ({done}/{queued})")
        if workers != 0 and sync != 0:
            raise ValueError(f"{label}: unexpected synchronous stream fallback for {kind}: {sync}")

    m_workers = re.search(r"jobs:\s*(.+)", text)
    m_policy = re.search(r"frame_policy:\s*(.+)", text)
    res = dict(
        label=label,
        owner=owner,
        policy=policy,
        workers=workers,
        worker_line=m_workers[1].strip() if m_workers else "",
        frame_policy_line=m_policy[1].strip() if m_policy else "",
        report=report,
        frames=summarize_frames(Path(str(report_path) + ".frames.csv"), report),
    )
    if owner == "dedicated":
        res["owner_ticks"] = summarize_owner_ticks(Path(str(report_path) + ".owner_ticks.csv"))
    if hold_tick > 0:
        m = re.search(r"held_tick: tick (\d+) held (\d+) ms, (\d+) frames rendered during hold, camera moved ([0-9.]+) units", text)
        if not m:
            raise ValueError(f"{label}: missing held_tick output line")
        held_frames, cam_dist = int(m[3]), float(m[4])
        if held_frames < 15 or cam_dist <= 10.0:
            raise ValueError(f"{label}: insufficient held-tick responsiveness ({held_frames} frames, {cam_dist} units)")
        res["held_tick"] = dict(tick=int(m[1]), hold_ms=int(m[2]), frames=held_frames, camera_moved=cam_dist)
    return res


def run_paired_comparison(out, name, game, scene, binary, cache, full_ref_crc, ref_acmd, noise,
                          base_cfg, cand_cfg, initial_pairs=10, max_pairs=20):
    b_p99, c_p99, ms_list, pct_list, pairs = [], [], [], [], []
    target = initial_pairs
    pair_idx = 0
    while pair_idx < target:
        pair_idx += 1
        order = "BC" if pair_idx % 2 == 1 else "CB"
        runs = {}
        for side in order:
            cfg = base_cfg if side == "B" else cand_cfg
            lbl = f"{name}-p{pair_idx:02d}-{side}"
            runs[side] = run_case(out, game, scene, lbl, binary, owner=cfg["owner"], policy=cfg["policy"],
                                  validate=False, cache=cache, full_ref_crc=full_ref_crc, ref_acmd=ref_acmd)
        bv = runs["B"]["frames"]["cpu"]["p99"]
        cv = runs["C"]["frames"]["cpu"]["p99"]
        dms = bv - cv
        dpct = 100.0 * dms / bv
        b_p99.append(bv)
        c_p99.append(cv)
        ms_list.append(dms)
        pct_list.append(dpct)
        pairs.append(dict(pair=pair_idx, order=order, B=bv, C=cv, ms=dms, percent=dpct,
                          B_detail=runs["B"]["frames"], C_detail=runs["C"]["frames"],
                          C_owner=runs["C"].get("owner_ticks")))
        print(f"    [{name}] pair {pair_idx:02d} ({order}): B={bv:.4f} ms  C={cv:.4f} ms  saved={dms:+.4f} ms ({dpct:+.2f}%)", flush=True)
        if pair_idx == initial_pairs:
            verdict = decision_s(pct_list, ms_list, noise)
            if verdict == "continue" and target < max_pairs:
                print(f"    [{name}] CI straddles threshold at 10 pairs -> extending to {max_pairs}", flush=True)
                target = max_pairs
            else:
                break

    verdict = decision_s(pct_list, ms_list, noise)
    bc_pct = [p["percent"] for p in pairs if p["order"] == "BC"]
    cb_pct = [p["percent"] for p in pairs if p["order"] == "CB"]
    half = len(pairs) // 2
    first_b = [p["B"] for p in pairs[:half]]
    second_b = [p["B"] for p in pairs[half:]]
    first_pct = [p["percent"] for p in pairs[:half]]
    second_pct = [p["percent"] for p in pairs[half:]]
    return dict(
        name=name,
        order_check=dict(
            bc_median_pct=median(bc_pct) if bc_pct else 0.0,
            cb_median_pct=median(cb_pct) if cb_pct else 0.0,
            first_half_B_median=median(first_b) if first_b else 0.0,
            second_half_B_median=median(second_b) if second_b else 0.0,
            first_half_pct_median=median(first_pct) if first_pct else 0.0,
            second_half_pct_median=median(second_pct) if second_pct else 0.0,
        ),
        verdict=verdict,
        pair_count=len(pairs),
        median_B=median(b_p99),
        median_C=median(c_p99),
        median_ms=median(ms_list),
        median_percent=median(pct_list),
        ci_ms=interval(ms_list),
        ci_percent=interval(pct_list),
        range_ms=[min(ms_list), max(ms_list)],
        range_percent=[min(pct_list), max(pct_list)],
        margin_to_10_pct=interval(pct_list)[0] - 10.0,
        pairs=pairs,
    )


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--reference", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--pairs", type=int, default=10, choices=(10, 20))
    args = ap.parse_args()

    out = args.out.resolve()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)

    protocol = read_json(args.reference / "protocol.json")
    game = Path(protocol["game"])
    for rel, digest in read_json(args.reference / "data.json").items():
        if ref.sha(game.parent / rel) != digest:
            raise ValueError(f"changed data file {rel}")

    pins = read_json(args.reference / "pins.json")
    for name in [*pins, "space_cpu-make.crc"]:
        shutil.copyfile(args.reference / name, out / name)

    runtime = out / "runtime"
    runtime.mkdir()
    files = [Path("build/bin/alamo_game.exe"), *Path("build/bin").glob("*.dll")]
    for f in files:
        shutil.copy2(f, runtime / f.name)
    binary = runtime / "alamo_game.exe"
    runtime_hashes = {f.name: ref.sha(f) for f in files}
    cache = out / "cache"
    scene = out / "space_cpu.abench"
    full_ref_crc = ref.crc_rows(out / "space_cpu-make.crc")
    ref_acmd = (out / "space_cpu.acmd").read_bytes()

    print("=== 1. Correctness matrix (0, 1, 4, 16, max workers; Vulkan validation ON; --crc-every 1) ===", flush=True)
    correctness = {}
    inline_zero = run_case(out, game, scene, "corr-inline-w0", binary, owner="inline", policy="serial",
                           validate=True, workers=0, cache=cache, full_ref_crc=full_ref_crc, ref_acmd=ref_acmd)
    correctness["inline_w0"] = inline_zero
    inline_zero_crc = ref.crc_rows(out / "corr-inline-w0.crc")
    for w in (0, 1, 4, 16, None):
        lbl = f"corr-dedicated-w{'max' if w is None else w}"
        r = run_case(out, game, scene, lbl, binary, owner="dedicated", policy="serial",
                     validate=True, workers=w, cache=cache, full_ref_crc=inline_zero_crc, ref_acmd=ref_acmd)
        correctness[lbl] = r

    print("=== 2. Held-tick camera responsiveness test (tick 80 held 250 ms; Vulkan validation ON) ===", flush=True)
    held = run_case(out, game, scene, "corr-held-tick", binary, owner="dedicated", policy="serial",
                    validate=True, workers=None, hold_tick=80, hold_ms=250, cache=cache,
                    full_ref_crc=inline_zero_crc, ref_acmd=ref_acmd)
    print(f"    held_tick verified: {held['held_tick']}", flush=True)

    print("=== 3. Reduced-presentation noise calibration (5 identical baseline pairs; validation OFF) ===", flush=True)
    cal_a, cal_b = [], []
    for i, order in enumerate(ref.ORDER, start=1):
        sides = {}
        for s in order:
            lbl = f"cal-p{i}-{s}"
            sides[s] = run_case(out, game, scene, lbl, binary, owner="inline", policy="shared",
                                validate=False, cache=cache, full_ref_crc=full_ref_crc, ref_acmd=ref_acmd)
        cal_a.append(sides["A"]["frames"]["cpu"]["p99"])
        cal_b.append(sides["B"]["frames"]["cpu"]["p99"])
    calibration = ref.paired(cal_a, cal_b)
    noise = calibration["noise_percent"]
    print(f"    reduced calibration noise = {noise:.4f}% (median A={calibration['median_A']:.4f} ms, B={calibration['median_B']:.4f} ms)", flush=True)

    print("=== 4. Paired comparison: Dedicated vs Reduced Production Baseline (net benefit) ===", flush=True)
    vs_prod = run_paired_comparison(
        out, "net", game, scene, binary, cache, full_ref_crc, ref_acmd, noise,
        base_cfg=dict(owner="inline", policy="shared"),
        cand_cfg=dict(owner="dedicated", policy="serial"),
        initial_pairs=args.pairs,
    )

    print("=== 5. Paired comparison: Dedicated vs Matched Inline Serial Control (isolated overlap) ===", flush=True)
    vs_serial = run_paired_comparison(
        out, "overlap", game, scene, binary, cache, full_ref_crc, ref_acmd, noise,
        base_cfg=dict(owner="inline", policy="serial"),
        cand_cfg=dict(owner="dedicated", policy="serial"),
        initial_pairs=args.pairs,
    )

    summary = dict(
        reference=str(args.reference),
        runtime=runtime_hashes,
        correctness={k: dict(ticks=v["report"]["ticks"], final_crc=v["report"]["final_crc"],
                             workers=v["workers"], owner=v["owner"],
                             cpu_p99=v["frames"]["cpu"]["p99"]) for k, v in correctness.items()},
        held_tick=held["held_tick"],
        calibration=calibration,
        vs_production=vs_prod,
        vs_serial_inline=vs_serial,
    )
    ref.save_json(out / "summary.json", summary)
    print("\n=== DECISION S SUMMARY ===", flush=True)
    print(f"Calibration noise: {noise:.4f}%", flush=True)
    print(f"Held tick:         {held['held_tick']}", flush=True)
    print(f"vs Production:     verdict={vs_prod['verdict']} median={vs_prod['median_ms']:+.4f} ms ({vs_prod['median_percent']:+.2f}%) CI=[{vs_prod['ci_percent'][0]:+.2f}%, {vs_prod['ci_percent'][1]:+.2f}%] (B={vs_prod['median_B']:.4f} -> C={vs_prod['median_C']:.4f} ms)", flush=True)
    print(f"vs Inline Serial:  verdict={vs_serial['verdict']} median={vs_serial['median_ms']:+.4f} ms ({vs_serial['median_percent']:+.2f}%) CI=[{vs_serial['ci_percent'][0]:+.2f}%, {vs_serial['ci_percent'][1]:+.2f}%] (B={vs_serial['median_B']:.4f} -> C={vs_serial['median_C']:.4f} ms)", flush=True)


if __name__ == "__main__":
    main()