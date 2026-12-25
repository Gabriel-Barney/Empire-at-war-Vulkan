"""Milestone E (#1939): Space 60 Hz VK_KHR_present_wait2 latency comparison and owner tick
lateness harness.

Runs paired inline vs dedicated benchmarks at fixed 60 Hz (--frame-cap 60) and uncapped /
high-refresh (--frame-cap 0), parses PresentLatencyTracker CSVs and present_latency:
summary lines, computes per-build percentiles and subtracts baseline from candidate per Rev 5
(<= 16.7 ms gate on median and p99 input_to_display_ms), checks 30 Hz x 60 Hz phase sweep
coverage, and summarizes owner_ticks.csv start lateness_ms across idle / loaded / timer-fallback
regimes (< 2.0 ms diagnostic gate).
"""
import argparse
import csv
import json
import math
import os
import re
import subprocess
import sys
from pathlib import Path
from statistics import median

LATENCY_BUDGET_MS = 16.7
OWNER_LATENESS_BUDGET_MS = 2.0
SIM_PERIOD_MS = 1000.0 / 30.0
DEFAULT_WARM_TICKS = 60
DEFAULT_PHASE_BINS = 4
DEFAULT_MIN_PHASE_COVERAGE = 0.75

REQUIRED_LATENCY_COLUMNS = (
    "frame",
    "swapchain_gen",
    "present_id",
    "sim_tick",
    "pub_completed_ns",
    "submit_ns",
    "present_call_ns",
    "display_complete_ns",
    "publish_to_display_ms",
    "present_to_display_ms",
    "request_id",
    "enqueue_ns",
    "input_to_display_ms",
    "sim_display_phase_ms",
    "used_present_wait2",
)

REQUIRED_OWNER_LATENESS_COLUMNS = ("tick", "lateness_ms", "held")

SUMMARY_RE = re.compile(
    r"present_latency:\s*"
    r"frames=(\d+)\s+"
    r"completed=(\d+)\s+"
    r"missing=(\d+)\s+"
    r"dropped=(\d+)\s+"
    r"requests=(\d+)\s+"
    r"refusals=(\d+)\s+"
    r"present_wait2=(true|false)\s+"
    r"pub_to_disp_ms\(p50/p95/p99\)=([0-9.]+)/([0-9.]+)/([0-9.]+)\s+"
    r"inp_to_disp_ms\(p50/p95/p99\)=([0-9.]+)/([0-9.]+)/([0-9.]+)"
)


class LatencyRunError(ValueError):
    """Raised when a latency benchmark run or artifact is missing or malformed."""


def percentile(values, p):
    """Nearest-rank percentile matching PresentLatencyTracker::percentile_sorted."""
    vals = sorted(float(v) for v in values)
    if not vals:
        return 0.0
    rank = math.ceil(p * len(vals))
    idx = 0 if rank <= 1 else min(rank - 1, len(vals) - 1)
    return vals[idx]


def distribution_stats(values):
    vals = sorted(float(v) for v in values)
    if not vals:
        return dict(count=0, mean=0.0, median=0.0, p50=0.0, p95=0.0, p99=0.0, min=0.0, worst=0.0)
    return dict(
        count=len(vals),
        mean=sum(vals) / len(vals),
        median=float(median(vals)),
        p50=percentile(vals, 0.50),
        p95=percentile(vals, 0.95),
        p99=percentile(vals, 0.99),
        min=vals[0],
        worst=vals[-1],
    )


def parse_present_latency_summary(log_text):
    """Parse the present_latency: summary line emitted by PresentLatencyTracker::format_summary."""
    if not log_text:
        return None
    matches = list(SUMMARY_RE.finditer(log_text))
    if not matches:
        return None
    m = matches[-1]
    return dict(
        total_frames=int(m[1]),
        completed_display_samples=int(m[2]),
        missing_display_samples=int(m[3]),
        dropped_frames=int(m[4]),
        request_samples=int(m[5]),
        refusals=int(m[6]),
        used_present_wait2=(m[7] == "true"),
        publish_to_display_ms=dict(p50=float(m[8]), p95=float(m[9]), p99=float(m[10])),
        input_to_display_ms=dict(p50=float(m[11]), p95=float(m[12]), p99=float(m[13])),
    )


