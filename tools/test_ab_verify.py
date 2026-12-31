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

    def verify_args(self, *args, code=0):
        output = io.StringIO()
        with redirect_stderr(output), redirect_stdout(output), patch("ab_verify.run_game", self.game):
            status = ab.main(ab.parse(["ab", "verify", *map(str, args), "--port-exe", str(self.exe)]))
        self.assertEqual(status, code, output.getvalue())
        return output.getvalue()

    def verify(self, scenario, *flags, code=0):
        return self.verify_args(scenario, *flags, code=code)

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

    def _promote_retail(self, name, shots, *, size=(16, 16), mods=()):
        w, h = size
        retail = self.root / f"retail-{name}-{w}x{h}-{'_'.join(mods) or 'vanilla'}"
        retail.mkdir(parents=True)
        monitor = Monitor(1, "display", 0, 0, w, h, 96, True)
        with patch("ab_refs.retail_settings", return_value={"WindowWidth": w, "WindowHeight": h}):
            ab_refs.write_session(retail, "retail", self.exe, self.root, list(mods), monitor, None, None, None, owned=True)
        for label, byte in shots.items():
            image = retail / f"{label}.png"
            image.write_bytes(png((0, 0, w, h), bytes([byte]) * (w * h * 4)))
            ab_refs.record_snap(retail, image, "now", label, (0, 0, w, h))
        with redirect_stdout(io.StringIO()):
            ab_refs.refs("promote", retail, name)

    def _write_recipe(self, name, steps, *, scenario=None):
        folder = self.root / "recipes"
        folder.mkdir(exist_ok=True)
        doc = dict(schema="alamo.ab-script", version=1, scenario=scenario or name, steps=steps)
        path = folder / f"{name}.json"
        path.write_text(json.dumps(doc), encoding="utf-8")
        return path

    def _install_script_game(self, pixel_for_label):
        launches = []

        def run(command, log, timeout):
            def value(flag):
                return command[command.index(flag) + 1]
            mode = value("--sim-thread")
            w, h = int(value("--width")), int(value("--height"))
            script_path = Path(value("--ab-script"))
            spec = json.loads(script_path.read_text(encoding="utf-8"))
            mods = [arg for arg in command[1:] if isinstance(arg, str) and arg.startswith(("MODPATH=", "STEAMMOD="))]
            launches.append(dict(mode=mode, width=w, height=h, mods=mods, script=spec, timeout=timeout))
            self.calls.append(mode)
            shots_dir = Path(value("--png-dir"))
            shots_dir.mkdir(exist_ok=True)
            for step in spec["steps"]:
                if step.get("action") != "shot":
                    continue
                label = step["label"]
                byte = pixel_for_label(label)
                path = shots_dir / f"{label}_port.png"
                path.write_bytes(png((0, 0, w, h), bytes([byte]) * (w * h * 4)))
                meta = dict(sim_thread=mode, resolution=dict(width=w, height=h),
                            environment="night" if mode == "dedicated" else "day")
                path.with_suffix(".meta.json").write_text(json.dumps(meta))

        self.game = run
        return launches

    def test_cli_requires_recipes_or_all_exclusively(self):
        self.assertIn("at least one", self.verify_args(code=1))
        self.assertIn("not both", self.verify_args("menu", "--all", code=1))
        self.assertFalse(self.calls)

    def test_multi_scenario_same_group_boots_once_per_mode(self):
        import ab_compare

        self._promote_retail("skirmish_a", {"menu": 0x40, "battle": 0xC0})
        self._write_recipe("skirmish_a", [
            {"action": "menu_wait"},
            {"action": "shot", "label": "menu"},
            {"action": "start_skirmish", "map": "Arena"},
            {"action": "shot", "label": "battle"},
        ])
        launches = self._install_script_game(
            lambda label: 0xC0 if label.endswith("__battle") else (0x40 if "skirmish_a" in label else 0x00)
        )
        started = []
        seen_during_dedicated = []
        real_start = ab_compare.start_section_diff
        base_game = self.game

        def spy_start(a, tool, report, index, title, baseline, port):
            started.append((index, title))
            return real_start(a, tool, report, index, title, baseline, port)

        def observing_game(command, log, timeout):
            if command[command.index("--sim-thread") + 1] == "dedicated":
                seen_during_dedicated.extend(started)
            return base_game(command, log, timeout)

        self.game = observing_game
        with patch.object(ab_compare, "start_section_diff", side_effect=spy_start):
            self.verify_args("menu", "skirmish_a", "--both-threads", "--fail-mae", "0")

        # One boot for inline and one boot for dedicated (not two per mode).
        self.assertEqual(self.calls, ["inline", "dedicated"])
        self.assertEqual(len(launches), 2)
        for launch in launches:
            actions = [s["action"] for s in launch["script"]["steps"]]
            self.assertIn("return_to_menu", actions)
            self.assertEqual(launch["timeout"], 360)
        self.assertEqual(seen_during_dedicated, [(1, "menu: retail vs inline"), (4, "skirmish_a: retail vs inline")])
        folder, = (self.root / "reports").iterdir()
        for suffix in ("md", "html"):
            report = (folder / ("report." + suffix)).read_text(encoding="utf-8")
            for heading in ("menu: retail vs inline", "menu: retail vs dedicated", "menu: inline vs dedicated",
                            "skirmish_a: retail vs inline", "skirmish_a: retail vs dedicated",
                            "skirmish_a: inline vs dedicated", "day vs night"):
                self.assertIn(heading, report)
        # 1 pair for menu x 3 sections + 2 pairs for skirmish_a x 3 sections = 9 overviews.
        self.assertEqual(len(list(folder.rglob("overview.png"))), 9)

    def test_multi_scenario_different_resolution_splits_boots(self):
        self._promote_retail("hires", {"vista": 0x80}, size=(32, 32))
        self._write_recipe("hires", [{"action": "menu_wait"}, {"action": "shot", "label": "vista"}])
        launches = self._install_script_game(lambda label: 0x80 if label == "vista" else 0x00)

        self.verify_args("menu", "hires", "--fail-mae", "0")
        self.assertEqual(self.calls, ["inline", "inline"])
        self.assertEqual([(item["width"], item["height"]) for item in launches], [(16, 16), (32, 32)])
        md, = self.root.glob("reports/*/report.md")
        text = md.read_text(encoding="utf-8")
        self.assertIn("menu: retail vs inline", text)
        self.assertIn("hires: retail vs inline", text)

    def test_multi_scenario_different_mod_stack_splits_boots(self):
        mod_dir = self.root / "Mods" / "Sub"
        (mod_dir / "Data").mkdir(parents=True)
        (mod_dir / "Data" / "mod.xml").write_text("<mod/>", encoding="utf-8")
        catalog = [dict(arg="MODPATH=Mods/Sub", root=str(mod_dir), version="1.0")]
        with patch("ab_refs._mod_catalog", return_value=catalog):
            self._promote_retail("modded", {"title": 0x20}, mods=["MODPATH=Mods/Sub"])
            self._write_recipe("modded", [{"action": "menu_wait"}, {"action": "shot", "label": "title"}])
            launches = self._install_script_game(lambda label: 0x20 if label == "title" else 0x00)
            self.verify_args("menu", "modded", "--fail-mae", "0")
        self.assertEqual(self.calls, ["inline", "inline"])
        self.assertEqual([item["mods"] for item in launches], [[], ["MODPATH=Mods/Sub"]])
        md, = self.root.glob("reports/*/report.md")
        text = md.read_text(encoding="utf-8")
        self.assertIn("menu: retail vs inline", text)
        self.assertIn("modded: retail vs inline", text)

    def test_all_discovers_only_valid_refs_with_recipes(self):
        self._promote_retail("alpha", {"shot_a": 0x55})
        self._write_recipe("alpha", [{"action": "menu_wait"}, {"action": "shot", "label": "shot_a"}])
        # Promoted reference without a recipe should be skipped silently by --all.
        self._promote_retail("orphan", {"shot_o": 0x11})
        # Stale reference (different fingerprint) should be skipped by --all.
        self._promote_retail("stale_sc", {"shot_s": 0x22})
        self._write_recipe("stale_sc", [{"action": "menu_wait"}, {"action": "shot", "label": "shot_s"}])
        for ref_file in (self.root / "refs").glob("*/ref.json"):
            data = json.loads(ref_file.read_text(encoding="utf-8"))
            if data["scenario_id"] == "stale_sc":
                data["mod_fingerprint"] = "0" * 64
                ref_file.write_text(json.dumps(data), encoding="utf-8")
        # Different resolution reference to test --resolution filtering.
        self._promote_retail("big", {"shot_b": 0x99}, size=(32, 32))
        self._write_recipe("big", [{"action": "menu_wait"}, {"action": "shot", "label": "shot_b"}])

        launches = self._install_script_game(
            lambda label: 0x55 if "alpha" in label else (0x99 if "big" in label else 0x00)
        )
        self.verify_args("--all", "--resolution", "16x16", "--fail-mae", "0")
        # Only alpha and menu match 16x16 with fresh fingerprint and recipes -> 1 single boot!
        self.assertEqual(len(launches), 1)
        md, = self.root.glob("reports/*/report.md")
        text = md.read_text(encoding="utf-8")
        self.assertIn("alpha: retail vs inline", text)
        self.assertIn("menu: retail vs inline", text)
        self.assertNotIn("orphan", text)
        self.assertNotIn("stale_sc", text)
        self.assertNotIn("big", text)

        # No matches when filtering for an unpromoted resolution.
        self.assertIn("No promoted retail references", self.verify_args("--all", "--resolution", "64x64", code=1))

        # --all --mod filters by mod stack and ignores unrelated files in CWD matching a scenario ID.
        mod_dir = self.root / "Mods" / "Pack"
        (mod_dir / "Data").mkdir(parents=True)
        (mod_dir / "Data" / "pack.xml").write_text("<pack/>", encoding="utf-8")
        catalog = [dict(arg="MODPATH=Mods/Pack", root=str(mod_dir), version="1.0")]
        with patch("ab_refs._mod_catalog", return_value=catalog):
            self._promote_retail("mod_only", {"mshot": 0x33}, mods=["MODPATH=Mods/Pack"])
            self._write_recipe("mod_only", [{"action": "menu_wait"}, {"action": "shot", "label": "mshot"}])
            mod_launches = self._install_script_game(lambda label: 0x33)
            self.verify_args("--all", "--mod", "MODPATH=Mods/Pack", "--fail-mae", "0")
        self.assertEqual(len(mod_launches), 1)
        self.assertEqual(mod_launches[0]["mods"], ["MODPATH=Mods/Pack"])

    def test_composite_failure_maps_step_index_to_scenario(self):
        self._promote_retail("skirmish_b", {"battle": 0x10})
        self._write_recipe("skirmish_b", [
            {"action": "menu_wait"},
            {"action": "start_skirmish", "map": "MissingMap"},
            {"action": "shot", "label": "battle"},
        ])

        def failing_game(command, log, timeout):
            # Steps: 0=menu_wait(menu), 1=shot(menu), 2=return_to_menu, 3=menu_wait(skirmish_b), 4=start_skirmish(skirmish_b)
            log.write_text(
                "[error] [script] --ab-script step 4 (start_skirmish) MissingMap failed (screen=menu, dialog=none)\n",
                encoding="utf-8",
            )
            raise RuntimeError(f"Port exited 1. See {log}")

        self.game = failing_game
        output = self.verify_args("menu", "skirmish_b", code=1)
        self.assertIn("Composite step 4 maps to scenario 'skirmish_b' step 1 (start_skirmish).", output)

        def failing_transition(command, log, timeout):
            log.write_text(
                "[error] [script] --ab-script step 2 (return_to_menu) return_to_menu timed out (screen=battle, dialog=none)\n",
                encoding="utf-8",
            )
            raise RuntimeError(f"Port exited 1. See {log}")

        self.game = failing_transition
        output = self.verify_args("menu", "skirmish_b", code=1)
        self.assertIn("Composite step 2 (return_to_menu) during transition before scenario 'skirmish_b'.", output)

    def test_composite_timeout_without_step_log_reports_in_progress_scenario(self):
        self._promote_retail("skirmish_c", {"battle": 0x10})
        self._write_recipe("skirmish_c", [
            {"action": "menu_wait"},
            {"action": "shot", "label": "battle"},
        ])

        def hanging_game(command, log, timeout):
            shots_dir = Path(command[command.index("--png-dir") + 1])
            shots_dir.mkdir(exist_ok=True)
            # First scenario shot completed; second scenario hung before taking its shot.
            spec = json.loads(Path(command[command.index("--ab-script") + 1]).read_text(encoding="utf-8"))
            first_shot = next(s["label"] for s in spec["steps"] if s["action"] == "shot")
            (shots_dir / f"{first_shot}_port.png").write_bytes(self.png)
            # Unrelated engine [error] mentioning "step 0" must not mask the in-progress scenario.
            log.write_text("[error] audio step 0 warning\n", encoding="utf-8")
            raise RuntimeError(f"Port timed out after {timeout}s. See {log}")

        self.game = hanging_game
        output = self.verify_args("menu", "skirmish_c", code=1)
        self.assertIn("In progress: scenario 'skirmish_c' (waiting for shot 'battle').", output)

    def test_verify_writes_report_json_and_supports_compare_report(self):
        self.verify("menu", "--both-threads")
        first_report, = (self.root / "reports").iterdir()
        first_json = first_report / "report.json"
        self.assertTrue(first_json.is_file())
        doc1 = json.loads(first_json.read_text(encoding="utf-8"))
        self.assertEqual(doc1["schema"], "alamo.ab_report")
        self.assertEqual(doc1["version"], 1)
        self.assertEqual([s["title"] for s in doc1["sections"]],
                         ["retail vs inline", "retail vs dedicated", "inline vs dedicated"])

        out = self.verify("menu", "--both-threads", "--compare-report", str(first_json))
        self.assertIn("0 regressed, 0 improved, 3 unchanged", out)
        second_report = sorted((self.root / "reports").iterdir())[-1]
        doc2 = json.loads((second_report / "report.json").read_text(encoding="utf-8"))
        self.assertEqual(doc2["compared_against"], str(first_json.resolve()))
        for sec in doc2["sections"]:
            self.assertEqual(sec["shots"][0]["delta"]["status"], "unchanged")
            self.assertEqual(sec["shots"][0]["delta"]["prev_section"], sec["title"])

        # Invalid --compare-report fails before launching the game.
        self.calls.clear()
        bad = self.root / "not_a_report.json"
        bad.write_text("{}", encoding="utf-8")
        err = self.verify("menu", "--compare-report", str(bad), code=1)
        self.assertIn("--compare-report", err)
        self.assertEqual(self.calls, [])


if __name__ == "__main__":
    unittest.main()
