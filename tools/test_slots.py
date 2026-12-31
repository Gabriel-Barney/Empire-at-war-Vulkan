#!/usr/bin/env python3
"""Machine-wide slots for full runs, small targeted tests and builds (docs/DEVELOPMENT.md "Test slots").

  test_slots.py hold SECONDS [--small]  take a slot, hold it, release it (used by the self-test)
  test_slots.py status            list the test and build slots, who holds them, and the waits of the last week
  test_slots.py selftest          this script's own tests (CTest alamo_test_slots_selftest)
  test_slots.py concurrent        two real dev.cmd suite runs started at once (CTest alamo_test_slots_concurrent)

dev.cmd check, test and suite take a slot around the CTest run. Small targeted runs use one separate slot in small\\.
ALAMO_TEST_SLOTS sets the number of normal slots (default 1); the slots live
in %ProgramData%\\alamo-dev\\test-slots, shared by every user, or ALAMO_TEST_SLOT_DIR. A slot is a Windows byte-range
lock on a file, which the system releases when the process exits, however it exits, so a crashed job never keeps one.
The holder's command and process id sit next to it for the waiting job to print.

Builds take a build slot the same way (ALAMO_BUILD_SLOTS), in the folder build\\ below the test slots. A job never waits
for a test slot, or for its turn to land, while it holds a build slot, so the waits cannot form a circle. Every finished
wait, for these slots and for a turn to land, is one line of waits.jsonl beside the slots. Standard library only.
"""

from __future__ import annotations

import contextlib
import datetime
from functools import partial
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

import msvcrt  # Windows only, like the project

REPORT_EVERY_S = 60.0  # a waiting job repeats its message, so a long wait does not look like a hang
BUILD_SLOTS = 2
SUMMARY_DAYS = 7


def slot_dir() -> str:
    d = os.environ.get("ALAMO_TEST_SLOT_DIR") or os.path.join(
        os.environ.get("ProgramData") or os.environ.get("LOCALAPPDATA") or tempfile.gettempdir(), "alamo-dev",
        "test-slots")
    os.makedirs(d, exist_ok=True)
    return d


def _count(variable: str, default: int) -> int:
    try:
        return max(1, int(os.environ.get(variable, default)))
    except ValueError:
        return default


def slot_count() -> int:
    return _count("ALAMO_TEST_SLOTS", 1)


def _subdir(*parts: str) -> str:
    d = os.path.join(slot_dir(), *parts)
    os.makedirs(d, exist_ok=True)
    return d


def small_slot_dir() -> str:
    return _subdir("small")


def build_slot_dir() -> str:
    return _subdir("build")


def build_slot_count() -> int:
    return _count("ALAMO_BUILD_SLOTS", BUILD_SLOTS)


def poll_interval(default: float = 1.0) -> float:
    raw = os.environ.get("ALAMO_TEST_SLOT_POLL")
    if raw is None:
        return default
    try:
        return max(0.01, float(raw))
    except ValueError:
        return default


def _info_path(d: str, i: int) -> str:
    return os.path.join(d, f"slot-{i}.json")


def _lock_path(d: str, i: int) -> str:
    return os.path.join(d, f"slot-{i}.lock")