def evaluate_phase_coverage(
    phase_values_ms,
    *,
    num_bins=DEFAULT_PHASE_BINS,
    period_ms=SIM_PERIOD_MS,
    min_coverage=DEFAULT_MIN_PHASE_COVERAGE,
):
    """Check phase coverage across the 30 Hz admission x 60 Hz display phase window [0, 33.333 ms)."""
    if num_bins <= 0:
        raise ValueError("num_bins must be positive")
    counts = [0] * num_bins
    vals = [float(v) for v in phase_values_ms if math.isfinite(float(v))]
    for v in vals:
        wrapped = math.fmod(v, period_ms)
        if wrapped < 0.0:
            wrapped += period_ms
        idx = int(wrapped / period_ms * num_bins)
        if idx >= num_bins:
            idx = num_bins - 1
        counts[idx] += 1
    covered = sum(1 for c in counts if c > 0)
    fraction = covered / num_bins
    span_ms = (max(vals) - min(vals)) if vals else 0.0
    ok = len(vals) > 0 and fraction >= min_coverage
    return dict(
        ok=ok,
        sample_count=len(vals),
        period_ms=period_ms,
        num_bins=num_bins,
        bin_counts=counts,
        covered_bins=covered,
        coverage_fraction=fraction,
        min_coverage_required=min_coverage,
        min_phase_ms=min(vals) if vals else 0.0,
        max_phase_ms=max(vals) if vals else 0.0,
        span_ms=span_ms,
    )


def parse_present_latency_csv(csv_path):
    """Parse a PresentLatencyTracker CSV into raw sample vectors and counts."""
    csv_path = Path(csv_path)
    if not csv_path.is_file():
        raise LatencyRunError(f"{csv_path}: missing present latency CSV")

    with csv_path.open(newline="", encoding="utf-8") as src:
        reader = csv.DictReader(src)
        fieldnames = tuple(reader.fieldnames or ())
        missing_cols = [c for c in REQUIRED_LATENCY_COLUMNS if c not in fieldnames]
        if missing_cols:
            raise LatencyRunError(f"{csv_path}: missing present latency columns {missing_cols}")

        total_frames = 0
        completed_samples = 0
        missing_samples = 0
        pub_ms = []
        pres_ms = []
        inp_ms = []
        phases_ms = []

        for row_idx, row in enumerate(reader, start=1):
            try:
                pub_ns = int(row["pub_completed_ns"])
                pres_ns = int(row["present_call_ns"])
                disp_ns = int(row["display_complete_ns"])
                req_id = int(row["request_id"])
                enq_ns = int(row["enqueue_ns"])
                used_wait2 = int(row["used_present_wait2"])
                v_pub = float(row["publish_to_display_ms"])
                v_pres = float(row["present_to_display_ms"])
                v_inp = float(row["input_to_display_ms"])
                v_phase = float(row["sim_display_phase_ms"])
            except (TypeError, ValueError) as exc:
                raise LatencyRunError(f"{csv_path}: invalid value at row {row_idx}: {exc}") from exc

            if not all(math.isfinite(x) for x in (v_pub, v_pres, v_inp, v_phase)):
                raise LatencyRunError(f"{csv_path}: non-finite float at row {row_idx}")

            total_frames += 1
            if used_wait2 != 0 and disp_ns > 0:
                completed_samples += 1
                if pub_ns > 0 and disp_ns >= pub_ns:
                    pub_ms.append(v_pub)
                    phases_ms.append(v_phase)
                if pres_ns > 0 and disp_ns >= pres_ns:
                    pres_ms.append(v_pres)
                if req_id != 0 and enq_ns > 0 and disp_ns >= enq_ns:
                    inp_ms.append(v_inp)
            else:
                missing_samples += 1

    return dict(
        csv_path=str(csv_path),
        total_frames=total_frames,
        completed_display_samples=completed_samples,
        missing_display_samples=missing_samples,
        request_samples=len(inp_ms),
        used_present_wait2=(completed_samples > 0),
        publish_to_display_samples_ms=pub_ms,
        present_to_display_samples_ms=pres_ms,
        input_to_display_samples_ms=inp_ms,
        sim_display_phase_samples_ms=phases_ms,
        publish_to_display_ms=distribution_stats(pub_ms),
        present_to_display_ms=distribution_stats(pres_ms),
        input_to_display_ms=distribution_stats(inp_ms),
    )


def summarize_present_latency_run(
    csv_path,
    log_text=None,
    *,
    num_phase_bins=DEFAULT_PHASE_BINS,
    min_phase_coverage=DEFAULT_MIN_PHASE_COVERAGE,
):
    """Combine PresentLatencyTracker CSV rows with optional present_latency: summary line."""
    parsed = parse_present_latency_csv(csv_path)
    summary_line = parse_present_latency_summary(log_text) if log_text is not None else None
    refusals = summary_line["refusals"] if summary_line is not None else 0
    dropped = summary_line["dropped_frames"] if summary_line is not None else 0
    total_frames = (
        max(parsed["total_frames"], summary_line["total_frames"])
        if summary_line is not None
        else parsed["total_frames"]
    )
    missing = (
        max(parsed["missing_display_samples"], summary_line["missing_display_samples"])
        if summary_line is not None
        else parsed["missing_display_samples"]
    )
    phase = evaluate_phase_coverage(
        parsed["sim_display_phase_samples_ms"],
        num_bins=num_phase_bins,
        min_coverage=min_phase_coverage,
    )
    parsed["total_frames"] = total_frames
    parsed["missing_display_samples"] = missing
    parsed["dropped_frames"] = dropped
    parsed["refusals"] = refusals
    parsed["summary_line"] = summary_line
    parsed["phase_coverage"] = phase
    return parsed


