"""Decision C (#1925 / Simulation 12): Full-presentation space replay correctness matrix,
held-tick + local-click probe, delayed/stalled presentation checks, separate profiling runs,
full-presentation noise calibration, paired overlap comparisons, and light/GPU-bound controls.

Run from the repository root against the retained Milestone A reference1898 directory:
  python -B -I tools/benchmark/measure_overlap_c.py ^
    --phase all ^
    --reference "E:/Empire at war Vulkan/build/reference1898/final" ^
    --out build/measureC/decision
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

WARM_TICKS = ref.WARM_TICKS
PRIMARY_SCENARIO = "space_cpu.abench"
LIGHT_SCENARIO = "space_light.abench"

FIRST_DECISION_PAIRS = 10
SECOND_DECISION_PAIRS = 20
MAX_PAIR_ATTEMPTS = 24
CALIBRATION_PAIRS = 5
CALIBRATION_MAX_ATTEMPTS = 8
CONTROL_MAX_ATTEMPTS = 14

DECISION_C_MIN_PCT = 10.0
LOGIC_P99_BUDGET_MS = 16.7
LOGIC_WORST_BUDGET_MS = 33.3
TICK_PERIOD_MS = 1000.0 / 30.0
TICK_PUBLISH_P99_BUDGET_MS = 33.3
MIN_SUSTAINED_TPS = 29.0
MAX_SNAPSHOT_AGE_P99_MS = 66.7
MAX_RETAINED_BYTES = 256 * 1024 * 1024
MAX_QUEUE_DEPTH = 8

ORDER_DRIFT_MIN_THRESHOLD_PCT = 10.0
ORDER_BIAS_NOISE_MULT = 2.0
DRIFT_NOISE_MULT = 3.0

HOLD_TICK = 80
HOLD_MS = 250
LOCAL_CLICK_TICK = 80
PRESENT_DELAY_MS = 20
HOLD_PRESENT_TICK = 100
HOLD_PRESENT_MS = 250

REQUIRED_EVENT_COLUMNS = (
    "tick",
    "sim_frame",
    "snapshot_digest",
    "hud_digest",
    "transient_events",
    "audio_cues",
    "notice_cues",
    "event_digest",
)

REQUIRED_OWNER_COLUMNS = (
    "tick",
    "sim_frame",
    "start_ns",
    "logic_end_ns",
    "capture_end_ns",
    "publish_end_ns",
    "logic_ms",
    "capture_ms",
    "hud_copy_ms",
    "publish_ms",
    "total_ms",
    "lateness_ms",
    "copy_bytes",
    "hud_alloc_bytes",
    "hud_retained_bytes",
    "held",
)

OPTIONAL_OWNER_COLUMNS = (
    "audio_copy_ms",
    "notice_copy_ms",
    "retained_bytes",
    "queue_depth",
)

INVALID_RUN_CRITERIA = [
    "non-zero process exit or timeout",
    "missing report, log, frames CSV, owner ticks CSV, CRC, ACMD, or event log",
    "Vulkan validation mismatch or any validation error/warning",
    "report status, mode, screen, presentation_check, fingerprint, preset, resolution, TAA, present_mode, frame_cap, warmup_frames, or tick count mismatch",
    "admitted commands (.acmd) diverge from reference",
    "CRC records diverge from reference at active cadence",
    "event log (.events.csv) diverges on matched-tick view digests or ordered event digests (when enabled)",
    "missing stream summary, undrained stream, or unexpected synchronous stream fallback for workers != 0",
    "invalid or incomplete frames CSV (count mismatch, non-contiguous frame ids, non-finite values, gpu <= 0, wait < 0 or wait >= wall, too few warmed frames)",
    "workload inversion (primary space_cpu not CPU-bound, or GPU control not GPU-bound)",
    "device mismatch across runs or worker allocation drift within a comparison arm",
    "scenario, game data, or staged runtime file hashes changed during run",
]


class InvalidRunError(ValueError):
    """Raised when a single benchmark run fails validity checks."""


def read_json(path):
    return json.loads(Path(path).read_bytes())


def interval(values):
    """Exact distribution-free 95% rank confidence interval for 10 or 20 paired samples."""
    bounds = {10: (2, 9), 20: (5, 16)}
    if len(values) not in bounds:
        raise ValueError(f"rank interval requires 10 or 20 samples, got {len(values)}")
    first, last = bounds[len(values)]
    ordered = sorted(values)
    return [ordered[first - 1], ordered[last - 1]]


def stats(values):
    vals = sorted(values)
    if not vals:
        return dict(count=0, mean=0.0, median=0.0, p99=0.0, worst=0.0)
    return dict(
        count=len(vals),
        mean=sum(vals) / len(vals),
        median=median(vals),
        p99=vals[math.ceil(0.99 * len(vals)) - 1],
        worst=vals[-1],
    )


def build_protocol(reference, candidate_exe, baseline_exe, candidate_hashes, baseline_hashes, pins,
                   *, initial_pairs=FIRST_DECISION_PAIRS, max_attempts=MAX_PAIR_ATTEMPTS,
                   control_pairs=CALIBRATION_PAIRS):
    return dict(
        milestone="C",
        decision="Decision C",
        ticket="#1925",
        reference=str(reference),
        candidate_exe=str(candidate_exe),
        baseline_exe=str(baseline_exe),
        candidate_runtime=candidate_hashes,
        baseline_runtime=baseline_hashes,
        pins=pins,
        warm_ticks=WARM_TICKS,
        measured_ticks=dict(space_cpu=300, space_light=120),
        comparisons=dict(
            primary="vs_production (inline shared vs dedicated serial on full-presentation space_cpu)",
            secondary="vs_serial_inline (inline serial vs dedicated serial on full-presentation space_cpu)",
            controls=dict(
                light="inline shared vs dedicated serial on space_light (bm-low 1280x720)",
                gpu_bound="inline shared vs dedicated serial on space_light (bm-ultra 7680x2100 TAA on)",
            ),
        ),
        decision_rule=dict(
            first_decision_valid_pairs=initial_pairs,
            second_decision_valid_pairs=SECOND_DECISION_PAIRS,
            max_pair_attempts=max_attempts,
            order_pattern="alternating BC / CB",
            ci_order_stats={10: [2, 9], 20: [5, 16]},
            min_percent_lower_bound=DECISION_C_MIN_PCT,
            require_pct_ci_above_noise=True,
            require_ms_ci_above_zero=True,
            owner_logic_p99_lt_ms=LOGIC_P99_BUDGET_MS,
            owner_logic_worst_le_ms=LOGIC_WORST_BUDGET_MS,
            tick_publish_p99_le_ms=TICK_PUBLISH_P99_BUDGET_MS,
            tick_period_ms=TICK_PERIOD_MS,
            min_sustained_tps=MIN_SUSTAINED_TPS,
            max_deadline_misses=0,
            max_unexpected_sync_fallbacks=0,
            max_snapshot_age_p99_ms=MAX_SNAPSHOT_AGE_P99_MS,
            max_retained_bytes=MAX_RETAINED_BYTES,
            max_queue_depth=MAX_QUEUE_DEPTH,
            control_baseline_pairs=CALIBRATION_PAIRS,
            control_paired_runs=control_pairs,
        ),
        invalid_run_criteria=list(INVALID_RUN_CRITERIA),
        profiling_policy=(
            "Profiling runs (--profile) are executed separately from timed runs; "
            "overlapping stages and percentiles are never summed or pooled with timed runs."
        ),
        zero_worker_policy="workers == 0 is correctness-only and explicitly excluded from performance conclusions.",
    )


def check_memory_bounded(series, *, max_bytes=MAX_RETAINED_BYTES):
    """Verify retained memory stays bounded without unbounded monotonic growth."""
    vals = [float(v) for v in series]
    if not vals:
        return dict(bounded=True, count=0, first_quarter_median=0.0, last_quarter_median=0.0,
                    growth_ratio=1.0, increasing_fraction=0.0, worst=0.0, reasons=[])
    reasons = []
    worst = max(vals)
    if any(not math.isfinite(v) or v < 0.0 for v in vals):
        reasons.append("non-finite or negative retained bytes")
    if worst > max_bytes:
        reasons.append(f"worst retained bytes {worst:.0f} exceeds limit {max_bytes}")
    q = max(1, len(vals) // 4)
    first_med = median(vals[:q])
    last_med = median(vals[-q:])
    if first_med > 0.0:
        growth_ratio = last_med / first_med
    elif last_med == 0.0:
        growth_ratio = 1.0
    else:
        growth_ratio = float("inf")
    inc = sum(1 for a, b in zip(vals, vals[1:]) if b > a)
    inc_frac = inc / (len(vals) - 1) if len(vals) > 1 else 0.0
    if len(vals) >= 16 and inc_frac >= 0.85 and growth_ratio > 2.0:
        reasons.append(f"monotonic retained-byte growth (inc_frac={inc_frac:.2f}, ratio={growth_ratio:.2f})")
    elif first_med > 0.0 and growth_ratio > 8.0 and last_med > 16 * 1024 * 1024:
        reasons.append(f"excessive retained-byte growth (ratio={growth_ratio:.2f}, last={last_med:.0f})")
    elif first_med == 0.0 and last_med > 32 * 1024 * 1024:
        reasons.append(f"retained bytes grew from 0 to {last_med:.0f}")
    return dict(
        bounded=not reasons,
        count=len(vals),
        first_quarter_median=first_med,
        last_quarter_median=last_med,
        growth_ratio=growth_ratio if math.isfinite(growth_ratio) else -1.0,
        increasing_fraction=inc_frac,
        worst=worst,
        reasons=reasons,
    )


def summarize_frames(csv_path, report, *, min_warmed_frames=100):
    csv_path = Path(csv_path)
    if not csv_path.is_file():
        raise InvalidRunError(f"{csv_path}: missing frames CSV")
    with csv_path.open(newline="", encoding="utf-8") as src:
        rows = [{k: float(v) for k, v in row.items()} for row in csv.DictReader(src)]
    start = report["start_tick"]
    if len(rows) != report["frames"] or report["gpu_frames"] != len(rows):
        raise InvalidRunError(f"{csv_path}: frame count mismatch ({len(rows)} vs {report['frames']}/{report['gpu_frames']})")
    if any(b["frame"] != a["frame"] + 1 for a, b in zip(rows, rows[1:])):
        raise InvalidRunError(f"{csv_path}: non-contiguous frame ids")
    if any(not all(map(math.isfinite, r.values())) or r["gpu"] <= 0 or not (0 <= r["wait"] < r["wall"]) for r in rows):
        raise InvalidRunError(f"{csv_path}: invalid frame timings")
    kept = [r for r in rows if r["tick"] > start + WARM_TICKS]
    if len(kept) < min_warmed_frames:
        raise InvalidRunError(f"{csv_path}: too few warmed frames ({len(kept)} < {min_warmed_frames})")
    cpu = [r["wall"] - r["wait"] for r in kept]
    ticks = [r for r in kept if r["ticked"]]
    draws = [r for r in kept if not r["ticked"]]
    ages = [
        (r["start_ns"] - r["pub_completed_ns"]) / 1e6
        for r in kept
        if r.get("start_ns", 0.0) > 0.0
        and r.get("pub_completed_ns", 0.0) > 0.0
        and r["start_ns"] >= r["pub_completed_ns"]
    ]
    skipped_views = sum(max(0, int(r["ticked"]) - 1) for r in kept)

    def col_stats(col, subset=kept):
        return stats([r.get(col, 0.0) for r in subset]) if subset else stats([])

    return dict(
        frames=len(kept),
        ticks_on_main=len(ticks),
        draws_only=len(draws),
        repeated_views=len(draws),
        skipped_views=skipped_views,
        snapshot_age_ms=stats(ages),
        wall=col_stats("wall"),
        cpu=stats(cpu),
        gpu=col_stats("gpu"),
        wait=col_stats("wait"),
        acquire=col_stats("acquire"),
        present=col_stats("present"),
        prepare=stats([r.get("prepare", 0.0) + r.get("draw_build", 0.0) + r.get("record", 0.0) for r in kept]),
        stages=dict(
            sim=col_stats("sim"),
            post_tick=col_stats("post_tick"),
            capture=col_stats("capture"),
            pre_frame=col_stats("pre_frame"),
            prepare=col_stats("prepare"),
            world=col_stats("world"),
            draw_build=col_stats("draw_build"),
            cull=col_stats("cull"),
            sort=col_stats("sort"),
            fill=col_stats("fill"),
            record=col_stats("record"),
            post=col_stats("post"),
            hud_feed=col_stats("hud_feed"),
            hud_build=col_stats("hud_build"),
            hud_record=col_stats("hud_record"),
            audio=col_stats("audio"),
        ),
        tick_cpu=stats([r["wall"] - r["wait"] for r in ticks]) if ticks else stats([]),
        draw_cpu=stats([r["wall"] - r["wait"] for r in draws]) if draws else stats([]),
        main_logic=col_stats("logic", ticks),
        main_capture=col_stats("capture", ticks),
        main_hud_copy=col_stats("hud_copy", ticks),
        main_hud_bytes=sum(r.get("hud_bytes", 0.0) for r in ticks),
    )


def summarize_owner_ticks(csv_path, warm_ticks=WARM_TICKS):
    csv_path = Path(csv_path)
    if not csv_path.is_file():
        raise InvalidRunError(f"{csv_path}: missing owner_ticks CSV")
    with csv_path.open(newline="", encoding="utf-8") as src:
        reader = csv.DictReader(src)
        fieldnames = set(reader.fieldnames or ())
        missing = [c for c in REQUIRED_OWNER_COLUMNS if c not in fieldnames]
        if missing:
            raise InvalidRunError(f"{csv_path}: missing owner_ticks columns {missing}")
        rows = []
        for row in reader:
            parsed = {}
            for k, v in row.items():
                if k is None:
                    continue
                parsed[k] = float(v)
            if not all(map(math.isfinite, parsed.values())):
                raise InvalidRunError(f"{csv_path}: non-finite value in owner_ticks CSV")
            rows.append(parsed)
    kept = [r for r in rows if r["tick"] > warm_ticks and r["held"] == 0]
    if not kept:
        raise InvalidRunError(f"{csv_path}: no warmed non-held owner ticks")
    span_s = (kept[-1]["publish_end_ns"] - kept[0]["start_ns"]) / 1e9
    sustained_tps = (len(kept) - 1) / span_s if span_s > 0 else 0.0
    deadline_misses = sum(1 for r in kept if r["total_ms"] > TICK_PERIOD_MS)
    late_start_over_period = sum(1 for r in kept if r["lateness_ms"] > TICK_PERIOD_MS)

    has_audio = "audio_copy_ms" in fieldnames
    has_notice = "notice_copy_ms" in fieldnames
    has_retained = "retained_bytes" in fieldnames
    has_queue = "queue_depth" in fieldnames

    retained_series = [r["retained_bytes"] if has_retained else r["hud_retained_bytes"] for r in kept]
    memory = check_memory_bounded(retained_series)

    return dict(
        total_ticks=len(rows),
        warmed_ticks=len(kept),
        held_ticks=sum(1 for r in rows if r["held"] != 0),
        sustained_tps=sustained_tps,
        deadline_misses=deadline_misses,
        late_start_over_period=late_start_over_period,
        optional_columns=sorted(c for c in OPTIONAL_OWNER_COLUMNS if c in fieldnames),
        logic_ms=stats([r["logic_ms"] for r in kept]),
        capture_ms=stats([r["capture_ms"] for r in kept]),
        hud_copy_ms=stats([r["hud_copy_ms"] for r in kept]),
        audio_copy_ms=stats([r["audio_copy_ms"] for r in kept]) if has_audio else None,
        notice_copy_ms=stats([r["notice_copy_ms"] for r in kept]) if has_notice else None,
        publish_ms=stats([r["publish_ms"] for r in kept]),
        total_ms=stats([r["total_ms"] for r in kept]),
        lateness_ms=stats([r["lateness_ms"] for r in kept]),
        copy_bytes=stats([r["copy_bytes"] for r in kept]),
        hud_alloc_bytes_total=sum(r["hud_alloc_bytes"] for r in kept),
        hud_retained_bytes=stats([r["hud_retained_bytes"] for r in kept]),
        retained_bytes=stats([r["retained_bytes"] for r in kept]) if has_retained else None,
        queue_depth=stats([r["queue_depth"] for r in kept]) if has_queue else None,
        memory=memory,
    )


def parse_event_log(csv_path):
    csv_path = Path(csv_path)
    if not csv_path.is_file():
        raise InvalidRunError(f"{csv_path}: missing event log CSV")
    with csv_path.open(newline="", encoding="utf-8") as src:
        reader = csv.DictReader(src)
        fieldnames = tuple(reader.fieldnames or ())
        missing = [c for c in REQUIRED_EVENT_COLUMNS if c not in fieldnames]
        if missing:
            raise InvalidRunError(f"{csv_path}: missing event log columns {missing}")
        rows = []
        seen_ticks = set()
        prev_tick = None
        for row in reader:
            rec = {c: (row.get(c) or "").strip() for c in REQUIRED_EVENT_COLUMNS}
            try:
                tick = int(rec["tick"])
                sim_frame = int(rec["sim_frame"])
            except ValueError as exc:
                raise InvalidRunError(f"{csv_path}: non-integer tick/sim_frame in {rec}") from exc
            if tick in seen_ticks:
                raise InvalidRunError(f"{csv_path}: duplicate tick {tick} in event log")
            if prev_tick is not None and tick < prev_tick:
                raise InvalidRunError(f"{csv_path}: non-monotonic tick {tick} after {prev_tick}")
            seen_ticks.add(tick)
            prev_tick = tick
            rec["tick_int"] = tick
            rec["sim_frame_int"] = sim_frame
            rows.append(rec)
    if not rows:
        raise InvalidRunError(f"{csv_path}: empty event log CSV")
    return rows


def compare_event_logs(ref_path, cand_path):
    ref_rows = parse_event_log(ref_path)
    cand_rows = parse_event_log(cand_path)
    mismatches = []
    if len(ref_rows) != len(cand_rows):
        mismatches.append(dict(kind="row_count", ref=len(ref_rows), cand=len(cand_rows)))
    compare_fields = (
        "tick",
        "sim_frame",
        "snapshot_digest",
        "hud_digest",
        "transient_events",
        "audio_cues",
        "notice_cues",
        "event_digest",
    )
    mismatch_count = len(mismatches)
    for idx, (rr, cr) in enumerate(zip(ref_rows, cand_rows)):
        diffs = {f: dict(ref=rr[f], cand=cr[f]) for f in compare_fields if rr[f] != cr[f]}
        if diffs:
            mismatch_count += 1
            if len(mismatches) < 20:
                mismatches.append(dict(kind="row_diff", index=idx, tick=rr["tick"], diffs=diffs))
    return dict(
        match=(mismatch_count == 0),
        ref_rows=len(ref_rows),
        cand_rows=len(cand_rows),
        ticks_compared=min(len(ref_rows), len(cand_rows)),
        mismatch_count=mismatch_count,
        mismatches=mismatches,
        first_mismatch=mismatches[0] if mismatches else None,
    )


def verify_event_log(ref_path, cand_path, label=""):
    res = compare_event_logs(ref_path, cand_path)
    if not res["match"]:
        prefix = f"{label}: " if label else ""
        raise InvalidRunError(f"{prefix}event log diverged ({res['mismatch_count']} mismatches, first={res['first_mismatch']})")
    return res


def parse_stream_loads(log_text, workers):
    loads = {
        k: list(map(int, vals))
        for k, *vals in re.findall(r"stream (\w+) queued (\d+) complete (\d+) synchronous (\d+) worker (\d+)", log_text)
    }
    if len(loads) != 7:
        raise InvalidRunError(f"missing stream summary (found {len(loads)} of 7 kinds)")
    unexpected_sync = 0
    for kind, (queued, done, sync, _on_worker) in loads.items():
        if queued != done:
            raise InvalidRunError(f"stream {kind} did not drain ({done}/{queued})")
        if workers != 0 and sync != 0:
            unexpected_sync += sync
    if unexpected_sync > 0:
        raise InvalidRunError(f"unexpected synchronous stream fallbacks with workers={workers}: {unexpected_sync}")
    return loads, unexpected_sync


def parse_held_tick(log_text, expected_tick, expected_hold_ms):
    m = re.search(
        r"held_tick: tick (\d+) held (\d+) ms, (\d+) frames rendered during hold, camera moved ([0-9.]+) units",
        log_text,
    )
    if not m:
        raise InvalidRunError("missing held_tick output line")
    tick, hold_ms, held_frames, cam_dist = int(m[1]), int(m[2]), int(m[3]), float(m[4])
    if tick != expected_tick or hold_ms != expected_hold_ms:
        raise InvalidRunError(f"held_tick mismatch: got tick={tick} hold_ms={hold_ms}, expected {expected_tick}/{expected_hold_ms}")
    if held_frames < 2 or cam_dist <= 0.0:
        raise InvalidRunError(f"insufficient held-tick responsiveness ({held_frames} frames, {cam_dist} units)")
    return dict(tick=tick, hold_ms=hold_ms, frames=held_frames, camera_moved=cam_dist)


def parse_local_click_probe(log_text, expected_tick):
    m = re.search(
        r"local_click_probe:\s*tick=(\d+)\s+frame=(\d+)\s+input_frame_response=(\d+)\s+flash=(\d+)\s+voice=(\d+)\s+latency_frames=(\d+)",
        log_text,
    )
    if not m:
        raise InvalidRunError("missing local_click_probe output line")
    res = dict(
        tick=int(m[1]),
        frame=int(m[2]),
        input_frame_response=int(m[3]),
        flash=int(m[4]),
        voice=int(m[5]),
        latency_frames=int(m[6]),
    )
    if res["tick"] != expected_tick:
        raise InvalidRunError(f"local_click_probe tick mismatch: got {res['tick']}, expected {expected_tick}")
    if res["input_frame_response"] != 1 or res["latency_frames"] != 0:
        raise InvalidRunError(
            f"local_click_probe failed responsiveness: input_frame_response={res['input_frame_response']}, "
            f"latency_frames={res['latency_frames']}"
        )
    return res


def parse_job_slot_busy(text):
    """Parse 'job slot busy (share of tick wall time; slot 0 = sim thread helping): 0:X% 1:Y% ...'."""
    m = re.search(
        r"job slot busy \(share of tick wall time; slot 0 = sim thread helping\):([^\r\n]+)",
        text,
    )
    if not m:
        return None
    slots = {int(slot): float(pct) for slot, pct in re.findall(r"(\d+):([0-9.]+)%", m[1])}
    if not slots:
        return None
    return dict(
        sim_thread_help_pct=slots.get(0),
        slots={str(k): v for k, v in sorted(slots.items())},
    )


def parse_profile_text(text):
    """Parse phase and GPU pass tables from .profile output without summing overlapping stages."""
    phases = {}
    gpu_passes = {}
    mode = None
    for raw in text.splitlines():
        line = raw.rstrip()
        if line.startswith("phase (ms)"):
            mode = "phase"
            continue
        if line.startswith("gpu pass (ms)"):
            mode = "gpu"
            continue
        if not line.strip() or line.startswith("worst "):
            mode = None
            continue
        if mode == "phase":
            m = re.match(r"^\s*([A-Za-z0-9_.\-]+)\s+([0-9.]+)\s+([0-9.]+)\s+([0-9.]+)\s+([0-9.]+)$", line)
            if m:
                phases[m[1]] = dict(mean=float(m[2]), p50=float(m[3]), p99=float(m[4]), max=float(m[5]))
        elif mode == "gpu":
            m = re.match(r"^\s*([A-Za-z0-9_.\-]+)\s+(\d+)\s+([0-9.]+)\s+([0-9.]+)\s+([0-9.]+)\s+([0-9.]+)$", line)
            if m:
                gpu_passes[m[1]] = dict(
                    frames=int(m[2]), mean=float(m[3]), p50=float(m[4]), p99=float(m[5]), max=float(m[6])
                )
    return dict(phases=phases, gpu_passes=gpu_passes)


def summarize_ticks_csv(csv_path, start_tick, warm_ticks=WARM_TICKS):
    csv_path = Path(csv_path)
    if not csv_path.is_file():
        return None
    with csv_path.open(newline="", encoding="utf-8") as src:
        reader = csv.DictReader(src)
        fieldnames = list(reader.fieldnames or ())
        rows = list(reader)
    if not rows or "tick" not in fieldnames:
        return None
    kept = [r for r in rows if int(r["tick"]) > start_tick + warm_ticks]
    if not kept:
        kept = rows
    zones = {}
    for col in fieldnames:
        if col == "tick":
            continue
        vals_ms = [float(r[col]) / 1e6 for r in kept]
        zones[col] = stats(vals_ms)
    return dict(warmed_ticks=len(kept), zones_ms=zones)


def evaluate_stat_decision_c(percent, ms, noise_pct, *, attempts=None,
                             max_attempts=MAX_PAIR_ATTEMPTS, min_pct=DECISION_C_MIN_PCT):
    if len(percent) != len(ms):
        raise ValueError("percent and ms lists must have equal length")
    n = len(percent)
    if n < FIRST_DECISION_PAIRS:
        if attempts is not None and attempts >= max_attempts:
            return dict(
                status="inconclusive",
                reason="attempt_cap_reached_before_first_decision",
                ci_percent=None,
                ci_ms=None,
                threshold_pct=max(min_pct, noise_pct),
            )
        return dict(
            status="continue",
            reason="collecting_first_decision_pairs",
            ci_percent=None,
            ci_ms=None,
            threshold_pct=max(min_pct, noise_pct),
        )
    if FIRST_DECISION_PAIRS < n < SECOND_DECISION_PAIRS:
        if attempts is not None and attempts >= max_attempts:
            return dict(
                status="inconclusive",
                reason="attempt_cap_reached_before_second_decision",
                ci_percent=None,
                ci_ms=None,
                threshold_pct=max(min_pct, noise_pct),
            )
        return dict(
            status="continue",
            reason="collecting_second_decision_pairs",
            ci_percent=None,
            ci_ms=None,
            threshold_pct=max(min_pct, noise_pct),
        )

    lo_pct, hi_pct = interval(percent)
    lo_ms, hi_ms = interval(ms)
    pct_pass = lo_pct >= min_pct and lo_pct > noise_pct
    ms_pass = lo_ms > 0.0
    pct_miss = hi_pct < min_pct or hi_pct <= noise_pct
    ms_miss = hi_ms <= 0.0

    if pct_pass and ms_pass:
        status, reason = "pass", "ci_above_threshold"
    elif pct_miss or ms_miss:
        status, reason = "miss", "ci_failed_threshold"
    elif n == FIRST_DECISION_PAIRS and (attempts is None or attempts < max_attempts):
        status, reason = "continue", "ci_straddles_threshold"
    elif n == SECOND_DECISION_PAIRS:
        status, reason = "inconclusive", "ci_straddles_threshold_at_final_look"
    else:
        status, reason = "inconclusive", "attempt_cap_reached_while_straddling"

    return dict(
        status=status,
        reason=reason,
        ci_percent=[lo_pct, hi_pct],
        ci_ms=[lo_ms, hi_ms],
        threshold_pct=max(min_pct, noise_pct),
    )


def check_order_and_drift(pairs, noise_pct):
    if not pairs:
        return dict(
            ok=False,
            reasons=["no valid pairs"],
            bc_median_pct=0.0,
            cb_median_pct=0.0,
            order_bias_pct=0.0,
            first_half_B_median=0.0,
            second_half_B_median=0.0,
            baseline_drift_pct=0.0,
            first_half_pct_median=0.0,
            second_half_pct_median=0.0,
            effect_drift_pct=0.0,
        )
    bc_pct = [p["percent"] for p in pairs if p["order"] == "BC"]
    cb_pct = [p["percent"] for p in pairs if p["order"] == "CB"]
    bc_med = median(bc_pct) if bc_pct else 0.0
    cb_med = median(cb_pct) if cb_pct else 0.0
    order_bias = abs(bc_med - cb_med)

    half = len(pairs) // 2
    first_b = [p["B"] for p in pairs[:half]] if half > 0 else [p["B"] for p in pairs]
    second_b = [p["B"] for p in pairs[half:]] if half > 0 else [p["B"] for p in pairs]
    first_b_med = median(first_b)
    second_b_med = median(second_b)
    baseline_drift_pct = (
        abs(second_b_med - first_b_med) / first_b_med * 100.0 if first_b_med > 0.0 else 0.0
    )

    first_pct = [p["percent"] for p in pairs[:half]] if half > 0 else [p["percent"] for p in pairs]
    second_pct = [p["percent"] for p in pairs[half:]] if half > 0 else [p["percent"] for p in pairs]
    first_pct_med = median(first_pct)
    second_pct_med = median(second_pct)
    effect_drift_pct = abs(second_pct_med - first_pct_med)
    overall_pct_med = median([p["percent"] for p in pairs])

    reasons = []
    if not bc_pct or not cb_pct:
        reasons.append("missing BC or CB order arm")
    order_limit = max(ORDER_DRIFT_MIN_THRESHOLD_PCT, ORDER_BIAS_NOISE_MULT * noise_pct)
    if bc_pct and cb_pct:
        if (bc_med <= 0.0 < cb_med or cb_med <= 0.0 < bc_med) and order_bias > order_limit:
            reasons.append(f"order bias flips sign (BC={bc_med:+.2f}%, CB={cb_med:+.2f}%)")
        elif overall_pct_med > 0.0 and order_bias > order_limit and order_bias > 0.5 * abs(overall_pct_med):
            reasons.append(f"excessive order bias ({order_bias:.2f}% > {order_limit:.2f}%)")

    drift_limit = max(ORDER_DRIFT_MIN_THRESHOLD_PCT, DRIFT_NOISE_MULT * noise_pct)
    if baseline_drift_pct > drift_limit:
        reasons.append(f"baseline half-run drift ({baseline_drift_pct:.2f}% > {drift_limit:.2f}%)")
    if (first_pct_med <= 0.0 < second_pct_med or second_pct_med <= 0.0 < first_pct_med) and effect_drift_pct > drift_limit:
        reasons.append(f"effect half-run drift flips sign ({first_pct_med:+.2f}% vs {second_pct_med:+.2f}%)")

    return dict(
        ok=not reasons,
        reasons=reasons,
        bc_median_pct=bc_med,
        cb_median_pct=cb_med,
        order_bias_pct=order_bias,
        first_half_B_median=first_b_med,
        second_half_B_median=second_b_med,
        baseline_drift_pct=baseline_drift_pct,
        first_half_pct_median=first_pct_med,
        second_half_pct_median=second_pct_med,
        effect_drift_pct=effect_drift_pct,
    )


def check_owner_budgets(pairs):
    owners = [p["C_owner"] for p in pairs if p.get("C_owner") is not None]
    if not owners or len(owners) != len(pairs):
        return dict(ok=False, gate_failures=["missing owner_ticks telemetry on candidate runs"])

    logic_p99_ms = median([o["logic_ms"]["p99"] for o in owners])
    logic_p99_max_run_ms = max(o["logic_ms"]["p99"] for o in owners)
    logic_worst_ms = max(o["logic_ms"]["worst"] for o in owners)
    capture_p99_ms = median([o["capture_ms"]["p99"] for o in owners])
    hud_copy_p99_ms = median([o["hud_copy_ms"]["p99"] for o in owners])
    publish_p99_ms = median([o["publish_ms"]["p99"] for o in owners])
    total_p99_ms = median([o["total_ms"]["p99"] for o in owners])
    total_worst_ms = max(o["total_ms"]["worst"] for o in owners)
    lateness_p99_ms = median([o["lateness_ms"]["p99"] for o in owners])
    lateness_worst_ms = max(o["lateness_ms"]["worst"] for o in owners)
    sustained_tps_median = median([o["sustained_tps"] for o in owners])
    sustained_tps_min = min(o["sustained_tps"] for o in owners)
    deadline_misses_total = sum(int(o.get("deadline_misses", 0)) for o in owners)
    unexpected_sync_fallbacks = sum(int(p.get("unexpected_sync_fallbacks", 0)) for p in pairs)

    ages_p99 = [p["C_detail"]["snapshot_age_ms"]["p99"] for p in pairs if p.get("C_detail")]
    ages_worst = [p["C_detail"]["snapshot_age_ms"]["worst"] for p in pairs if p.get("C_detail")]
    snapshot_age_p99_ms = median(ages_p99) if ages_p99 else 0.0
    snapshot_age_worst_ms = max(ages_worst) if ages_worst else 0.0

    memory_bounded = all(o.get("memory", {}).get("bounded", True) for o in owners)
    retained_worst_bytes = max(
        (o["retained_bytes"]["worst"] if o.get("retained_bytes") is not None else o["hud_retained_bytes"]["worst"])
        for o in owners
    )
    queue_depths = [o["queue_depth"]["worst"] for o in owners if o.get("queue_depth") is not None]
    queue_depth_worst = max(queue_depths) if queue_depths else None
    queue_depth_bounded = queue_depth_worst is None or queue_depth_worst <= MAX_QUEUE_DEPTH

    gates = dict(
        owner_logic_p99_ok=(logic_p99_ms < LOGIC_P99_BUDGET_MS),
        owner_logic_worst_ok=(logic_worst_ms <= LOGIC_WORST_BUDGET_MS),
        tick_publish_period_ok=(
            total_p99_ms <= TICK_PUBLISH_P99_BUDGET_MS
            and deadline_misses_total == 0
            and sustained_tps_min >= MIN_SUSTAINED_TPS
        ),
        zero_sync_fallbacks_ok=(unexpected_sync_fallbacks == 0),
        bounded_memory_and_age_ok=(
            memory_bounded
            and queue_depth_bounded
            and snapshot_age_p99_ms <= MAX_SNAPSHOT_AGE_P99_MS
        ),
    )

    failures = []
    if not gates["owner_logic_p99_ok"]:
        failures.append(f"owner logic p99 {logic_p99_ms:.3f} ms >= {LOGIC_P99_BUDGET_MS} ms")
    if not gates["owner_logic_worst_ok"]:
        failures.append(f"worst owner logic tick {logic_worst_ms:.3f} ms > {LOGIC_WORST_BUDGET_MS} ms")
    if not gates["tick_publish_period_ok"]:
        failures.append(
            f"tick-through-publish failed active period: total_p99={total_p99_ms:.3f} ms, "
            f"deadline_misses={deadline_misses_total}, min_tps={sustained_tps_min:.2f}"
        )
    if not gates["zero_sync_fallbacks_ok"]:
        failures.append(f"unexpected sync asset fallbacks: {unexpected_sync_fallbacks}")
    if not gates["bounded_memory_and_age_ok"]:
        failures.append(
            f"unbounded memory/age: memory_bounded={memory_bounded}, queue_depth_worst={queue_depth_worst}, "
            f"snapshot_age_p99={snapshot_age_p99_ms:.3f} ms"
        )

    return dict(
        ok=not failures,
        gates=gates,
        gate_failures=failures,
        owner_logic_p99_ms=logic_p99_ms,
        owner_logic_p99_max_run_ms=logic_p99_max_run_ms,
        owner_logic_worst_ms=logic_worst_ms,
        owner_capture_p99_ms=capture_p99_ms,
        owner_hud_copy_p99_ms=hud_copy_p99_ms,
        owner_publish_p99_ms=publish_p99_ms,
        owner_total_p99_ms=total_p99_ms,
        owner_total_worst_ms=total_worst_ms,
        owner_lateness_p99_ms=lateness_p99_ms,
        owner_lateness_worst_ms=lateness_worst_ms,
        sustained_tps_median=sustained_tps_median,
        sustained_tps_min=sustained_tps_min,
        deadline_misses_total=deadline_misses_total,
        unexpected_sync_fallbacks=unexpected_sync_fallbacks,
        snapshot_age_p99_ms=snapshot_age_p99_ms,
        snapshot_age_worst_ms=snapshot_age_worst_ms,
        retained_worst_bytes=retained_worst_bytes,
        memory_bounded=memory_bounded,
        queue_depth_worst=queue_depth_worst,
        queue_depth_bounded=queue_depth_bounded,
    )


def evaluate_decision_c(pairs, noise_pct, *, attempts=None, max_attempts=MAX_PAIR_ATTEMPTS,
                        min_pct=DECISION_C_MIN_PCT):
    b_vals = [p["B"] for p in pairs]
    c_vals = [p["C"] for p in pairs]
    ms_vals = [p["ms"] for p in pairs]
    pct_vals = [p["percent"] for p in pairs]

    stat = evaluate_stat_decision_c(
        pct_vals, ms_vals, noise_pct, attempts=attempts, max_attempts=max_attempts, min_pct=min_pct
    )
    order_check = check_order_and_drift(pairs, noise_pct)
    budgets = check_owner_budgets(pairs)

    gate_failures = []
    if not order_check["ok"]:
        gate_failures.extend(f"order/drift: {r}" for r in order_check["reasons"])
    gate_failures.extend(budgets["gate_failures"])

    stat_status = stat["status"]
    if stat_status == "pass":
        verdict = "pass" if not gate_failures else "miss"
    else:
        verdict = stat_status

    ci_pct = stat["ci_percent"]
    return dict(
        verdict=verdict,
        stat_verdict=stat_status,
        stat_reason=stat["reason"],
        pair_count=len(pairs),
        attempts=attempts if attempts is not None else len(pairs),
        max_attempts=max_attempts,
        noise_percent=noise_pct,
        threshold_percent=stat["threshold_pct"],
        median_B=median(b_vals) if b_vals else 0.0,
        median_C=median(c_vals) if c_vals else 0.0,
        median_ms=median(ms_vals) if ms_vals else 0.0,
        median_percent=median(pct_vals) if pct_vals else 0.0,
        ci_ms=stat["ci_ms"],
        ci_percent=ci_pct,
        range_ms=[min(ms_vals), max(ms_vals)] if ms_vals else [0.0, 0.0],
        range_percent=[min(pct_vals), max(pct_vals)] if pct_vals else [0.0, 0.0],
        margin_to_10_pct=(ci_pct[0] - min_pct) if ci_pct is not None else None,
        order_check=order_check,
        budgets=budgets,
        gate_failures=gate_failures,
    )


def evaluate_control(pairs, baseline_noise_pct, *, gpu_bound=False):
    if not pairs:
        return dict(ok=False, reasons=["no valid control pairs"], pair_count=0)
    b_vals = [p["B"] for p in pairs]
    c_vals = [p["C"] for p in pairs]
    ms_vals = [p["ms"] for p in pairs]
    pct_vals = [p["percent"] for p in pairs]
    med_pct = median(pct_vals)
    med_ms = median(ms_vals)
    ci_pct = interval(pct_vals) if len(pairs) in (10, 20) else None
    ci_ms = interval(ms_vals) if len(pairs) in (10, 20) else None

    # Positive percent = candidate faster; negative percent = candidate regressed.
    regression_pct = -med_pct
    no_regression_beyond_noise = regression_pct <= baseline_noise_pct
    if ci_pct is not None and ci_pct[1] < -baseline_noise_pct:
        no_regression_beyond_noise = False

    unexpected_sync = sum(int(p.get("unexpected_sync_fallbacks", 0)) for p in pairs)
    reasons = []
    if not no_regression_beyond_noise:
        reasons.append(
            f"control regressed {regression_pct:.2f}% beyond baseline noise {baseline_noise_pct:.2f}%"
        )
    if unexpected_sync > 0:
        reasons.append(f"unexpected sync asset fallbacks: {unexpected_sync}")

    res = dict(
        ok=not reasons,
        reasons=reasons,
        gpu_bound=gpu_bound,
        pair_count=len(pairs),
        baseline_noise_percent=baseline_noise_pct,
        median_B=median(b_vals),
        median_C=median(c_vals),
        median_ms=med_ms,
        median_percent=med_pct,
        regression_percent=regression_pct,
        within_baseline_variation=no_regression_beyond_noise,
        abs_median_within_noise=(abs(med_pct) <= baseline_noise_pct),
        range_ms=[min(ms_vals), max(ms_vals)],
        range_percent=[min(pct_vals), max(pct_vals)],
        ci_ms=ci_ms,
        ci_percent=ci_pct,
        unexpected_sync_fallbacks=unexpected_sync,
    )
    if gpu_bound:
        b_gpu = [p["B_detail"]["gpu"]["median"] for p in pairs if p.get("B_detail")]
        c_gpu = [p["C_detail"]["gpu"]["median"] for p in pairs if p.get("C_detail")]
        res["median_B_gpu_ms"] = median(b_gpu) if b_gpu else 0.0
        res["median_C_gpu_ms"] = median(c_gpu) if c_gpu else 0.0
    return res


def stage_runtime(exe_path, dst_dir):
    exe_path = Path(exe_path).resolve()
    if not exe_path.is_file():
        raise FileNotFoundError(f"missing executable: {exe_path}")
    dst_dir = Path(dst_dir)
    if dst_dir.exists():
        shutil.rmtree(dst_dir)
    dst_dir.mkdir(parents=True)
    files = [exe_path, *sorted(exe_path.parent.glob("*.dll"))]
    for src in files:
        shutil.copy2(src, dst_dir / src.name)
    hashes = {src.name: ref.sha(dst_dir / src.name) for src in files}
    return dst_dir / exe_path.name, hashes


def verify_hashes(folder, expected_hashes, kind):
    folder = Path(folder)
    for name, digest in expected_hashes.items():
        if ref.sha(folder / name) != digest:
            raise InvalidRunError(f"{kind} file changed during run: {name}")


def write_ai_lane_recipe(out, recipe_src=None):
    """Create a fresh recipe for the AI-lane-ON reference scenario inside out."""
    out = Path(out)
    recipe_src = Path(recipe_src) if recipe_src is not None else (Path(__file__).resolve().parent / PRIMARY_SCENARIO)
    if not recipe_src.is_file():
        raise FileNotFoundError(f"missing recipe scenario: {recipe_src}")
    stripped_keys = {"save", "orders", "fingerprint", "fingerprint_every", "start_tick", "workers", "final_crc", "version"}
    out_lines = []
    saw_name = False
    for line in recipe_src.read_text(encoding="utf-8").splitlines():
        head = line.split(None, 1)[0] if line.strip() else ""
        if head == "name":
            out_lines.append("name space_cpu_ai_lane")
            saw_name = True
        elif head in stripped_keys:
            continue
        else:
            out_lines.append(line)
    if not saw_name:
        out_lines.insert(1, "name space_cpu_ai_lane")
    dst = out / "space_cpu_ai_lane.abench"
    for suffix in (".alsv", ".acmd", ".crc"):
        stale = dst.with_suffix(suffix)
        if stale.exists():
            stale.unlink()
    dst.write_text("\n".join(out_lines).rstrip() + "\n", encoding="utf-8", newline="\n")
    return dst


def run_case(out, game, scene, label, binary, *, owner, policy, make=False, save_path=None,
             validate=False, workers=None, ai_lane=False, profile=False, gpu=False, event_log=False,
             hold_tick=0, hold_ms=0, probe_local_click_tick=0,
             present_delay_ms=0, hold_present_tick=0, hold_present_ms=0,
             cache=None, full_ref_crc=None, ref_acmd=None, ref_event_log=None,
             min_warmed_frames=100, check_cpu_bound=False, check_gpu_bound=False):
    report_path = out / f"{label}.json"
    crc_path = out / f"{label}.crc"
    log_path = out / f"{label}.log"
    err_path = out / f"{label}.stderr"
    event_log_path = out / f"{label}.events.csv" if event_log else None
    profile_path = out / f"{label}.profile" if profile else None

    cadence = 1 if validate else 64
    cmd = [
        str(binary), "--hidden", "--game", str(game), "--cache-dir", str(cache or (out / "cache")),
        "--benchmark", "realtime",
        "--bench-make" if make else "--bench-scenario", str(scene),
        "--bench-sim-owner", owner,
        "--bench-frame-policy", policy,
        "--bench-settle", "60",
        "--crc-every", str(cadence),
        "--bench-report", str(report_path),
        "--bench-crc-out", str(crc_path),
    ]
    if save_path is not None:
        cmd += ["--bench-save", str(save_path)]
    if event_log_path is not None:
        cmd += ["--bench-event-log", str(event_log_path)]
    if workers is not None:
        cmd += ["--workers", str(workers)]
    if ai_lane:
        cmd += ["--ai-lane"]
    if hold_tick > 0:
        cmd += ["--bench-hold-tick", str(hold_tick), "--bench-hold-ms", str(hold_ms)]
    if probe_local_click_tick > 0:
        cmd += ["--bench-probe-local-click", str(probe_local_click_tick)]
    if present_delay_ms > 0:
        cmd += ["--bench-present-delay-ms", str(present_delay_ms)]
    if hold_present_tick > 0:
        cmd += ["--bench-hold-present-tick", str(hold_present_tick), "--bench-hold-present-ms", str(hold_present_ms)]
    if profile:
        cmd += ["--profile", "--profile-out", str(profile_path)]
    if gpu:
        cmd += ["--bench-preset", "bm-ultra", "--width", "7680", "--height", "2100"]

    print(
        f"  run: {label} (owner={owner}, policy={policy}, workers={workers}, ai_lane={int(ai_lane)}, "
        f"val={int(validate)}, prof={int(profile)}, gpu={int(gpu)})",
        flush=True,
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
                timeout=600,
                env=dict(os.environ, ALAMO_VK_VALIDATION=str(int(validate))),
            )
    except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as exc:
        raise InvalidRunError(f"{label}: process failed: {exc}") from exc

    if not report_path.is_file():
        raise InvalidRunError(f"{label}: missing report JSON")
    text = (
        log_path.read_text(encoding="utf-8", errors="replace")
        + "\n"
        + err_path.read_text(encoding="utf-8", errors="replace")
    )
    val_str = "on" if validate else "off"
    lane_str = "on" if ai_lane else "off"
    m_live = re.search(
        rf"live_space:.*lane {lane_str}\b[^,]*,\s*workers (\d+), background (\d+), crc every {cadence}, profile {int(profile)}",
        text,
    )
    if not m_live:
        raise InvalidRunError(f"{label}: missing or mismatched live_space settings line (lane={lane_str}, crc={cadence}, profile={int(profile)})")
    reported_workers = (int(m_live[1]), int(m_live[2]))
    if not validate and reported_workers[0] == 0:
        raise InvalidRunError(f"{label}: timed run used 0 workers")
    if workers is not None and reported_workers[0] != workers:
        raise InvalidRunError(f"{label}: worker count mismatch (expected {workers}, got {reported_workers[0]})")

    report = read_json(report_path)
    expected_res = ("bm-ultra", 7680, 2100) if gpu else ("bm-low", 1280, 720)
    if (
        f", validation {val_str}" not in text
        or f"validation: {val_str}, 0 errors, 0 warnings" not in text
        or "EaW install not found" in text
        or report.get("result") != "ok"
        or report.get("mode") != "realtime"
        or report.get("screen") != "battle"
        or report.get("presentation_check") != "match"
        or (not make and report.get("fingerprint") != "match")
        or report.get("excluded_frames", 0) != 0
        or report.get("frame_cap", 0) != 0
        or report.get("present_mode") != "immediate"
        or bool(report.get("taa")) != bool(gpu)
        or report.get("ticks") != report.get("target_ticks")
        or report.get("warmup_frames", 0) < 60
        or (report.get("preset"), report.get("width"), report.get("height")) != expected_res
    ):
        raise InvalidRunError(f"{label}: failed validation, settings, resolution, or fingerprint check")

    acmd_path = Path(str(report_path) + ".acmd")
    if not acmd_path.is_file():
        raise InvalidRunError(f"{label}: missing .acmd file")
    if ref_acmd is not None and acmd_path.read_bytes() != ref_acmd:
        raise InvalidRunError(f"{label}: admitted commands (.acmd) differ from reference")

    if not crc_path.is_file():
        raise InvalidRunError(f"{label}: missing .crc file")
    if full_ref_crc is not None:
        try:
            ref.check_crc(full_ref_crc, ref.crc_rows(crc_path), cadence)
        except ValueError as exc:
            raise InvalidRunError(f"{label}: {exc}") from exc

    event_check = None
    if event_log_path is not None:
        if ref_event_log is not None:
            event_check = verify_event_log(ref_event_log, event_log_path, label=label)
        else:
            parsed_events = parse_event_log(event_log_path)
            event_check = dict(match=True, ref_rows=len(parsed_events), cand_rows=len(parsed_events),
                               ticks_compared=len(parsed_events), mismatch_count=0, first_mismatch=None)

    loads, unexpected_sync = parse_stream_loads(text, workers)

    frames = summarize_frames(Path(str(report_path) + ".frames.csv"), report, min_warmed_frames=min_warmed_frames)
    if check_cpu_bound and frames["cpu"]["median"] <= frames["gpu"]["median"]:
        raise InvalidRunError(
            f"{label}: primary scene is GPU-bound (cpu_med={frames['cpu']['median']:.3f} <= gpu_med={frames['gpu']['median']:.3f})"
        )
    if check_gpu_bound and frames["gpu"]["median"] <= frames["cpu"]["median"]:
        raise InvalidRunError(
            f"{label}: GPU control is CPU-bound (gpu_med={frames['gpu']['median']:.3f} <= cpu_med={frames['cpu']['median']:.3f})"
        )

    m_jobs = re.search(r"jobs:\s*(.+)", text)
    m_policy = re.search(r"frame_policy:\s*(.+)", text)
    res = dict(
        label=label,
        owner=owner,
        policy=policy,
        workers=workers,
        workers_reported=list(reported_workers),
        ai_lane=ai_lane,
        gpu=gpu,
        device=report["device"],
        worker_line=m_jobs[1].strip() if m_jobs else "",
        frame_policy_line=m_policy[1].strip() if m_policy else "",
        stream_loads=loads,
        unexpected_sync_fallbacks=unexpected_sync,
        report=report,
        frames=frames,
        acmd_path=str(acmd_path),
        crc_path=str(crc_path),
    )
    if event_log_path is not None:
        res["event_log_path"] = str(event_log_path)
        res["event_check"] = event_check
    if owner == "dedicated":
        res["owner_ticks"] = summarize_owner_ticks(Path(str(report_path) + ".owner_ticks.csv"))
    if hold_tick > 0:
        res["held_tick"] = parse_held_tick(text, hold_tick, hold_ms)
    if probe_local_click_tick > 0:
        res["local_click_probe"] = parse_local_click_probe(text, probe_local_click_tick)
    if profile:
        prof_text = profile_path.read_text(encoding="utf-8", errors="replace") if profile_path.is_file() else ""
        job_slot_busy = parse_job_slot_busy(prof_text) or parse_job_slot_busy(text)
        res["profile"] = dict(
            profile_file=str(profile_path),
            parsed=parse_profile_text(prof_text),
            ticks=summarize_ticks_csv(Path(str(report_path) + ".ticks.csv"), report["start_tick"]),
            job_slot_busy=job_slot_busy,
            note=(
                "Per-stage timings and percentiles are reported individually; "
                "do not sum overlapping stages or their percentiles."
            ),
        )
    return res


def run_correctness_phase(out, game, scene, candidate_binary, cache, full_ref_crc, ref_acmd):
    print("=== Phase 1: Correctness Matrix (Vulkan validation ON, --crc-every 1) ===", flush=True)
    checks = {}
    failures = []

    def record(name, fn, *, excluded_from_performance=False):
        try:
            r = fn()
            entry = dict(
                ok=True,
                excluded_from_performance=excluded_from_performance,
                owner=r["owner"],
                policy=r["policy"],
                workers=r["workers"],
                workers_reported=r["workers_reported"],
                ai_lane=r["ai_lane"],
                ticks=r["report"]["ticks"],
                final_crc=r["report"]["final_crc"],
                cpu_p99=r["frames"]["cpu"]["p99"],
                unexpected_sync_fallbacks=r["unexpected_sync_fallbacks"],
            )
            if "event_check" in r:
                entry["event_check"] = r["event_check"]
            if "held_tick" in r:
                entry["held_tick"] = r["held_tick"]
            if "local_click_probe" in r:
                entry["local_click_probe"] = r["local_click_probe"]
            if "owner_ticks" in r:
                ot = r["owner_ticks"]
                entry["owner_summary"] = dict(
                    sustained_tps=ot["sustained_tps"],
                    logic_p99_ms=ot["logic_ms"]["p99"],
                    logic_worst_ms=ot["logic_ms"]["worst"],
                    total_p99_ms=ot["total_ms"]["p99"],
                    deadline_misses=ot["deadline_misses"],
                    memory_bounded=ot["memory"]["bounded"],
                    queue_depth_worst=ot["queue_depth"]["worst"] if ot.get("queue_depth") else None,
                )
            checks[name] = entry
            return r
        except InvalidRunError as exc:
            checks[name] = dict(ok=False, excluded_from_performance=excluded_from_performance, error=str(exc))
            failures.append(f"{name}: {exc}")
            print(f"    [FAIL] {name}: {exc}", flush=True)
            return None

    # 1a. Inline 0-worker reference (AI lane OFF)
    inline_w0 = record(
        "inline_w0",
        lambda: run_case(
            out, game, scene, "corr-inline-w0", candidate_binary,
            owner="inline", policy="serial", validate=True, workers=0, ai_lane=False,
            event_log=True, cache=cache, full_ref_crc=full_ref_crc, ref_acmd=ref_acmd,
        ),
        excluded_from_performance=True,
    )
    inline_w0_crc = ref.crc_rows(out / "corr-inline-w0.crc") if inline_w0 else full_ref_crc
    inline_w0_events = out / "corr-inline-w0.events.csv" if inline_w0 else None

    # 1b. Dedicated serial across workers 0, 1, 4, 16, max
    for w in (0, 1, 4, 16, None):
        lbl = f"corr-dedicated-w{'max' if w is None else w}"
        record(
            lbl,
            lambda w=w, lbl=lbl: run_case(
                out, game, scene, lbl, candidate_binary,
                owner="dedicated", policy="serial", validate=True, workers=w, ai_lane=False,
                event_log=True, cache=cache, full_ref_crc=inline_w0_crc, ref_acmd=ref_acmd,
                ref_event_log=inline_w0_events,
            ),
            excluded_from_performance=(w == 0),
        )

    # 1c. AI lane ON: build a separate AI-lane-ON reference scenario, then verify inline-w0 vs dedicated (0, 1, 4, 16, max)
    ai_lane_scene = write_ai_lane_recipe(out)
    ai_make = record(
        "corr-ai-lane-make",
        lambda: run_case(
            out, game, ai_lane_scene, "corr-ai-lane-make", candidate_binary,
            owner="inline", policy="serial", make=True, save_path=out / "space_cpu.alsv",
            validate=True, workers=0, ai_lane=True, cache=cache,
        ),
        excluded_from_performance=True,
    )
    if ai_make is not None:
        ai_make_crc = ref.crc_rows(Path(ai_make["crc_path"]))
        ai_make_acmd = ai_lane_scene.with_suffix(".acmd").read_bytes()
        ai_inline = record(
            "corr-ai-lane-inline-w0",
            lambda: run_case(
                out, game, ai_lane_scene, "corr-ai-lane-inline-w0", candidate_binary,
                owner="inline", policy="serial", validate=True, workers=0, ai_lane=True,
                event_log=True, cache=cache, full_ref_crc=ai_make_crc, ref_acmd=ai_make_acmd,
            ),
            excluded_from_performance=True,
        )
    else:
        ai_inline = None
        checks["corr-ai-lane-inline-w0"] = dict(ok=False, excluded_from_performance=True,
                                                error="skipped: corr-ai-lane-make failed")
        failures.append("corr-ai-lane-inline-w0: skipped because corr-ai-lane-make failed")

    if ai_inline is not None:
        ai_ref_crc = ref.crc_rows(Path(ai_inline["crc_path"]))
        ai_ref_acmd = Path(ai_inline["acmd_path"]).read_bytes()
        ai_ref_events = Path(ai_inline["event_log_path"])
        for w in (0, 1, 4, 16, None):
            lbl = f"corr-ai-lane-dedicated-w{'max' if w is None else w}"
            record(
                lbl,
                lambda w=w, lbl=lbl: run_case(
                    out, game, ai_lane_scene, lbl, candidate_binary,
                    owner="dedicated", policy="serial", validate=True, workers=w, ai_lane=True,
                    event_log=True, cache=cache, full_ref_crc=ai_ref_crc, ref_acmd=ai_ref_acmd,
                    ref_event_log=ai_ref_events,
                ),
                excluded_from_performance=(w == 0),
            )
    else:
        for w in (0, 1, 4, 16, None):
            lbl = f"corr-ai-lane-dedicated-w{'max' if w is None else w}"
            checks[lbl] = dict(ok=False, excluded_from_performance=(w == 0),
                               error="skipped: AI-lane inline reference failed")
            failures.append(f"{lbl}: skipped because AI-lane inline reference failed")

    # 1d. Held-tick + local-click probe (byte-identical .acmd and .crc; camera movement + 0-frame response)
    record(
        "corr-held-tick-local-click",
        lambda: run_case(
            out, game, scene, "corr-held-tick-local-click", candidate_binary,
            owner="dedicated", policy="serial", validate=True, workers=None, ai_lane=False,
            hold_tick=HOLD_TICK, hold_ms=HOLD_MS, probe_local_click_tick=LOCAL_CLICK_TICK,
            cache=cache, full_ref_crc=inline_w0_crc, ref_acmd=ref_acmd,
        ),
    )

    # 1e. Slower presentation (--bench-present-delay-ms 20)
    def run_delayed():
        r = run_case(
            out, game, scene, "corr-present-delay", candidate_binary,
            owner="dedicated", policy="serial", validate=True, workers=None, ai_lane=False,
            present_delay_ms=PRESENT_DELAY_MS, event_log=True, cache=cache,
            full_ref_crc=inline_w0_crc, ref_acmd=ref_acmd, ref_event_log=inline_w0_events,
            min_warmed_frames=10,
        )
        ot = r["owner_ticks"]
        if not ot["memory"]["bounded"]:
            raise InvalidRunError(f"corr-present-delay: unbounded retention ({ot['memory']['reasons']})")
        if ot.get("queue_depth") and ot["queue_depth"]["worst"] > MAX_QUEUE_DEPTH:
            raise InvalidRunError(f"corr-present-delay: queue_depth {ot['queue_depth']['worst']} > {MAX_QUEUE_DEPTH}")
        return r

    record("corr-present-delay", run_delayed)

    # 1f. Stalled presentation (--bench-hold-present-tick 100 --bench-hold-present-ms 250)
    def run_stalled():
        r = run_case(
            out, game, scene, "corr-present-stall", candidate_binary,
            owner="dedicated", policy="serial", validate=True, workers=None, ai_lane=False,
            hold_present_tick=HOLD_PRESENT_TICK, hold_present_ms=HOLD_PRESENT_MS,
            event_log=True, cache=cache, full_ref_crc=inline_w0_crc, ref_acmd=ref_acmd,
            ref_event_log=inline_w0_events, min_warmed_frames=10,
        )
        ot = r["owner_ticks"]
        if not ot["memory"]["bounded"]:
            raise InvalidRunError(f"corr-present-stall: unbounded retention ({ot['memory']['reasons']})")
        if ot.get("queue_depth") and ot["queue_depth"]["worst"] > MAX_QUEUE_DEPTH:
            raise InvalidRunError(f"corr-present-stall: queue_depth {ot['queue_depth']['worst']} > {MAX_QUEUE_DEPTH}")
        return r

    record("corr-present-stall", run_stalled)

    return dict(ok=not failures, failures=failures, checks=checks)


def run_profile_phase(out, game, scene, baseline_binary, candidate_binary, cache, full_ref_crc, ref_acmd):
    print("=== Phase 2: Separate Profiling Runs (--profile, validation OFF, --crc-every 64) ===", flush=True)
    inline_prof = run_case(
        out, game, scene, "prof-inline-production", baseline_binary,
        owner="inline", policy="shared", validate=False, profile=True, cache=cache,
        full_ref_crc=full_ref_crc, ref_acmd=ref_acmd,
    )
    dedicated_prof = run_case(
        out, game, scene, "prof-dedicated-serial", candidate_binary,
        owner="dedicated", policy="serial", validate=False, profile=True, cache=cache,
        full_ref_crc=full_ref_crc, ref_acmd=ref_acmd,
    )

    def summarize_profile_run(r):
        out_run = dict(
            label=r["label"],
            owner=r["owner"],
            policy=r["policy"],
            workers_reported=r["workers_reported"],
            frame_policy_line=r["frame_policy_line"],
            worker_line=r["worker_line"],
            stream_loads=r["stream_loads"],
            unexpected_sync_fallbacks=r["unexpected_sync_fallbacks"],
            frames=r["frames"],
            profile=r["profile"],
        )
        if "owner_ticks" in r:
            out_run["owner_ticks"] = r["owner_ticks"]
        return out_run

    return dict(
        note=(
            "Profiling runs are strictly separate from timed runs. "
            "Per-stage timings and percentiles are reported individually and must never be summed."
        ),
        inline_production=summarize_profile_run(inline_prof),
        dedicated_serial=summarize_profile_run(dedicated_prof),
    )


def run_calibration_loop(out, prefix, game, scene, binary, cache, full_ref_crc, ref_acmd,
                         *, gpu=False, target_pairs=CALIBRATION_PAIRS, max_attempts=CALIBRATION_MAX_ATTEMPTS,
                         hash_verifier=None):
    cal_a, cal_b, invalid_attempts = [], [], []
    expected_device = None
    expected_workers = None
    attempt = 0
    while len(cal_a) < target_pairs and attempt < max_attempts:
        attempt += 1
        order = ref.ORDER[(len(cal_a)) % len(ref.ORDER)]
        sides = {}
        try:
            if hash_verifier is not None:
                hash_verifier()
            for s in order:
                lbl = f"{prefix}-a{attempt:02d}-{s}"
                r = run_case(
                    out, game, scene, lbl, binary,
                    owner="inline", policy="shared", validate=False, gpu=gpu, cache=cache,
                    full_ref_crc=full_ref_crc, ref_acmd=ref_acmd,
                    check_cpu_bound=(not gpu and scene.name == PRIMARY_SCENARIO),
                    check_gpu_bound=gpu,
                )
                if expected_device is None:
                    expected_device = r["device"]
                    expected_workers = r["workers_reported"]
                elif r["device"] != expected_device or r["workers_reported"] != expected_workers:
                    raise InvalidRunError(
                        f"{lbl}: device/worker drift ({r['device']}/{r['workers_reported']} vs {expected_device}/{expected_workers})"
                    )
                sides[s] = r
        except InvalidRunError as exc:
            invalid_attempts.append(dict(attempt=attempt, order=order, error=str(exc)))
            print(f"    [{prefix}] attempt {attempt:02d} INVALID: {exc}", flush=True)
            continue
        cal_a.append(sides["A"]["frames"]["cpu"]["p99"])
        cal_b.append(sides["B"]["frames"]["cpu"]["p99"])
        print(
            f"    [{prefix}] valid pair {len(cal_a)}/{target_pairs} ({order}): "
            f"A={cal_a[-1]:.4f} ms  B={cal_b[-1]:.4f} ms",
            flush=True,
        )
    if len(cal_a) < target_pairs:
        raise InvalidRunError(
            f"{prefix}: only {len(cal_a)}/{target_pairs} valid calibration pairs in {attempt} attempts"
        )
    result = ref.paired(cal_a, cal_b)
    result["attempts"] = attempt
    result["invalid_attempts"] = invalid_attempts
    result["device"] = expected_device
    result["workers_reported"] = expected_workers
    return result


def run_calibrate_phase(out, game, scene, baseline_binary, cache, full_ref_crc, ref_acmd, *, hash_verifier=None):
    print("=== Phase 3: Full-Presentation Noise Calibration (5 alternating pairs, validation OFF) ===", flush=True)
    calibration = run_calibration_loop(
        out, "cal", game, scene, baseline_binary, cache, full_ref_crc, ref_acmd,
        gpu=False, hash_verifier=hash_verifier,
    )
    print(
        f"    full-presentation noise = {calibration['noise_percent']:.4f}% "
        f"(median A={calibration['median_A']:.4f} ms, B={calibration['median_B']:.4f} ms)",
        flush=True,
    )
    return calibration


def run_paired_comparison(out, name, game, scene, base_binary, cand_binary, cache, full_ref_crc, ref_acmd, noise_pct,
                          *, base_cfg, cand_cfg, initial_pairs=FIRST_DECISION_PAIRS,
                          max_pairs=SECOND_DECISION_PAIRS, max_attempts=MAX_PAIR_ATTEMPTS,
                          hash_verifier=None):
    valid_pairs = []
    invalid_attempts = []
    target = initial_pairs
    attempt = 0
    first_decision_snapshot = None
    expected_device = None
    expected_workers = {"B": None, "C": None}

    while len(valid_pairs) < target and attempt < max_attempts:
        attempt += 1
        pair_num = len(valid_pairs) + 1
        order = "BC" if pair_num % 2 == 1 else "CB"
        runs = {}
        try:
            if hash_verifier is not None:
                hash_verifier()
            for side in order:
                cfg = base_cfg if side == "B" else cand_cfg
                binary = base_binary if side == "B" else cand_binary
                lbl = f"{name}-a{attempt:02d}-{side}"
                r = run_case(
                    out, game, scene, lbl, binary,
                    owner=cfg["owner"], policy=cfg["policy"], validate=False, cache=cache,
                    full_ref_crc=full_ref_crc, ref_acmd=ref_acmd,
                    check_cpu_bound=True,
                )
                if expected_device is None:
                    expected_device = r["device"]
                elif r["device"] != expected_device:
                    raise InvalidRunError(f"{lbl}: device changed ({r['device']} vs {expected_device})")
                if expected_workers[side] is None:
                    expected_workers[side] = r["workers_reported"]
                elif r["workers_reported"] != expected_workers[side]:
                    raise InvalidRunError(
                        f"{lbl}: side {side} worker allocation changed ({r['workers_reported']} vs {expected_workers[side]})"
                    )
                runs[side] = r
        except InvalidRunError as exc:
            invalid_attempts.append(dict(attempt=attempt, pair_slot=pair_num, order=order, error=str(exc)))
            print(f"    [{name}] attempt {attempt:02d} INVALID ({order}): {exc}", flush=True)
            continue

        bv = runs["B"]["frames"]["cpu"]["p99"]
        cv = runs["C"]["frames"]["cpu"]["p99"]
        dms = bv - cv
        dpct = 100.0 * dms / bv
        pair_rec = dict(
            pair=len(valid_pairs) + 1,
            attempt=attempt,
            order=order,
            B=bv,
            C=cv,
            ms=dms,
            percent=dpct,
            unexpected_sync_fallbacks=(
                runs["B"]["unexpected_sync_fallbacks"] + runs["C"]["unexpected_sync_fallbacks"]
            ),
            B_detail=runs["B"]["frames"],
            C_detail=runs["C"]["frames"],
            C_owner=runs["C"].get("owner_ticks"),
        )
        valid_pairs.append(pair_rec)
        print(
            f"    [{name}] pair {pair_rec['pair']:02d} (attempt {attempt:02d}, {order}): "
            f"B={bv:.4f} ms  C={cv:.4f} ms  saved={dms:+.4f} ms ({dpct:+.2f}%)",
            flush=True,
        )

        if len(valid_pairs) == initial_pairs and target == initial_pairs:
            first_decision_snapshot = evaluate_decision_c(
                valid_pairs, noise_pct, attempts=attempt, max_attempts=max_attempts
            )
            if first_decision_snapshot["stat_verdict"] == "continue" and target < max_pairs and attempt < max_attempts:
                print(
                    f"    [{name}] CI straddles threshold at {initial_pairs} valid pairs -> extending to {max_pairs} "
                    f"(attempt cap {max_attempts})",
                    flush=True,
                )
                target = max_pairs
            else:
                break

    evaluation = evaluate_decision_c(valid_pairs, noise_pct, attempts=attempt, max_attempts=max_attempts)
    evaluation["name"] = name
    evaluation["base_config"] = base_cfg
    evaluation["candidate_config"] = cand_cfg
    evaluation["device"] = expected_device
    evaluation["workers_reported"] = expected_workers
    evaluation["first_decision_snapshot"] = first_decision_snapshot
    evaluation["invalid_attempts"] = invalid_attempts
    evaluation["pairs"] = valid_pairs
    return evaluation


def run_paired_phase(out, game, scene, baseline_binary, candidate_binary, cache, full_ref_crc, ref_acmd,
                     noise_pct, *, initial_pairs=FIRST_DECISION_PAIRS, max_attempts=MAX_PAIR_ATTEMPTS,
                     hash_verifier=None):
    print("=== Phase 4: Paired Comparisons (validation OFF, --crc-every 64, alternating BC/CB) ===", flush=True)
    vs_production = run_paired_comparison(
        out, "vs_production", game, scene, baseline_binary, candidate_binary, cache,
        full_ref_crc, ref_acmd, noise_pct,
        base_cfg=dict(owner="inline", policy="shared"),
        cand_cfg=dict(owner="dedicated", policy="serial"),
        initial_pairs=initial_pairs,
        max_attempts=max_attempts,
        hash_verifier=hash_verifier,
    )
    vs_serial_inline = run_paired_comparison(
        out, "vs_serial_inline", game, scene, candidate_binary, candidate_binary, cache,
        full_ref_crc, ref_acmd, noise_pct,
        base_cfg=dict(owner="inline", policy="serial"),
        cand_cfg=dict(owner="dedicated", policy="serial"),
        initial_pairs=initial_pairs,
        max_attempts=max_attempts,
        hash_verifier=hash_verifier,
    )
    return dict(vs_production=vs_production, vs_serial_inline=vs_serial_inline)


def run_control_arm(out, name, game, light_scene, baseline_binary, candidate_binary, cache,
                    light_crc, light_acmd, *, gpu_bound=False, control_pairs=CALIBRATION_PAIRS,
                    max_attempts=CONTROL_MAX_ATTEMPTS, hash_verifier=None):
    print(f"  -- Control [{name}] (gpu_bound={gpu_bound}): 5-pair baseline noise + {control_pairs} paired runs --", flush=True)
    cal = run_calibration_loop(
        out, f"ctrl-{name}-cal", game, light_scene, baseline_binary, cache, light_crc, light_acmd,
        gpu=gpu_bound, target_pairs=CALIBRATION_PAIRS, max_attempts=CALIBRATION_MAX_ATTEMPTS,
        hash_verifier=hash_verifier,
    )
    valid_pairs = []
    invalid_attempts = []
    attempt = 0
    expected_device = cal["device"]
    expected_workers = {"B": None, "C": None}
    while len(valid_pairs) < control_pairs and attempt < max_attempts:
        attempt += 1
        pair_num = len(valid_pairs) + 1
        order = "BC" if pair_num % 2 == 1 else "CB"
        runs = {}
        try:
            if hash_verifier is not None:
                hash_verifier()
            for side in order:
                owner = "inline" if side == "B" else "dedicated"
                policy = "shared" if side == "B" else "serial"
                binary = baseline_binary if side == "B" else candidate_binary
                lbl = f"ctrl-{name}-a{attempt:02d}-{side}"
                r = run_case(
                    out, game, light_scene, lbl, binary,
                    owner=owner, policy=policy, validate=False, gpu=gpu_bound, cache=cache,
                    full_ref_crc=light_crc, ref_acmd=light_acmd,
                    min_warmed_frames=50, check_gpu_bound=gpu_bound,
                )
                if expected_device is not None and r["device"] != expected_device:
                    raise InvalidRunError(f"{lbl}: device changed ({r['device']} vs {expected_device})")
                if expected_workers[side] is None:
                    expected_workers[side] = r["workers_reported"]
                elif r["workers_reported"] != expected_workers[side]:
                    raise InvalidRunError(
                        f"{lbl}: side {side} worker count changed ({r['workers_reported']} vs {expected_workers[side]})"
                    )
                runs[side] = r
        except InvalidRunError as exc:
            invalid_attempts.append(dict(attempt=attempt, pair_slot=pair_num, order=order, error=str(exc)))
            print(f"    [ctrl-{name}] attempt {attempt:02d} INVALID ({order}): {exc}", flush=True)
            continue
        bv = runs["B"]["frames"]["cpu"]["p99"]
        cv = runs["C"]["frames"]["cpu"]["p99"]
        dms = bv - cv
        dpct = 100.0 * dms / bv
        valid_pairs.append(dict(
            pair=len(valid_pairs) + 1,
            attempt=attempt,
            order=order,
            B=bv,
            C=cv,
            ms=dms,
            percent=dpct,
            unexpected_sync_fallbacks=(
                runs["B"]["unexpected_sync_fallbacks"] + runs["C"]["unexpected_sync_fallbacks"]
            ),
            B_detail=runs["B"]["frames"],
            C_detail=runs["C"]["frames"],
            C_owner=runs["C"].get("owner_ticks"),
        ))
        print(
            f"    [ctrl-{name}] pair {len(valid_pairs):02d} ({order}): "
            f"B={bv:.4f} ms  C={cv:.4f} ms  saved={dms:+.4f} ms ({dpct:+.2f}%)",
            flush=True,
        )
    ev = evaluate_control(valid_pairs, cal["noise_percent"], gpu_bound=gpu_bound)
    ev["calibration"] = cal
    ev["attempts"] = attempt
    ev["invalid_attempts"] = invalid_attempts
    ev["pairs"] = valid_pairs
    return ev


def run_controls_phase(out, game, light_scene, baseline_binary, candidate_binary, cache,
                       light_crc, light_acmd, *, control_pairs=CALIBRATION_PAIRS, hash_verifier=None):
    print("=== Phase 5: Light & GPU-Bound Controls (validation OFF, --crc-every 64) ===", flush=True)
    light = run_control_arm(
        out, "light", game, light_scene, baseline_binary, candidate_binary, cache,
        light_crc, light_acmd, gpu_bound=False, control_pairs=control_pairs, hash_verifier=hash_verifier,
    )
    gpu_bound = run_control_arm(
        out, "gpu_bound", game, light_scene, baseline_binary, candidate_binary, cache,
        light_crc, light_acmd, gpu_bound=True, control_pairs=control_pairs, hash_verifier=hash_verifier,
    )
    return dict(ok=(light["ok"] and gpu_bound["ok"]), light=light, gpu_bound=gpu_bound)


def summarize_overall_decision_c(summary):
    corr = summary.get("correctness")
    paired = summary.get("paired") or {}
    controls = summary.get("controls")
    vs_prod = paired.get("vs_production")

    corr_ok = corr["ok"] if isinstance(corr, dict) and "ok" in corr else None
    controls_ok = controls["ok"] if isinstance(controls, dict) and "ok" in controls else None
    primary_verdict = vs_prod["verdict"] if isinstance(vs_prod, dict) else None

    reasons = []
    if corr_ok is False:
        reasons.extend(f"correctness: {f}" for f in corr.get("failures", []))
    if isinstance(vs_prod, dict):
        if vs_prod["stat_verdict"] != "pass":
            reasons.append(f"vs_production stats: {vs_prod['stat_verdict']} ({vs_prod['stat_reason']})")
        reasons.extend(f"vs_production gate: {g}" for g in vs_prod.get("gate_failures", []))
    if controls_ok is False:
        for ctrl_name in ("light", "gpu_bound"):
            c = controls.get(ctrl_name) or {}
            if not c.get("ok", True):
                reasons.extend(f"control {ctrl_name}: {r}" for r in c.get("reasons", []))

    if corr_ok is False or controls_ok is False or primary_verdict == "miss":
        overall = "miss"
    elif primary_verdict == "pass" and corr_ok is not False and controls_ok is not False:
        overall = "pass" if (corr_ok is True and controls_ok is True) else "partial_pass"
    elif primary_verdict in ("inconclusive", "continue"):
        overall = primary_verdict
    elif corr_ok is True and primary_verdict is None:
        overall = "partial_correctness_ok"
    else:
        overall = "incomplete"

    return dict(
        verdict=overall,
        correctness_ok=corr_ok,
        primary_verdict=primary_verdict,
        secondary_verdict=(paired.get("vs_serial_inline") or {}).get("verdict"),
        controls_ok=controls_ok,
        reasons=reasons,
    )


def render_markdown_report(summary):
    lines = ["# Decision C Measurement Report (#1925 / Simulation 12)", ""]
    overall = summary.get("decision_c") or summarize_overall_decision_c(summary)
    lines.append(f"- **Overall Decision C verdict:** `{overall['verdict']}`")
    lines.append(f"- **Correctness matrix:** `{overall['correctness_ok']}`")
    lines.append(f"- **Primary (`vs_production`):** `{overall['primary_verdict']}`")
    lines.append(f"- **Secondary (`vs_serial_inline`):** `{overall['secondary_verdict']}`")
    lines.append(f"- **Controls (`light` + `gpu_bound`):** `{overall['controls_ok']}`")
    if overall.get("reasons"):
        lines.append("- **Findings / Misses:**")
        for r in overall["reasons"]:
            lines.append(f"  - {r}")
    lines.append("")

    proto = summary.get("protocol") or {}
    if proto:
        lines.append("## Protocol & Runtime")
        lines.append(f"- Reference: `{proto.get('reference', '')}`")
        lines.append(f"- Candidate exe: `{proto.get('candidate_exe', '')}`")
        lines.append(f"- Baseline exe: `{proto.get('baseline_exe', '')}`")
        lines.append(f"- Warm-up ticks: `{proto.get('warm_ticks', WARM_TICKS)}`")
        lines.append(f"- Attempt cap: `{proto.get('decision_rule', {}).get('max_pair_attempts', MAX_PAIR_ATTEMPTS)}`")
        lines.append("")

    corr = summary.get("correctness")
    if corr:
        lines.append("## 1. Correctness Matrix (Vulkan Validation ON, `--crc-every 1`)")
        lines.append("")
        lines.append("| Case | Pass | Owner | Workers | AI Lane | Final CRC | CPU p99 (ms) | Perf Scope | Notes |")
        lines.append("| --- | --- | --- | --- | --- | --- | ---: | --- | --- |")
        for name, c in corr.get("checks", {}).items():
            notes = []
            if not c.get("ok"):
                notes.append(c.get("error", "failed"))
            if c.get("held_tick"):
                ht = c["held_tick"]
                notes.append(f"held={ht['frames']}f/{ht['camera_moved']:.1f}u")
            if c.get("local_click_probe"):
                lp = c["local_click_probe"]
                notes.append(f"click_resp={lp['input_frame_response']} lat={lp['latency_frames']}")
            if c.get("event_check"):
                notes.append(f"events={c['event_check']['ticks_compared']}t")
            scope = "excluded (0-worker)" if c.get("excluded_from_performance") else "in-scope"
            cpu_p99 = f"{c['cpu_p99']:.3f}" if isinstance(c.get("cpu_p99"), (int, float)) else "-"
            lines.append(
                f"| `{name}` | {'PASS' if c.get('ok') else 'FAIL'} | {c.get('owner', '-')} | "
                f"{c.get('workers', 'max')} | {c.get('ai_lane', False)} | `{c.get('final_crc', '-')}` | "
                f"{cpu_p99} | {scope} | {'; '.join(notes) or '-'} |"
            )
        lines.append("")

    prof = summary.get("profile")
    if prof:
        lines.append("## 2. Separate Profiling Runs (`--profile`, Validation OFF)")
        lines.append("")
        lines.append(f"> {prof.get('note', '')}")
        lines.append("")
        for arm in ("inline_production", "dedicated_serial"):
            run = prof.get(arm)
            if not run:
                continue
            lines.append(f"### `{arm}` (`{run['owner']}` / `{run['policy']}`, workers={run['workers_reported']})")
            lines.append("")
            lines.append("| Stage (individual, non-additive) | Median (ms) | p99 (ms) | Worst (ms) |")
            lines.append("| --- | ---: | ---: | ---: |")
            fr = run["frames"]
            for sname, sdict in [
                ("cpu (wall - wait)", fr["cpu"]),
                ("gpu", fr["gpu"]),
                ("wait", fr["wait"]),
                ("prepare+draw_build+record", fr["prepare"]),
                *[(f"frame.{k}", v) for k, v in fr.get("stages", {}).items()],
            ]:
                lines.append(f"| `{sname}` | {sdict['median']:.3f} | {sdict['p99']:.3f} | {sdict['worst']:.3f} |")
            if run.get("owner_ticks"):
                ot = run["owner_ticks"]
                for sname in ("logic_ms", "capture_ms", "hud_copy_ms", "audio_copy_ms", "notice_copy_ms", "publish_ms", "total_ms", "lateness_ms"):
                    if ot.get(sname) is not None:
                        sdict = ot[sname]
                        lines.append(f"| `owner.{sname}` | {sdict['median']:.3f} | {sdict['p99']:.3f} | {sdict['worst']:.3f} |")
            prof_detail = run.get("profile") or {}
            tick_zones = (prof_detail.get("ticks") or {}).get("zones_ms") or {}
            if "jobs.for_wait" in tick_zones:
                fw = tick_zones["jobs.for_wait"]
                lines.append(f"| `tick.jobs.for_wait` | {fw['median']:.3f} | {fw['p99']:.3f} | {fw['worst']:.3f} |")
            lines.append("")
            busy = prof_detail.get("job_slot_busy")
            if busy:
                slot_str = ", ".join(f"{k}:{v:.0f}%" for k, v in busy.get("slots", {}).items())
                help_pct = busy.get("sim_thread_help_pct")
                help_str = f"{help_pct:.0f}%" if help_pct is not None else "N/A"
                lines.append(f"- **Help during waits (`job slot busy`):** sim thread (slot 0) = `{help_str}` | slots: `{slot_str}`")
            loads = run.get("stream_loads") or {}
            if loads:
                lines.append("")
                lines.append("| Stream Queue | Queued | Complete | Synchronous | Worker |")
                lines.append("| --- | ---: | ---: | ---: | ---: |")
                for kind, counts in sorted(loads.items()):
                    q, done, sync, on_w = counts
                    lines.append(f"| `{kind}` | {q} | {done} | {sync} | {on_w} |")
            lines.append("")

    cal = summary.get("calibration")
    if cal:
        lines.append("## 3. Full-Presentation Noise Calibration")
        lines.append("")
        lines.append(
            f"- Noise (`median(|A-B|/A)`): **{cal['noise_percent']:.4f}%** "
            f"(median A={cal['median_A']:.4f} ms, median B={cal['median_B']:.4f} ms, "
            f"attempts={cal.get('attempts', len(cal['A']))}, invalid={len(cal.get('invalid_attempts', []))})"
        )
        lines.append("")

    paired = summary.get("paired") or {}
    if paired:
        lines.append("## 4. Paired Comparisons (`space_cpu.abench`, Full Presentation)")
        lines.append("")
        for key in ("vs_production", "vs_serial_inline"):
            comp = paired.get(key)
            if not comp:
                continue
            ci_pct = comp.get("ci_percent")
            ci_ms = comp.get("ci_ms")
            ci_pct_str = f"[{ci_pct[0]:+.2f}%, {ci_pct[1]:+.2f}%]" if ci_pct else "N/A"
            ci_ms_str = f"[{ci_ms[0]:+.4f}, {ci_ms[1]:+.4f}] ms" if ci_ms else "N/A"
            lines.append(f"### `{key}` — Verdict: `{comp['verdict']}` (stat=`{comp['stat_verdict']}`)")
            lines.append("")
            lines.append(
                f"- Valid pairs: `{comp['pair_count']}` (attempts: `{comp['attempts']}/{comp['max_attempts']}`, "
                f"invalid: `{len(comp.get('invalid_attempts', []))}`)"
            )
            lines.append(
                f"- Median CPU p99: B=`{comp['median_B']:.4f} ms` -> C=`{comp['median_C']:.4f} ms` "
                f"| Saved: `{comp['median_ms']:+.4f} ms` (`{comp['median_percent']:+.2f}%`)"
            )
            lines.append(f"- 95% Rank CI: `{ci_pct_str}` / `{ci_ms_str}` (threshold >= `max(10.0%, {comp['noise_percent']:.4f}%)`)")
            oc = comp.get("order_check") or {}
            lines.append(
                f"- Order/Drift (`ok={oc.get('ok')}`): BC=`{oc.get('bc_median_pct', 0):+.2f}%`, "
                f"CB=`{oc.get('cb_median_pct', 0):+.2f}%`, baseline drift=`{oc.get('baseline_drift_pct', 0):.2f}%`"
            )
            bg = comp.get("budgets") or {}
            if "owner_logic_p99_ms" in bg:
                lines.append(
                    f"- Owner budgets (`ok={bg.get('ok')}`): logic p99=`{bg['owner_logic_p99_ms']:.3f} ms`, "
                    f"logic worst=`{bg['owner_logic_worst_ms']:.3f} ms`, total p99=`{bg['owner_total_p99_ms']:.3f} ms`, "
                    f"min TPS=`{bg['sustained_tps_min']:.2f}`, deadline misses=`{bg['deadline_misses_total']}`, "
                    f"snapshot age p99=`{bg['snapshot_age_p99_ms']:.3f} ms`, "
                    f"retained worst=`{bg['retained_worst_bytes']:.0f} B`"
                )
            if comp.get("gate_failures"):
                lines.append(f"- Gate failures: `{'; '.join(comp['gate_failures'])}`")
            lines.append("")
            lines.append("| Pair | Order | B p99 (ms) | C p99 (ms) | Saved (ms) | Saved (%) |")
            lines.append("| ---: | --- | ---: | ---: | ---: | ---: |")
            for p in comp.get("pairs", []):
                lines.append(
                    f"| {p['pair']} | {p['order']} | {p['B']:.4f} | {p['C']:.4f} | {p['ms']:+.4f} | {p['percent']:+.2f}% |"
                )
            lines.append("")

    controls = summary.get("controls")
    if controls:
        lines.append("## 5. Light & GPU-Bound Controls")
        lines.append("")
        lines.append("| Control | Pass | Baseline Noise (%) | Pairs | B p99 (ms) | C p99 (ms) | Saved (%) | Notes |")
        lines.append("| --- | --- | ---: | ---: | ---: | ---: | ---: | --- |")
        for cname in ("light", "gpu_bound"):
            c = controls.get(cname)
            if not c:
                continue
            note_parts = []
            if c.get("reasons"):
                note_parts.extend(c["reasons"])
            elif c.get("median_percent", 0.0) > c.get("baseline_noise_percent", 0.0):
                note_parts.append("improved; no regression")
            else:
                note_parts.append("no regression")
            if cname == "gpu_bound" or c.get("gpu_bound"):
                note_parts.append(
                    f"gpu median {c.get('median_B_gpu_ms', 0.0):.3f} -> {c.get('median_C_gpu_ms', 0.0):.3f} ms"
                )
            notes = "; ".join(note_parts)
            lines.append(
                f"| `{cname}` | {'PASS' if c.get('ok') else 'FAIL'} | {c.get('baseline_noise_percent', 0):.4f}% | "
                f"{c.get('pair_count', 0)} | {c.get('median_B', 0):.4f} | {c.get('median_C', 0):.4f} | "
                f"{c.get('median_percent', 0):+.2f}% | {notes} |"
            )
        lines.append("")

    return "\n".join(lines).rstrip() + "\n"


def save_outputs(out, summary):
    summary["decision_c"] = summarize_overall_decision_c(summary)
    ref.save_json(out / "summary.json", summary)
    (out / "report.md").write_text(render_markdown_report(summary), encoding="utf-8", newline="\n")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument(
        "--phase",
        default="all",
        choices=("all", "correctness", "profile", "calibrate", "paired", "controls"),
    )
    ap.add_argument("--reference", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--exe", type=Path, default=Path("build/bin/alamo_game.exe"))
    ap.add_argument("--baseline-exe", type=Path, default=None)
    ap.add_argument("--pairs", type=int, default=FIRST_DECISION_PAIRS, choices=(10, 20))
    ap.add_argument("--max-attempts", type=int, default=MAX_PAIR_ATTEMPTS)
    ap.add_argument("--control-pairs", type=int, default=CALIBRATION_PAIRS, choices=(5, 10))
    ap.add_argument("--noise-pct", type=float, default=None)
    ap.add_argument("--clean", action="store_true", help="Remove existing --out directory before running.")
    args = ap.parse_args(argv)

    reference = args.reference.resolve()
    out = args.out.resolve()
    if args.clean and out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)

    protocol_ref = read_json(reference / "protocol.json")
    game = Path(protocol_ref["game"])
    for rel, digest in read_json(reference / "data.json").items():
        if ref.sha(game.parent / rel) != digest:
            raise ValueError(f"changed data file {rel}")

    pins = read_json(reference / "pins.json")
    needed_files = [*pins, "space_cpu-make.crc"]
    if (reference / "space_light-make.crc").is_file():
        needed_files.append("space_light-make.crc")
    elif args.phase in ("all", "controls"):
        raise FileNotFoundError(f"missing {reference / 'space_light-make.crc'} required for controls")
    for name in needed_files:
        shutil.copyfile(reference / name, out / name)

    candidate_exe = args.exe.resolve()
    baseline_exe = args.baseline_exe.resolve() if args.baseline_exe is not None else candidate_exe
    candidate_binary, candidate_hashes = stage_runtime(candidate_exe, out / "runtime_candidate")
    baseline_binary, baseline_hashes = stage_runtime(baseline_exe, out / "runtime_baseline")

    plan = build_protocol(
        reference, candidate_exe, baseline_exe, candidate_hashes, baseline_hashes, pins,
        initial_pairs=args.pairs, max_attempts=args.max_attempts, control_pairs=args.control_pairs,
    )
    ref.save_json(out / "plan.json", plan)

    summary_path = out / "summary.json"
    summary = read_json(summary_path) if summary_path.is_file() and args.phase != "all" else {}
    summary["protocol"] = plan
    summary["reference"] = str(reference)
    summary["runtime"] = dict(candidate=candidate_hashes, baseline=baseline_hashes)

    cache = out / "cache"
    cpu_scene = out / PRIMARY_SCENARIO
    light_scene = out / LIGHT_SCENARIO
    cpu_crc = ref.crc_rows(out / "space_cpu-make.crc")
    cpu_acmd = (out / "space_cpu.acmd").read_bytes()

    def verify_all_hashes():
        verify_hashes(out, pins, "scenario")
        verify_hashes(out / "runtime_candidate", candidate_hashes, "candidate_runtime")
        verify_hashes(out / "runtime_baseline", baseline_hashes, "baseline_runtime")

    phases = (
        ("correctness", "profile", "calibrate", "paired", "controls")
        if args.phase == "all"
        else (args.phase,)
    )

    exit_code = 0
    for phase in phases:
        verify_all_hashes()
        if phase == "correctness":
            corr = run_correctness_phase(out, game, cpu_scene, candidate_binary, cache, cpu_crc, cpu_acmd)
            summary["correctness"] = corr
            save_outputs(out, summary)
            if not corr["ok"]:
                exit_code = 1
                if args.phase == "all":
                    print("Correctness matrix failed; stopping before timed phases.", flush=True)
                    break
        elif phase == "profile":
            summary["profile"] = run_profile_phase(
                out, game, cpu_scene, baseline_binary, candidate_binary, cache, cpu_crc, cpu_acmd
            )
            save_outputs(out, summary)
        elif phase == "calibrate":
            summary["calibration"] = run_calibrate_phase(
                out, game, cpu_scene, baseline_binary, cache, cpu_crc, cpu_acmd,
                hash_verifier=verify_all_hashes,
            )
            save_outputs(out, summary)
        elif phase == "paired":
            if args.noise_pct is not None:
                noise_pct = args.noise_pct
            elif "calibration" in summary:
                noise_pct = summary["calibration"]["noise_percent"]
            else:
                raise ValueError("--phase paired requires calibration in summary.json or --noise-pct")
            summary["paired"] = run_paired_phase(
                out, game, cpu_scene, baseline_binary, candidate_binary, cache, cpu_crc, cpu_acmd,
                noise_pct, initial_pairs=args.pairs, max_attempts=args.max_attempts,
                hash_verifier=verify_all_hashes,
            )
            save_outputs(out, summary)
        elif phase == "controls":
            light_crc = ref.crc_rows(out / "space_light-make.crc")
            light_acmd = (out / "space_light.acmd").read_bytes()
            summary["controls"] = run_controls_phase(
                out, game, light_scene, baseline_binary, candidate_binary, cache, light_crc, light_acmd,
                control_pairs=args.control_pairs, hash_verifier=verify_all_hashes,
            )
            save_outputs(out, summary)

    overall = summary.get("decision_c") or summarize_overall_decision_c(summary)
    print("\n=== DECISION C SUMMARY ===", flush=True)
    print(f"Overall verdict: {overall['verdict']}", flush=True)
    if "calibration" in summary:
        print(f"Calibration noise: {summary['calibration']['noise_percent']:.4f}%", flush=True)
    if "paired" in summary:
        for k in ("vs_production", "vs_serial_inline"):
            c = summary["paired"][k]
            ci_str = f"[{c['ci_percent'][0]:+.2f}%, {c['ci_percent'][1]:+.2f}%]" if c["ci_percent"] else "N/A"
            print(
                f"{k:18s}: verdict={c['verdict']} (stat={c['stat_verdict']}) "
                f"median={c['median_ms']:+.4f} ms ({c['median_percent']:+.2f}%) CI={ci_str} "
                f"(B={c['median_B']:.4f} -> C={c['median_C']:.4f} ms)",
                flush=True,
            )
    if "controls" in summary:
        for cname in ("light", "gpu_bound"):
            c = summary["controls"][cname]
            print(
                f"control {cname:10s}: ok={c['ok']} median={c['median_percent']:+.2f}% "
                f"(noise={c['baseline_noise_percent']:.4f}%)",
                flush=True,
            )
    return exit_code


if __name__ == "__main__":
    sys.exit(main())
