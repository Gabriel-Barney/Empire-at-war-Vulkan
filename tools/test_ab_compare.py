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