def _aggregate_build_runs(runs, *, num_phase_bins, min_phase_coverage):
    pub_all = []
    pres_all = []
    inp_all = []
    phase_all = []
    total_frames = 0
    completed = 0
    missing = 0
    dropped = 0
    refusals = 0
    for r in runs:
        pub_all.extend(r["publish_to_display_samples_ms"])
        pres_all.extend(r["present_to_display_samples_ms"])
        inp_all.extend(r["input_to_display_samples_ms"])
        phase_all.extend(r["sim_display_phase_samples_ms"])
        total_frames += int(r["total_frames"])
        completed += int(r["completed_display_samples"])
        missing += int(r["missing_display_samples"])
        dropped += int(r.get("dropped_frames", 0))
        refusals += int(r.get("refusals", 0))
    return dict(
        run_count=len(runs),
        total_frames=total_frames,
        completed_display_samples=completed,
        missing_display_samples=missing,
        dropped_frames=dropped,
        request_samples=len(inp_all),
        refusals=refusals,
        used_present_wait2=(completed > 0),
        publish_to_display_ms=distribution_stats(pub_all),
        present_to_display_ms=distribution_stats(pres_all),
        input_to_display_ms=distribution_stats(inp_all),
        phase_coverage=evaluate_phase_coverage(
            phase_all, num_bins=num_phase_bins, min_coverage=min_phase_coverage
        ),
    )


def _subtract_stats(base_stats, cand_stats):
    """Per Rev 5: compute each percentile on each build, then subtract baseline from candidate."""
    return dict(
        mean_ms=cand_stats["mean"] - base_stats["mean"],
        median_ms=cand_stats["median"] - base_stats["median"],
        p50_ms=cand_stats["p50"] - base_stats["p50"],
        p95_ms=cand_stats["p95"] - base_stats["p95"],
        p99_ms=cand_stats["p99"] - base_stats["p99"],
        worst_ms=cand_stats["worst"] - base_stats["worst"],
    )


