"""Unit tests for tools/benchmark/measure_overlap_c.py (Decision C / #1925)."""
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).parent))
import measure_overlap_c as mc


def make_owner_summary(
    *,
    logic_p99=10.0,
    logic_worst=18.0,
    capture_p99=1.2,
    hud_copy_p99=0.4,
    publish_p99=0.3,
    total_p99=12.5,
    total_worst=21.0,
    lateness_p99=0.5,
    lateness_worst=1.5,
    sustained_tps=30.0,
    deadline_misses=0,
    retained_worst=2 * 1024 * 1024,
    memory_bounded=True,
    queue_depth_worst=1.0,
):
    return dict(
        total_ticks=360,
        warmed_ticks=300,
        held_ticks=0,
        sustained_tps=sustained_tps,
        deadline_misses=deadline_misses,
        late_start_over_period=0,
        optional_columns=["audio_copy_ms", "notice_copy_ms", "queue_depth", "retained_bytes"],
        logic_ms=dict(count=300, mean=logic_p99 * 0.7, median=logic_p99 * 0.7, p99=logic_p99, worst=logic_worst),
        capture_ms=dict(count=300, mean=capture_p99 * 0.7, median=capture_p99 * 0.7, p99=capture_p99, worst=capture_p99 * 1.2),
        hud_copy_ms=dict(count=300, mean=hud_copy_p99 * 0.7, median=hud_copy_p99 * 0.7, p99=hud_copy_p99, worst=hud_copy_p99 * 1.2),
        audio_copy_ms=dict(count=300, mean=0.1, median=0.1, p99=0.2, worst=0.3),
        notice_copy_ms=dict(count=300, mean=0.05, median=0.05, p99=0.1, worst=0.2),
        publish_ms=dict(count=300, mean=publish_p99 * 0.7, median=publish_p99 * 0.7, p99=publish_p99, worst=publish_p99 * 1.2),
        total_ms=dict(count=300, mean=total_p99 * 0.7, median=total_p99 * 0.7, p99=total_p99, worst=total_worst),
        lateness_ms=dict(count=300, mean=0.1, median=0.1, p99=lateness_p99, worst=lateness_worst),
        copy_bytes=dict(count=300, mean=1024.0, median=1024.0, p99=2048.0, worst=4096.0),
        hud_alloc_bytes_total=300 * 1024,
        hud_retained_bytes=dict(count=300, mean=retained_worst, median=retained_worst, p99=retained_worst, worst=retained_worst),
        retained_bytes=dict(count=300, mean=retained_worst, median=retained_worst, p99=retained_worst, worst=retained_worst),
        queue_depth=dict(count=300, mean=1.0, median=1.0, p99=queue_depth_worst, worst=queue_depth_worst),
        memory=dict(bounded=memory_bounded, reasons=[] if memory_bounded else ["monotonic leak"]),
    )


def make_pair(idx, b_ms, c_ms, *, order=None, owner_overrides=None, age_p99=12.0, sync_fallbacks=0, gpu_med=5.0):
    order = order or ("BC" if idx % 2 == 1 else "CB")
    dms = b_ms - c_ms
    dpct = 100.0 * dms / b_ms
    owner = make_owner_summary(**(owner_overrides or {}))
    frame_detail = dict(
        cpu=dict(count=300, mean=c_ms * 0.8, median=c_ms * 0.8, p99=c_ms, worst=c_ms * 1.1),
        gpu=dict(count=300, mean=gpu_med, median=gpu_med, p99=gpu_med * 1.2, worst=gpu_med * 1.5),
        snapshot_age_ms=dict(count=300, mean=age_p99 * 0.5, median=age_p99 * 0.5, p99=age_p99, worst=age_p99 * 1.2),
    )
    b_detail = dict(
        cpu=dict(count=300, mean=b_ms * 0.8, median=b_ms * 0.8, p99=b_ms, worst=b_ms * 1.1),
        gpu=dict(count=300, mean=gpu_med, median=gpu_med, p99=gpu_med * 1.2, worst=gpu_med * 1.5),
        snapshot_age_ms=dict(count=300, mean=0.0, median=0.0, p99=0.0, worst=0.0),
    )
    return dict(
        pair=idx,
        attempt=idx,
        order=order,
        B=b_ms,
        C=c_ms,
        ms=dms,
        percent=dpct,
        unexpected_sync_fallbacks=sync_fallbacks,
        B_detail=b_detail,
        C_detail=frame_detail,
        C_owner=owner,
    )


