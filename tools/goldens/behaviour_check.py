#!/usr/bin/env python3
"""The behaviour check: each synthetic scenario's 0-worker CRC log against the reference stored in the repository
(docs/SIMULATION.md "Behaviour check").

  behaviour_check.py compare NAME ACTUAL... ACTUAL file(s) (concatenated in order when split across shards) against
                                            tests/goldens/behaviour/NAME.crc; exit 1 naming the first difference.
                                            CTest <name>_reference runs it.
  behaviour_check.py regen [-- CTEST_ARGS]  rebuild nothing, run the scenarios (dev.cmd test -L behaviour) and rewrite
                                            every reference from this build's logs; review the diff, then declare the
                                            change in the pull request ('Behaviour: <scenarios and systems>')
  behaviour_check.py selftest               this script's own unit tests, including the injected failures
                                            (CTest alamo_behaviour_check_selftest)

A scenario joins the check with REFERENCE in its alamo_add_worker_count_check (engine/CMakeLists.txt). Its reference
is stored as a checkpoint log (ALAMO_CRC 2, every 64th tick plus the first and last: tools/goldens/convert_goldens.py)
when the scenario writes an ALAMO_CRC log, and verbatim (LF line ends) when it writes its own per-tick digest lines.
`landing` accepts a changed reference only in a pull request whose 'Behaviour:' line declares a change
(tools/landing_gate.py).

Exit code: 0 same, 1 differs or no reference, 2 usage or unreadable input. Standard library only.
"""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
REFS = os.path.join(ROOT, "tests", "goldens", "behaviour")
REGEN_ENV = "ALAMO_BEHAVIOUR_REGEN"  # set by regen: compare writes the reference instead of comparing
CHECKPOINT = 64
sys.path.insert(0, HERE)  # python -I leaves the script's folder off sys.path

import convert_goldens as cg  # noqa: E402

REGEN_HINT = ("If this pull request changes behaviour on purpose, run `python -I tools/goldens/behaviour_check.py regen`, "
              "commit the new references and declare the change ('Behaviour: <scenarios and systems>'); otherwise the "
              "change is not 'Behaviour: none' (docs/SIMULATION.md \"Behaviour check\").")


def _read(path: str) -> str:
    with open(path, encoding="utf-8", newline="") as f:
        return f.read().replace("\r\n", "\n")


def is_crc_log(text: str) -> bool:
    return text.startswith("ALAMO_CRC ")


def reference_text(actual: str) -> str:
    """What regen stores for a scenario whose log is `actual`."""
    if is_crc_log(actual):
        return cg.to_text(cg.checkpointed(cg.parse(actual), CHECKPOINT, ()))
    return actual if actual.endswith("\n") or not actual else actual + "\n"


def difference(reference: str, actual: str) -> str | None:
    """None when `actual` matches `reference`, else what differs first."""
    if is_crc_log(reference) != is_crc_log(actual):
        return "the log formats differ (one is an ALAMO_CRC log, the other is not)"
    if is_crc_log(reference):
        try:
            r = cg.compare(cg.parse(reference), cg.parse(actual))
        except cg.CrcError as e:
            return f"unreadable CRC log: {e}"
        return None if r.ok else r.message
    ref, act = reference.rstrip("\n").split("\n"), actual.rstrip("\n").split("\n")
    for i, (a, b) in enumerate(zip(ref, act), 1):
        if a != b:
            return f"line {i} differs: reference {a!r}, actual {b!r}"
    if len(ref) != len(act):
        return f"the reference has {len(ref)} lines, the actual log {len(act)}"
    return None


def _split_sections(text: str) -> list[str]:
    """Split a multi-section digest log into `# <name>` blocks preserving exact lines."""
    sections: list[str] = []
    cur: list[str] = []
    for line in text.splitlines(True):
        if line.startswith("# ") and cur:
            sections.append("".join(cur))
            cur = [line]
        else:
            cur.append(line)
    if cur:
        sections.append("".join(cur))
    return sections


