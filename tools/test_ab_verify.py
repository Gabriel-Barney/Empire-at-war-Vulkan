"""Run hidden verification with a fake game, the reference store and real native image comparisons."""
from contextlib import ExitStack, redirect_stderr, redirect_stdout
import io
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import ab
import ab_refs
from ab_win32 import Monitor, png


class VerifyTests(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.root = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        stack.enter_context(patch.object(ab, "RUNS", str(self.root)))
        stack.enter_context(patch.dict(os.environ, ALAMO_AB_REF_DIR=str(self.root / "refs"),
                                      ALAMO_TEST_SLOT_DIR=str(self.root / "slots"), ALAMO_FOC_DATA=str(self.root)))
        stack.enter_context(patch("ab_win32.processes", return_value={}))
        stack.enter_context(patch("ab_refs.retail_settings", return_value={"WindowWidth": 16, "WindowHeight": 16}))
        stack.enter_context(patch("ab_refs._git", return_value=""))
        (self.root / "Data").mkdir()
        retail = self.root / "retail"
        retail.mkdir()
        self.exe = self.root / "alamo_game.exe"
        self.exe.touch()
        monitor = Monitor(1, "display", 0, 0, 16, 16, 96, True)
        ab_refs.write_session(retail, "retail", self.exe, self.root, [], monitor, None, None, None, owned=True)
        image = retail / "menu.png"
        self.png = png((0, 0, 16, 16), bytes(16 * 16 * 4))
        image.write_bytes(self.png)
        ab_refs.record_snap(retail, image, "now", "menu", (0, 0, 16, 16))
        with redirect_stdout(io.StringIO()):
            ab_refs.refs("promote", retail, "menu")
        self.calls = []

    def game(self, command, log, timeout):
        def value(flag):
            return command[command.index(flag) + 1]
        mode = value("--sim-thread")
        self.calls.append(mode)
        for flag in ("--developer", "--hidden", "--no-intro", "--ab-script", "--video-options"):
            self.assertIn(flag, command)
        self.assertEqual(value("--audio"), "off")
        self.assertEqual(value("--width"), "16")
        self.assertEqual(value("--seed"), "1")
        path = Path(value("--png-dir")) / "menu_port.png"
        path.parent.mkdir(exist_ok=True)
        path.write_bytes(self.png)
        meta = dict(sim_thread=mode, resolution=dict(width=16, height=16),
                    environment="night" if mode == "dedicated" else "day", fog_of_war=mode == "inline")
        path.with_suffix(".meta.json").write_text(json.dumps(meta))

    def verify(self, scenario, *flags, code=0):
        output = io.StringIO()
        with redirect_stderr(output), redirect_stdout(output), patch("ab_verify.run_game", self.game):
            status = ab.main(ab.parse(["ab", "verify", str(scenario), "--port-exe", str(self.exe), *flags]))
        self.assertEqual(status, code, output.getvalue())
        return output.getvalue()

    def test_one_scenario(self):
        self.verify("menu")
        self.assertEqual(self.calls, ["inline"])
        md, = self.root.glob("reports/*/report.md")
        self.assertIn("menu_port.png", md.read_text(encoding="utf-8"))

    def test_dedicated_only(self):
        self.verify("menu", "--sim-thread", "dedicated")
        self.assertEqual(self.calls, ["dedicated"])

    def test_both_threads_and_recipe_path(self):
        recipe = self.root / "capture.json"
        recipe.write_text(json.dumps(dict(schema="alamo.ab-script", version=1, scenario="menu",
                                          steps=[dict(action="shot", label="menu")])))
        self.verify(recipe, "--both-threads", "--fail-mae", "0")
        self.assertEqual(self.calls, ["inline", "dedicated"])
        folder, = (self.root / "reports").iterdir()
        for suffix in ("md", "html"):
            report = (folder / ("report." + suffix)).read_text(encoding="utf-8")
            for note in ("retail vs inline", "retail vs dedicated", "inline vs dedicated", "day vs night",
                         "fog_of_war", "menu_port.png"):
                self.assertIn(note, report)
        self.assertEqual(len(list(folder.rglob("overview.png"))), 3)

    def test_stale_reference_refused_before_launch(self):
        (self.root / "Data" / "changed.xml").write_text("<changed/>")
        self.assertIn("fingerprint", self.verify("menu", code=1))
        self.assertFalse(self.calls)

    def test_pretend_success_without_a_shot_fails(self):
        self.game = lambda *args: None
        self.assertIn("menu_port", self.verify("menu", code=1))

    def test_both_threads_overlaps_inline_diff_with_dedicated_run(self):
        import ab_compare

        started = []
        seen_during_dedicated = []
        batch_job_counts = []
        real_start = ab_compare.start_section_diff
        real_batch = ab_compare._diff_batch
        base_game = self.game

        def spy_start(a, tool, report, index, title, baseline, port):
            started.append((index, title))
            return real_start(a, tool, report, index, title, baseline, port)

        def spy_batch(tool, jobs):
            batch_job_counts.append(len(jobs))
            return real_batch(tool, jobs)

        def observing_game(command, log, timeout):
            mode = command[command.index("--sim-thread") + 1]
            if mode == "dedicated":
                seen_during_dedicated.extend(started)
            return base_game(command, log, timeout)

        self.game = observing_game
        with (patch.object(ab_compare, "start_section_diff", side_effect=spy_start),
              patch.object(ab_compare, "_diff_batch", side_effect=spy_batch)):
            self.verify("menu", "--both-threads")
        self.assertEqual(seen_during_dedicated, [(1, "retail vs inline")])
        # Final compare only diffs retail-vs-dedicated and inline-vs-dedicated, never recomputing retail-vs-inline.
        self.assertEqual(batch_job_counts, [2])
        folder, = (self.root / "reports").iterdir()
        self.assertEqual(len(list(folder.rglob("overview.png"))), 3)

    def test_both_threads_cancels_overlapped_diff_when_dedicated_fails(self):
        import subprocess
        import sys
        import ab_compare

        spawned = []
        real_popen = ab_compare.subprocess.Popen
        base_game = self.game

        def slow_popen(*args, **kwargs):
            proc = real_popen(
                [sys.executable, "-I", "-c", "import time; time.sleep(30)"],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                encoding="utf-8",
                creationflags=subprocess.CREATE_NO_WINDOW,
            )
            spawned.append(proc)
            return proc

        def failing_dedicated(command, log, timeout):
            mode = command[command.index("--sim-thread") + 1]
            if mode == "dedicated":
                self.assertEqual(len(spawned), 1)
                self.assertIsNone(spawned[0].poll())
                raise RuntimeError("dedicated crashed")
            return base_game(command, log, timeout)

        self.game = failing_dedicated
        with patch.object(ab_compare.subprocess, "Popen", side_effect=slow_popen):
            output = self.verify("menu", "--both-threads", code=1)
        self.assertIn("dedicated crashed", output)
        self.assertEqual(len(spawned), 1)
        self.assertIsNotNone(spawned[0].poll())
        self.assertEqual(list((self.root / "reports").iterdir()), [])

    def test_both_threads_queries_git_revision_once(self):
        from unittest.mock import call

        sha = "b" * 40
        with patch("ab_refs._git", side_effect=[sha, ""]) as git_mock:
            self.verify("menu", "--both-threads")
        self.assertEqual(git_mock.call_args_list, [call("rev-parse", "HEAD"), call("status", "--porcelain")])
        sessions = [json.loads(p.read_text(encoding="utf-8"))
                    for p in self.root.glob("*-*/session.json")]
        self.assertEqual(len(sessions), 2)
        for run in sessions:
            self.assertEqual((run["git_sha"], run["dirty"]), (sha, False))


if __name__ == "__main__":
    unittest.main()