class StatisticalIntervalTests(unittest.TestCase):
    def test_exact_rank_intervals_10_and_20(self):
        self.assertEqual(mc.interval(list(reversed(range(1, 11)))), [2, 9])
        self.assertEqual(mc.interval(list(reversed(range(1, 21)))), [5, 16])
        for bad_n in (0, 5, 9, 11, 19, 21):
            with self.assertRaises(ValueError):
                mc.interval(list(range(bad_n)))

    def test_stat_decision_c_pass_miss_continue_inconclusive_cap24(self):
        # Clear pass at 10 pairs
        res = mc.evaluate_stat_decision_c([15.0] * 10, [3.0] * 10, noise_pct=2.0, attempts=10)
        self.assertEqual(res["status"], "pass")
        self.assertEqual(res["ci_percent"], [15.0, 15.0])

        # Exact boundary: lo_pct == 10.0 and > noise -> pass; lo_pct == noise (noise == 10) -> NOT pass
        res_eq10 = mc.evaluate_stat_decision_c([10.0] * 10, [1.0] * 10, noise_pct=2.0, attempts=10)
        self.assertEqual(res_eq10["status"], "pass")
        res_eq_noise = mc.evaluate_stat_decision_c([10.0] * 10, [1.0] * 10, noise_pct=10.0, attempts=10)
        self.assertEqual(res_eq_noise["status"], "miss")

        # Miss at 10 pairs: hi_pct < 10.0
        res_miss = mc.evaluate_stat_decision_c([8.0] * 10, [1.5] * 10, noise_pct=2.0, attempts=10)
        self.assertEqual(res_miss["status"], "miss")

        # Miss at 10 pairs: ms CI fails (<= 0)
        res_ms_miss = mc.evaluate_stat_decision_c([15.0] * 10, [-0.5] * 10, noise_pct=2.0, attempts=10)
        self.assertEqual(res_ms_miss["status"], "miss")

        # Straddles 10% at 10 pairs -> continue when attempts < 24
        straddle_10 = [6.0, 7.0, 8.0, 9.0, 10.5, 11.0, 12.0, 13.0, 14.0, 15.0]
        res_cont = mc.evaluate_stat_decision_c(straddle_10, [2.0] * 10, noise_pct=2.0, attempts=10)
        self.assertEqual(res_cont["status"], "continue")
        self.assertEqual(res_cont["reason"], "ci_straddles_threshold")

        # Straddles ms 0.0 at 10 pairs -> continue
        straddle_ms = [-0.5, -0.2, 0.1, 0.2, 0.5, 0.8, 1.0, 1.2, 1.5, 2.0]
        res_cont_ms = mc.evaluate_stat_decision_c([15.0] * 10, straddle_ms, noise_pct=2.0, attempts=10)
        self.assertEqual(res_cont_ms["status"], "continue")

        # Straddles at 10 pairs when attempt cap 24 is already hit -> inconclusive
        res_cap_at_10 = mc.evaluate_stat_decision_c(straddle_10, [2.0] * 10, noise_pct=2.0, attempts=24, max_attempts=24)
        self.assertEqual(res_cap_at_10["status"], "inconclusive")

        # Straddles at 20 pairs -> inconclusive
        straddle_20 = [5.0] * 10 + [15.0] * 10
        res_inc_20 = mc.evaluate_stat_decision_c(straddle_20, [2.0] * 20, noise_pct=2.0, attempts=20)
        self.assertEqual(res_inc_20["status"], "inconclusive")

        # Pass at 20 pairs (rank [5, 16] clears threshold even with 4 low outliers)
        pass_20 = [5.0] * 4 + [12.0] * 16
        res_pass_20 = mc.evaluate_stat_decision_c(pass_20, [2.0] * 20, noise_pct=2.0, attempts=20)
        self.assertEqual(res_pass_20["status"], "pass")

        # Cap 24 reached before 10 valid pairs -> inconclusive
        res_cap_8 = mc.evaluate_stat_decision_c([15.0] * 8, [3.0] * 8, noise_pct=2.0, attempts=24, max_attempts=24)
        self.assertEqual(res_cap_8["status"], "inconclusive")
        self.assertEqual(res_cap_8["reason"], "attempt_cap_reached_before_first_decision")

        # Cap 24 reached between 10 and 20 valid pairs -> inconclusive
        res_cap_15 = mc.evaluate_stat_decision_c([15.0] * 15, [3.0] * 15, noise_pct=2.0, attempts=24, max_attempts=24)
        self.assertEqual(res_cap_15["status"], "inconclusive")
        self.assertEqual(res_cap_15["reason"], "attempt_cap_reached_before_second_decision")


