"""Synthetic CLI and lifecycle checks for dev.cmd ab."""

import tempfile
import unittest
from pathlib import Path

import ab


class Commands(unittest.TestCase):
    def test_opt_in_gpu_snap_does_not_require_foreground_or_desktop_pixels(self):
        import json
        from unittest.mock import Mock, patch

        args = ab.parse(["ab", "start", "port", "--ab-control-port", "0", "--env", "Night"])
        flags = ab.launch_args(args, Path("FoC"), [], None, Path("run/profile"))
        self.assertIn("--developer", flags)
        self.assertEqual(flags[flags.index("--env") + 1], "Night")
        self.assertEqual(flags[flags.index("--ab-control-port") + 1], "0")
        desktop = Mock()
        desktop.identity.return_value = ("exe", "time")
        desktop.processes.return_value = {1: "alamo_game.exe"}
        with tempfile.TemporaryDirectory() as tmp:
            session = dict(game="port", pid=1, exe="exe", created="time", dir=tmp, ab_control_port=1234)

            def capture(port, path):
                self.assertEqual(port, 1234)
                path.write_bytes(b"png")
                path.with_suffix(".meta.json").write_text('{"resolution":{"width":10,"height":20}}')

            with patch("ab_control.request", capture):
                ab.snap(ab.parse(["ab", "snap", "--label", "My scene"]), desktop, session)
            row = json.loads((Path(tmp) / "snaps.jsonl").read_text())
            self.assertEqual((row["label"], row["backend"], row["rect"]), ("My scene", "vulkan", [0, 0, 10, 20]))
            desktop.capture.assert_not_called()
            desktop.foreground.assert_not_called()

    def test_single_shot_snap_defaults_to_ab_tool_when_present_and_falls_back_when_absent(self):
        from contextlib import redirect_stdout
        import io
        import json
        from types import SimpleNamespace
        from unittest.mock import MagicMock, Mock, patch

        window = SimpleNamespace(hwnd=55, pid=1, owner=0, rect=(0, 0, 8, 4))
        desktop = Mock()
        desktop.identity.return_value = ("exe", "time")
        desktop.processes.return_value = {1: "starwarsg.exe"}
        desktop.windows.return_value = [window]
        desktop.foreground.return_value = 55
        desktop.capture.return_value = bytes(8 * 4 * 4)
        desktop.png.return_value = b"python-png"

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            session = dict(game="retail", pid=1, exe="exe", created="time", dir=str(root / "native"))
            fake_tool = root / "ab_tool.exe"
            fake_tool.write_bytes(b"exe")
            process = MagicMock()
            process.__enter__.return_value = process
            process.stdout = [json.dumps(dict(schema="alamo.ab_capture", version=1, epoch_ms=5000,
                                              path="capture_5000_1_0.png", rect=[0, 0, 8, 4], backend="dxgi"))]
            process.wait.return_value = 0

            with (redirect_stdout(io.StringIO()),
                  patch.object(ab, "video_tool", return_value=fake_tool) as lookup,
                  patch("subprocess.Popen", return_value=process) as launch,
                  patch("time.sleep")):
                ab.snap(ab.parse(["ab", "snap", "--label", "menu"]), desktop, session)
            lookup.assert_called_once_with("ab_tool", build=False)
            cmd = launch.call_args.args[0]
            self.assertEqual(cmd[:6], [fake_tool, "capture", "--hwnd", "55", "--pid", "1"])
            self.assertNotIn("--count", cmd)
            self.assertNotIn("--every", cmd)
            desktop.capture.assert_not_called()
            desktop.png.assert_not_called()
            row = json.loads((root / "native" / "snaps.jsonl").read_text())
            self.assertEqual((row["label"], row["backend"]), ("menu", "dxgi"))

            # When ab_tool.exe is absent and --native was not requested, fall back cleanly to Python.
            fallback_session = dict(game="retail", pid=1, exe="exe", created="time", dir=str(root / "py"))
            missing_tool = root / "missing_ab_tool.exe"
            with (redirect_stdout(io.StringIO()),
                  patch.object(ab, "video_tool", return_value=missing_tool) as lookup,
                  patch("time.sleep")):
                ab.snap(ab.parse(["ab", "snap", "--label", "fallback"]), desktop, fallback_session)
            lookup.assert_called_once_with("ab_tool", build=False)
            desktop.capture.assert_called_once_with((0, 0, 8, 4))
            desktop.png.assert_called_once()
            py_row = json.loads((root / "py" / "snaps.jsonl").read_text())
            self.assertEqual(py_row["label"], "fallback")
            self.assertEqual((root / "py" / py_row["path"]).read_bytes(), b"python-png")

            # Explicit --native requires ab_tool and requests a build instead of falling back.
            with (patch.object(ab, "video_tool", return_value=missing_tool) as lookup,
                  self.assertRaisesRegex(ValueError, "Missing")):
                ab.snap(ab.parse(["ab", "snap", "--native"]), desktop, fallback_session)
            lookup.assert_called_once_with("ab_tool", build=True)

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

    def test_stop_uses_wait_exit_without_sleep_and_falls_back_when_absent(self):
        from types import SimpleNamespace
        from unittest.mock import Mock, patch

        desktop = Mock()
        desktop.windows.return_value = [SimpleNamespace(pid=10, owner=0, hwnd=99, rect=(0, 0, 10, 10))]
        exe = "StarWarsG.exe"
        session = dict(owned=True, pid=10, exe=exe, created=60, game="retail")
        desktop.identity.return_value = (exe, 60)
        desktop.wait_exit.return_value = True
        with patch("time.sleep") as sleep:
            ab.stop(desktop, session, False)
        desktop.close.assert_called_once_with(99, 10)
        desktop.wait_exit.assert_called_once_with(10, (exe, 60), 15)
        sleep.assert_not_called()

        desktop.wait_exit.reset_mock()
        desktop.wait_exit.side_effect = [False, True]
        with patch("time.sleep") as sleep:
            ab.stop(desktop, session, True)
        desktop.terminate.assert_called_once_with(10, (exe, 60))
        self.assertEqual(desktop.wait_exit.call_count, 2)
        sleep.assert_not_called()

        # Fallback for a minimal desktop double without wait_exit.
        class LegacyDesktop:
            def __init__(self):
                self.checks = [(exe, 60), (exe, 60), None]

            def identity(self, pid):
                return self.checks.pop(0)

            def windows(self, include_minimized=False):
                return [SimpleNamespace(pid=10, owner=0, hwnd=99, rect=(0, 0, 10, 10))]

            def close(self, hwnd, pid):
                pass

        with patch("time.sleep") as sleep:
            ab.stop(LegacyDesktop(), session, False)
        sleep.assert_called_once_with(0.1)

    def test_settle_tails_port_log_incrementally_and_delays_gdi_fallback(self):
        from types import SimpleNamespace
        from unittest.mock import Mock, patch

        desktop = Mock()
        desktop.identity.return_value = ("port", 3)
        desktop.windows.return_value = [SimpleNamespace(pid=9, owner=0, hwnd=7, rect=(0, 0, 10, 10))]
        desktop.foreground.return_value = 7
        desktop.place.return_value = False
        session = dict(game="port", pid=9, exe="port", created=3)

        with tempfile.TemporaryDirectory() as tmp:
            log_path = Path(tmp) / "port.log"
            log_path.write_bytes(b"boot\n" + b"x" * 2048)
            opens = 0
            real_open = Path.open

            def counting_open(path_self, *args, **kwargs):
                nonlocal opens
                if path_self == log_path:
                    opens += 1
                return real_open(path_self, *args, **kwargs)

            step = 0

            def fake_sleep(_sec):
                nonlocal step
                step += 1
                if step == 2:
                    with real_open(log_path, "ab") as f:
                        f.write(b"sav")
                elif step == 3:
                    with real_open(log_path, "ab") as f:
                        f.write(b"es: ready\n")

            with patch.object(Path, "open", counting_open), patch("time.sleep", side_effect=fake_sleep):
                self.assertEqual(ab.settle(desktop, session, None, 30, 15, log=log_path), 7)
            self.assertEqual(opens, 1)
            desktop.capture.assert_not_called()

            # When the log stays silent past the delay, settle falls back to GDI pixels.
            silent_log = Path(tmp) / "silent.log"
            silent_log.write_bytes(b"still starting\n")
            now = [100.0]

            def advance(_sec):
                now[0] += 2.0

            desktop.capture.return_value = b"\xff" * 400
            with patch("time.monotonic", side_effect=lambda: now[0]), patch("time.sleep", side_effect=advance):
                self.assertEqual(ab.settle(desktop, session, None, 30, 15, log=silent_log), 7)
            desktop.capture.assert_called_once()

    def test_video_tool_skips_dev_import_when_fresh_and_rebuilds_on_codec_edit(self):
        import os
        import sys
        import time
        from types import SimpleNamespace
        from unittest.mock import MagicMock, patch

        root = Path(__file__).resolve().parents[1]
        png_cpp = (root / "engine/render/src/png.cpp").resolve()
        with tempfile.TemporaryDirectory() as tmp:
            fake_build = Path(tmp)
            exe = fake_build / "bin" / "ab_tool.exe"
            exe.parent.mkdir(parents=True)
            exe.write_bytes(b"stub")
            future_ns = int((time.time() + 3600) * 1e9)
            os.utime(exe, ns=(future_ns, future_ns))

            env = {k: v for k, v in os.environ.items() if k != "ALAMO_AB_TOOL"}
            clean_modules = {k: v for k, v in sys.modules.items() if k != "dev"}
            with (patch.dict(os.environ, env, clear=True),
                  patch.dict(sys.modules, clean_modules, clear=True),
                  patch.object(ab, "build_dir", return_value=fake_build)):
                result = ab.video_tool("ab_tool")
                self.assertEqual(result, exe)
                self.assertNotIn("dev", sys.modules)

            # build=False returns the expected path without importing dev even when absent.
            missing_build = fake_build / "empty"
            with (patch.dict(os.environ, env, clear=True),
                  patch.dict(sys.modules, clean_modules, clear=True),
                  patch.object(ab, "build_dir", return_value=missing_build)):
                self.assertEqual(ab.video_tool("ab_tool", build=False), missing_build / "bin" / "ab_tool.exe")
                self.assertNotIn("dev", sys.modules)

            # Making only engine/render/src/png.cpp newer than exe marks ab_tool stale.
            real_stat = Path.stat

            def fake_stat(path_self, *args, **kwargs):
                st = real_stat(path_self, *args, **kwargs)
                if path_self.resolve() == png_cpp:
                    return SimpleNamespace(st_mtime_ns=future_ns + 1_000_000)
                return st

            fake_dev = MagicMock()
            fake_dev.main.return_value = 0
            with (patch.dict(os.environ, env, clear=True),
                  patch.dict(sys.modules, {**clean_modules, "dev": fake_dev}, clear=True),
                  patch.object(ab, "build_dir", return_value=fake_build),
                  patch.object(Path, "stat", fake_stat)):
                ab.video_tool("ab_tool")
            fake_dev.main.assert_called_once_with(["build", "ab_tool"])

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
