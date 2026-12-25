"""Unit tests for tools/benchmark/measure_latency_e.py (Milestone E / #1939)."""
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).parent))
import measure_latency_e as ml


def write_latency_csv(path, rows):
    hdr = ",".join(ml.REQUIRED_LATENCY_COLUMNS)
    body = []
    for r in rows:
        body.append(
            f"{r['frame']},{r.get('swapchain_gen', 1)},{r.get('present_id', r['frame'])},{r.get('sim_tick', r['frame'])},"
            f"{r.get('pub_completed_ns', 1_000_000)},{r.get('submit_ns', 2_000_000)},{r.get('present_call_ns', 3_000_000)},"
            f"{r.get('display_complete_ns', 20_000_000)},{r.get('publish_to_display_ms', 19.0):.4f},"
            f"{r.get('present_to_display_ms', 17.0):.4f},{r.get('request_id', 0)},{r.get('enqueue_ns', 0)},"
            f"{r.get('input_to_display_ms', 0.0):.4f},{r.get('sim_display_phase_ms', 0.0):.4f},"
            f"{1 if r.get('used_present_wait2', True) else 0}"
        )
    Path(path).write_text(hdr + "\n" + "\n".join(body) + "\n", encoding="utf-8", newline="\n")


def write_owner_ticks_csv(path, lateness_values, *, warm_ticks=60, held_indices=()):
    hdr = "tick,sim_frame,start_ns,logic_end_ns,capture_end_ns,publish_end_ns,logic_ms,capture_ms,hud_copy_ms,publish_ms,total_ms,lateness_ms,copy_bytes,hud_alloc_bytes,hud_retained_bytes,held"
    rows = []
    # Write warmup ticks first (with deliberately high lateness to prove warmup exclusion).
    for t in range(1, warm_ticks + 1):
        ns = t * 33_333_333
        rows.append(f"{t},{t},{ns},{ns+5000000},{ns+6000000},{ns+7000000},5.0,1.0,0.5,0.5,7.0,9.500,1024,512,4096,0")
    for idx, lat in enumerate(lateness_values, start=1):
        t = warm_ticks + idx
        ns = t * 33_333_333
        held = 1 if idx in held_indices else 0
        rows.append(
            f"{t},{t},{ns},{ns+5000000},{ns+6000000},{ns+7000000},5.0,1.0,0.5,0.5,7.0,{lat:.4f},1024,512,4096,{held}"
        )
    Path(path).write_text(hdr + "\n" + "\n".join(rows) + "\n", encoding="utf-8", newline="\n")


def make_swept_rows(input_latencies_ms, pub_offset_ms=10.0, *, missing_count=0):
    rows = []
    n = len(input_latencies_ms)
    for i, inp_ms in enumerate(input_latencies_ms, start=1):
        phase = ((i - 1) / max(1, n)) * ml.SIM_PERIOD_MS
        enq_ns = 1_000_000_000 + i * 16_666_667
        disp_ns = enq_ns + int(inp_ms * 1_000_000)
        pub_ns = disp_ns - int(pub_offset_ms * 1_000_000)
        rows.append(
            dict(
                frame=i,
                sim_tick=i,
                pub_completed_ns=pub_ns,
                submit_ns=pub_ns + 1_000_000,
                present_call_ns=pub_ns + 2_000_000,
                display_complete_ns=disp_ns,
                publish_to_display_ms=pub_offset_ms,
                present_to_display_ms=pub_offset_ms - 2.0,
                request_id=i,
                enqueue_ns=enq_ns,
                input_to_display_ms=inp_ms,
                sim_display_phase_ms=phase,
                used_present_wait2=True,
            )
        )
    for j in range(1, missing_count + 1):
        rows.append(
            dict(
                frame=n + j,
                sim_tick=n + j,
                pub_completed_ns=1_000_000,
                submit_ns=2_000_000,
                present_call_ns=3_000_000,
                display_complete_ns=0,
                publish_to_display_ms=0.0,
                present_to_display_ms=0.0,
                request_id=0,
                enqueue_ns=0,
                input_to_display_ms=0.0,
                sim_display_phase_ms=0.0,
                used_present_wait2=False,
            )
        )
    return rows