class DecisionCBudgetGateTests(unittest.TestCase):
    def test_full_pass_when_stats_and_all_gates_pass(self):
        pairs = [make_pair(i, 20.0, 16.0) for i in range(1, 11)]  # +20% savings, +4 ms
        ev = mc.evaluate_decision_c(pairs, noise_pct=2.0, attempts=10)
        self.assertEqual(ev["stat_verdict"], "pass")
        self.assertEqual(ev["verdict"], "pass")
        self.assertEqual(ev["gate_failures"], [])

    def test_owner_logic_p99_over_budget_fails_decision_c(self):
        pairs = [make_pair(i, 20.0, 16.0, owner_overrides=dict(logic_p99=16.8)) for i in range(1, 11)]
        ev = mc.evaluate_decision_c(pairs, noise_pct=2.0, attempts=10)
        self.assertEqual(ev["stat_verdict"], "pass")
        self.assertEqual(ev["verdict"], "miss")
        self.assertFalse(ev["budgets"]["gates"]["owner_logic_p99_ok"])

    def test_owner_logic_worst_over_33_3_fails_decision_c(self):
        pairs = [make_pair(i, 20.0, 16.0) for i in range(1, 11)]
        pairs[4]["C_owner"]["logic_ms"]["worst"] = 34.0
        ev = mc.evaluate_decision_c(pairs, noise_pct=2.0, attempts=10)
        self.assertEqual(ev["verdict"], "miss")
        self.assertFalse(ev["budgets"]["gates"]["owner_logic_worst_ok"])

    def test_tick_through_publication_and_deadline_miss_fails(self):
        pairs_miss = [make_pair(i, 20.0, 16.0, owner_overrides=dict(deadline_misses=1)) for i in range(1, 11)]
        ev1 = mc.evaluate_decision_c(pairs_miss, noise_pct=2.0, attempts=10)
        self.assertEqual(ev1["verdict"], "miss")
        self.assertFalse(ev1["budgets"]["gates"]["tick_publish_period_ok"])

        pairs_slow = [make_pair(i, 20.0, 16.0, owner_overrides=dict(sustained_tps=25.0)) for i in range(1, 11)]
        ev2 = mc.evaluate_decision_c(pairs_slow, noise_pct=2.0, attempts=10)
        self.assertEqual(ev2["verdict"], "miss")
        self.assertFalse(ev2["budgets"]["gates"]["tick_publish_period_ok"])

    def test_unexpected_sync_fallback_fails_decision_c(self):
        pairs = [make_pair(i, 20.0, 16.0, sync_fallbacks=(1 if i == 3 else 0)) for i in range(1, 11)]
        ev = mc.evaluate_decision_c(pairs, noise_pct=2.0, attempts=10)
        self.assertEqual(ev["verdict"], "miss")
        self.assertFalse(ev["budgets"]["gates"]["zero_sync_fallbacks_ok"])

    def test_unbounded_memory_queue_or_snapshot_age_fails(self):
        p_mem = [make_pair(i, 20.0, 16.0, owner_overrides=dict(memory_bounded=False)) for i in range(1, 11)]
        self.assertEqual(mc.evaluate_decision_c(p_mem, noise_pct=2.0)["verdict"], "miss")

        p_q = [make_pair(i, 20.0, 16.0, owner_overrides=dict(queue_depth_worst=12.0)) for i in range(1, 11)]
        self.assertEqual(mc.evaluate_decision_c(p_q, noise_pct=2.0)["verdict"], "miss")

        p_age = [make_pair(i, 20.0, 16.0, age_p99=80.0) for i in range(1, 11)]
        self.assertEqual(mc.evaluate_decision_c(p_age, noise_pct=2.0)["verdict"], "miss")

    def test_order_bias_and_baseline_drift_fail(self):
        # Huge baseline drift between first half (20 ms) and second half (28 ms)
        pairs_drift = [make_pair(i, 20.0 if i <= 5 else 28.0, 16.0 if i <= 5 else 22.4) for i in range(1, 11)]
        ev_drift = mc.evaluate_decision_c(pairs_drift, noise_pct=2.0, attempts=10)
        self.assertFalse(ev_drift["order_check"]["ok"])
        self.assertEqual(ev_drift["verdict"], "miss")

        # Huge order bias: BC saves 40%, CB saves 12% (bias 28% > 10% and > 0.5 * 26%)
        pairs_order = [
            make_pair(i, 20.0, 12.0 if i % 2 == 1 else 17.6) for i in range(1, 11)
        ]
        ev_order = mc.evaluate_decision_c(pairs_order, noise_pct=2.0, attempts=10)
        self.assertFalse(ev_order["order_check"]["ok"])
        self.assertEqual(ev_order["verdict"], "miss")


