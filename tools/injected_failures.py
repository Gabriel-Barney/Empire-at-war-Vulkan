#!/usr/bin/env python3
"""Injected failures: each must fail at the intended point and say so (docs/GROUND_UP_WORKFLOW_DESIGN.md "Rollout and
measures of success", step 3).

  injected_failures.py compile        a compile error in tests/fixtures/injected_failures/compile fails dev.cmd at
                                      the build step, with the compiler error as the first diagnostic
  injected_failures.py wrong-result   a test with a wrong result in tests/fixtures/injected_failures/wrong_result fails
                                      the suite run (tools/test_suite.py), which names it
  injected_failures.py quarantine     the same wrong result, quarantined with a current entry, is reported and does not
                                      fail the run; with an expired entry it fails again and the entry is named
  injected_failures.py evidence       entries of tests/fixtures/injected_failures/evidence leave an engine log and a
                                      crash report: a failed attempt's are kept and named, a passed one keeps only
                                      a crash report, which is named too and does not fail the run

CTest runs them (alamo_injected_compile_failure, alamo_injected_wrong_result, alamo_injected_quarantine,
alamo_injected_evidence; synthetic), so landing runs them. The fixtures are separate CMake projects, configured into a
temporary folder: never part of the engine build or a suite.
dev.cmd's logs for the injected run go to that folder too, so build\\logs\\dev-last.json keeps the real run's result.
Standard library only.
"""

from __future__ import annotations

import contextlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
FIXTURES = os.path.join(ROOT, "tests", "fixtures", "injected_failures")
sys.path.insert(0, HERE)  # python -I leaves the script's folder off sys.path


def _cmake_env() -> dict[str, str]:
    """Current environment with toolchain/cmake/bin prepended when present (Windows checkouts);
    on Linux/Ubuntu without a local toolchain, system cmake and ctest on PATH are used."""
    env = dict(os.environ)
    cmake_bin = os.path.join(ROOT, "toolchain", "cmake", "bin")
    if os.path.isdir(cmake_bin):
        path_key = next((k for k in env if k.upper() == "PATH"), "PATH")
        env[path_key] = os.pathsep.join([cmake_bin, env.get(path_key, "")])
    return env


def _find_tool(name: str, env: dict[str, str]) -> str | None:
    path_key = next((k for k in env if k.upper() == "PATH"), "PATH")
    return shutil.which(name, path=env.get(path_key, ""))


def _configure_none_project(src: str, bdir: str, env: dict[str, str]) -> str:
    cmake = _find_tool("cmake", env)
    if not cmake:
        raise RuntimeError("cmake not found on PATH or in toolchain/cmake/bin")
    cmd = [cmake]
    if _find_tool("ninja", env):
        cmd += ["-G", "Ninja"]
    cmd += ["-S", src, "-B", bdir]
    p = subprocess.run(cmd, env=env, capture_output=True, encoding="utf-8", errors="replace")
    if p.returncode != 0:
        raise AssertionError(f"cmake configure failed ({p.returncode}):\n{p.stdout}\n{p.stderr}")
    return p.stderr


class _InjectedCase(unittest.TestCase):
    def setUp(self):
        self.work = tempfile.mkdtemp(prefix="alamo_injected_")
        self.addCleanup(shutil.rmtree, self.work, True)
        self.env = _cmake_env()
        self.bdir = os.path.join(self.work, "build")