class PresentLatencyParsingTests(unittest.TestCase):
    def test_parse_csv_and_summary_line(self):
        with tempfile.TemporaryDirectory() as tmp:
            csv_path = Path(tmp) / "lat.csv"
            rows = make_swept_rows([20.0, 22.0, 24.0, 26.0, 28.0, 30.0, 32.0, 34.0], pub_offset_ms=12.0, missing_count=1)
            write_latency_csv(csv_path, rows)

            log_text = (
                "noise before\n"
                "present_latency: frames=9 completed=8 missing=1 dropped=2 requests=8 refusals=3 "
                "present_wait2=true pub_to_disp_ms(p50/p95/p99)=12.000/12.000/12.000 "
                "inp_to_disp_ms(p50/p95/p99)=26.000/34.000/34.000\n"
            )
            res = ml.summarize_present_latency_run(csv_path, log_text)
            self.assertEqual(res["total_frames"], 9)
            self.assertEqual(res["completed_display_samples"], 8)
            self.assertEqual(res["missing_display_samples"], 1)
            self.assertEqual(res["dropped_frames"], 2)
            self.assertEqual(res["refusals"], 3)
            self.assertEqual(res["request_samples"], 8)
            self.assertTrue(res["used_present_wait2"])
            self.assertAlmostEqual(res["input_to_display_ms"]["median"], 27.0)
            self.assertAlmostEqual(res["input_to_display_ms"]["p99"], 34.0)
            self.assertTrue(res["phase_coverage"]["ok"])
            self.assertEqual(res["phase_coverage"]["covered_bins"], 4)

    def test_missing_columns_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            bad_csv = Path(tmp) / "bad.csv"
            bad_csv.write_text("frame,sim_tick\n1,1\n", encoding="utf-8")
            with self.assertRaises(ml.LatencyRunError):
                ml.parse_present_latency_csv(bad_csv)

    def test_phase_coverage_detects_narrow_window(self):
        narrow = ml.evaluate_phase_coverage([1.0, 2.0, 3.0, 4.0], num_bins=4, min_coverage=0.75)
        self.assertFalse(narrow["ok"])
        self.assertEqual(narrow["covered_bins"], 1)
        full = ml.evaluate_phase_coverage([2.0, 10.0, 18.0, 28.0], num_bins=4, min_coverage=0.75)
        self.assertTrue(full["ok"])
        self.assertEqual(full["covered_bins"], 4)


