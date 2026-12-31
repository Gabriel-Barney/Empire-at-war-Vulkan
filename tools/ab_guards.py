"""Machine-wide A/B exclusion and checks before reading visible desktop pixels."""

import _winapi
from contextlib import contextmanager, ExitStack
import os
import subprocess
import sys
import time


if __name__ == "__main__":
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import test_slots


_SESSION = "dev.cmd ab session PID "


def _watch_game(root: str, pid: str, handle: int):
    """Keep the session slot until the original process exits, even if its PID is reused."""
    deadline = time.monotonic() + 2  # A restart can briefly overlap the previous watcher.
    while not (slot := test_slots.try_acquire(_SESSION + pid, root, 1)):
        if time.monotonic() >= deadline:
            raise SystemExit("Previous desktop-ab session has not ended.")
        time.sleep(0.025)
    try:
        _winapi.WaitForSingleObject(handle, _winapi.INFINITE)
    finally:
        slot.release()


def _start_watcher(root: str, pid: int):
    handle = _winapi.OpenProcess(_winapi.SYNCHRONIZE, True, pid)
    try:
        args = [sys._base_executable, "-I", os.path.abspath(__file__), root, str(pid), str(handle)]
        info = subprocess.STARTUPINFO(lpAttributeList={"handle_list": [handle]})
        watcher, thread, watcher_pid, _ = _winapi.CreateProcess(
            args[0], subprocess.list2cmdline(args), None, None, True, subprocess.CREATE_NO_WINDOW, None, None, info)
        _winapi.CloseHandle(thread)
    finally:
        _winapi.CloseHandle(handle)

    deadline = time.monotonic() + 10
    try:
        while test_slots.holder(root, 0).get("pid") != watcher_pid:
            if time.monotonic() >= deadline or _winapi.WaitForSingleObject(watcher, 10) == _winapi.WAIT_OBJECT_0:
                raise ValueError(f"Could not reserve desktop-ab for PID {pid}.")
    finally:
        _winapi.CloseHandle(watcher)


@contextmanager
def desktop_slot(hidden=False):
    """Serialize operations within a checkout and reserve the desktop across commands."""
    root = os.path.join(test_slots.slot_dir(), "desktop-ab")
    commands = os.path.join(root, "commands")
    os.makedirs(commands, exist_ok=True)
    with ExitStack() as locks:
        command = test_slots.try_acquire("dev.cmd ab", commands, 1)
        if command is None:
            raise ValueError(f"desktop-ab busy: {test_slots.describe(test_slots.holder(commands, 0))}")
        locks.callback(command.release)
        if hidden:
            yield None  # Serialize the process check and launch, without reserving the desktop.
            return

        slot = test_slots.try_acquire("dev.cmd ab", root, 1)
        owner = {} if slot else test_slots.holder(root, 0)
        if not slot and not owner:  # A previous watcher can exit between the two calls.
            slot = test_slots.try_acquire("dev.cmd ab", root, 1)
        if slot:
            locks.callback(slot.release)
        elif (not owner.get("command", "").startswith(_SESSION)
              or os.path.normcase(owner.get("cwd", "")) != os.path.normcase(os.getcwd())):
            raise ValueError(f"desktop-ab busy: {test_slots.describe(owner)}. Use dev.cmd ab stop "
                             "in the owning checkout or close the game manually.")

        def hold_session(pid: int):
            if owner.get("command") == _SESSION + str(pid):
                return
            if slot:
                slot.release()  # The command lock still covers the hand-off.
            _start_watcher(root, pid)

        yield hold_session


def ensure_alone(processes: dict[int, str], allowed_pid: int | None = None) -> None:
    for pid, name in processes.items():
        if pid != allowed_pid and name.casefold() in ("starwarsg.exe", "alamo_game.exe"):
            raise ValueError(f"{name} PID {pid} is running. Use dev.cmd ab stop in its checkout "
                             "or close the game manually.")


def check_capture(desktop, window, bring_to_front: bool, keep_cursor: bool) -> None:
    processes = desktop.processes()
    ensure_alone(processes, window.pid)
    if bring_to_front and desktop.foreground() != window.hwnd:
        desktop.focus(window.hwnd)
        time.sleep(0.1)
    if desktop.foreground() != window.hwnd:
        raise ValueError("Game is not in the foreground. Focus it or retry with --bring-to-front.")
    if not keep_cursor:
        desktop.park_cursor(window.rect)
        time.sleep(0.06)  # Let the game redraw without a hover.
        if desktop.foreground() != window.hwnd:
            raise ValueError("Game lost foreground before capture.")
    left, top, right, bottom = window.rect
    for other in desktop.windows():
        if other.hwnd == window.hwnd:
            if other.pid != window.pid or other.rect != window.rect:
                raise ValueError("Game window changed before capture.")
            break
        x1, y1, x2, y2 = other.rect
        if x1 < right and x2 > left and y1 < bottom and y2 > top:
            name = processes.get(other.pid, "window")
            raise ValueError(f"Game is occluded by {name} PID {other.pid}. Uncover it before capture.")
    else:
        raise ValueError("Game is no longer visible.")

    if any(name.casefold() in ("gameoverlayui.exe", "gameoverlayui64.exe") for name in processes.values()):
        import warnings
        warnings.warn("Steam Overlay process detected. Check the capture for in-game overlays.")


class Burst:
    def __init__(self, dedup: bool):
        self.dedup = dedup
        self.previous = None

    @staticmethod
    def samples(count, every):
        """With an interval but no count, continue until interrupted."""
        limit = count or (None if every else 1)
        taken = 0
        while limit is None or taken < limit:
            started = time.monotonic()
            yield taken
            taken += 1
            if every and taken != limit:
                time.sleep(max(0, started + every - time.monotonic()))

    def changed(self, pixels: bytes) -> bool:
        if not self.dedup:
            return True
        if self.previous == pixels:
            return False
        self.previous = pixels
        return True


if __name__ == "__main__":
    _watch_game(sys.argv[1], sys.argv[2], int(sys.argv[3]))