class ParserAndEventLogTests(unittest.TestCase):
    def test_owner_ticks_base_and_extended_columns(self):
        with tempfile.TemporaryDirectory() as tmp:
            p_base = Path(tmp) / "base.owner_ticks.csv"
            base_hdr = ",".join(mc.REQUIRED_OWNER_COLUMNS)
            rows = []
            for t in range(1, 361):
                held = 1 if t == 80 else 0
                start_ns = t * 33_333_333
                pub_end_ns = start_ns + 10_000_000
                rows.append(
                    f"{t},{t},{start_ns},{start_ns+6000000},{start_ns+8000000},{pub_end_ns},"
                    f"6.0,2.0,0.5,1.5,10.0,0.2,4096,1024,65536,{held}"
                )
            p_base.write_text(base_hdr + "\n" + "\n".join(rows) + "\n", encoding="utf-8")
            s_base = mc.summarize_owner_ticks(p_base)
            self.assertEqual(s_base["warmed_ticks"], 299)  # ticks 61..360 excluding held tick 80
            self.assertEqual(s_base["held_ticks"], 1)
            self.assertEqual(s_base["deadline_misses"], 0)
            self.assertIsNone(s_base["audio_copy_ms"])
            self.assertIsNone(s_base["queue_depth"])
            self.assertTrue(s_base["memory"]["bounded"])
            self.assertAlmostEqual(s_base["sustained_tps"], 29.9, delta=0.2)

            p_ext = Path(tmp) / "ext.owner_ticks.csv"
            ext_hdr = base_hdr + "," + ",".join(mc.OPTIONAL_OWNER_COLUMNS)
            ext_rows = [
                row + f",0.15,0.05,{65536 + (i % 4) * 1024},2"
                for i, row in enumerate(rows)
            ]
            p_ext.write_text(ext_hdr + "\n" + "\n".join(ext_rows) + "\n", encoding="utf-8")
            s_ext = mc.summarize_owner_ticks(p_ext)
            self.assertEqual(s_ext["optional_columns"], sorted(mc.OPTIONAL_OWNER_COLUMNS))
            self.assertAlmostEqual(s_ext["audio_copy_ms"]["median"], 0.15)
            self.assertAlmostEqual(s_ext["notice_copy_ms"]["median"], 0.05)
            self.assertEqual(s_ext["queue_depth"]["worst"], 2.0)
            self.assertTrue(s_ext["memory"]["bounded"])

    def test_memory_leak_detection(self):
        flat = [1_000_000 + (i % 5) * 1024 for i in range(100)]
        self.assertTrue(mc.check_memory_bounded(flat)["bounded"])
        leak = [1_000_000 + i * 200_000 for i in range(100)]
        res = mc.check_memory_bounded(leak)
        self.assertFalse(res["bounded"])
        self.assertTrue(res["reasons"])

    def test_event_log_comparison(self):
        with tempfile.TemporaryDirectory() as tmp:
            hdr = ",".join(mc.REQUIRED_EVENT_COLUMNS)
            r1 = Path(tmp) / "ref.events.csv"
            r2 = Path(tmp) / "same.events.csv"
            r3 = Path(tmp) / "diff_view.events.csv"
            r4 = Path(tmp) / "diff_event.events.csv"
            r5 = Path(tmp) / "bad_order.events.csv"
            body = [
                "1,101,aaa1,hhh1,2,1,0,eee1",
                "2,102,aaa2,hhh2,0,3,1,eee2",
                "3,103,aaa3,hhh3,1,0,0,eee3",
            ]
            r1.write_text(hdr + "\n" + "\n".join(body) + "\n", encoding="utf-8")
            r2.write_text(hdr + "\n" + "\n".join(body) + "\n", encoding="utf-8")
            r3.write_text(hdr + "\n" + "\n".join([body[0], "2,102,XXXX,hhh2,0,3,1,eee2", body[2]]) + "\n", encoding="utf-8")
            r4.write_text(hdr + "\n" + "\n".join([body[0], body[1], "3,103,aaa3,hhh3,1,0,0,ZZZZ"]) + "\n", encoding="utf-8")
            r5.write_text(hdr + "\n" + "\n".join([body[1], body[0]]) + "\n", encoding="utf-8")

            ok = mc.verify_event_log(r1, r2)
            self.assertTrue(ok["match"])
            self.assertEqual(ok["ticks_compared"], 3)

            d_view = mc.compare_event_logs(r1, r3)
            self.assertFalse(d_view["match"])
            self.assertIn("snapshot_digest", d_view["first_mismatch"]["diffs"])
            with self.assertRaises(mc.InvalidRunError):
                mc.verify_event_log(r1, r3, label="view-test")

            d_ev = mc.compare_event_logs(r1, r4)
            self.assertFalse(d_ev["match"])
            self.assertIn("event_digest", d_ev["first_mismatch"]["diffs"])

            with self.assertRaises(mc.InvalidRunError):
                mc.parse_event_log(r5)

    def test_log_parsers_probes_streams_and_profile(self):
        held_line = "held_tick: tick 80 held 250 ms, 34 frames rendered during hold, camera moved 42.50 units"
        ht = mc.parse_held_tick(held_line, 80, 250)
        self.assertEqual(ht["frames"], 34)
        self.assertAlmostEqual(ht["camera_moved"], 42.5)
        with self.assertRaises(mc.InvalidRunError):
            mc.parse_held_tick("held_tick: tick 80 held 250 ms, 1 frames rendered during hold, camera moved 0.00 units", 80, 250)

        click_ok = "local_click_probe: tick=80 frame=245 input_frame_response=1 flash=1 voice=1 latency_frames=0"
        lp = mc.parse_local_click_probe(click_ok, 80)
        self.assertEqual((lp["frame"], lp["input_frame_response"], lp["latency_frames"]), (245, 1, 0))
        with self.assertRaises(mc.InvalidRunError):
            mc.parse_local_click_probe(click_ok.replace("latency_frames=0", "latency_frames=1"), 80)
        with self.assertRaises(mc.InvalidRunError):
            mc.parse_local_click_probe(click_ok.replace("input_frame_response=1", "input_frame_response=0"), 80)

        kinds = ("model", "texture", "particle", "shader", "audio", "anim", "font")
        stream_ok = "\n".join(f"stream {k} queued 10 complete 10 synchronous 0 worker 10" for k in kinds)
        loads, unexp = mc.parse_stream_loads(stream_ok, workers=None)
        self.assertEqual((len(loads), unexp), (7, 0))

        stream_sync = "\n".join(f"stream {k} queued 10 complete 10 synchronous 2 worker 8" for k in kinds)
        # Allowed at workers == 0
        _, unexp0 = mc.parse_stream_loads(stream_sync, workers=0)
        self.assertEqual(unexp0, 0)
        # Rejected at workers > 0 or default max (None)
        with self.assertRaises(mc.InvalidRunError):
            mc.parse_stream_loads(stream_sync, workers=4)
        with self.assertRaises(mc.InvalidRunError):
            mc.parse_stream_loads(stream_sync, workers=None)

        prof_txt = (
            "phase (ms)          mean      p50      p99      max\n"
            "frame             12.340   11.200   18.500   22.100\n"
            "prepare            2.100    2.000    3.500    4.200\n"
            "gpu pass (ms)     frames     mean      p50      p99      max\n"
            "frame                900    4.100    4.000    5.200    6.000\n"
        )
        parsed = mc.parse_profile_text(prof_txt)
        self.assertAlmostEqual(parsed["phases"]["frame"]["p99"], 18.5)
        self.assertEqual(parsed["gpu_passes"]["frame"]["frames"], 900)

        busy_txt = (
            "something before\n"
            "job slot busy (share of tick wall time; slot 0 = sim thread helping): 0:18% 1:42% 2:39% 3:37%\n"
            "worst 3 ticks:\n"
        )
        busy = mc.parse_job_slot_busy(busy_txt)
        self.assertIsNotNone(busy)
        self.assertEqual(busy["sim_thread_help_pct"], 18.0)
        self.assertEqual(busy["slots"], {"0": 18.0, "1": 42.0, "2": 39.0, "3": 37.0})
        self.assertIsNone(mc.parse_job_slot_busy("no busy line here"))