def compare_latency_builds(
    baseline_runs,
    candidate_runs,
    *,
    budget_ms=LATENCY_BUDGET_MS,
    min_request_samples=1,
    num_phase_bins=DEFAULT_PHASE_BINS,
    min_phase_coverage=DEFAULT_MIN_PHASE_COVERAGE,
    allow_missing=False,
    allow_dropped=False,
    allow_refusals=False,
    require_phase_coverage=True,
):
    """Compare baseline (inline) and candidate (dedicated) builds via per-build percentile subtraction."""
    if not baseline_runs or not candidate_runs:
        raise LatencyRunError("both baseline and candidate runs are required for latency comparison")

    base = _aggregate_build_runs(
        baseline_runs, num_phase_bins=num_phase_bins, min_phase_coverage=min_phase_coverage
    )
    cand = _aggregate_build_runs(
        candidate_runs, num_phase_bins=num_phase_bins, min_phase_coverage=min_phase_coverage
    )

    delta_inp = _subtract_stats(base["input_to_display_ms"], cand["input_to_display_ms"])
    delta_pub = _subtract_stats(base["publish_to_display_ms"], cand["publish_to_display_ms"])
    delta_pres = _subtract_stats(base["present_to_display_ms"], cand["present_to_display_ms"])

    present_wait2_ok = base["used_present_wait2"] and cand["used_present_wait2"]
    request_samples_ok = (
        base["request_samples"] >= min_request_samples
        and cand["request_samples"] >= min_request_samples
    )
    missing_ok = allow_missing or (
        base["missing_display_samples"] == 0 and cand["missing_display_samples"] == 0
    )
    dropped_ok = allow_dropped or (base["dropped_frames"] == 0 and cand["dropped_frames"] == 0)
    refusals_ok = allow_refusals or (base["refusals"] == 0 and cand["refusals"] == 0)
    phase_ok = (not require_phase_coverage) or (
        base["phase_coverage"]["ok"] and cand["phase_coverage"]["ok"]
    )
    median_gate_ok = request_samples_ok and (delta_inp["median_ms"] <= budget_ms)
    p99_gate_ok = request_samples_ok and (delta_inp["p99_ms"] <= budget_ms)

    gates = dict(
        present_wait2_ok=present_wait2_ok,
        request_samples_ok=request_samples_ok,
        input_to_display_median_ok=median_gate_ok,
        input_to_display_p99_ok=p99_gate_ok,
        phase_coverage_ok=phase_ok,
        zero_missing_ok=missing_ok,
        zero_dropped_ok=dropped_ok,
        zero_refusals_ok=refusals_ok,
    )

    failures = []
    if not present_wait2_ok:
        failures.append(
            f"VK_KHR_present_wait2 missing (baseline={base['used_present_wait2']}, "
            f"candidate={cand['used_present_wait2']})"
        )
    if not request_samples_ok:
        failures.append(
            f"insufficient input_to_display request samples (baseline={base['request_samples']}, "
            f"candidate={cand['request_samples']}, required>={min_request_samples})"
        )
    if request_samples_ok and not median_gate_ok:
        failures.append(
            f"input_to_display median delta {delta_inp['median_ms']:+.3f} ms exceeds {budget_ms:.1f} ms gate"
        )
    if request_samples_ok and not p99_gate_ok:
        failures.append(
            f"input_to_display p99 delta {delta_inp['p99_ms']:+.3f} ms exceeds {budget_ms:.1f} ms gate"
        )
    if not phase_ok:
        failures.append(
            f"phase coverage below {min_phase_coverage:.0%} "
            f"(baseline={base['phase_coverage']['coverage_fraction']:.0%}, "
            f"candidate={cand['phase_coverage']['coverage_fraction']:.0%})"
        )
    if not missing_ok:
        failures.append(
            f"missing display samples (baseline={base['missing_display_samples']}, "
            f"candidate={cand['missing_display_samples']})"
        )
    if not dropped_ok:
        failures.append(
            f"dropped frames (baseline={base['dropped_frames']}, candidate={cand['dropped_frames']})"
        )
    if not refusals_ok:
        failures.append(
            f"request refusals (baseline={base['refusals']}, candidate={cand['refusals']})"
        )

    return dict(
        ok=not failures,
        verdict="pass" if not failures else "fail",
        budget_ms=budget_ms,
        baseline=base,
        candidate=cand,
        delta=dict(
            input_to_display_ms=delta_inp,
            publish_to_display_ms=delta_pub,
            present_to_display_ms=delta_pres,
        ),
        gates=gates,
        gate_failures=failures,
    )


def summarize_owner_lateness(csv_path, *, warm_ticks=DEFAULT_WARM_TICKS, budget_ms=OWNER_LATENESS_BUDGET_MS):
    """Parse owner_ticks.csv start lateness_ms and check against the < 2.0 ms diagnostic gate."""
    csv_path = Path(csv_path)
    if not csv_path.is_file():
        raise LatencyRunError(f"{csv_path}: missing owner_ticks CSV")

    with csv_path.open(newline="", encoding="utf-8") as src:
        reader = csv.DictReader(src)
        fieldnames = set(reader.fieldnames or ())
        missing = [c for c in REQUIRED_OWNER_LATENESS_COLUMNS if c not in fieldnames]
        if missing:
            raise LatencyRunError(f"{csv_path}: missing owner_ticks columns {missing}")

        total_rows = 0
        held_rows = 0
        kept_lateness = []
        for row_idx, row in enumerate(reader, start=1):
            try:
                tick = float(row["tick"])
                lateness = float(row["lateness_ms"])
                held = float(row["held"])
            except (TypeError, ValueError) as exc:
                raise LatencyRunError(f"{csv_path}: invalid owner_ticks value at row {row_idx}: {exc}") from exc
            if not all(math.isfinite(v) for v in (tick, lateness, held)):
                raise LatencyRunError(f"{csv_path}: non-finite value at row {row_idx}")
            total_rows += 1
            if held != 0.0:
                held_rows += 1
                continue
            if tick > warm_ticks:
                kept_lateness.append(lateness)

    if not kept_lateness:
        raise LatencyRunError(f"{csv_path}: no warmed non-held owner ticks (warm_ticks={warm_ticks})")

    dist = distribution_stats(kept_lateness)
    over_budget = sum(1 for v in kept_lateness if v >= budget_ms)
    ok = dist["p99"] < budget_ms
    return dict(
        csv_path=str(csv_path),
        ok=ok,
        budget_ms=budget_ms,
        total_ticks=total_rows,
        warmed_ticks=len(kept_lateness),
        held_ticks=held_rows,
        over_budget_count=over_budget,
        lateness_ms=dist,
        failure=None if ok else f"lateness p99 {dist['p99']:.3f} ms >= {budget_ms:.1f} ms diagnostic gate",
    )