class CompileFailure(unittest.TestCase):
    def setUp(self):
        # dev.Runner.finish computes a path relative to ROOT, so keep CompileFailure on the same drive under build/tmp.
        tmp = os.path.join(ROOT, "build", "tmp")  # where tests write (dev.test_env)
        os.makedirs(tmp, exist_ok=True)
        self.work = tempfile.mkdtemp(prefix="alamo_injected_", dir=tmp)
        self.addCleanup(shutil.rmtree, self.work, True)
        import dev
        self.dev = dev
        self.env = dev.msvc_env()
        self.bdir = os.path.join(self.work, "build")

    def test_compile_error_fails_at_the_build_step_with_the_compiler_diagnostic(self):
        dev = self.dev
        logs = os.path.join(self.work, "logs")
        out = io.StringIO()
        # The injected run's dev.cmd logs and dev-last.json go to the work folder, not build\logs.
        with mock.patch.object(dev, "LOG_DIR", logs), contextlib.redirect_stdout(out):
            r = dev.Runner("check", ["--injected-compile-failure"])
            r.env = self.env
            failure = None
            try:
                r.run("configure (injected)", ["cmake", "-G", "Ninja", "--toolchain", dev.CMAKE_TOOLCHAIN, "-S",
                                               os.path.join(FIXTURES, "compile"), "-B", self.bdir], r.env)
                dev.build(r, self.bdir, None)
            except dev.StepFailed as e:
                failure = e
            code = r.finish(failure)  # closes the log even when configure failed
        text = out.getvalue()
        self.assertIsNotNone(failure, "the broken fixture built:\n" + text)
        self.assertNotEqual(code, 0)
        self.assertIn("FAILED at step 'build all'", text)
        first = next(line for line in text.splitlines() if "first diagnostic:" in line)
        self.assertRegex(first, r"\(\d+,\d+\): error: ")
        self.assertIn("injected_compile_failure", first)
        with open(os.path.join(logs, "dev-last.json"), encoding="utf-8") as f:
            last = json.load(f)
        self.assertEqual((last["ok"], last["failed_step"]), (False, "build all"))
        self.assertRegex(last["first_diagnostic"], r"\(\d+,\d+\): error: ")


class WrongResult(_InjectedCase):
    def test_wrong_result_fails_the_suite_and_names_the_test(self):
        _configure_none_project(os.path.join(FIXTURES, "wrong_result"), self.bdir, self.env)
        p = subprocess.run([sys.executable, "-I", os.path.join(HERE, "test_suite.py"), "--build", self.bdir,
                            "--suite", "synthetic", "--", "-R", "^alamo_injected_"],
                           env=self.env, capture_output=True, text=True)
        self.assertEqual(p.returncode, 1, p.stdout + p.stderr)
        with open(os.path.join(self.bdir, "test-results", "report-synthetic.md"), encoding="utf-8") as f:
            report = f.read()
        # The report file and the console summary both carry the counts and name the failed test, and only it.
        for text in (report, p.stdout):
            self.assertIn("| synthetic | 1 | 1 |", text)
            failed = text.split("## Failed", 1)[1].split("##", 1)[0]
            self.assertIn("alamo_injected_wrong_result", failed)
            self.assertNotIn("alamo_injected_right_result", failed)


class Quarantine(_InjectedCase):
    """The flaky-check exercise of #31 as a permanent check (tests/quarantine.txt; docs/DEVELOPMENT.md "Test suites")."""

    def run_suite(self, expiry: str) -> tuple[int, str]:
        listing = os.path.join(self.work, "quarantine.txt")
        with open(listing, "w", encoding="utf-8") as f:
            f.write(f"alamo_injected_wrong_result\t#28\tGabriel\t{expiry}\n")
        p = subprocess.run([sys.executable, "-I", os.path.join(HERE, "test_suite.py"), "--build", self.bdir,
                            "--suite", "synthetic", "--", "-R", "^alamo_injected_"],
                           env=dict(self.env, ALAMO_QUARANTINE_FILE=listing), capture_output=True, text=True)
        return p.returncode, p.stdout + p.stderr

    def test_current_entry_reports_and_expired_entry_fails(self):
        _configure_none_project(os.path.join(FIXTURES, "wrong_result"), self.bdir, self.env)
        code, out = self.run_suite("2999-12-31")
        self.assertEqual(code, 0, out)
        self.assertIn("## Quarantined", out)
        self.assertIn("alamo_injected_wrong_result (#28, Gabriel, until 2999-12-31)", out)
        self.assertIn("1 quarantined", out)
        code, out = self.run_suite("2000-01-01")
        self.assertEqual(code, 1, out)
        self.assertIn("alamo_injected_wrong_result: its quarantine (#28, Gabriel) expired on 2000-01-01", out)
        self.assertIn("alamo_injected_wrong_result", out.split("## Failed", 1)[1])