def _record(d: str, i: int) -> dict:
    try:
        with open(_info_path(d, i), encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def is_free(d: str, i: int) -> bool:
    """True when no process holds slot i (probes the lock itself; a crashed holder's record may still be there)."""
    fd = os.open(_lock_path(d, i), os.O_RDWR | os.O_CREAT)
    try:
        msvcrt.locking(fd, msvcrt.LK_NBLCK, 1)
    except OSError:
        return False
    else:
        msvcrt.locking(fd, msvcrt.LK_UNLCK, 1)
        return True
    finally:
        os.close(fd)


def holder(d: str, i: int) -> dict:
    """Who holds slot i, or {} when it is free."""
    return {} if is_free(d, i) else _record(d, i)


def describe(h: dict) -> str:
    return (f"pid {h.get('pid', '?')}: {h.get('command', '?')} in {h.get('cwd', '?')} since {h.get('since', '?')}"
            if h else "free")


class Slot:
    """A held slot; release() or process exit frees it."""

    def __init__(self, fd: int, index: int, d: str):
        self.fd, self.index, self.dir = fd, index, d

    def release(self) -> None:
        if self.fd is None:
            return
        with contextlib.suppress(OSError):
            os.remove(_info_path(self.dir, self.index))  # before unlocking, so it never removes the next holder's
        with contextlib.suppress(OSError):
            msvcrt.locking(self.fd, msvcrt.LK_UNLCK, 1)
        os.close(self.fd)
        self.fd = None


def try_acquire(command: str, d: str, count: int) -> Slot | None:
    for i in range(count):
        fd = os.open(_lock_path(d, i), os.O_RDWR | os.O_CREAT)
        try:
            msvcrt.locking(fd, msvcrt.LK_NBLCK, 1)
        except OSError:
            os.close(fd)
            continue
        slot = Slot(fd, i, d)
        try:
            info = {"pid": os.getpid(), "command": command, "cwd": os.getcwd(),
                    "since": datetime.datetime.now().isoformat(timespec="seconds")}
            tmp = _info_path(d, i) + f".{os.getpid()}"
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(info, f)
            os.replace(tmp, _info_path(d, i))  # a reader sees the old record or the new one, never half
        except BaseException:
            slot.release()
            raise
        return slot
    return None


def record_wait(what: str, command: str, waited_s: float, held: list[dict]) -> None:
    """Adds one finished wait to waits.jsonl. It never fails the job that waited."""
    entry = {"at": datetime.datetime.now().isoformat(timespec="seconds"), "what": what, "waited_s": round(waited_s, 1),
             "command": command, "cwd": os.getcwd(), "behind": [describe(h) for h in held] or ["unknown holder"]}
    with contextlib.suppress(OSError):
        with open(os.path.join(slot_dir(), "waits.jsonl"), "ab") as f:
            f.write((json.dumps(entry) + "\n").encode())


def wait_summary(now: datetime.datetime | None = None) -> list[str]:
    """One line for each kind of slot somebody waited for in the last SUMMARY_DAYS days."""
    since = ((now or datetime.datetime.now()) - datetime.timedelta(days=SUMMARY_DAYS)).isoformat()
    kinds: dict[str, list[dict]] = {}
    with contextlib.suppress(OSError), open(os.path.join(slot_dir(), "waits.jsonl"), encoding="utf-8") as f:
        for line in f:
            with contextlib.suppress(ValueError, KeyError):  # a line cut short by a crash
                entry = json.loads(line)
                if entry["at"] >= since:
                    kinds.setdefault(entry["what"], []).append(entry)
    out = []
    for what, entries in sorted(kinds.items()):
        longest = max(entries, key=lambda e: e["waited_s"])
        out.append(f"{len(entries)} wait(s) for {what}, {sum(e['waited_s'] for e in entries) / 60:.1f} min in total; longest "
                   f"{longest['waited_s'] / 60:.1f} min: {longest['command']} in {longest['cwd']} behind "
                   + "; ".join(longest["behind"]))
    return out


def test_status(exclude: str | None = None) -> list[str]:
    lanes = (("test", slot_dir(), slot_count()), ("small test", small_slot_dir(), 1))
    return [f"{kind} slot {i}: {describe(holder(d, i))}" for kind, d, n in lanes if d != exclude for i in range(n)]


def acquire(command: str, d: str | None = None, count: int | None = None, poll: float | None = None, say=None,
            what: str = "a test slot", source: str = ", ALAMO_TEST_SLOTS", show_tests: bool = False) -> Slot:
    """Waits for a slot. It says which jobs hold the slots, once their records are written, and repeats that every
    REPORT_EVERY_S seconds while it waits. tools/land.py takes its turn to merge the same way, in a folder of its own."""
    say = say or partial(print, flush=True)  # a waiting job must not keep its message in the buffer of a pipe
    d = d or slot_dir()
    count = count if count is not None else slot_count()
    poll = poll_interval() if poll is None else poll
    start = time.monotonic()
    said_at = None
    behind: list[dict] | None = None
    while True:
        slot = try_acquire(command, d, count)
        if slot:
            if said_at is not None:
                say(f"dev.cmd: got {what} after {time.monotonic() - start:.0f} s")
            if behind is not None:  # a wait can finish before the holder writes its record
                record_wait(what, command, time.monotonic() - start, behind)
            return slot
        now = time.monotonic()
        held = [h for h in (holder(d, i) for i in range(count)) if h]
        behind = behind or held
        # The holder writes its record just after taking the lock: wait a moment for it rather than print "pid ?".
        ready = held and all("pid" in h for h in held)
        if (said_at is None and (ready or now - start > 2.0)) or (said_at is not None and now - said_at >= REPORT_EVERY_S):
            details = [describe(h) for h in held]
            if show_tests:
                details.extend(test_status(exclude=d))
            say(f"dev.cmd: waiting for {what} ({count} on this machine{source}) "
                f"for {now - start:.0f} s: " + "; ".join(details))
            said_at = now
        time.sleep(poll)


def acquire_test_tree(command: str, path: str) -> Slot:
    """Take this before either lane. Both share CTest logs and per-test artifacts in the build tree."""
    key = hashlib.sha256(os.fsencode(path)).hexdigest()[:16]
    return acquire(command, _subdir("trees", key), 1, what="the test slot for this build tree", source="", show_tests=True)


def acquire_test(command: str, small: bool = False, poll: float | None = None) -> Slot:
    if small:
        return acquire(command, small_slot_dir(), 1, poll, what="a small test slot", source="", show_tests=True)
    return acquire(command, poll=poll, show_tests=True)


def main(argv: list[str]) -> int:
    if argv == ["selftest"]:
        return selftest()
    if argv == ["status"]:
        for line in test_status():
            print(line)
        for i in range(build_slot_count()):
            print(f"build slot {i}: {describe(holder(build_slot_dir(), i))}")
        print(f"last {SUMMARY_DAYS} days: " + ("\n  ".join(wait_summary()) or "nobody waited"))
        return 0
    if argv == ["concurrent"]:
        suite = unittest.defaultTestLoader.loadTestsFromTestCase(_Concurrent)
        return 0 if unittest.TextTestRunner(verbosity=2).run(suite).wasSuccessful() else 1
    if len(argv) == 3 and argv[0] == "_suite":
        return _dev_suite(argv[1], argv[2])
    if len(argv) >= 2 and argv[0] == "hold" and argv[2:] in ([], ["--small"]):
        slot = acquire_test("test_slots.py " + " ".join(argv), small=len(argv) == 3, poll=poll_interval(0.2))
        print(f"holding slot {slot.index}", flush=True)
        time.sleep(float(argv[1]))
        slot.release()
        print("released", flush=True)
        return 0
    print(__doc__)
    return 2


FIXTURE_TEST = "alamo_slot_fixture"


def _dev_suite(bdir: str, logs: str) -> int:
    """One 'dev.cmd suite' run on bdir, through dev.py's own code, with its logs in logs (the concurrent test)."""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import dev
    dev.LOG_DIR = logs
    args = ["synthetic", "--", "-R", f"^{FIXTURE_TEST}$"]
    r = dev.Runner("suite", args)
    r.env = dict(os.environ)
    failure = None
    try:
        dev.test_suite(r, bdir, args)
    except dev.StepFailed as e:
        failure = e
    code = r.finish(failure)
    print(f"run_id={r.run_id} pid={os.getpid()}", flush=True)
    return code


# ------------------------------------------------------------------------------------------------- self-test

class _Tests(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix="alamo_slots_")
        self.addCleanup(shutil.rmtree, self.dir, True)
        self.env = dict(os.environ, ALAMO_TEST_SLOT_DIR=self.dir, ALAMO_TEST_SLOTS="1", ALAMO_TEST_SLOT_POLL="0.15")

    def hold(self, seconds: float, small: bool = False) -> subprocess.Popen:
        # The base interpreter, not a venv's python.exe: that one is a launcher whose child Python holds the lock, so
        # its pid would not be the holder's and killing it would leave the child running.
        python = getattr(sys, "_base_executable", None) or sys.executable
        args = ["hold", str(seconds)] + (["--small"] if small else [])
        return subprocess.Popen([python, "-I", os.path.abspath(__file__), *args], env=self.env,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)

    def wait_for_holder(self, timeout: float = 20.0) -> None:
        end = time.monotonic() + timeout
        while not holder(self.dir, 0) and time.monotonic() < end:
            time.sleep(0.01)
        self.assertTrue(holder(self.dir, 0), "the first job never took the slot")

    def test_second_job_waits_names_the_holder_and_then_runs(self):
        from unittest import mock  # slow to import, and dev.py imports this file on every run
        first = self.hold(60)
        self.wait_for_holder()
        second = self.hold(0)
        waiting = second.stdout.readline()  # printed while it waits, not when it ends
        self.assertIsNone(second.poll())
        first.kill()
        first.communicate(timeout=30)
        rest, _ = second.communicate(timeout=60)
        self.assertEqual(second.returncode, 0, waiting + rest)
        self.assertIn("waiting for a test slot", waiting)
        self.assertIn("small test slot 0: free", waiting)
        self.assertIn(f"pid {first.pid}: test_slots.py hold 60", waiting)
        self.assertIn("got a test slot", rest)
        with mock.patch.dict(os.environ, self.env):
            summary = wait_summary()
            self.assertEqual(wait_summary(datetime.datetime.now() + datetime.timedelta(days=SUMMARY_DAYS + 1)), [])
        self.assertEqual(len(summary), 1, "only the job that waited is recorded")
        self.assertIn("1 wait(s) for a test slot", summary[0])
        self.assertIn(f"test_slots.py hold 0 in {os.getcwd()} behind pid {first.pid}: test_slots.py hold 60", summary[0])

    def test_small_runs_take_turns_beside_a_full_run(self):
        normal = try_acquire("full suite", self.dir, 1)
        self.addCleanup(normal.release)
        first = self.hold(60, small=True)
        self.addCleanup(first.kill)
        self.assertIn("holding slot 0", first.stdout.readline())
        second = self.hold(0, small=True)
        self.addCleanup(second.kill)
        waiting = second.stdout.readline()
        self.assertIn("waiting for a small test slot", waiting)
        self.assertIn(f"pid {first.pid}: test_slots.py hold 60", waiting)
        self.assertIn(f"test slot 0: pid {os.getpid()}: full suite", waiting)
        first.kill()
        first.communicate(timeout=10)
        rest, _ = second.communicate(timeout=10)
        self.assertEqual(second.returncode, 0, rest)
        self.assertIn("got a small test slot", rest)
        with open(os.path.join(self.dir, "waits.jsonl"), encoding="utf-8") as f:
            wait = json.loads(f.read())
        self.assertEqual(wait["what"], "a small test slot")
        self.assertGreater(wait["waited_s"], 0)
        self.assertEqual(len(wait["behind"]), 1)
        self.assertIn(f"pid {first.pid}:", wait["behind"][0])

    def test_wait_that_ends_before_the_holder_publishes_its_name_is_recorded(self):
        from unittest import mock
        with mock.patch.dict(os.environ, self.env):
            # Hold the byte-range lock without a holder record, then exit at the first poll.
            with open(_lock_path(self.dir, 0), "wb+") as lock:
                msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
                with mock.patch.object(time, "sleep", side_effect=lambda _: lock.close()):
                    acquire_test("target").release()
            self.assertIn("1 wait(s) for a test slot", " ".join(wait_summary()))

    def test_slot_of_a_killed_job_is_free_at_once(self):
        crashed = self.hold(60)
        self.wait_for_holder()
        self.assertIsNone(try_acquire("probe", self.dir, 1))
        crashed.kill()  # no release(): the system drops the lock with the process
        crashed.wait(timeout=30)
        slot = try_acquire("probe", self.dir, 1)
        self.assertIsNotNone(slot)
        self.assertEqual(holder(self.dir, 0)["pid"], os.getpid())
        slot.release()
        self.assertEqual(holder(self.dir, 0), {})

    def test_two_slots_run_two_jobs_side_by_side(self):
        a = try_acquire("a", self.dir, 2)
        b = try_acquire("b", self.dir, 2)
        self.assertEqual({a.index, b.index}, {0, 1})
        self.assertIsNone(try_acquire("c", self.dir, 2))
        a.release(), b.release()

    def test_slot_count_from_the_environment(self):
        from unittest import mock  # slow to import, and dev.py imports this file on every run
        for variable, count, default in (("ALAMO_TEST_SLOTS", slot_count, 1),
                                         ("ALAMO_BUILD_SLOTS", build_slot_count, BUILD_SLOTS)):
            for value, want in (("3", 3), ("0", 1), ("x", default)):
                with mock.patch.dict(os.environ, {variable: value}):
                    self.assertEqual(count(), want)

    def test_poll_interval_from_the_environment(self):
        old = os.environ.get("ALAMO_TEST_SLOT_POLL")
        try:
            os.environ.pop("ALAMO_TEST_SLOT_POLL", None)
            self.assertEqual(poll_interval(), 1.0)
            for value, want in (("0.15", 0.15), ("0", 0.01), ("-1", 0.01), ("x", 1.0)):
                os.environ["ALAMO_TEST_SLOT_POLL"] = value
                self.assertEqual(poll_interval(), want)
        finally:
            os.environ.pop("ALAMO_TEST_SLOT_POLL", None) if old is None else os.environ.__setitem__("ALAMO_TEST_SLOT_POLL", old)


class _Concurrent(unittest.TestCase):
    """Two real dev.cmd suite runs started at the same moment on one build tree, one slot (docs/DEVELOPMENT.md "Test slots")."""

    def test_two_jobs_started_at_once(self):
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import dev
        root = dev.ROOT
        os.makedirs(os.path.join(root, "build", "tmp"), exist_ok=True)
        work = tempfile.mkdtemp(prefix="alamo_slots_", dir=os.path.join(root, "build", "tmp"))
        self.addCleanup(shutil.rmtree, work, True)
        env = dict(dev.msvc_env(), ALAMO_TEST_SLOT_DIR=os.path.join(work, "slots"), ALAMO_TEST_SLOTS="1",
                   ALAMO_TEST_SLOT_POLL="0.15")
        bdir = os.path.join(work, "build")
        subprocess.run(dev.resolve(["cmake", "-G", "Ninja", "-S", os.path.join(root, "tests", "fixtures", "test_slots"),
                                    "-B", bdir], env), env=env, check=True, capture_output=True)
        python = getattr(sys, "_base_executable", None) or sys.executable  # see _Tests.hold
        jobs = [subprocess.Popen([python, "-I", os.path.abspath(__file__), "_suite", bdir, os.path.join(work, name)],
                                 env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                for name in ("logs-a", "logs-b")]  # started back to back, neither waits for the other
        outs = [j.communicate(timeout=240)[0] for j in jobs]
        both = "\n---\n".join(outs)
        self.assertEqual([j.returncode for j in jobs], [0, 0], both)
        runs = [dict(kv.split("=") for kv in o.strip().splitlines()[-1].split()) for o in outs]
        waited = [i for i, o in enumerate(outs) if "waiting for the test slot for this build tree" in o]
        self.assertEqual(len(waited), 1, "exactly one job waits:\n" + both)
        other = runs[1 - waited[0]]
        self.assertIn(f"pid {other['pid']}: dev.cmd suite synthetic", outs[waited[0]])  # names the holder
        self.assertIn("small test slot 0: free", outs[waited[0]])
        self.assertIn("got the test slot for this build tree", outs[waited[0]])
        ids = [r["run_id"] for r in runs]
        self.assertNotEqual(ids[0], ids[1])
        for run_id, name in zip(ids, ("logs-a", "logs-b")):
            self.assertTrue(os.path.isdir(os.path.join(root, "build", "tmp", run_id)), "own temp folder")
            with open(os.path.join(dev.run_results_dir(bdir, run_id), "report-synthetic.md"), encoding="utf-8") as f:
                self.assertIn("Total: 1 passed, 0 failed", f.read(), "own report survives")
            self.assertEqual(len([n for n in os.listdir(os.path.join(work, name)) if n.endswith("-suite.log")]), 1)
            shutil.rmtree(os.path.join(root, "build", "tmp", run_id), ignore_errors=True)


def selftest() -> int:
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(_Tests)
    return 0 if unittest.TextTestRunner(verbosity=2).run(suite).wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
