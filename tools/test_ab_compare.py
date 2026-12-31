"""End-to-end A/B reports using synthetic RGB captures and the native diff tool."""
from contextlib import ExitStack, redirect_stderr, redirect_stdout
import io
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import ab
import ab_compare
import ab_refs
from ab_win32 import png


class ComparisonTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        patches = ExitStack()
        self.addCleanup(patches.close)
        patches.enter_context(patch.object(ab, "RUNS", str(self.root)))
        patches.enter_context(patch.dict(os.environ, ALAMO_AB_REF_DIR=str(self.root / "refs")))

    def session(self, name, game="port", **extra):
        folder = self.root / name
        folder.mkdir()
        run = dict(version=2, game=game, session_id=name, owned=True, mod_key="vanilla",
                   mod_fingerprint="clean", monitor=dict(width=16, height=16))
        (folder / "session.json").write_text(json.dumps(run | extra))
        return folder

    def snap(self, folder, label, red=0, width=16):
        rect = (0, 0, width, 16)
        path = folder / f"{folder.name}-{len(list(folder.glob('*.png')))}.png"
        path.write_bytes(png(rect, bytes([0, 0, red, 0]) * width * 16))
        ab_refs.record_snap(folder, path, "time", label, rect)
        return path

    def compare(self, left, right, *args, status=0):
        log = io.StringIO()
        with redirect_stdout(log), redirect_stderr(log):
            code = ab.main(ab.parse(["ab", "compare", str(left), str(right), *args]))
        self.assertEqual(code, status, log.getvalue())
        return log.getvalue()

    def test_disjoint_sessions_list_both_unmatched_labels_and_fail(self):
        retail = self.session("first", "retail")
        port = self.session("second")
        self.snap(retail, "<menu>|entry")
        self.snap(port, "battle")
        output = self.compare(retail, port, status=1)
        self.assertIn("battle", output)
        report, = (self.root / "reports").iterdir()
        html = (report / "report.html").read_text(encoding="utf-8")
        self.assertIn("&lt;menu&gt;", html)
        self.assertIn("battle", html)
        self.assertNotIn("<menu>", html)
        self.assertIn("unmatched", (report / "report.md").read_text(encoding="utf-8").lower())

    def test_reference_lookup_and_manifest_warnings(self):
        retail = self.session("first", "retail", git_sha="cafe123", dirty=True, retail_settings={"ShadowDetail": 0},
                              mod_stack=[{"arg": "A", "version": "1.0"}], video_options={"gamma": "50"})
        port = self.session("second", git_sha="feed123", environment="Day", mod_stack=[{"arg": "A", "version": "2.0"}],
                            video_options={"width": "16", "height": "16", "gamma": "49"})
        self.snap(retail, "intro")
        self.snap(port, "intro").with_suffix(".meta.json").write_text('{"gamma":"49","environment":"Day"}')
        with redirect_stdout(io.StringIO()):
            ab_refs.refs("promote", retail, "scenario-1")
        output = self.compare("scenario-1", port)
        report, = (self.root / "reports").iterdir()
        md = (report / "report.md").read_text(encoding="utf-8")
        for value in ["ShadowDetail", "gamma", "Day", "1.0", "2.0"]:
            self.assertIn(value, output)
            self.assertIn(value, md)
        for value in ["cafe123", "dirty", "feed123"]:
            self.assertIn(value, md)
        self.assertEqual(md.count("Day"), 1)
        another = self.session("third", "retail", mod_fingerprint="new")
        self.snap(another, "intro")
        with redirect_stdout(io.StringIO()):
            ab_refs.refs("promote", another, "scenario-1")
        self.assertIn("ambiguous", self.compare("scenario-1", port, status=1).lower())

    def test_burst_pairing_metrics_gallery_and_native_probes(self):
        retail = self.session("first", "retail")
        port = self.session("second")
        for folder in retail, port:
            self.snap(folder, "radar")
            self.snap(folder, "radar", 60 if folder == port else 0)
        self.snap(port, "radar")
        output = self.compare(retail, port, "--roi", "hud:0,0,4,4", "--probe", "center:0.5,0.5",
                              "--fail-mae", "20")
        self.assertIn("Unmatched port: radar #3", output)
        report, = (self.root / "reports").iterdir()
        md = (report / "report.md").read_text(encoding="utf-8")
        html = (report / "report.html").read_text(encoding="utf-8")
        for value in ["first-0.png", "second-1.png", "radar #2", "center", "[60, 0, 0]", "20"]:
            self.assertIn(value, md)
        for value in ["hud", "SSIM", "MAE", "heatmap.png", "crop-1.png", "overview.png"]:
            self.assertIn(value, html)
        self.assertEqual(len(list(report.rglob("overview.png"))), 2)
        self.assertEqual(len(list(report.rglob("crop-1.png"))), 1)
        self.assertTrue((report / "sheet.png").is_file())

    def test_port_to_port_limits_and_sidecar_warnings(self):
        left = self.session("inline")
        right = self.session("dedicated")
        self.snap(left, "map").with_suffix(".meta.json").write_text(
            '{"environment":{"name":"Dawn"},"fog_of_war":true,"video_options":{"gamma":"50"}}')
        self.snap(right, "map", 60).with_suffix(".meta.json").write_text(
            '{"environment":{"name":"Noon"},"fog_of_war":false,"video_options":{"gamma":"65"}}')
        for flag, limit, reason in [("--fail-mae", "19", "MAE"), ("--fail-ssim", "1", "SSIM")]:
            output = self.compare(left, right, flag, limit, status=1)
            self.assertIn(reason, output)
        for report in (self.root / "reports").iterdir():
            md = (report / "report.md").read_text(encoding="utf-8")
            for value in ["Dawn", "Noon", "fog_of_war", "gamma", "65"]:
                self.assertIn(value, md)
        self.compare(left, right, "--fail-ssim", "-1")

    def test_unequal_dimensions_fail_but_keep_other_pairs(self):
        left = self.session("a", "retail")
        right = self.session("b")
        self.snap(left, "wide", width=32)
        self.snap(right, "wide")
        self.snap(left, "menu")
        self.snap(right, "menu")
        output = self.compare(left, right, status=1)
        self.assertIn("32x16", output)
        report, = (self.root / "reports").iterdir()
        md = (report / "report.md").read_text(encoding="utf-8")
        self.assertIn("wide", md)
        self.assertIn("16x16", md)
        self.assertIn("| menu |", md)

    def test_malformed_manifest_or_limit_never_reports_parity(self):
        left = self.session("a", "retail")
        right = self.session("b", video_options=["bad field"])
        self.snap(left, "menu")
        self.snap(right, "menu")
        self.assertIn("video_options", self.compare(left, right, status=1))
        self.assertIn("fail-mae", self.compare(left, right, "--fail-mae", "nan", status=1))

    def test_multi_section_uses_single_diff_batch_invocation(self):
        retail = self.session("retail", "retail")
        inline = self.session("inline", "port", sim_thread="inline")
        dedicated = self.session("dedicated", "port", sim_thread="dedicated")
        for label, retail_r, inline_r, dedicated_r in [("menu", 0, 0, 0), ("battle", 0, 60, 60)]:
            self.snap(retail, label, retail_r)
            self.snap(inline, label, inline_r)
            self.snap(dedicated, label, dedicated_r)

        calls = []
        real_native = ab_compare._native

        def spy_native(tool, *args, **kwargs):
            calls.append(args[0])
            return real_native(tool, *args, **kwargs)

        options = ab.parse(["ab", "compare", str(retail), str(inline)])
        tool = ab.video_tool("ab_tool")
        comparisons = [
            ("retail vs inline", retail, inline),
            ("retail vs dedicated", retail, dedicated),
            ("inline vs dedicated", inline, dedicated),
        ]
        log = io.StringIO()
        with patch.object(ab_compare, "_native", side_effect=spy_native), redirect_stdout(log), redirect_stderr(log):
            code = ab_compare.compare(options, tool, self.root / "reports", comparisons)
        self.assertEqual(code, 0, log.getvalue())
        self.assertEqual(calls.count("diff-batch"), 1)
        self.assertEqual(calls.count("diff"), 0)
        self.assertEqual(calls.count("sheet"), 3)
        report, = (self.root / "reports").iterdir()
        md = (report / "report.md").read_text(encoding="utf-8")
        html = (report / "report.html").read_text(encoding="utf-8")
        for heading in ("retail vs inline", "retail vs dedicated", "inline vs dedicated"):
            self.assertIn(heading, md)
            self.assertIn(heading, html)
        self.assertEqual(len(list(report.rglob("overview.png"))), 6)
        self.assertEqual(len(list(report.rglob("heatmap.png"))), 6)
        self.assertEqual(len(list(report.rglob("composite.png"))), 6)
        for index in (1, 2, 3):
            self.assertTrue((report / f"{index}-sheet.png").is_file())

    def test_ignore_roi_fail_tile_mae_and_localized_report_columns(self):
        # 200x16 spans two tiles: (0,0) = 192x16, (1,0) = 8x16.
        # Put a bright red patch solely inside the edge tile (1,0):
        # full-frame MAE = (8*16*90)/(200*16*3) = 1.2, while edge tile MAE = 90/3 = 30.
        retail = self.session("retail", "retail")
        port = self.session("port")
        rect = (0, 0, 200, 16)
        black = bytes([0, 0, 0, 0]) * 200 * 16
        patched = bytearray(black)
        for y in range(16):
            for x in range(192, 200):
                patched[(y * 200 + x) * 4 + 2] = 90  # BGRA -> R=90
        p_left = retail / "edge.png"
        p_right = port / "edge.png"
        p_left.write_bytes(png(rect, black))
        p_right.write_bytes(png(rect, bytes(patched)))
        ab_refs.record_snap(retail, p_left, "time", "edge", rect)
        ab_refs.record_snap(port, p_right, "time", "edge", rect)

        # Full MAE passes --fail-mae 5, while --fail-tile-mae 20 catches the localized edge tile diff.
        self.compare(retail, port, "--fail-mae", "5")
        fail_out = self.compare(retail, port, "--fail-mae", "5", "--fail-tile-mae", "20", status=1)
        self.assertIn("worst tile MAE", fail_out)
        reports = sorted((self.root / "reports").iterdir())
        md = (reports[-1] / "report.md").read_text(encoding="utf-8")
        html = (reports[-1] / "report.html").read_text(encoding="utf-8")
        for token in ("Tile MAE", "P99", "Bias RGB", "30", "+3.60"):
            self.assertIn(token, md)
            self.assertIn(token, html)

        # Excluding the edge tile via --ignore-roi makes --fail-tile-mae 0 pass.
        self.compare(retail, port, "--ignore-roi", "edge_mask:192,0,8,16", "--fail-tile-mae", "0")
        self.assertIn("fail-tile-mae", self.compare(retail, port, "--fail-tile-mae", "nan", status=1))
        self.assertIn("fail-thread-mae", self.compare(retail, port, "--fail-thread-mae", "-1", status=1))
        # A stale ab_tool omitting worst_tile_mae must fail loudly instead of silently passing --fail-tile-mae.
        stale = [dict(schema="alamo.ab_diff", version=1, width=200, height=16,
                      full=dict(mae=0, rmse=0, max_delta=0, pct_above=0, ssim=1),
                      rois={}, probes=[], crops=[], heatmap="heatmap.png",
                      overview="overview.png", composite="composite.png")]
        with patch.object(ab_compare, "_diff_batch", return_value=stale):
            stale_out = self.compare(retail, port, "--fail-tile-mae", "0", status=1)
        self.assertIn("worst_tile_mae", stale_out)

    def test_thread_parity_threshold_and_nonzero_warning(self):
        retail = self.session("retail", "retail")
        inline = self.session("inline", "port", sim_thread="inline")
        dedicated = self.session("dedicated", "port", sim_thread="dedicated")
        self.snap(retail, "battle", 0)
        self.snap(inline, "battle", 60)
        self.snap(dedicated, "battle", 66)  # small diff vs inline (MAE = 2), large vs retail (MAE = 22)

        tool = ab.video_tool("ab_tool")
        comparisons = [
            ("retail vs inline", retail, inline),
            ("retail vs dedicated", retail, dedicated),
            ("inline vs dedicated", inline, dedicated),
        ]

        # Without --fail-thread-mae, retail --fail-mae 25 passes, but inline-vs-dedicated emits a warning.
        opts_warn = ab.parse(["ab", "compare", str(retail), str(inline), "--fail-mae", "25"])
        log_warn = io.StringIO()
        with redirect_stdout(log_warn), redirect_stderr(log_warn):
            code = ab_compare.compare(opts_warn, tool, self.root / "reports", comparisons)
        self.assertEqual(code, 0, log_warn.getvalue())
        self.assertIn("thread parity MAE", log_warn.getvalue())

        # With --fail-mae 25 --fail-thread-mae 0, retail passes but inline-vs-dedicated fails.
        opts_fail = ab.parse(["ab", "compare", str(retail), str(inline),
                              "--fail-mae", "25", "--fail-thread-mae", "0"])
        log_fail = io.StringIO()
        with redirect_stdout(log_fail), redirect_stderr(log_fail):
            code = ab_compare.compare(opts_fail, tool, self.root / "reports", comparisons)
        self.assertEqual(code, 1, log_fail.getvalue())
        self.assertIn("thread parity MAE", log_fail.getvalue())

        # Direct port-to-port compare with distinct sim_thread uses --fail-thread-mae independently of --fail-mae.
        self.compare(inline, dedicated, "--fail-mae", "0", "--fail-thread-mae", "5", status=0)
        self.compare(inline, dedicated, "--fail-mae", "25", "--fail-thread-mae", "1", status=1)

    def test_unsettled_sidecar_warnings(self):
        retail = self.session("retail", "retail")
        port = self.session("port")
        self.snap(retail, "menu")
        self.snap(port, "menu").with_suffix(".meta.json").write_text(json.dumps(dict(
            settled=False, pending_pipelines=2, translation_pending=1, pending_assets=3,
        )))
        out = self.compare(retail, port)
        report, = (self.root / "reports").iterdir()
        md = (report / "report.md").read_text(encoding="utf-8")
        html = (report / "report.html").read_text(encoding="utf-8")
        for text in (out, md, html):
            for token in ("unsettled", "settled=false", "pending_pipelines=2",
                          "translation_pending=1", "pending_assets=3"):
                self.assertIn(token, text)

        # Clean settled sidecar produces no unsettled warning.
        retail2 = self.session("retail2", "retail")
        port2 = self.session("port2")
        self.snap(retail2, "menu")
        self.snap(port2, "menu").with_suffix(".meta.json").write_text(json.dumps(dict(
            settled=True, pending_pipelines=0, translation_pending=0, pending_assets=0,
        )))
        clean_out = self.compare(retail2, port2)
        self.assertNotIn("unsettled", clean_out)

    def test_report_json_schema_metrics_thresholds_and_statuses(self):
        retail = self.session("retail", "retail", git_sha="aaa111")
        port = self.session("port", git_sha="bbb222")
        self.snap(retail, "clean", 0)
        self.snap(port, "clean", 0)
        self.snap(retail, "warned", 0)
        self.snap(port, "warned", 0).with_suffix(".meta.json").write_text(json.dumps(dict(settled=False)))
        self.snap(retail, "failed", 0)
        self.snap(port, "failed", 60)
        self.snap(retail, "badsize", width=32)
        self.snap(port, "badsize", width=16)

        out = self.compare(
            retail, port,
            "--roi", "hud:0,0,4,4",
            "--ignore-roi", "skip:12,12,4,4",
            "--probe", "center:0.5,0.5",
            "--fail-mae", "10",
            "--fail-tile-mae", "50",
            "--fail-ssim", "0.5",
            status=1,
        )
        report, = (self.root / "reports").iterdir()
        json_path = report / "report.json"
        self.assertTrue(json_path.is_file())
        self.assertIn(str(json_path), out)

        doc = json.loads(json_path.read_text(encoding="utf-8"))
        self.assertEqual(doc["schema"], "alamo.ab_report")
        self.assertEqual(doc["version"], 1)
        self.assertIsInstance(doc["generated_at"], str)
        self.assertTrue(doc["failed"])
        self.assertIsNone(doc["compared_against"])
        self.assertEqual(doc["thresholds"], {
            "threshold": 10,
            "fail_mae": 10.0,
            "fail_ssim": 0.5,
            "fail_tile_mae": 50.0,
            "fail_thread_mae": None,
            "ignore_roi": ["skip:12,12,4,4"],
        })
        self.assertEqual(len(doc["sections"]), 1)
        sec = doc["sections"][0]
        self.assertEqual(sec["title"], "")
        self.assertTrue(sec["failed"])
        self.assertEqual(Path(sec["baseline_dir"]), retail)
        self.assertEqual(Path(sec["port_dir"]), port)
        self.assertIn("aaa111", sec["revision"])
        self.assertIn("bbb222", sec["revision"])

        by_label = {shot["label"]: shot for shot in sec["shots"]}
        self.assertEqual(set(by_label), {"clean", "warned", "failed", "badsize"})
        self.assertEqual(by_label["clean"]["status"], "pass")
        self.assertEqual(by_label["clean"]["key"], ["clean", 1])
        self.assertEqual(by_label["clean"]["warnings"], [])
        self.assertEqual(by_label["clean"]["width"], 16)
        self.assertEqual(by_label["clean"]["height"], 16)
        self.assertIn("hud", by_label["clean"]["rois"])
        self.assertEqual(len(by_label["clean"]["probes"]), 1)
        self.assertIsNone(by_label["clean"]["delta"])

        self.assertEqual(by_label["warned"]["status"], "warn")
        self.assertTrue(any("unsettled" in w for w in by_label["warned"]["warnings"]))

        self.assertEqual(by_label["failed"]["status"], "fail")
        self.assertGreater(by_label["failed"]["full"]["mae"], 10.0)
        self.assertTrue(any("MAE" in w for w in by_label["failed"]["warnings"]))
        self.assertTrue(by_label["failed"]["crops"])

        self.assertEqual(by_label["badsize"]["status"], "fail")
        self.assertIsNone(by_label["badsize"]["full"])
        self.assertNotIn("error", by_label["badsize"])
        self.assertTrue(any("32x16" in w for w in by_label["badsize"]["warnings"]))

    def test_interactive_report_html_structure_summary_matrix_and_inline_warnings(self):
        retail = self.session("retail", "retail")
        port = self.session("port")
        self.snap(retail, "clean", 0)
        self.snap(port, "clean", 0)
        self.snap(retail, '<hud>&"1"', 0).with_suffix(".meta.json").write_text(json.dumps(dict(fog_of_war=True)))
        self.snap(port, '<hud>&"1"', 60).with_suffix(".meta.json").write_text(
            json.dumps(dict(fog_of_war=False, settled=False))
        )

        self.compare(retail, port, "--fail-mae", "10", status=1)
        report, = (self.root / "reports").iterdir()
        html = (report / "report.html").read_text(encoding="utf-8")

        # Summary matrix appears before shot cards and links to stable shot anchor IDs.
        matrix_pos = html.index('<table class="summary-matrix">')
        card1_pos = html.index('id="shot-0001"')
        card2_pos = html.index('id="shot-0002"')
        self.assertLess(matrix_pos, card1_pos)
        self.assertLess(card1_pos, card2_pos)
        self.assertIn('href="#shot-0001"', html)
        self.assertIn('href="#shot-0002"', html)
        self.assertIn("badge-pass", html)
        self.assertIn("badge-fail", html)
        self.assertIn("&lt;hud&gt;&amp;&quot;1&quot;", html)
        self.assertNotIn('<hud>&"1"', html)

        # Interactive wipe/flicker/1:1 zoom controls, keyboard handler, and static img fallbacks.
        for token in (
            'class="ab-viewer"',
            'class="ab-slider" type="range" min="0" max="100" value="50"',
            'data-mode="wipe"',
            'data-mode="a"',
            'data-mode="b"',
            'data-mode="diff"',
            'data-action="flicker"',
            'data-action="zoom"',
            "clip-path:inset(0 0 0 var(--wipe,50%))",
            "keydown",
            "toggleFlicker",
            "toggleZoom",
            "overview.png",
            "heatmap.png",
            "crop-1.png",
        ):
            self.assertIn(token, html)

        # Offline self-contained: no external script/stylesheet URLs.
        self.assertNotIn("http://", html)
        self.assertNotIn("https://", html)

        # Per-shot warnings render inline inside the failing shot's card, not in the clean shot's card.
        card1_html = html[card1_pos:card2_pos]
        card2_html = html[card2_pos:]
        self.assertNotIn("shot-warnings", card1_html)
        self.assertIn("shot-warnings", card2_html)
        self.assertIn("fog_of_war", card2_html)
        self.assertIn("settled=false", card2_html)

        # Asset URL helper handles relative paths under build/ab and external file:// URIs safely.
        rel_url = ab_compare._asset_url(report, port / "port-0.png")
        self.assertTrue(rel_url.startswith("../../port/"))
        with tempfile.TemporaryDirectory() as other_tmp:
            external = Path(other_tmp) / "shot #1.png"
            external.touch()
            uri = ab_compare._asset_url(report, external)
            self.assertTrue(uri.startswith("file:///"))
            self.assertIn("%20%231.png", uri)

    def test_compare_report_regression_deltas_and_validation(self):
        # Run 1 baseline report.
        r1 = self.session("r1", "retail")
        p1 = self.session("p1")
        self.snap(r1, "improved", 0)
        self.snap(p1, "improved", 60)   # MAE = 20
        self.snap(r1, "regressed", 0)
        self.snap(p1, "regressed", 0)   # MAE = 0
        self.snap(r1, "unchanged", 0)
        self.snap(p1, "unchanged", 30)  # MAE = 10
        self.compare(r1, p1)
        prev_report = sorted((self.root / "reports").iterdir())[-1] / "report.json"

        # Run 2 compared against Run 1.
        r2 = self.session("r2", "retail")
        p2 = self.session("p2")
        self.snap(r2, "improved", 0)
        self.snap(p2, "improved", 15)   # MAE = 5  (delta = -15)
        self.snap(r2, "regressed", 0)
        self.snap(p2, "regressed", 45)  # MAE = 15 (delta = +15)
        self.snap(r2, "unchanged", 0)
        self.snap(p2, "unchanged", 30)  # MAE = 10 (delta = 0)
        self.snap(r2, "brand_new", 0)
        self.snap(p2, "brand_new", 0)   # no match -> new
        out = self.compare(r2, p2, "--compare-report", str(prev_report))
        self.assertIn("1 regressed, 1 improved, 1 unchanged, 1 new", out)

        curr_dir = sorted((self.root / "reports").iterdir())[-1]
        doc = json.loads((curr_dir / "report.json").read_text(encoding="utf-8"))
        self.assertEqual(doc["compared_against"], str(prev_report.resolve()))
        shots = {s["label"]: s for s in doc["sections"][0]["shots"]}

        self.assertEqual(shots["improved"]["delta"]["status"], "improved")
        self.assertAlmostEqual(shots["improved"]["delta"]["mae_delta"], -15.0, places=5)
        self.assertAlmostEqual(shots["improved"]["delta"]["worst_tile_mae_delta"], -15.0, places=5)
        self.assertGreater(shots["improved"]["delta"]["ssim_delta"], 0.0)

        self.assertEqual(shots["regressed"]["delta"]["status"], "regressed")
        self.assertAlmostEqual(shots["regressed"]["delta"]["mae_delta"], 15.0, places=5)
        self.assertAlmostEqual(shots["regressed"]["delta"]["worst_tile_mae_delta"], 15.0, places=5)
        self.assertLess(shots["regressed"]["delta"]["ssim_delta"], 0.0)

        self.assertEqual(shots["unchanged"]["delta"]["status"], "unchanged")
        self.assertAlmostEqual(shots["unchanged"]["delta"]["mae_delta"], 0.0, places=9)
        self.assertAlmostEqual(shots["unchanged"]["delta"]["worst_tile_mae_delta"], 0.0, places=9)

        self.assertIsNone(shots["brand_new"]["delta"])

        html = (curr_dir / "report.html").read_text(encoding="utf-8")
        md = (curr_dir / "report.md").read_text(encoding="utf-8")
        for token in ("Δ MAE", "Δ Tile MAE", "delta-improved", "delta-regressed", "delta-unchanged", "delta-new"):
            self.assertIn(token, html)
        for token in ("Δ MAE", "Δ Tile MAE", "improved", "regressed", "unchanged", "new", "Delta vs "):
            self.assertIn(token, md)

        # Fallback unique-label matching across differing section titles, and refusal on ambiguous multi-section label.
        tool = ab.video_tool("ab_tool")
        opts = ab.parse(["ab", "compare", str(r2), str(p2), "--compare-report", str(prev_report)])
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            rc = ab_compare.compare(opts, tool, self.root / "reports", [("renamed section", r2, p2)])
        self.assertEqual(rc, 0)
        renamed_doc = json.loads((sorted((self.root / "reports").iterdir())[-1] / "report.json").read_text(encoding="utf-8"))
        renamed_shots = {s["label"]: s for s in renamed_doc["sections"][0]["shots"]}
        self.assertEqual(renamed_shots["improved"]["delta"]["status"], "improved")
        self.assertEqual(renamed_shots["improved"]["delta"]["prev_section"], "")

        # Multi-section report with duplicate label "unchanged" across sections (including when one errored
        # with full=None) must not ambiguously match across sections.
        multi_prev = self.root / "multi_prev.json"
        multi_prev.write_text(json.dumps({
            "schema": "alamo.ab_report",
            "version": 1,
            "sections": [
                {"title": "sec A", "shots": [{"label": "unchanged", "full": None}]},
                {"title": "sec B", "shots": [{"label": "unchanged", "full": {"mae": 9.0, "ssim": 0.5}}]},
            ],
        }), encoding="utf-8")
        self.compare(r2, p2, "--compare-report", str(multi_prev))
        ambig_doc = json.loads((sorted((self.root / "reports").iterdir())[-1] / "report.json").read_text(encoding="utf-8"))
        ambig_shots = {s["label"]: s for s in ambig_doc["sections"][0]["shots"]}
        self.assertIsNone(ambig_shots["unchanged"]["delta"])

        # Same-section errored shot (sec A has full=None) must not fall back to sec B's valid metrics either.
        opts_sec_a = ab.parse(["ab", "compare", str(r2), str(p2), "--compare-report", str(multi_prev)])
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            rc = ab_compare.compare(opts_sec_a, tool, self.root / "reports", [("sec A", r2, p2)])
        self.assertEqual(rc, 0)
        sec_a_doc = json.loads((sorted((self.root / "reports").iterdir())[-1] / "report.json").read_text(encoding="utf-8"))
        sec_a_shots = {s["label"]: s for s in sec_a_doc["sections"][0]["shots"]}
        self.assertIsNone(sec_a_shots["unchanged"]["delta"])

        # Errored shot in current run with --compare-report renders em-dash in summary matrix delta cells, not "new".
        r_err = self.session("r_err", "retail")
        p_err = self.session("p_err")
        self.snap(r_err, "bad", width=32)
        self.snap(p_err, "bad", width=16)
        self.compare(r_err, p_err, "--compare-report", str(prev_report), status=1)
        err_html = (sorted((self.root / "reports").iterdir())[-1] / "report.html").read_text(encoding="utf-8")
        matrix_start = err_html.index('<table class="summary-matrix">')
        matrix_html = err_html[matrix_start:err_html.index("</table>", matrix_start)]
        self.assertNotIn("delta-new", matrix_html)
        self.assertIn("<td>—<td>—", matrix_html)

        # Markdown delta summary uses folder name rather than leaking full local path.
        self.assertNotIn(str(prev_report.resolve()), md)
        self.assertIn(prev_report.parent.name, md)

        # Invalid --compare-report inputs fail loudly.
        self.assertIn("--compare-report", self.compare(r2, p2, "--compare-report", str(self.root / "missing.json"), status=1))
        for name, content in (
            ("bad_json.json", "{not json"),
            ("bad_schema.json", json.dumps({"schema": "other", "version": 1, "sections": []})),
            ("bad_version.json", json.dumps({"schema": "alamo.ab_report", "version": 2, "sections": []})),
            ("bool_version.json", json.dumps({"schema": "alamo.ab_report", "version": True, "sections": []})),
            ("bad_sections.json", json.dumps({"schema": "alamo.ab_report", "version": 1, "sections": "nope"})),
            ("bad_shot.json", json.dumps({"schema": "alamo.ab_report", "version": 1,
                                          "sections": [{"title": "", "shots": [{}]}]})),
        ):
            bad = self.root / name
            bad.write_text(content, encoding="utf-8")
            self.assertIn("--compare-report", self.compare(r2, p2, "--compare-report", str(bad), status=1))