class InvalidRunFilteringAndCapTests(unittest.TestCase):
    def _fake_run(self, p99, *, owner="inline", policy="shared", workers_reported=(8, 2), device="RTX"):
        res = dict(
            label="fake",
            owner=owner,
            policy=policy,
            workers=None,
            workers_reported=list(workers_reported),
            device=device,
            unexpected_sync_fallbacks=0,
            frames=dict(
                cpu=dict(count=300, mean=p99 * 0.8, median=p99 * 0.8, p99=p99, worst=p99 * 1.1),
                gpu=dict(count=300, mean=4.0, median=4.0, p99=5.0, worst=6.0),
                snapshot_age_ms=dict(count=300, mean=10.0, median=10.0, p99=15.0, worst=20.0),
            ),
        )
        if owner == "dedicated":
            res["owner_ticks"] = make_owner_summary()
        return res

    def test_invalid_runs_are_filtered_and_pass_at_10_valid_pairs(self):
        # Fail on attempts 2 and 5; succeed on remaining 10 valid pairs -> 12 total attempts, 10 valid pairs
        call_attempts = {"B_or_C_fail": {2, 5}}
        with tempfile.TemporaryDirectory() as tmp:
            def fake_run_case(out, game, scene, label, binary, *, owner, policy, **kwargs):
                attempt_num = int(label.split("-a")[1].split("-")[0])
                if attempt_num in call_attempts["B_or_C_fail"] and owner == "dedicated":
                    raise mc.InvalidRunError("transient GPU hitch")
                return self._fake_run(
                    20.0 if owner == "inline" else 16.0,
                    owner=owner,
                    policy=policy,
                    workers_reported=(8, 2) if owner == "inline" else (7, 2),
                )

            with mock.patch.object(mc, "run_case", side_effect=fake_run_case):
                ev = mc.run_paired_comparison(
                    Path(tmp), "vs_production", Path("g"), Path("s"), Path("b"), Path("c"),
                    Path(tmp), [], b"", noise_pct=2.0,
                    base_cfg=dict(owner="inline", policy="shared"),
                    cand_cfg=dict(owner="dedicated", policy="serial"),
                )
            self.assertEqual(ev["verdict"], "pass")
            self.assertEqual(ev["pair_count"], 10)
            self.assertEqual(ev["attempts"], 12)
            self.assertEqual(len(ev["invalid_attempts"]), 2)
            self.assertEqual([p["order"] for p in ev["pairs"]], ["BC", "CB"] * 5)

    def test_straddling_continues_to_20_and_stops_at_cap_24(self):
        # Straddles at 10 valid pairs, with 6 invalid attempts -> hits cap 24 at 18 valid pairs -> inconclusive
        invalid_attempts = {3, 7, 12, 15, 19, 22}
        # First 10 valid pairs straddle 10%: five 6% pairs and five 14% pairs
        pct_schedule = [6.0, 14.0] * 12
        seen_valid = {"n": 0}

        with tempfile.TemporaryDirectory() as tmp:
            def fake_run_case(out, game, scene, label, binary, *, owner, policy, **kwargs):
                attempt_num = int(label.split("-a")[1].split("-")[0])
                if attempt_num in invalid_attempts:
                    raise mc.InvalidRunError("synthetic invalid run")
                if owner == "inline":
                    return self._fake_run(20.0, owner=owner, policy=policy)
                pct = pct_schedule[seen_valid["n"]]
                seen_valid["n"] += 1
                return self._fake_run(20.0 * (1.0 - pct / 100.0), owner=owner, policy=policy)

            with mock.patch.object(mc, "run_case", side_effect=fake_run_case):
                ev = mc.run_paired_comparison(
                    Path(tmp), "vs_production", Path("g"), Path("s"), Path("b"), Path("c"),
                    Path(tmp), [], b"", noise_pct=2.0,
                    base_cfg=dict(owner="inline", policy="shared"),
                    cand_cfg=dict(owner="dedicated", policy="serial"),
                )
            self.assertEqual(ev["attempts"], 24)
            self.assertEqual(ev["pair_count"], 18)
            self.assertEqual(len(ev["invalid_attempts"]), 6)
            self.assertEqual(ev["first_decision_snapshot"]["stat_verdict"], "continue")
            self.assertEqual(ev["verdict"], "inconclusive")
            self.assertEqual(ev["stat_reason"], "attempt_cap_reached_before_second_decision")