class Evidence(_InjectedCase):
    """docs/DEVELOPMENT.md "Evidence of a failed test"."""

    def test_failed_attempts_keep_their_files_and_passed_ones_only_crash_reports(self):
        _configure_none_project(os.path.join(FIXTURES, "evidence"), self.bdir, self.env)
        shutil.rmtree(os.path.join(self.bdir, "tmp"), ignore_errors=True)  # CTest makes the entries' TEMP folders (#2641)
        # As when CTest runs this check: the folder of the outer entry is in the environment and is not this run's to clear.
        outer = os.path.join(self.work, "outer")
        os.makedirs(outer)
        with open(os.path.join(outer, "engine-outer.log"), "w", encoding="utf-8") as f:
            f.write("outer")
        env = dict(self.env, ALAMO_LOG_DIR=outer, ALAMO_CRASHDUMP_DIR=outer, CTEST_PARALLEL_LEVEL="9")
        p = subprocess.run([sys.executable, "-I", os.path.join(HERE, "test_suite.py"), "--build", self.bdir,
                            "--suite", "synthetic", "--", "-R", "^alamo_injected_evidence_"],
                           env=env, capture_output=True, text=True)
        out = p.stdout + p.stderr
        self.assertEqual(p.returncode, 1, out)
        self.assertEqual(os.listdir(outer), ["engine-outer.log"])
        results = os.path.join(self.bdir, "test-results")
        self.assertFalse(os.path.exists(os.path.join(results, "live")), out)
        kept = {}
        root = os.path.join(results, "evidence")
        for folder, _, files in os.walk(root):
            for name in files:
                with open(os.path.join(folder, name), encoding="utf-8") as f:
                    kept[os.path.relpath(os.path.join(folder, name), root).replace(os.sep, "/")] = f.read()
        prefix = "alamo_injected_evidence_"
        crash = kept.pop(f"{prefix}crash/first/app_20261231-210000_1.txt", "")
        self.assertIn("app.exe+0x1F", crash, out)
        self.assertEqual(kept, {
            f"{prefix}fail/first/engine-1.log": "run 1\n", f"{prefix}fail/first/crash-1.dmp": "MDMP",
            f"{prefix}fail/retry/engine-2.log": "run 2\n", f"{prefix}fail/retry/crash-2.dmp": "MDMP",
            f"{prefix}flaky/first/engine-1.log": "run 1\n", f"{prefix}flaky/first/crash-1.dmp": "MDMP",
            f"{prefix}fail_w4/first/engine-1.log": "run 1\n", f"{prefix}fail_w4/first/crash-1.dmp": "MDMP",
        }, out)
        with open(os.path.join(results, "report-synthetic.md"), encoding="utf-8") as f:
            report = f.read()
        self.assertIn("| synthetic | 8 | 2 | 0 | 1 |", report)
        for text in (report, out):
            named = re.search(r"^- 1 x app[.]exe[+]0x1F [(]access violation[)], build unknown, newest 2026-12-31 21:00:00: (.+)$",
                              text, re.M)
            self.assertTrue(named and os.path.isfile(os.path.join(ROOT, named.group(1))), text)
        for name in ("fail", "flaky", "fail_w4"):
            shown = re.search(rf"^- {prefix}{name}: (.+)$", report, re.M).group(1)
            self.assertTrue(os.path.samefile(os.path.join(ROOT, shown), os.path.join(root, prefix + name)), shown)
            self.assertIn(f"evidence: {prefix}{name}: {shown}", out)
        self.assertNotIn(f"{prefix}pass1:", report)
        with open(os.path.join(results, "flaky.jsonl"), encoding="utf-8") as f:
            flaky = json.loads(f.read())
        self.assertTrue(os.path.samefile(os.path.join(ROOT, flaky["evidence"]), os.path.join(root, prefix + "flaky")))

    @unittest.skipUnless(os.name == "nt", "the limit is Windows's")
    def test_a_build_folder_with_a_path_too_long_for_the_tests_is_named(self):
        bdir = os.path.join(self.work, "long")
        bdir += "\u05d0" * (200 - len(bdir))  # two bytes each, but one character
        errors = _configure_none_project(os.path.join(FIXTURES, "evidence"), bdir, self.env)
        self.assertRegex(" ".join(errors.split()), "CMake Warning .* path of the build folder has 200 characters", errors)


def main(argv: list[str]) -> int:
    cases = {"compile": CompileFailure, "wrong-result": WrongResult, "quarantine": Quarantine, "evidence": Evidence}
    if len(argv) != 1 or argv[0] not in cases:
        print(f"usage: injected_failures.py {'|'.join(cases)}")
        return 2
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(cases[argv[0]])
    return 0 if unittest.TextTestRunner(verbosity=2).run(suite).wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
