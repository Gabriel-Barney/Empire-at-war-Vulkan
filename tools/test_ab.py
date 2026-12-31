"""Synthetic CLI and lifecycle checks for dev.cmd ab."""

import tempfile
import unittest
from pathlib import Path

import ab


class Commands(unittest.TestCase):
    def test_legacy_extras_cannot_override_the_manifest_or_evade_game_detection(self):
        from contextlib import redirect_stderr
        import io
        for args in (["retail-tr", "-ModId", "none", "-ExtraArgs", "STEAMMOD=12"],
                     ["port-tr", "-ExtraArgs", "MODPATH=Mods/Extra"],
                     ["port-tr", "-ExtraArgs", "--video-options", "personal.txt"],
                     ["port-tr", "-PortExe", "another.exe"]):
            with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                ab.parse(args)

    def test_existing_shortcuts(self):
        self.assertEqual(ab.parse(["retail-tr", "-List"]).action, "list-monitors")
        args = ab.parse(["port-tr", "-Snap", "-SnapLabel", "galaxy", "-SnapEvery", "0.5", "-SnapCount", "4"])
        self.assertEqual((args.action, args.game, args.label, args.every, args.count),
                         ("snap", "port", "galaxy", 0.5, 4))
        args = ab.parse(["port-tr", "-PortAudio", "off", "-UiScale", "125", "-Monitor", "2"])
        self.assertEqual((args.action, args.game, args.audio, args.ui_scale, args.monitor),
                         ("start", "port", "off", 125, 2))

    def test_mod_order_and_defaults_for_both_games(self):
        for game in ("retail", "port"):
            for alias, expected in (("tr", "1125571106"), ("fotr", "1976399102"),
                                    ("remake", "3689306867"), ("aol", "1463042552")):
                self.assertEqual(ab.mods([alias]), ["STEAMMOD=" + expected])
            self.assertEqual(ab.mods(ab.parse([game + "-tr"]).mod), ["STEAMMOD=1125571106"])
            self.assertEqual(ab.mods(ab.parse([game + "-tr", "-ModId", "none"]).mod), [])
            self.assertEqual(ab.mods(ab.parse(["ab", "start", game, "--mod", "vanilla"]).mod), [])
            with tempfile.TemporaryDirectory(prefix="A local mod ") as folder:
                args = ab.parse(["ab", "start", game, "--mod", "12", "--mod", folder,
                                 "--mod", "STEAMMOD=123", "--mod", "MODPATH=Mods/Base"])
                self.assertEqual(ab.mods(args.mod), ["STEAMMOD=12", "MODPATH=" + folder,
                                                      "STEAMMOD=123", "MODPATH=Mods/Base"])
        with self.assertRaises(ValueError):
            ab.mods(["none", "tr"])
        with self.assertRaises(ValueError):
            ab.mods(["STEAMMOD=bad"])

    def test_launch_arguments(self):
        from types import SimpleNamespace
        monitor = SimpleNamespace(width=1600, height=900)
        args = ab.parse(["ab", "start", "port", "--audio", "null", "--sim-thread", "dedicated",
                         "--seed", "0", "--mod", "vanilla"])
        self.assertEqual(args.preset, "fast")
        self.assertEqual(ab.launch_args(args, Path("FoC"), [], monitor, Path("profile")),
                         ["--game", "FoC", "--video-options", "profile", "--no-intro", "--audio", "null",
                          "--sim-thread", "dedicated", "--seed", "0"])
        args = ab.parse(["ab", "start", "port", "--preset", "debug", "--with-intro", "--build"])
        self.assertNotIn("--no-intro", ab.launch_args(args, Path("FoC"), [], monitor, Path("profile")))
        args = ab.parse(["retail-tr", "-ExtraArgs", "FOO"])
        self.assertEqual(ab.launch_args(args, Path("FoC"), ["STEAMMOD=1", "MODPATH=My Mod"], monitor, None),
                         ["STEAMMOD=1", "MODPATH=My Mod", "WINDOWED", "SCREENWIDTH=1600", "SCREENHEIGHT=900", "FOO"])


