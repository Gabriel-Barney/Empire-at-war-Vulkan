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
import measure_frame_costs as costs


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

    def test_only_exclusive_movable_work_leaves_the_frame(self):
        tick = dict(wall=15, wait=2, ticked=1, logic=4, capture=1, hud_copy=0.5, post_tick=3)
        self.assertEqual(costs.adjusted(tick), 8)  # includes the copy and retained post-tick work
        self.assertEqual(costs.adjusted(dict(tick, ticked=0)), 13)

    def test_planned_rank_bounds_and_stop(self):
        self.assertEqual(costs.interval(list(reversed(range(10)))), [1, 8])
        self.assertEqual(costs.interval(list(range(20))), [4, 15])
        self.assertEqual(costs.decision([11] * 10, 3), "pass")
        self.assertEqual(costs.decision([11] * 10, 11), "miss")
        self.assertEqual(costs.decision([5, 15] * 5, 2), "continue")
        self.assertEqual(costs.decision([5, 15] * 10, 2), "inconclusive")

    def test_cold_completion_cannot_outlive_its_model(self):
        trace = ("stream_model A request at_us 1\nstream_model A ready at_us 2\nstream_model A retire at_us 3\n"
                 "stream_result shader 1 ready owner B\nstream_result particle 1 ready owner C\n"
                 "stream_retire shader B\nstream_retire particle C\n")
        loads = dict(shader=[1], model=[1], particle=[1])
        self.assertEqual(costs.residency(trace, loads)["model"], 1)
        for bad in (trace.replace("A ready", "A failed"), trace + "stream_model A ready at_us 4\n",
                    trace.replace("retire", "request"), trace.replace("particle 1 ready", "particle 1 failed"),
                    trace.replace("stream_retire shader B\n", ""), trace.replace("owner C", "owner D"),
                    "stream_retire particle C\n" + trace,
                    "stream_retire particle C\n" + trace.replace("stream_retire particle C\n", "")):
            with self.assertRaises(ValueError):
                costs.residency(bad, loads)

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
    for mode in ("serial", "isolated"):
        result = reference.run(out, game, scene, mode, binary, validate=True, workers=4,
                               extra=["--bench-frame-policy", mode, "--bench-stream-trace"], cache=out / (mode + "-cache"))
        costs.validate_policy(out / (mode + ".log"), mode, tuple(map(int, result["workers"])), 2, True)
        costs.frames(out / (mode + ".json.frames.csv"), True)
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