def parse_sections_spec(spec: str) -> tuple[int, int, int]:
    """Parse '<begin>:<end>/<total>' into (begin, end, total)."""
    try:
        span, raw_total = spec.split("/", 1)
        raw_lo, raw_hi = span.split(":", 1)
        lo, hi, total = int(raw_lo), int(raw_hi), int(raw_total)
    except ValueError:
        raise ValueError(f"invalid --sections {spec!r} (expected <begin>:<end>/<total>)") from None
    if not (0 <= lo < hi <= total):
        raise ValueError(f"invalid --sections bounds {spec!r}")
    return lo, hi, total


def compare(name: str, actual_path: str | list[str], refs: str = REFS, out=sys.stdout,
            sections: tuple[int, int, int] | None = None) -> int:
    ref_path = os.path.join(refs, name + ".crc")
    try:
        shown = os.path.relpath(ref_path, ROOT).replace("\\", "/")
    except ValueError:  # another drive (the self-test's temporary folder)
        shown = ref_path
    paths = [actual_path] if isinstance(actual_path, str) else list(actual_path)
    parts: list[str] = []
    for p in paths:
        try:
            parts.append(_read(p))
        except OSError as e:
            print(f"behaviour check {name}: cannot read the scenario's log {p}: {e}", file=out)
            return 2
    actual = "".join(parts)
    if os.environ.get(REGEN_ENV) == "1":
        os.makedirs(refs, exist_ok=True)
        if sections is not None and os.path.exists(ref_path):
            lo, hi, total = sections
            ref_secs = _split_sections(_read(ref_path))
            act_secs = _split_sections(reference_text(actual))
            if len(ref_secs) == total and len(act_secs) == (hi - lo):
                ref_secs[lo:hi] = act_secs
                with open(ref_path, "w", encoding="utf-8", newline="\n") as f:
                    f.write("".join(ref_secs))
                print(f"behaviour check {name}[{lo}:{hi}/{total}]: updated {shown}", file=out)
                return 0
        with open(ref_path, "w", encoding="utf-8", newline="\n") as f:
            f.write(reference_text(actual))
        print(f"behaviour check {name}: wrote {shown}", file=out)
        return 0
    if not os.path.exists(ref_path):
        print(f"behaviour check {name}: no reference {shown}. {REGEN_HINT}", file=out)
        return 1
    reference = _read(ref_path)
    if sections is not None:
        lo, hi, total = sections
        ref_secs = _split_sections(reference)
        if len(ref_secs) != total:
            print(f"behaviour check {name}: expected {total} sections in {shown}, found {len(ref_secs)}", file=out)
            return 1
        reference = "".join(ref_secs[lo:hi])
    diff = difference(reference, actual)
    if diff is None:
        tag = f"[{sections[0]}:{sections[1]}/{sections[2]}]" if sections is not None else ""
        print(f"behaviour check {name}{tag}: same as {shown}", file=out)
        return 0
    print(f"behaviour check {name}: the scenario's CRC log differs from {shown}: {diff}. {REGEN_HINT}", file=out)
    return 1


def regen(ctest_args: list[str]) -> int:
    """Run every REFERENCE scenario (its 0-worker run comes along as a fixture) with compare in write mode."""
    env = dict(os.environ, **{REGEN_ENV: "1"})
    cmd = ["cmd", "/c", os.path.join(ROOT, "dev.cmd"), "test", "-L", "behaviour", *ctest_args]
    print("behaviour check: " + " ".join(cmd[2:]) + f" with {REGEN_ENV}=1")
    rc = subprocess.run(cmd, cwd=ROOT, env=env).returncode
    if rc == 0:
        print("behaviour check: references rewritten; review `git diff tests/goldens/behaviour` and declare the "
              "change in the pull request's 'Behaviour:' line")
    return rc


# --- self-test ------------------------------------------------------------------------------------------------------

_CRC = ("ALAMO_CRC 1\nsystems 2 a b\nparity 1 a.parity\n# scenario x seed 1 workers 0\n"
        + "".join(f"{t} {t * 7 + 1:x} {t:x} {t * 3:x} {t * 5:x}\n" for t in range(0, 200)))
_DIGESTS = "".join(f"{(t * 2654435761) & 0xFFFFFFFFFFFFFFFF:016x}\n" for t in range(40))