class PercentileSubtractionAndGateTests(unittest.TestCase):
    def test_per_build_percentile_subtraction_and_16_7ms_gate(self):
        with tempfile.TemporaryDirectory() as tmp:
            base_csv = Path(tmp) / "base.csv"
            cand_ok_csv = Path(tmp) / "cand_ok.csv"
            cand_p99_fail_csv = Path(tmp) / "cand_p99_fail.csv"
            cand_med_fail_csv = Path(tmp) / "cand_med_fail.csv"

            # Unsorted distributions to verify per-build percentile calculation before subtracting!
            base_vals = [20.0] * 95 + [25.0] * 5  # median=20.0, p99=25.0
            cand_ok_vals = [32.0] * 95 + [40.0] * 5  # median=32.0 (+12.0 <= 16.7), p99=40.0 (+15.0 <= 16.7)
            cand_p99_fail_vals = [30.0] * 95 + [45.0] * 5  # median=30.0 (+10.0 <= 16.7), p99=45.0 (+20.0 > 16.7)
            cand_med_fail_vals = [38.0] * 95 + [39.0] * 5  # median=38.0 (+18.0 > 16.7), p99=39.0 (+14.0 <= 16.7)

            write_latency_csv(base_csv, make_swept_rows(base_vals))
            write_latency_csv(cand_ok_csv, make_swept_rows(cand_ok_vals))
            write_latency_csv(cand_p99_fail_csv, make_swept_rows(cand_p99_fail_vals))
            write_latency_csv(cand_med_fail_csv, make_swept_rows(cand_med_fail_vals))

            b_run = ml.summarize_present_latency_run(base_csv)
            c_ok = ml.summarize_present_latency_run(cand_ok_csv)
            c_p99_bad = ml.summarize_present_latency_run(cand_p99_fail_csv)
            c_med_bad = ml.summarize_present_latency_run(cand_med_fail_csv)

            ev_ok = ml.compare_latency_builds([b_run], [c_ok])
            self.assertTrue(ev_ok["ok"])
            self.assertEqual(ev_ok["verdict"], "pass")
            self.assertAlmostEqual(ev_ok["delta"]["input_to_display_ms"]["median_ms"], 12.0)
            self.assertAlmostEqual(ev_ok["delta"]["input_to_display_ms"]["p99_ms"], 15.0)

            ev_p99_bad = ml.compare_latency_builds([b_run], [c_p99_bad])
            self.assertFalse(ev_p99_bad["ok"])
            self.assertTrue(ev_p99_bad["gates"]["input_to_display_median_ok"])
            self.assertFalse(ev_p99_bad["gates"]["input_to_display_p99_ok"])

            ev_med_bad = ml.compare_latency_builds([b_run], [c_med_bad])
            self.assertFalse(ev_med_bad["ok"])
            self.assertFalse(ev_med_bad["gates"]["input_to_display_median_ok"])
            self.assertTrue(ev_med_bad["gates"]["input_to_display_p99_ok"])

    def test_refusals_missing_and_dropped_reported_and_fail_gates(self):
        with tempfile.TemporaryDirectory() as tmp:
            base_csv = Path(tmp) / "base.csv"
            cand_csv = Path(tmp) / "cand.csv"
            write_latency_csv(base_csv, make_swept_rows([20.0] * 16))
            write_latency_csv(cand_csv, make_swept_rows([25.0] * 16, missing_count=2))

            cand_log = (
                "present_latency: frames=18 completed=16 missing=2 dropped=1 requests=16 refusals=4 "
                "present_wait2=true pub_to_disp_ms(p50/p95/p99)=10.000/10.000/10.000 "
                "inp_to_disp_ms(p50/p95/p99)=25.000/25.000/25.000\n"
            )
            b_run = ml.summarize_present_latency_run(base_csv)
            c_run = ml.summarize_present_latency_run(cand_csv, cand_log)
            ev = ml.compare_latency_builds([b_run], [c_run])
            self.assertFalse(ev["ok"])
            self.assertFalse(ev["gates"]["zero_missing_ok"])
            self.assertFalse(ev["gates"]["zero_dropped_ok"])
            self.assertFalse(ev["gates"]["zero_refusals_ok"])
            self.assertEqual(ev["candidate"]["missing_display_samples"], 2)
            self.assertEqual(ev["candidate"]["dropped_frames"], 1)
            self.assertEqual(ev["candidate"]["refusals"], 4)