class Sessions(unittest.TestCase):
    def test_only_an_owned_process_with_matching_creation_time_can_be_forced(self):
        from unittest.mock import Mock
        desktop = Mock()
        desktop.windows.return_value = []
        exe = "StarWarsG.exe"
        session = dict(owned=False, pid=10, exe=exe, created=60, game="retail")
        desktop.identity.return_value = (exe, 60)
        with self.assertRaises(ValueError):
            ab.stop(desktop, session, True)
        session["owned"] = True
        desktop.identity.return_value = (exe, 61)
        with self.assertRaises(ValueError):
            ab.stop(desktop, session, True)
        desktop.terminate.assert_not_called()
        desktop.close.assert_not_called()
        desktop.identity.side_effect = [(exe, 60), (exe, 60), None]
        ab.stop(desktop, session, True)
        desktop.terminate.assert_called_once_with(10, (exe, 60))

    def test_steam_relaunch_must_forward_this_launch_marker(self):
        from unittest.mock import Mock
        desktop = Mock()
        exe = Path("StarWarsG.exe")
        desktop.processes.return_value = {33: "starwarsg.exe"}
        desktop.identity.return_value = (str(exe), 90)
        desktop.command_args.return_value = [str(exe), "WINDOWED", "ALAMO_AB=other"]
        with self.assertRaises(ValueError):
            ab.relaunched(desktop, exe, "ALAMO_AB=this")
        desktop.command_args.return_value[-1] = "ALAMO_AB=this"
        self.assertEqual(ab.relaunched(desktop, exe, "ALAMO_AB=this"), (33, (str(exe), 90)))

    def test_readiness_resets_on_move_and_requires_port_content(self):
        from unittest.mock import Mock, patch
        from types import SimpleNamespace
        desktop = Mock()
        desktop.identity.return_value = ("port", 3)
        desktop.windows.return_value = [SimpleNamespace(pid=9, owner=0, hwnd=7, rect=(0, 0, 10, 10))]
        desktop.foreground.return_value = 7
        desktop.place.side_effect = [False, True, False, False, False]
        desktop.capture.side_effect = [bytes(400), b"\xff" * 400]
        session = dict(game="port", pid=9, exe="port", created=3)
        with patch("time.sleep") as sleep:
            self.assertEqual(ab.settle(desktop, session, None, 30, 10), 7)
        self.assertEqual(sleep.call_count, 4)
        sleep.assert_called_with(0.25)

    def test_successful_dev_command_leaves_interactive_child_running(self):
        """Exercise the real venv redirector + dev_job boundary without touching the desktop."""
        import _winapi
        import os
        import shutil
        import subprocess

        root = Path(__file__).resolve().parents[1]
        if not (root / "toolchain/venv/Scripts/python.exe").exists():
            self.skipTest("dev.cmd requires the project venv")
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            shim = (root / "dev.cmd").read_text().replace(r"%~dp0toolchain", str(root / "toolchain"))
            (folder / "dev.cmd").write_text(shim)
            tools = folder / "tools"
            tools.mkdir()
            for script in ("dev.py", "dev_job.py"):
                shutil.copyfile(root / "tools" / script, tools / script)
            (tools / "ab.py").write_text(
                "import subprocess, sys, types\n"
                "def parse(argv): return types.SimpleNamespace(action='start')\n"
                "def main(argv):\n"
                "    child = subprocess.Popen([sys._base_executable, '-I', '-c', 'import time; time.sleep(1)'],\n"
                "        stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,\n"
                "        creationflags=subprocess.CREATE_NO_WINDOW)\n"
                "    print(child.pid)\n"
                "    return 0\n")
            output = subprocess.check_output([os.environ["COMSPEC"], "/d", "/c", "dev.cmd", "ab", "start", "port"],
                                             cwd=tmp, text=True, timeout=10)
            handle = _winapi.OpenProcess(_winapi.SYNCHRONIZE, False, int(output))
            try:
                self.assertEqual(_winapi.WaitForSingleObject(handle, 100), _winapi.WAIT_TIMEOUT)
                self.assertEqual(_winapi.WaitForSingleObject(handle, 5000), _winapi.WAIT_OBJECT_0)
            finally:
                _winapi.CloseHandle(handle)
