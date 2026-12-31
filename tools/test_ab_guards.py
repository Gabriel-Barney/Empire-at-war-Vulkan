"""Synthetic A/B safety tests, with no desktop access."""
import _winapi
import os
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import ab_guards as guards
import test_slots


class GuardTests(unittest.TestCase):
    def test_any_game_blocks_start_and_only_the_target_is_allowed_during_capture(self):
        for name in ("StarWarsG.exe", "ALAMO_GAME.EXE"):
            with self.assertRaisesRegex(ValueError, r"42.*dev\.cmd ab stop"):
                guards.ensure_alone({42: name})
        guards.ensure_alone({42: "alamo_game.exe", 99: "other.exe"}, allowed_pid=42)
        with self.assertRaisesRegex(ValueError, "54"):
            guards.ensure_alone({42: "alamo_game.exe", 54: "StarWarsG.exe"}, allowed_pid=42)

    def test_commands_do_not_race_or_leave_locks_on_error(self):
        with tempfile.TemporaryDirectory() as root, patch.dict(os.environ, ALAMO_TEST_SLOT_DIR=root):
            path = os.path.join(root, "desktop-ab")
            with self.assertRaisesRegex(RuntimeError, "launch failed"):
                with guards.desktop_slot():
                    self.assertFalse(test_slots.is_free(path, 0))
                    with self.assertRaisesRegex(ValueError, "desktop-ab"):
                        with guards.desktop_slot():
                            self.fail("a second desktop command was admitted")
                    raise RuntimeError("launch failed")
            with guards.desktop_slot():
                self.assertFalse(test_slots.is_free(path, 0))
            self.assertTrue(test_slots.is_free(path, 0))

    def test_a_crash_releases_the_slot_and_an_unrelated_holder_still_blocks(self):
        with tempfile.TemporaryDirectory() as root, patch.dict(os.environ, ALAMO_TEST_SLOT_DIR=root):
            code = ("import os, sys; sys.path.insert(0, sys.argv[1]); import ab_guards\n"
                    "with ab_guards.desktop_slot(): os._exit(42)")
            result = subprocess.run([sys.executable, "-I", "-c", code, os.path.dirname(__file__)], timeout=10)
            self.assertEqual(result.returncode, 42)
            with guards.desktop_slot():
                pass
            slot = test_slots.try_acquire("unrelated", os.path.join(root, "desktop-ab"), 1)
            try:
                with self.assertRaisesRegex(ValueError, "unrelated"):
                    with guards.desktop_slot():
                        self.fail("admitted with an unrelated holder")
            finally:
                slot.release()

    def test_session_spans_commands_and_releases_on_game_exit(self):
        with tempfile.TemporaryDirectory() as root, patch.dict(os.environ, ALAMO_TEST_SLOT_DIR=root):
            path = os.path.join(root, "desktop-ab")
            # Closing stdin ends this stand-in game even on assertion failure.
            game_cmd = [sys._base_executable, "-I", "-c", "import sys; sys.stdin.read()"]
            with subprocess.Popen(game_cmd, stdin=subprocess.PIPE) as game:
                with guards.desktop_slot() as hold_session:
                    hold_session(game.pid)
                watcher = test_slots.holder(path, 0)["pid"]
                with guards.desktop_slot() as attach:
                    attach(game.pid)
                self.assertEqual(test_slots.holder(path, 0)["pid"], watcher)
                with patch.object(os, "getcwd", return_value=root), self.assertRaisesRegex(
                        ValueError, f"{game.pid}.*dev.cmd ab stop"):
                    with guards.desktop_slot():
                        self.fail("another checkout entered the session")
                handle = _winapi.OpenProcess(_winapi.SYNCHRONIZE, False, watcher)
                try:
                    game.communicate(timeout=10)
                    self.assertEqual(_winapi.WaitForSingleObject(handle, 5000), _winapi.WAIT_OBJECT_0)
                    self.assertTrue(test_slots.is_free(path, 0))
                finally:
                    _winapi.CloseHandle(handle)

    def test_foreground_and_cursor(self):
        desktop = Mock()
        game = SimpleNamespace(hwnd=1, pid=42, title="Game", rect=(-800, 0, 0, 600))
        desktop.processes.return_value = {42: "StarWarsG.exe"}
        desktop.windows.return_value = [game]
        desktop.foreground.return_value = 2
        with self.assertRaisesRegex(ValueError, "foreground"):
            guards.check_capture(desktop, game, False, False)
        desktop.park_cursor.assert_not_called()
        with self.assertRaisesRegex(ValueError, "foreground"):
            guards.check_capture(desktop, game, True, False)
        desktop.focus.assert_called_once_with(1)
        desktop.foreground.return_value = 1
        guards.check_capture(desktop, game, False, True)
        desktop.park_cursor.assert_not_called()
        guards.check_capture(desktop, game, False, False)
        desktop.park_cursor.assert_called_once_with(game.rect)

    def test_only_visible_overlap_above_the_game_blocks_capture(self):
        desktop = Mock()
        game = SimpleNamespace(hwnd=1, pid=42, title="Game", rect=(-800, 0, 0, 600))
        desktop.foreground.return_value = game.hwnd
        desktop.processes.return_value = {42: "StarWarsG.exe", 77: "other.exe"}
        neighbor = SimpleNamespace(hwnd=2, pid=77, title="", rect=(0, 0, 800, 600))
        popup = SimpleNamespace(hwnd=3, pid=77, title="", rect=(-1, 20, 800, 40))
        desktop.windows.return_value = [neighbor, game, popup]
        guards.check_capture(desktop, game, False, True)
        desktop.windows.return_value = [popup, game]
        with self.assertRaisesRegex(ValueError, "occluded.*77"):
            guards.check_capture(desktop, game, False, True)
        desktop.windows.return_value = [neighbor]
        with self.assertRaisesRegex(ValueError, "visible"):
            guards.check_capture(desktop, game, False, True)
        desktop.windows.return_value = [game]
        desktop.processes.return_value[77] = "GameOverlayUI.exe"
        with self.assertWarnsRegex(UserWarning, "Steam Overlay"):
            guards.check_capture(desktop, game, False, True)

    def test_dedup_skips_only_consecutive_identical_frames(self):
        frames = [b"A", b"A", b"B", b"B", b"A"]
        burst = guards.Burst(dedup=True)
        self.assertEqual([burst.changed(pixels) for pixels in frames], [True, False, True, False, True])
        burst = guards.Burst(dedup=False)
        self.assertTrue(all(burst.changed(pixels) for pixels in frames))