def evaluate_lateness_regimes(regime_csvs, *, warm_ticks=DEFAULT_WARM_TICKS, budget_ms=OWNER_LATENESS_BUDGET_MS):
    """Evaluate owner start lateness_ms across named regimes (e.g. idle, loaded, timer_fallback)."""
    regimes = {}
    failures = []
    for name, path in regime_csvs.items():
        if path is None:
            continue
        res = summarize_owner_lateness(path, warm_ticks=warm_ticks, budget_ms=budget_ms)
        regimes[name] = res
        if not res["ok"]:
            failures.append(f"{name}: {res['failure']}")
    return dict(
        ok=not failures,
        budget_ms=budget_ms,
        regimes=regimes,
        failures=failures,
    )


def build_game_command(
    binary,
    game,
    scene,
    report_path,
    crc_path,
    latency_csv_path,
    *,
    sim_thread,
    frame_cap,
    cache_dir,
    policy=None,
    hidden=True,
    present_mode="default",
    settle_frames=60,
    workers=None,
    probe_local_click_tick=0,
):
    """Build exact alamo_game.exe CLI invocation for fixed-60 Hz / uncapped latency measurement."""
    if sim_thread not in ("inline", "dedicated"):
        raise ValueError(f"unsupported sim_thread: {sim_thread}")
    eff_policy = policy or ("serial" if sim_thread == "dedicated" else "shared")
    cmd = [
        str(binary),
        "--game",
        str(game),
        "--cache-dir",
        str(cache_dir),
        "--benchmark",
        "realtime",
        "--bench-scenario",
        str(scene),
        "--sim-thread",
        sim_thread,
        "--bench-sim-owner",
        sim_thread,
        "--bench-frame-policy",
        eff_policy,
        "--frame-cap",
        str(int(frame_cap)),
        "--bench-settle",
        str(int(settle_frames)),
        "--present-latency-out",
        str(latency_csv_path),
        "--bench-report",
        str(report_path),
        "--bench-crc-out",
        str(crc_path),
    ]
    if hidden:
        cmd.append("--hidden")
    if present_mode == "mailbox":
        cmd.append("--mailbox")
    elif present_mode == "immediate":
        cmd.append("--immediate")
    if workers is not None:
        cmd += ["--workers", str(int(workers))]
    if probe_local_click_tick > 0:
        cmd += ["--bench-probe-local-click", str(int(probe_local_click_tick))]
    return cmd


def check_frame_cap(report, frame_cap, label):
    """Fail a run whose frame cap was not the requested one: its latencies answer another question."""
    ran = report.get("frame_cap")
    if ran != int(frame_cap):
        raise LatencyRunError(f"{label}: ran with frame cap {ran}, not the requested {int(frame_cap)}")


def run_latency_case(
    out_dir,
    binary,
    game,
    scene,
    label,
    *,
    sim_thread,
    frame_cap,
    cache_dir=None,
    policy=None,
    hidden=True,
    present_mode="default",
    settle_frames=60,
    workers=None,
    probe_local_click_tick=0,
    warm_ticks=DEFAULT_WARM_TICKS,
    timeout_s=600,
):
    """Run one alamo_game.exe latency benchmark invocation and parse its telemetry."""
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    report_path = out_dir / f"{label}.json"
    crc_path = out_dir / f"{label}.crc"
    latency_csv = out_dir / f"{label}.present_latency.csv"
    log_path = out_dir / f"{label}.log"
    err_path = out_dir / f"{label}.stderr"

    cmd = build_game_command(
        binary,
        game,
        scene,
        report_path,
        crc_path,
        latency_csv,
        sim_thread=sim_thread,
        frame_cap=frame_cap,
        cache_dir=cache_dir or (out_dir / "cache"),
        policy=policy,
        hidden=hidden,
        present_mode=present_mode,
        settle_frames=settle_frames,
        workers=workers,
        probe_local_click_tick=probe_local_click_tick,
    )
    try:
        with log_path.open("wb") as sout, err_path.open("wb") as serr:
            sout.write((subprocess.list2cmdline(cmd) + "\n").encode("utf-8"))
            sout.flush()
            subprocess.run(
                cmd,
                stdout=sout,
                stderr=serr,
                check=True,
                timeout=timeout_s,
                env=dict(os.environ, ALAMO_VK_VALIDATION="0"),
            )
    except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as exc:
        raise LatencyRunError(f"{label}: process failed: {exc}") from exc

    log_text = (
        log_path.read_text(encoding="utf-8", errors="replace")
        + "\n"
        + err_path.read_text(encoding="utf-8", errors="replace")
    )
    check_frame_cap(json.loads(report_path.read_text(encoding="utf-8")), frame_cap, label)
    latency = summarize_present_latency_run(latency_csv, log_text)
    owner_csv = Path(str(report_path) + ".owner_ticks.csv")
    owner_lateness = (
        summarize_owner_lateness(owner_csv, warm_ticks=warm_ticks)
        if sim_thread == "dedicated" and owner_csv.is_file()
        else None
    )
    return dict(
        label=label,
        sim_thread=sim_thread,
        frame_cap=int(frame_cap),
        latency_csv=str(latency_csv),
        owner_ticks_csv=str(owner_csv) if owner_csv.is_file() else None,
        latency=latency,
        owner_lateness=owner_lateness,
    )


