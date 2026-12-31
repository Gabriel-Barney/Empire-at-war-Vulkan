"""Motion sequences share the session and reference formats used by live A/B runs."""

from contextlib import redirect_stdout
import io
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import ab
import ab_refs
from ab_win32 import png


class VideoTests(unittest.TestCase):
    def test_anchor_alignment_scaled_output_and_promotion(self):
        def grab(cmd, **kwargs):
            self.assertEqual(cmd[3:], ["--indexed", "--width", "4", "12.4000000", "43.4000000", "58.4000000"])
            for i in range(3):
                (Path(cmd[2]) / f"frame-{i}.png").write_bytes(png((0, 0, 4, 2), bytes(32)))
            return subprocess.CompletedProcess(cmd, 0, "video 8x4, 90.00 s -> frames 4x2\n"
                                               "frame 0 124000000\nframe 1 434100000\nframe 2 584000000\n")

        with tempfile.TemporaryDirectory() as tmp, redirect_stdout(io.StringIO()):
            root = Path(tmp)
            (root / "Data").mkdir()
            video = root / "clip.mp4"
            video.touch()
            args = ["ab", "extract-video", str(video), "--side", "retail", "--mod", "vanilla",
                    "--anchor", "12.4", "--offsets", "0,31,46", "--labels", "t0,wide,close", "--width", "4",
                    "--foc-dir", str(root)]
            with (patch.object(ab, "RUNS", str(root / "runs")),
                  patch.dict(os.environ, ALAMO_AB_REF_DIR=str(root / "store")),
                  patch.object(ab, "video_tool", return_value=root / "framegrab.exe"),
                  patch("subprocess.run", side_effect=grab),
                  patch("ab_refs._git", side_effect=["a" * 40, ""])):
                self.assertEqual(ab.main(ab.parse(args)), 0)
                run, = (root / "runs").iterdir()
                session = json.loads((run / "session.json").read_text())
                self.assertEqual(session["extraction_sha"], "a" * 40)
                self.assertIsNone(session["git_sha"])
                self.assertEqual(session["source_size"], [8, 4])
                self.assertEqual(session["monitor"]["width"], 4)
                self.assertIsNone(session["video_options"])
                shots = [json.loads(line) for line in (run / "snaps.jsonl").read_text().splitlines()]
                self.assertEqual([shot["label"] for shot in shots], ["t0", "wide", "close"])
                self.assertEqual([shot["video_seconds"] for shot in shots], [12.4, 43.41, 58.4])
                self.assertTrue(all(shot["session_id"] == session["session_id"] for shot in shots))
                ab_refs.refs("promote", run, "sequence")
                self.assertEqual(len(list((root / "store").rglob("*.png"))), 3)
            port = root / "runs" / run.name
            (port / "session.json").write_text(json.dumps(session | {"game": "port"}))
            with (patch.object(ab, "RUNS", str(root / "runs")),
                  patch.dict(os.environ, ALAMO_AB_REF_DIR=str(root / "store"))):
                self.assertEqual(ab.main(ab.parse(["ab", "compare", "sequence", str(port), "--fail-mae", "0"])), 0)
            report, = (root / "runs/reports").glob("*/report.md")
            for label in ["t0", "wide", "close"]:
                self.assertIn(f"| {label} |", report.read_text(encoding="utf-8"))

    def test_native_burst_keeps_capture_times_and_region_changes(self):
        from unittest.mock import MagicMock
        from types import SimpleNamespace
        with tempfile.TemporaryDirectory() as tmp, redirect_stdout(io.StringIO()):
            run = Path(tmp)
            window = SimpleNamespace(hwnd=12, pid=34)
            output = dict(schema="alamo.ab_capture", version=1, epoch_ms=1234, path="frame.png",
                          rect=[0, 0, 8, 4], backend="dxgi",
                          roi_mae=12.8, roi_changed=True, preview="small.png")
            process = MagicMock()
            process.__enter__.return_value = process
            process.stdout = [json.dumps(output)]
            process.wait.return_value = 0
            args = ab.parse(["ab", "snap", "--label", "icon", "--every", "0.1", "--count", "5",
                             "--watch-roi", "1,2,3,1", "--change-threshold", "5", "--preview-width", "4"])
            with patch("subprocess.Popen", return_value=process) as launch:
                ab.native_snap(args, Path("ab_tool.exe"), window, run, run / "shots")
            cmd = launch.call_args.args[0]
            self.assertIn("--guard", cmd)
            self.assertEqual(cmd[cmd.index("--pid") + 1], "34")
            self.assertEqual(cmd[cmd.index("--watch-roi") + 1], "1,2,3,1")
            snap = json.loads((run / "snaps.jsonl").read_text())
            self.assertEqual(snap["label"], "icon")
            self.assertEqual(snap["time"], "1970-01-01T00:00:01.234+00:00")
            self.assertEqual(snap["roi_mae"], 12.8)
            self.assertEqual(Path(snap["preview"]), Path("shots/small.png"))