class OwnerLatenessAndReportTests(unittest.TestCase):
    def test_owner_lateness_regimes_and_diagnostic_gate(self):
        with tempfile.TemporaryDirectory() as tmp:
            idle_csv = Path(tmp) / "idle.owner_ticks.csv"
            loaded_csv = Path(tmp) / "loaded.owner_ticks.csv"
            fallback_csv = Path(tmp) / "fallback.owner_ticks.csv"

            # Held tick has huge lateness 50 ms and must be excluded; warmup ticks have 9.5 ms and must be excluded.
            write_owner_ticks_csv(idle_csv, [0.15] * 99 + [50.0], warm_ticks=60, held_indices=(100,))
            write_owner_ticks_csv(loaded_csv, [0.40] * 98 + [1.20, 1.50], warm_ticks=60)
            write_owner_ticks_csv(fallback_csv, [0.50] * 95 + [2.40] * 5, warm_ticks=60)

            res = ml.evaluate_lateness_regimes(
                dict(idle=idle_csv, loaded=loaded_csv, timer_fallback=fallback_csv),
                warm_ticks=60,
                budget_ms=2.0,
            )
            self.assertFalse(res["ok"])
            self.assertTrue(res["regimes"]["idle"]["ok"])
            self.assertEqual(res["regimes"]["idle"]["held_ticks"], 1)
            self.assertTrue(res["regimes"]["loaded"]["ok"])
            self.assertAlmostEqual(res["regimes"]["loaded"]["lateness_ms"]["p99"], 1.20)
            self.assertAlmostEqual(res["regimes"]["loaded"]["lateness_ms"]["worst"], 1.50)
            self.assertFalse(res["regimes"]["timer_fallback"]["ok"])
            self.assertEqual(res["regimes"]["timer_fallback"]["over_budget_count"], 5)

    def test_cli_offline_analyze_mode(self):
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            b_csv = tdir / "b.csv"
            c_csv = tdir / "c.csv"
            idle_csv = tdir / "idle.csv"
            write_latency_csv(b_csv, make_swept_rows([20.0] * 20))
            write_latency_csv(c_csv, make_swept_rows([26.0] * 20))
            write_owner_ticks_csv(idle_csv, [0.25] * 40, warm_ticks=10)
            out_dir = tdir / "out"
            rc = ml.main([
                "--out", str(out_dir),
                "--analyze-baseline-csv", str(b_csv),
                "--analyze-candidate-csv", str(c_csv),
                "--owner-idle-csv", str(idle_csv),
                "--warm-ticks", "10",
            ])
            self.assertEqual(rc, 0)
            rep = json.loads((out_dir / "latency_report.json").read_text(encoding="utf-8"))
            self.assertEqual(rep["verdict"], "pass")
            self.assertTrue((out_dir / "latency_report.md").is_file())

    def test_paired_regime_mock_and_markdown_json_reports(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "report_out"
            calls = []

            def fake_run_case(out_dir, binary, game, scene, label, *, sim_thread, frame_cap, **kwargs):
                calls.append((label, sim_thread, frame_cap))
                csv_p = Path(out_dir) / f"{label}.present_latency.csv"
                vals = [20.0] * 16 if sim_thread == "inline" else [28.0] * 16
                write_latency_csv(csv_p, make_swept_rows(vals))
                owner_p = None
                if sim_thread == "dedicated":
                    owner_p = Path(out_dir) / f"{label}.owner_ticks.csv"
                    write_owner_ticks_csv(owner_p, [0.35] * 40, warm_ticks=10)
                return dict(
                    label=label,
                    sim_thread=sim_thread,
                    frame_cap=frame_cap,
                    latency_csv=str(csv_p),
                    owner_ticks_csv=str(owner_p) if owner_p else None,
                    latency=ml.summarize_present_latency_run(csv_p),
                    owner_lateness=ml.summarize_owner_lateness(owner_p, warm_ticks=10) if owner_p else None,
                )

            with mock.patch.object(ml, "run_latency_case", side_effect=fake_run_case):
                c60 = ml.run_paired_regime(out, "fixed_60hz", "alamo_game.exe", "game", "scene.abench", frame_cap=60, pairs=2)
                c0 = ml.run_paired_regime(out, "uncapped", "alamo_game.exe", "game", "scene.abench", frame_cap=0, pairs=2)

            self.assertEqual([p["order"] for p in c60["pairs"]], ["BC", "CB"])
            self.assertTrue(c60["ok"] and c0["ok"])
            lateness = ml.evaluate_lateness_regimes({"loaded": c60["owner_ticks_csvs"][0]}, warm_ticks=10)
            rep = ml.build_overall_report({"fixed_60hz": c60, "uncapped": c0}, lateness)
            json_p, md_p = ml.write_reports(out, rep)
            loaded_json = json.loads(json_p.read_text(encoding="utf-8"))
            md_text = md_p.read_text(encoding="utf-8")
            self.assertEqual(loaded_json["verdict"], "pass")
            self.assertIn("fixed_60hz", md_text)
            self.assertIn("uncapped", md_text)
            self.assertIn("Owner Tick Start Lateness", md_text)

    def test_a_run_without_the_requested_frame_cap_fails(self):
        ml.check_frame_cap({"frame_cap": 60}, 60, "ok")
        for report in ({"frame_cap": 0}, {}):
            with self.assertRaisesRegex(ml.LatencyRunError, "not the requested 60"):
                ml.check_frame_cap(report, 60, "case")

    def test_build_game_command_uses_exact_cli_flags(self):
        cmd = ml.build_game_command(
            "alamo_game.exe",
            "E:/FoC",
            "space_cpu.abench",
            "out/r.json",
            "out/r.crc",
            "out/r.lat.csv",
            sim_thread="dedicated",
            frame_cap=60,
            cache_dir="out/cache",
        )
        self.assertIn("--sim-thread", cmd)
        self.assertIn("dedicated", cmd)
        self.assertIn("--frame-cap", cmd)
        self.assertIn("60", cmd)
        self.assertIn("--present-latency-out", cmd)
        self.assertIn("out/r.lat.csv", cmd)


if __name__ == "__main__":
    unittest.main()