def run_paired_regime(
    out_dir,
    regime_name,
    binary,
    game,
    scene,
    *,
    frame_cap,
    pairs=3,
    budget_ms=LATENCY_BUDGET_MS,
    min_request_samples=1,
    allow_missing=False,
    allow_dropped=False,
    allow_refusals=False,
    require_phase_coverage=True,
    **case_kwargs,
):
    """Run alternating BC/CB pairs of inline vs dedicated runs for one frame-cap regime."""
    out_dir = Path(out_dir) / regime_name
    out_dir.mkdir(parents=True, exist_ok=True)
    baseline_runs = []
    candidate_runs = []
    pair_records = []
    owner_csvs = []

    for idx in range(1, pairs + 1):
        order = "BC" if idx % 2 == 1 else "CB"
        arms = ("inline", "dedicated") if order == "BC" else ("dedicated", "inline")
        res_by_arm = {}
        for arm in arms:
            lbl = f"{regime_name}-p{idx:02d}-{arm}"
            res_by_arm[arm] = run_latency_case(
                out_dir,
                binary,
                game,
                scene,
                lbl,
                sim_thread=arm,
                frame_cap=frame_cap,
                **case_kwargs,
            )
        baseline_runs.append(res_by_arm["inline"]["latency"])
        candidate_runs.append(res_by_arm["dedicated"]["latency"])
        if res_by_arm["dedicated"]["owner_ticks_csv"]:
            owner_csvs.append(res_by_arm["dedicated"]["owner_ticks_csv"])
        pair_records.append(
            dict(
                pair=idx,
                order=order,
                baseline_label=res_by_arm["inline"]["label"],
                candidate_label=res_by_arm["dedicated"]["label"],
                baseline_input_p50_ms=res_by_arm["inline"]["latency"]["input_to_display_ms"]["median"],
                candidate_input_p50_ms=res_by_arm["dedicated"]["latency"]["input_to_display_ms"]["median"],
                baseline_input_p99_ms=res_by_arm["inline"]["latency"]["input_to_display_ms"]["p99"],
                candidate_input_p99_ms=res_by_arm["dedicated"]["latency"]["input_to_display_ms"]["p99"],
            )
        )

    comparison = compare_latency_builds(
        baseline_runs,
        candidate_runs,
        budget_ms=budget_ms,
        min_request_samples=min_request_samples,
        allow_missing=allow_missing,
        allow_dropped=allow_dropped,
        allow_refusals=allow_refusals,
        require_phase_coverage=require_phase_coverage,
    )
    comparison["regime"] = regime_name
    comparison["frame_cap"] = int(frame_cap)
    comparison["pairs"] = pair_records
    comparison["owner_ticks_csvs"] = owner_csvs
    return comparison


def _fmt_ms(val):
    return f"{float(val):.3f}"


def _fmt_delta(val):
    return f"{float(val):+.3f}"