class ControlAndReportTests(unittest.TestCase):
    def test_control_evaluation_within_and_beyond_noise(self):
        # Slight -1.5% regression within 2.5% baseline noise -> ok
        ok_pairs = [make_pair(i, 10.0, 10.15) for i in range(1, 6)]
        ev_ok = mc.evaluate_control(ok_pairs, baseline_noise_pct=2.5, gpu_bound=False)
        self.assertTrue(ev_ok["ok"])
        self.assertTrue(ev_ok["within_baseline_variation"])

        # -4.0% regression beyond 2.5% baseline noise -> fail
        bad_pairs = [make_pair(i, 10.0, 10.40) for i in range(1, 6)]
        ev_bad = mc.evaluate_control(bad_pairs, baseline_noise_pct=2.5, gpu_bound=True)
        self.assertFalse(ev_bad["ok"])
        self.assertFalse(ev_bad["within_baseline_variation"])

        # Positive speedup (+5%) -> always ok (no regression)
        fast_pairs = [make_pair(i, 10.0, 9.50) for i in range(1, 6)]
        ev_fast = mc.evaluate_control(fast_pairs, baseline_noise_pct=1.0, gpu_bound=False)
        self.assertTrue(ev_fast["ok"])

    def test_markdown_report_generation(self):
        pairs = [make_pair(i, 20.0, 16.0) for i in range(1, 11)]
        ev = mc.evaluate_decision_c(pairs, noise_pct=2.0, attempts=10)
        ev["pairs"] = pairs
        ev["invalid_attempts"] = []
        summary = dict(
            protocol=mc.build_protocol("ref", "cand.exe", "base.exe", {"a": "1"}, {"a": "1"}, {"p": "2"}),
            correctness=dict(
                ok=True,
                failures=[],
                checks={
                    "corr-dedicated-w0": dict(
                        ok=True, excluded_from_performance=True, owner="dedicated",
                        workers=0, ai_lane=False, final_crc="deadbeef", cpu_p99=25.0,
                    ),
                    "corr-held-tick-local-click": dict(
                        ok=True, excluded_from_performance=False, owner="dedicated",
                        workers=None, ai_lane=False, final_crc="deadbeef", cpu_p99=16.0,
                        held_tick=dict(tick=80, hold_ms=250, frames=30, camera_moved=35.0),
                        local_click_probe=dict(tick=80, frame=100, input_frame_response=1, flash=1, voice=1, latency_frames=0),
                    ),
                },
            ),
            calibration=dict(A=[20.0] * 5, B=[20.2] * 5, noise_percent=1.0, median_A=20.0, median_B=20.2, attempts=5, invalid_attempts=[]),
            profile=dict(
                note="Profiling runs are strictly separate from timed runs.",
                dedicated_serial=dict(
                    label="prof-dedicated-serial",
                    owner="dedicated",
                    policy="serial",
                    workers_reported=[7, 2],
                    stream_loads={"model": [12, 12, 0, 12], "shader": [5, 5, 0, 5]},
                    frames=dict(
                        cpu=dict(median=9.0, p99=11.0, worst=12.0),
                        gpu=dict(median=4.0, p99=5.0, worst=6.0),
                        wait=dict(median=0.5, p99=1.0, worst=1.5),
                        prepare=dict(median=3.0, p99=4.0, worst=4.5),
                        stages=dict(prepare=dict(median=1.5, p99=2.0, worst=2.5)),
                    ),
                    owner_ticks=make_owner_summary(),
                    profile=dict(
                        ticks=dict(
                            warmed_ticks=300,
                            zones_ms={"jobs.for_wait": dict(median=0.45, p99=0.90, worst=1.20)},
                        ),
                        job_slot_busy=dict(sim_thread_help_pct=22.0, slots={"0": 22.0, "1": 48.0, "2": 45.0}),
                    ),
                ),
            ),
            paired=dict(vs_production=ev, vs_serial_inline=ev),
            controls=dict(
                ok=True,
                light=mc.evaluate_control([make_pair(i, 5.0, 5.02) for i in range(1, 6)], baseline_noise_pct=2.0),
                gpu_bound=mc.evaluate_control(
                    [make_pair(i, 8.0, 7.50, gpu_med=14.25) for i in range(1, 6)],
                    baseline_noise_pct=2.0,
                    gpu_bound=True,
                ),
            ),
        )
        summary["decision_c"] = mc.summarize_overall_decision_c(summary)
        self.assertEqual(summary["decision_c"]["verdict"], "pass")
        md = mc.render_markdown_report(summary)
        self.assertIn("# Decision C Measurement Report (#1925 / Simulation 12)", md)
        self.assertIn("excluded (0-worker)", md)
        self.assertIn("vs_production", md)
        self.assertIn("gpu_bound", md)
        self.assertIn("`tick.jobs.for_wait`", md)
        self.assertIn("sim thread (slot 0) = `22%`", md)
        self.assertIn("| Stream Queue | Queued | Complete | Synchronous | Worker |", md)
        self.assertIn("| `model` | 12 | 12 | 0 | 12 |", md)
        self.assertIn("| `light` | PASS |", md)
        self.assertIn("| no regression |", md)
        self.assertIn("improved; no regression; gpu median 14.250 -> 14.250 ms", md)


