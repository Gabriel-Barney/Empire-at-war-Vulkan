"""Motion sequences share the session and reference formats used by live A/B runs."""

from contextlib import nullcontext, redirect_stdout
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
    def _run_extract(self, root: Path, grab, extra_args: list[str], *, git_sha: str = "a" * 40,
                     extra_env: dict[str, str] | None = None, stderr: io.StringIO | None = None) -> int:
        (root / "Data").mkdir(exist_ok=True)
        video = root / "clip.mp4"
        video.touch()
        args = ["ab", "extract-video", str(video), "--side", "retail", "--mod", "vanilla",
                *extra_args, "--foc-dir", str(root)]
        with (redirect_stdout(io.StringIO()),
              patch("sys.stderr", stderr) if stderr is not None else nullcontext(),
              patch.object(ab, "RUNS", str(root / "runs")),
              patch.dict(os.environ, extra_env or {}),
              patch.object(ab, "video_tool", return_value=root / "framegrab.exe"),
              patch("subprocess.run", side_effect=grab),
              patch("ab_refs._git", side_effect=[git_sha, ""])):
            return ab.main(ab.parse(args))

    def test_anchor_alignment_scaled_output_and_promotion(self):
        def grab(cmd, **kwargs):
            self.assertEqual(cmd[3:], ["--indexed", "--width", "4", "12.4000000", "43.4000000", "58.4000000"])
            for i in range(3):
                (Path(cmd[2]) / f"frame-{i}.png").write_bytes(png((0, 0, 4, 2), bytes(32)))
            return subprocess.CompletedProcess(cmd, 0, "video 8x4, 90.00 s -> frames 4x2\n"
                                               "frame 0 124000000\nframe 1 434100000\nframe 2 584000000\n")

        with tempfile.TemporaryDirectory() as tmp, redirect_stdout(io.StringIO()):
            root = Path(tmp)
            rc = self._run_extract(root, grab, ["--anchor", "12.4", "--offsets", "0,31,46",
                                                "--labels", "t0,wide,close", "--width", "4"],
                                   extra_env=dict(ALAMO_AB_REF_DIR=str(root / "store")))
            self.assertEqual(rc, 0)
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
            with patch.dict(os.environ, ALAMO_AB_REF_DIR=str(root / "store")):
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

    def test_unsorted_and_close_offsets_preserve_indexed_mapping(self):
        # Simulate framegrab sorting timestamps chronologically while keeping original CLI indices,
        # and reusing a single decoded frame for duplicate / sub-frame-interval requests.
        expected_rgba = {
            0: bytes([200, 10, 20, 255] * 8),
            1: bytes([10, 200, 30, 255] * 8),
            2: bytes([40, 50, 210, 255] * 8),
            3: bytes([40, 50, 210, 255] * 8),
            4: bytes([90, 90, 90, 255] * 8),
        }

        def grab(cmd, **kwargs):
            self.assertEqual(cmd[3:], ["--indexed", "16.0000000", "10.0000000", "10.0400000", "10.0400000", "11.5000000"])
            for i, raw in expected_rgba.items():
                (Path(cmd[2]) / f"frame-{i}.png").write_bytes(png((0, 0, 4, 2), raw))
            stdout = (
                "video 4x2, 30.00 s -> frames 4x2\n"
                "frame 1 100000000\n"
                "frame 2 100500000\n"
                "frame 3 100500000\n"
                "frame 4 115000000\n"
                "frame 0 160000000\n"
            )
            return subprocess.CompletedProcess(cmd, 0, stdout)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rc = self._run_extract(root, grab, ["--anchor", "10", "--offsets", "6,0,0.04,0.04,1.5",
                                                "--labels", "late,first,close_a,close_b,mid"], git_sha="b" * 40)
            self.assertEqual(rc, 0)
            run, = (root / "runs").iterdir()
            shots = [json.loads(line) for line in (run / "snaps.jsonl").read_text().splitlines()]
            self.assertEqual([s["label"] for s in shots], ["late", "first", "close_a", "close_b", "mid"])
            self.assertEqual([s["requested_seconds"] for s in shots], [16.0, 10.0, 10.04, 10.04, 11.5])
            self.assertEqual([s["video_seconds"] for s in shots], [16.0, 10.0, 10.05, 10.05, 11.5])
            self.assertEqual([Path(s["path"]).name for s in shots], [f"frame-{i}.png" for i in range(5)])
            for i, s in enumerate(shots):
                self.assertEqual((run / s["path"]).read_bytes(), png((0, 0, 4, 2), expected_rgba[i]))

    def test_indexed_parsing_rejects_skipped_or_missing_frames_without_publishing(self):
        cases = [
            # Chronological stdout where index 0 was past the end and skipped.
            ("skipped", "video 4x2, 5.00 s -> frames 4x2\nframe 1 10000000\nskip 20.00 s: past the end\n", [1]),
            # Stdout reports both indices, but frame-1.png is missing on disk.
            ("missing_file", "video 4x2, 5.00 s -> frames 4x2\nframe 0 10000000\nframe 1 20000000\n", [0]),
        ]
        for name, stdout, written in cases:
            with self.subTest(case=name), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)

                def grab(cmd, **kwargs):
                    for i in written:
                        (Path(cmd[2]) / f"frame-{i}.png").write_bytes(png((0, 0, 4, 2), bytes(32)))
                    return subprocess.CompletedProcess(cmd, 0, stdout)

                rc = self._run_extract(root, grab, ["--anchor", "0", "--offsets", "20,1", "--labels", "past,ok"],
                                       stderr=io.StringIO())
                self.assertEqual(rc, 1)
                self.assertEqual(list((root / "runs").iterdir()), [])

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

    def test_single_shot_native_snap_omits_burst_flags(self):
        from unittest.mock import MagicMock
        from types import SimpleNamespace
        with tempfile.TemporaryDirectory() as tmp, redirect_stdout(io.StringIO()):
            run = Path(tmp)
            window = SimpleNamespace(hwnd=21, pid=42)
            output = dict(schema="alamo.ab_capture", version=1, epoch_ms=2500, path="capture_2500_42_0.png",
                          rect=[0, 0, 16, 12], backend="dxgi")
            process = MagicMock()
            process.__enter__.return_value = process
            process.stdout = [json.dumps(output)]
            process.wait.return_value = 0
            args = ab.parse(["ab", "snap", "--label", "hero"])
            with patch("subprocess.Popen", return_value=process) as launch:
                ab.native_snap(args, Path("ab_tool.exe"), window, run, run / "shots")
            cmd = launch.call_args.args[0]
            self.assertEqual(cmd, [Path("ab_tool.exe"), "capture", "--hwnd", "21", "--pid", "42",
                                   "--guard", "--out", run / "shots"])
            snap = json.loads((run / "snaps.jsonl").read_text())
            self.assertEqual((snap["label"], snap["backend"]), ("hero", "dxgi"))
            self.assertEqual(snap["time"], "1970-01-01T00:00:02.500+00:00")