def render_markdown_report(report):
    """Render a structured Markdown summary of latency and owner start lateness gates."""
    lines = [
        "# Milestone E Space Latency & Lateness Report (#1939)",
        "",
        f"- **Overall verdict**: `{report['verdict'].upper()}`",
        f"- **Latency delta gate (candidate - baseline)**: `<= {report['latency_budget_ms']:.1f} ms` (median and p99 `input_to_display_ms`)",
        f"- **Owner start lateness diagnostic gate**: `< {report['lateness_budget_ms']:.1f} ms` (p99 `lateness_ms`)",
        "",
    ]

    comparisons = report.get("comparisons", {})
    if comparisons:
        lines += [
            "## Display Latency Comparisons (Per-Build Percentile Subtraction)",
            "",
            "| Regime | Frame Cap | Metric | Baseline p50 / p95 / p99 (ms) | Candidate p50 / p95 / p99 (ms) | Delta p50 / p95 / p99 (ms) | Verdict |",
            "| --- | ---: | --- | --- | --- | --- | --- |",
        ]
        for name, comp in comparisons.items():
            cap = comp.get("frame_cap", 0)
            cap_label = f"{cap} Hz" if cap else "uncapped"
            for metric_key, label in (
                ("input_to_display_ms", "input_to_display"),
                ("publish_to_display_ms", "publish_to_display"),
                ("present_to_display_ms", "present_to_display"),
            ):
                b = comp["baseline"][metric_key]
                c = comp["candidate"][metric_key]
                d = comp["delta"][metric_key]
                verdict_cell = comp["verdict"].upper() if metric_key == "input_to_display_ms" else "info"
                lines.append(
                    f"| `{name}` | {cap_label} | `{label}` | "
                    f"{_fmt_ms(b['median'])} / {_fmt_ms(b['p95'])} / {_fmt_ms(b['p99'])} | "
                    f"{_fmt_ms(c['median'])} / {_fmt_ms(c['p95'])} / {_fmt_ms(c['p99'])} | "
                    f"{_fmt_delta(d['median_ms'])} / {_fmt_delta(d['p95_ms'])} / {_fmt_delta(d['p99_ms'])} | "
                    f"{verdict_cell} |"
                )
        lines += [
            "",
            "### Telemetry Integrity & Phase Sweep Coverage (30 Hz x 60 Hz)",
            "",
            "| Regime | Build | present_wait2 | Frames | Completed | Missing | Dropped | Requests | Refusals | Phase Bins Covered |",
            "| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |",
        ]
        for name, comp in comparisons.items():
            for build_name in ("baseline", "candidate"):
                b = comp[build_name]
                ph = b["phase_coverage"]
                lines.append(
                    f"| `{name}` | `{build_name}` | `{str(b['used_present_wait2']).lower()}` | "
                    f"{b['total_frames']} | {b['completed_display_samples']} | "
                    f"{b['missing_display_samples']} | {b['dropped_frames']} | "
                    f"{b['request_samples']} | {b['refusals']} | "
                    f"{ph['covered_bins']}/{ph['num_bins']} ({ph['coverage_fraction']:.0%}) |"
                )
        lines.append("")

    lateness = report.get("owner_lateness")
    if lateness and lateness.get("regimes"):
        lines += [
            "## Owner Tick Start Lateness (`lateness_ms`)",
            "",
            "| Regime | Warmed Ticks | p50 (ms) | p95 (ms) | p99 (ms) | Worst (ms) | Over Gate | Verdict |",
            "| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |",
        ]
        for name, r in lateness["regimes"].items():
            d = r["lateness_ms"]
            lines.append(
                f"| `{name}` | {r['warmed_ticks']} | {_fmt_ms(d['p50'])} | {_fmt_ms(d['p95'])} | "
                f"{_fmt_ms(d['p99'])} | {_fmt_ms(d['worst'])} | {r['over_budget_count']} | "
                f"{'PASS' if r['ok'] else 'FAIL'} |"
            )
        lines.append("")

    failures = report.get("failures", [])
    if failures:
        lines += ["## Gate Failures", ""]
        for item in failures:
            lines.append(f"- {item}")
        lines.append("")
    return "\n".join(lines)


def build_overall_report(
    comparisons,
    owner_lateness=None,
    *,
    latency_budget_ms=LATENCY_BUDGET_MS,
    lateness_budget_ms=OWNER_LATENESS_BUDGET_MS,
):
    failures = []
    for name, comp in comparisons.items():
        for reason in comp.get("gate_failures", []):
            failures.append(f"{name}: {reason}")
    if owner_lateness is not None:
        for reason in owner_lateness.get("failures", []):
            failures.append(f"owner_lateness/{reason}")
    return dict(
        ticket="#1939",
        milestone="E",
        ok=not failures,
        verdict="pass" if not failures else "fail",
        latency_budget_ms=latency_budget_ms,
        lateness_budget_ms=lateness_budget_ms,
        comparisons=comparisons,
        owner_lateness=owner_lateness,
        failures=failures,
    )


def write_reports(out_dir, report):
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    json_path = out_dir / "latency_report.json"
    md_path = out_dir / "latency_report.md"
    json_path.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n")
    md_path.write_text(render_markdown_report(report), encoding="utf-8", newline="\n")
    return json_path, md_path