class AiLaneCorrectnessMatrixTests(unittest.TestCase):
    def test_write_ai_lane_recipe_strips_pins_and_stale_sidecars(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            src = out / "src_space_cpu.abench"
            src.write_text(
                "ALAMO_BENCH 2\n"
                "name space_cpu\n"
                "ticks 360\n"
                "host game\n"
                "mode realtime\n"
                "live_space 1\n"
                "preset bm-low\n"
                "save space_cpu.alsv 123 deadbeef\n"
                "orders space_cpu.acmd 10 cafebabe\n"
                "fingerprint space_cpu.crc 20 feedface\n"
                "camera 0 -1400 -1050 0 60 42 4300\n",
                encoding="utf-8",
            )
            stale_crc = out / "space_cpu_ai_lane.crc"
            stale_crc.write_text("stale\n", encoding="utf-8")

            dst = mc.write_ai_lane_recipe(out, recipe_src=src)
            self.assertEqual(dst, out / "space_cpu_ai_lane.abench")
            self.assertFalse(stale_crc.exists())
            text = dst.read_text(encoding="utf-8")
            self.assertIn("name space_cpu_ai_lane\n", text)
            self.assertIn("live_space 1\n", text)
            self.assertIn("camera 0 -1400 -1050 0 60 42 4300\n", text)
            for forbidden in ("save ", "orders ", "fingerprint "):
                self.assertNotIn(forbidden, text)

    def test_correctness_phase_builds_separate_ai_lane_reference_and_sweeps_workers(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            scene = out / "space_cpu.abench"
            scene.write_text("ALAMO_BENCH 2\nname space_cpu\n", encoding="utf-8")
            (out / "space_cpu.alsv").write_bytes(b"save")
            calls = []

            def fake_run_case(out_dir, game, sc, label, binary, **kwargs):
                calls.append((label, sc.name, kwargs))
                crc_path = out_dir / f"{label}.crc"
                acmd_path = out_dir / f"{label}.json.acmd"
                ev_path = out_dir / f"{label}.events.csv"
                if kwargs.get("ai_lane"):
                    crc_path.write_text("1600 aaaa\n1601 bbbb\n", encoding="utf-8")
                    acmd_path.write_bytes(b"ai_lane_acmd")
                    if kwargs.get("make"):
                        sc.with_suffix(".acmd").write_bytes(b"ai_lane_acmd")
                else:
                    crc_path.write_text("1600 1111\n1601 2222\n", encoding="utf-8")
                    acmd_path.write_bytes(b"off_acmd")
                if kwargs.get("event_log"):
                    ev_path.write_text(
                        ",".join(mc.REQUIRED_EVENT_COLUMNS) + "\n1,1601,s,h,0,0,0,e\n",
                        encoding="utf-8",
                    )
                res = dict(
                    label=label,
                    owner=kwargs["owner"],
                    policy=kwargs["policy"],
                    workers=kwargs.get("workers"),
                    workers_reported=[0 if kwargs.get("workers") == 0 else 8, 0],
                    ai_lane=kwargs.get("ai_lane", False),
                    unexpected_sync_fallbacks=0,
                    report=dict(ticks=360, final_crc="bbbb" if kwargs.get("ai_lane") else "2222"),
                    frames=dict(cpu=dict(count=300, mean=10.0, median=10.0, p99=12.0, worst=14.0)),
                    acmd_path=str(acmd_path),
                    crc_path=str(crc_path),
                )
                if kwargs.get("event_log"):
                    res["event_log_path"] = str(ev_path)
                    res["event_check"] = dict(match=True, ticks_compared=1, mismatch_count=0)
                if kwargs["owner"] == "dedicated":
                    res["owner_ticks"] = make_owner_summary()
                if kwargs.get("hold_tick"):
                    res["held_tick"] = dict(tick=80, hold_ms=250, frames=30, camera_moved=25.0)
                if kwargs.get("probe_local_click_tick"):
                    res["local_click_probe"] = dict(
                        tick=80, frame=100, input_frame_response=1, flash=1, voice=1, latency_frames=0
                    )
                return res

            with mock.patch.object(mc, "run_case", side_effect=fake_run_case):
                res = mc.run_correctness_phase(
                    out, Path("game"), scene, Path("alamo_game.exe"), out / "cache",
                    ["1600 1111", "1601 2222"], b"off_acmd",
                )

            self.assertTrue(res["ok"], res["failures"])
            by_label = {lbl: (sc_name, kw) for lbl, sc_name, kw in calls}
            self.assertIn("corr-ai-lane-make", by_label)
            sc_name, mk_kw = by_label["corr-ai-lane-make"]
            self.assertEqual(sc_name, "space_cpu_ai_lane.abench")
            self.assertTrue(mk_kw["make"])
            self.assertEqual(mk_kw["save_path"], out / "space_cpu.alsv")
            self.assertTrue(mk_kw["ai_lane"])
            self.assertEqual(mk_kw["workers"], 0)

            self.assertEqual(by_label["corr-ai-lane-inline-w0"][0], "space_cpu_ai_lane.abench")
            self.assertEqual(by_label["corr-ai-lane-inline-w0"][1]["ref_acmd"], b"ai_lane_acmd")
            self.assertEqual(by_label["corr-ai-lane-inline-w0"][1]["full_ref_crc"], ["1600 aaaa", "1601 bbbb"])

            for w_lbl, w_val in [("0", 0), ("1", 1), ("4", 4), ("16", 16), ("max", None)]:
                lbl = f"corr-ai-lane-dedicated-w{w_lbl}"
                self.assertIn(lbl, by_label)
                sc_n, kw = by_label[lbl]
                self.assertEqual(sc_n, "space_cpu_ai_lane.abench")
                self.assertTrue(kw["ai_lane"])
                self.assertEqual(kw["workers"], w_val)
                self.assertEqual(kw["ref_acmd"], b"ai_lane_acmd")
                self.assertEqual(kw["full_ref_crc"], ["1600 aaaa", "1601 bbbb"])
                self.assertEqual(kw["ref_event_log"], out / "corr-ai-lane-inline-w0.events.csv")
                self.assertEqual(res["checks"][lbl]["excluded_from_performance"], w_val == 0)


if __name__ == "__main__":
    unittest.main()