def _inject(text: str, line_no: int) -> str:
    """A one-record simulation change: the last hex digit of line `line_no` (0-based) flips one bit."""
    lines = text.split("\n")
    line = lines[line_no]
    lines[line_no] = line[:-1] + f"{int(line[-1], 16) ^ 1:x}"
    return "\n".join(lines)


class _Case(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix="alamo_behaviour_")
        self.addCleanup(shutil.rmtree, self.dir, True)
        self.refs = os.path.join(self.dir, "refs")
        os.makedirs(self.refs)
        self.addCleanup(os.environ.pop, REGEN_ENV, None)
        os.environ.pop(REGEN_ENV, None)

    def write(self, name: str, text: str) -> str:
        p = os.path.join(self.dir, name)
        with open(p, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        return p

    def run_compare(self, name: str, actual: str):
        import io
        out = io.StringIO()
        rc = compare(name, self.write(name + "_w0.crc", actual), self.refs, out)
        return rc, out.getvalue()

    def store(self, name: str, actual: str):
        os.environ[REGEN_ENV] = "1"
        rc, _ = self.run_compare(name, actual)
        os.environ.pop(REGEN_ENV)
        self.assertEqual(rc, 0)


class Tests(_Case):
    def test_crc_log_reference_is_a_checkpoint_log_and_matches_its_run(self):
        self.store("s", _CRC)
        with open(os.path.join(self.refs, "s.crc"), encoding="utf-8") as f:
            ref = f.read()
        self.assertTrue(ref.startswith("ALAMO_CRC 2\n"))
        self.assertIn("checkpoint 64\n", ref)
        self.assertLess(len(ref), len(_CRC) // 5)
        self.assertEqual(self.run_compare("s", _CRC)[0], 0)
        self.assertEqual(self.run_compare("s", _CRC.replace("\n", "\r\n"))[0], 0)  # line ends do not matter

    def test_injected_change_on_a_checkpoint_tick_fails_and_names_the_window(self):
        self.store("s", _CRC)
        rc, msg = self.run_compare("s", _inject(_CRC, 4 + 128))  # tick 128, a stored checkpoint
        self.assertEqual(rc, 1)
        self.assertIn("s.crc", msg)
        self.assertIn("tick 128 differs in b", msg)
        self.assertIn("65..128", msg)
        self.assertIn("regen", msg)

    def test_a_change_that_reaches_later_ticks_is_caught_at_the_next_checkpoint(self):
        self.store("s", _CRC)
        lines = _CRC.split("\n")
        changed = lines[:4 + 100] + [_inject(line, 0) for line in lines[4 + 100:-1]] + [""]  # every tick from 100 on
        rc, msg = self.run_compare("s", "\n".join(changed))
        self.assertEqual(rc, 1)
        self.assertIn("tick 128 differs", msg)

    def test_a_shorter_run_fails(self):
        self.store("s", _CRC)
        rc, msg = self.run_compare("s", "".join(_CRC.splitlines(True)[:-10]))
        self.assertEqual(rc, 1)
        self.assertIn("not in the other log", msg)

    def test_digest_lines_are_stored_verbatim_and_compared_line_by_line(self):
        self.store("d", _DIGESTS)
        with open(os.path.join(self.refs, "d.crc"), encoding="utf-8") as f:
            self.assertEqual(f.read(), _DIGESTS)
        self.assertEqual(self.run_compare("d", _DIGESTS)[0], 0)
        rc, msg = self.run_compare("d", _inject(_DIGESTS, 17))
        self.assertEqual(rc, 1)
        self.assertIn("line 18 differs", msg)
        rc, msg = self.run_compare("d", _DIGESTS + "00\n")
        self.assertEqual(rc, 1)
        self.assertIn("40 lines, the actual log 41", msg)

    def test_missing_reference_fails_with_the_regen_command(self):
        rc, msg = self.run_compare("nothing", _CRC)
        self.assertEqual(rc, 1)
        self.assertIn("no reference", msg)
        self.assertIn("behaviour_check.py regen", msg)

    def test_format_mismatch_fails(self):
        self.store("s", _CRC)
        self.assertEqual(self.run_compare("s", _DIGESTS)[0], 1)

    def test_unreadable_actual_is_a_usage_error(self):
        import io
        self.assertEqual(compare("s", os.path.join(self.dir, "absent.crc"), self.refs, io.StringIO()), 2)

    def test_multi_part_actual_concatenates_in_order(self):
        import io
        lines = _DIGESTS.splitlines(True)
        p0 = self.write("part0.crc", "".join(lines[:20]))
        p1 = self.write("part1.crc", "".join(lines[20:]))
        os.environ[REGEN_ENV] = "1"
        self.assertEqual(compare("multi", [p0, p1], self.refs, io.StringIO()), 0)
        os.environ.pop(REGEN_ENV)
        self.assertEqual(compare("multi", [p0, p1], self.refs, io.StringIO()), 0)
        self.assertEqual(compare("multi", [p1, p0], self.refs, io.StringIO()), 1)
        self.assertEqual(compare("multi", [p0, os.path.join(self.dir, "missing.crc")], self.refs, io.StringIO()), 2)

    def test_section_slice_compare_and_partial_regen(self):
        import io
        sec_a = "# alpha\n0 aaa\n64 bbb\n"
        sec_b = "# beta\n0 ccc\n64 ddd\n"
        sec_c = "# gamma\n0 eee\n64 fff\n"
        self.store("sec", sec_a + sec_b + sec_c)
        p0 = self.write("s0.crc", sec_a + sec_b)
        p1 = self.write("s1.crc", sec_c)
        self.assertEqual(compare("sec", p0, self.refs, io.StringIO(), sections=(0, 2, 3)), 0)
        self.assertEqual(compare("sec", p1, self.refs, io.StringIO(), sections=(2, 3, 3)), 0)
        self.assertEqual(compare("sec", p0, self.refs, io.StringIO(), sections=(0, 2, 4)), 1)
        self.assertEqual(compare("sec", p1, self.refs, io.StringIO(), sections=(0, 2, 3)), 1)
        # Partial regen updates only its slice in place.
        p1_new = self.write("s1_new.crc", "# gamma\n0 999\n64 fff\n")
        os.environ[REGEN_ENV] = "1"
        self.assertEqual(compare("sec", p1_new, self.refs, io.StringIO(), sections=(2, 3, 3)), 0)
        os.environ.pop(REGEN_ENV)
        self.assertEqual(compare("sec", p0, self.refs, io.StringIO(), sections=(0, 2, 3)), 0)
        self.assertEqual(compare("sec", p1_new, self.refs, io.StringIO(), sections=(2, 3, 3)), 0)


class StoredReferences(unittest.TestCase):
    """Every stored reference reads, and a one-record change to it is caught (the injected failure on real data)."""

    def test_each_stored_reference_detects_an_injected_change(self):
        names = sorted(n for n in os.listdir(REFS) if n.endswith(".crc")) if os.path.isdir(REFS) else []
        self.assertTrue(names, f"no references in {REFS}")
        for n in names:
            with self.subTest(reference=n):
                ref = _read(os.path.join(REFS, n))
                self.assertIsNone(difference(ref, ref))
                body = [i for i, line in enumerate(ref.split("\n")) if line and line[0] in "0123456789abcdef"]
                self.assertTrue(body, "no records")
                self.assertIsNotNone(difference(ref, _inject(ref, body[len(body) // 2])))


def selftest() -> int:
    suite = unittest.TestSuite()
    for case in (Tests, StoredReferences):
        suite.addTests(unittest.defaultTestLoader.loadTestsFromTestCase(case))
    return 0 if unittest.TextTestRunner(verbosity=2).run(suite).wasSuccessful() else 1


def main(argv: list[str]) -> int:
    if argv == ["selftest"]:
        return selftest()
    if len(argv) >= 3 and argv[0] == "compare":
        rest = argv[1:]
        sections = None
        if rest[:1] == ["--sections"] and len(rest) >= 4:
            try:
                sections = parse_sections_spec(rest[1])
            except ValueError as e:
                print(f"behaviour check: {e}", file=sys.stderr)
                return 2
            rest = rest[2:]
        if len(rest) >= 2:
            return compare(rest[0], rest[1:], sections=sections)
    if argv[:1] == ["regen"]:
        rest = argv[1:]
        return regen(rest[1:] if rest[:1] == ["--"] else rest)
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