def parse_args(argv=None):
    p = argparse.ArgumentParser(description="Milestone E (#1939) fixed-60 Hz latency & owner lateness harness")
    p.add_argument("--out", required=True, help="Output directory for JSON and Markdown reports")
    p.add_argument("--binary", help="Path to alamo_game.exe (live run mode)")
    p.add_argument("--game", help="Path to FoC game data directory (live run mode)")
    p.add_argument("--scene", help="Path to .abench scenario (live run mode)")
    p.add_argument("--pairs", type=int, default=3, help="Paired inline/dedicated runs per frame-cap regime")
    p.add_argument("--frame-caps", default="60,0", help="Comma-separated frame caps to run (default: 60,0)")
    p.add_argument("--visible", action="store_true", help="Run with a visible window instead of --hidden")
    p.add_argument("--present-mode", choices=("default", "mailbox", "immediate"), default="default")
    p.add_argument("--workers", type=int, default=None, help="Optional --workers override")
    p.add_argument("--probe-local-click", type=int, default=0, help="Optional --bench-probe-local-click tick")
    p.add_argument("--budget-ms", type=float, default=LATENCY_BUDGET_MS, help="Latency delta gate in ms (default: 16.7)")
    p.add_argument("--lateness-budget-ms", type=float, default=OWNER_LATENESS_BUDGET_MS, help="Owner lateness gate (ms)")
    p.add_argument("--warm-ticks", type=int, default=DEFAULT_WARM_TICKS, help="Warmup ticks excluded from owner lateness")
    p.add_argument("--analyze-baseline-csv", help="Offline analysis: baseline PresentLatencyTracker CSV")
    p.add_argument("--analyze-candidate-csv", help="Offline analysis: candidate PresentLatencyTracker CSV")
    p.add_argument("--analyze-baseline-log", help="Offline analysis: optional baseline log containing present_latency:")
    p.add_argument("--analyze-candidate-log", help="Offline analysis: optional candidate log containing present_latency:")
    p.add_argument("--owner-idle-csv", help="Optional idle owner_ticks.csv for lateness reporting")
    p.add_argument("--owner-loaded-csv", help="Optional loaded owner_ticks.csv for lateness reporting")
    p.add_argument("--owner-fallback-csv", help="Optional timer-fallback owner_ticks.csv for lateness reporting")
    return p.parse_args(argv)


def main(argv=None):
    args = parse_args(argv)
    out_dir = Path(args.out)
    comparisons = {}
    regime_csvs = {}

    if args.analyze_baseline_csv or args.analyze_candidate_csv:
        if not (args.analyze_baseline_csv and args.analyze_candidate_csv):
            raise SystemExit("--analyze-baseline-csv and --analyze-candidate-csv must both be supplied")
        b_log = Path(args.analyze_baseline_log).read_text(encoding="utf-8", errors="replace") if args.analyze_baseline_log else None
        c_log = Path(args.analyze_candidate_log).read_text(encoding="utf-8", errors="replace") if args.analyze_candidate_log else None
        b_run = summarize_present_latency_run(args.analyze_baseline_csv, b_log)
        c_run = summarize_present_latency_run(args.analyze_candidate_csv, c_log)
        comp = compare_latency_builds([b_run], [c_run], budget_ms=args.budget_ms)
        comp["regime"] = "fixed_60hz"
        comp["frame_cap"] = 60
        comparisons["fixed_60hz"] = comp
    else:
        if not (args.binary and args.game and args.scene):
            raise SystemExit("live mode requires --binary, --game, and --scene (or use --analyze-*-csv)")
        caps = [int(tok.strip()) for tok in args.frame_caps.split(",") if tok.strip()]
        for cap in caps:
            rname = f"fixed_{cap}hz" if cap > 0 else "uncapped"
            comp = run_paired_regime(
                out_dir,
                rname,
                args.binary,
                args.game,
                args.scene,
                frame_cap=cap,
                pairs=args.pairs,
                budget_ms=args.budget_ms,
                hidden=not args.visible,
                present_mode=args.present_mode,
                workers=args.workers,
                probe_local_click_tick=args.probe_local_click,
                warm_ticks=args.warm_ticks,
            )
            comparisons[rname] = comp
            if comp["owner_ticks_csvs"] and "loaded" not in regime_csvs:
                regime_csvs["loaded"] = comp["owner_ticks_csvs"][0]

    if args.owner_idle_csv:
        regime_csvs["idle"] = args.owner_idle_csv
    if args.owner_loaded_csv:
        regime_csvs["loaded"] = args.owner_loaded_csv
    if args.owner_fallback_csv:
        regime_csvs["timer_fallback"] = args.owner_fallback_csv

    owner_lateness = (
        evaluate_lateness_regimes(regime_csvs, warm_ticks=args.warm_ticks, budget_ms=args.lateness_budget_ms)
        if regime_csvs
        else None
    )
    report = build_overall_report(
        comparisons,
        owner_lateness,
        latency_budget_ms=args.budget_ms,
        lateness_budget_ms=args.lateness_budget_ms,
    )
    json_path, md_path = write_reports(out_dir, report)
    print(f"measure_latency_e: {report['verdict'].upper()} ({json_path}, {md_path})")
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
