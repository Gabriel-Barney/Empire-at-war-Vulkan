"""Synthetic checks and a separate rendered replay of the light skirmish."""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import space_reference as reference


class ReferenceTests(unittest.TestCase):
    def test_waits_are_removed_per_frame_before_ranking(self):
        frames = [{"wall": 102, "wait": 100}] * 98 + [{"wall": 5, "wait": 1}, {"wall": 7, "wait": 0}]
        self.assertEqual(reference.cpu_p99(frames), 4)

    def test_pair_order_does_not_flip_the_denominator(self):
        result = reference.paired([10, 20, 10, 10, 10], [11, 19, 10, 7, 12])
        self.assertEqual(result["percent"], [-10, 5, 0, 30, -20])
        self.assertEqual(result["ms"], [-1, 1, 0, 3, -2])
        self.assertEqual(result["noise_percent"], 10)

    def test_warmup_ends_after_all_frames_of_tick_60(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "frames.csv"
            report = {"start_tick": 100, "end_tick": 161, "frames": 63, "gpu_frames": 63}
            rows = [f"{i},{100+i},1,100,1,1,2,1" for i in range(1, 61)]
            rows += ["61,160,0,100,1,1,0,0", "62,161,1,6,2,1,3,1", "63,161,0,3,1,1,0,0"]
            path.write_text("frame,tick,ticked,wall,wait,gpu,sim,post_tick\n" + "\n".join(rows))
            result = reference.summarize(path, report)
            self.assertEqual((result["frames"], result["cpu_p99"]), (2, 4))
            report["gpu_frames"] = 62
            with self.assertRaises(ValueError):
                reference.summarize(path, report)

    def test_missing_or_changed_crc_is_rejected(self):
        full = ["63 a", "64 b", "65 c", "66 d"]
        reference.check_crc(full, ["63 a", "64 b", "66 d"], 64)
        for bad in (["63 a", "66 d"], ["63 a", "64 x", "66 d"], full[:-1]):
            with self.assertRaises(ValueError):
                reference.check_crc(full, bad, 64)


def replay(binary, out):
    game = Path(os.environ["ALAMO_FOC_DATA"])
    out.mkdir(parents=True, exist_ok=True)
    scene = out / "space_light.abench"
    shutil.copyfile(reference.HERE / scene.name, scene)
    reference.run(out, game, scene, "space_light-make", binary, make=True, validate=True)
    reference.run(out, game, scene, "one-worker", binary, validate=True, profile=True, workers=1)
    (out / "blocked.json.frames.csv").mkdir(exist_ok=True)
    try:
        reference.run(out, game, scene, "blocked", binary, validate=True)
    except subprocess.CalledProcessError as error:
        report = json.loads((out / "blocked.json").read_bytes())
        if error.returncode != 1 or report["result"] != "failed" or report["error"] != "cannot write live_space samples":
            raise
    else:
        raise AssertionError("benchmark accepted a missing trace")


if __name__ == "__main__" and sys.argv[1:2] == ["--replay"]:
    replay(Path(sys.argv[2]), Path(sys.argv[3]))
elif __name__ == "__main__":
    unittest.main()
