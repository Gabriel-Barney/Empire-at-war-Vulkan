#!/usr/bin/env python3
"""Cross-platform parallel runner for the repo's pure Python source-tree lints and selftests.

  python3 -I tools/source_lints.py [--jobs N] [--root PATH]
  python3 -I tools/source_lints.py --selftest

Runs every entry listed in tests/source_lints.txt in parallel, each in its own isolated temporary directory and with
the synthetic suite's clean environment (no game data, Vulkan drivers hidden). Standard library only.
"""

from __future__ import annotations

import argparse
from collections.abc import Mapping
from concurrent.futures import ThreadPoolExecutor, as_completed
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parent.parent
CREATION_FLAGS = getattr(subprocess, "CREATE_NO_WINDOW", 0)

# Exact Python invocations matching CTest in engine/core, engine/objects, engine/lua, engine/apps, engine/apps/game,
# and tools/parity. Kept 1:1 with tests/source_lints.txt (checked by --selftest).
SOURCE_LINTS: dict[str, list[str]] = {
    "alamo_behaviour_check_selftest": ["-I", "{root}/tools/goldens/behaviour_check.py", "selftest"],
    "alamo_bench_compare_tool": ["-I", "{root}/tools/benchmark/test_compare_results.py", "{workdir}/bench_compare"],
    "alamo_bench_measure_latency_e_tool": ["-I", "{root}/tools/benchmark/test_measure_latency_e.py"],
    "alamo_bench_space_reference_tool": ["-I", "{root}/tools/benchmark/test_space_reference.py"],
    "alamo_bench_worker_sweep_tool": ["-I", "{root}/tools/benchmark/test_worker_sweep.py", "{workdir}/bench_worker_sweep"],
    "alamo_build_report_selftest": ["-I", "{root}/tools/build_report.py", "selftest"],
    "alamo_claude_hooks_selftest": ["-I", "{root}/tools/claude_hooks.py", "selftest"],
    "alamo_core_doc_refs_lint": ["-I", "{root}/tools/lint/check_doc_refs.py", "--root", "{root}"],
    "alamo_core_doc_refs_lint_selftest": ["-I", "{root}/tools/lint/check_doc_refs.py", "--selftest"],
    "alamo_core_frame_casts_lint": ["-I", "{root}/tools/lint/check_frame_casts.py", "--root", "{root}"],
    "alamo_core_frame_casts_lint_selftest": ["-I", "{root}/tools/lint/check_frame_casts.py", "--selftest"],
    "alamo_core_limits_lint": ["-I", "{root}/tools/lint/check_limits.py", "--engine", "{root}/engine"],
    "alamo_core_limits_lint_selftest": ["-I", "{root}/tools/lint/check_limits.py", "--selftest"],
    "alamo_core_maintainability_lint": ["-I", "{root}/tools/lint/check_maintainability.py"],
    "alamo_core_maintainability_lint_selftest": ["-I", "{root}/tools/lint/check_maintainability.py", "--selftest"],
    "alamo_core_mod_names_lint": ["-I", "{root}/tools/lint/check_mod_names.py", "--engine", "{root}/engine"],
    "alamo_core_mod_names_lint_selftest": ["-I", "{root}/tools/lint/check_mod_names.py", "--selftest"],
    "alamo_core_mod_system_lint": ["-I", "{root}/tools/lint/check_mod_system.py", "--root", "{root}"],
    "alamo_core_mod_system_lint_selftest": ["-I", "{root}/tools/lint/check_mod_system.py", "--selftest"],
    "alamo_core_sim_math_lint": ["-I", "{root}/tools/lint/check_sim_math.py", "--root", "{root}"],
    "alamo_core_sim_math_lint_selftest": ["-I", "{root}/tools/lint/check_sim_math.py", "--selftest"],
    "alamo_core_sim_scope_selftest": ["-I", "{root}/tools/lint/sim_scope.py", "--selftest"],
    "alamo_core_simulation_paths_lint": ["-I", "{root}/tools/lint/check_simulation_paths.py", "--root", "{root}"],
    "alamo_core_simulation_paths_lint_selftest": ["-I", "{root}/tools/lint/check_simulation_paths.py", "--selftest"],
    "alamo_core_stderr_lint": ["-I", "{root}/tools/lint/check_stderr.py"],
    "alamo_core_stderr_lint_selftest": ["-I", "{root}/tools/lint/check_stderr.py", "--selftest"],
    "alamo_core_ui_text_lint": ["-I", "{root}/tools/lint/check_ui_text.py", "--engine", "{root}/engine"],
    "alamo_core_ui_text_lint_selftest": ["-I", "{root}/tools/lint/check_ui_text.py", "--selftest"],
    "alamo_game_host_reads_lint": ["-I", "{root}/tools/lint/check_game_host_reads.py", "--root", "{root}"],
    "alamo_game_host_reads_lint_selftest": ["-I", "{root}/tools/lint/check_game_host_reads.py", "--selftest"],
    "alamo_goldens_convert_selftest": ["-I", "{root}/tools/goldens/convert_goldens.py", "--selftest"],
    "alamo_goldens_mod_golden_selftest": ["-I", "{root}/tools/goldens/mod_golden.py", "--selftest"],
    "alamo_landing_gate_selftest": ["-I", "{root}/tools/landing_gate.py", "selftest"],
    "alamo_lua_retail_returns_selftest": ["-I", "{root}/engine/lua/tools/gen_retail_returns.py", "--selftest"],
    "alamo_nightly_record_selftest": ["-I", "{root}/tools/nightly_record.py", "selftest"],
    "alamo_objects_reader_sites_check": ["-I", "{root}/engine/objects/tools/gen_reader_sites.py", "--check"],
    "alamo_objects_reader_sites_selftest": ["-I", "{root}/engine/objects/tools/gen_reader_sites.py", "--selftest"],
    "alamo_objects_tag_ledger_lint": ["-I", "{root}/tools/lint/check_tag_ledger.py"],
    "alamo_objects_tag_ledger_lint_selftest": ["-I", "{root}/tools/lint/check_tag_ledger.py", "--selftest"],
    "alamo_objects_tag_reads_lint": ["-I", "{root}/tools/lint/check_tag_reads.py"],
    "alamo_objects_tag_reads_lint_selftest": ["-I", "{root}/tools/lint/check_tag_reads.py", "--selftest"],
    "alamo_package_smoke_selftest": ["-I", "{root}/tools/package_smoke.py", "selftest"],
    "alamo_pr_cache_selftest": ["-I", "{root}/tools/pr_cache.py", "selftest"],
    "alamo_roadmap_flow_selftest": ["-I", "{root}/tools/roadmap_flow.py", "selftest"],
    "alamo_sim_ai_orders_lint": ["-I", "{root}/tools/lint/check_ai_orders.py"],
    "alamo_sim_ai_orders_lint_selftest": ["-I", "{root}/tools/lint/check_ai_orders.py", "--selftest"],
    "alamo_sim_battle_ledger_lint": ["-I", "{root}/tools/lint/check_battle_ledger.py"],
    "alamo_sim_battle_ledger_lint_selftest": ["-I", "{root}/tools/lint/check_battle_ledger.py", "--selftest"],
    "alamo_sim_lane_hooks_lint": ["-I", "{root}/tools/lint/check_lane_hooks.py"],
    "alamo_sim_lane_hooks_lint_selftest": ["-I", "{root}/tools/lint/check_lane_hooks.py", "--selftest"],
    "alamo_skills_check": ["-I", "{root}/tools/skills.py", "check"],
    "alamo_skills_selftest": ["-I", "{root}/tools/skills.py", "selftest"],
    "alamo_source_lints_selftest": ["-I", "{root}/tools/source_lints.py", "--selftest"],
    "alamo_test_suite_selftest": ["-I", "{root}/tools/test_suite.py", "--selftest"],
    "parity_autoresolve_selftest": ["-I", "{root}/tools/parity/autoresolve_check.py", "selftest"],
    "parity_harness_selftest": ["-I", "{root}/tools/parity/parity_harness.py", "selftest"],
    "parity_mod_refs_selftest": ["-I", "{root}/tools/parity/mod_refs.py", "selftest"],
}


def load_list(path: Path) -> list[str]:
    """Return the first whitespace-delimited token from each non-empty, non-comment line."""
    entries: list[str] = []
    for line in path.read_text(encoding="utf-8").splitlines():
        head = line.split("#", 1)[0].strip()
        if head:
            entries.append(head.split()[0])
    return entries


def format_command(args: list[str], root: Path, workdir: Path, python_exe: str = sys.executable) -> list[str]:
    """Expand {root}/{workdir} placeholders and prepend the interpreter with -B to avoid .pyc races."""
    return [python_exe, "-B", *(a.format(root=str(root), workdir=str(workdir)) for a in args)]


def script_path_of(args: list[str], root: Path) -> Path:
    """Return the .py script path referenced by an entry in SOURCE_LINTS."""
    for arg in args:
        if arg.endswith(".py"):
            return Path(arg.format(root=str(root), workdir=""))
    raise ValueError(f"no .py script in {args!r}")


def worker_env(workdir: Path, base_env: Mapping[str, str] | None = None) -> dict[str, str]:
    """Build an isolated synthetic-suite environment pointing TEMP/TMP/TMPDIR at workdir."""
    env = dict(os.environ if base_env is None else base_env)
    tmp = str(workdir)
    env["TEMP"] = tmp
    env["TMP"] = tmp
    env["TMPDIR"] = tmp
    for key in ("ALAMO_FOC_DATA", "ALAMO_EAW_DATA", "ALAMO_Q2_TRACES"):
        env.pop(key, None)
    env["VK_LOADER_DRIVERS_DISABLE"] = "*"
    return env


def run_one(name: str, args: list[str], root: Path) -> tuple[str, int, float, str]:
    """Run one source lint in its own temporary directory and return (name, exit_code, seconds, output)."""
    t0 = time.monotonic()
    with tempfile.TemporaryDirectory(prefix=f"alamo_lint_{name}_") as td:
        workdir = Path(td)
        cmd = format_command(args, root, workdir)
        proc = subprocess.run(
            cmd,
            cwd=str(root),
            env=worker_env(workdir),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            creationflags=CREATION_FLAGS,
        )
    return name, proc.returncode, time.monotonic() - t0, proc.stdout


def run_all(root: Path, jobs: int) -> int:
    """Run every entry in SOURCE_LINTS in parallel and print a concise summary."""
    t0 = time.monotonic()
    failures: list[tuple[str, int, float, str]] = []
    total = len(SOURCE_LINTS)
    with ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        futures = {pool.submit(run_one, name, args, root): name for name, args in SOURCE_LINTS.items()}
        for fut in as_completed(futures):
            name, rc, secs, out = fut.result()
            if rc != 0:
                failures.append((name, rc, secs, out))
    elapsed = time.monotonic() - t0
    passed = total - len(failures)
    if failures:
        for name, rc, secs, out in sorted(failures):
            print(f"FAIL {name} (exit {rc}, {secs:.2f}s):")
            if out.strip():
                print(out.rstrip())
        print(f"{passed}/{total} passed, {len(failures)} failed in {elapsed:.2f}s")
        return 1
    print(f"{passed}/{total} passed in {elapsed:.2f}s")
    return 0


def selftest(root: Path) -> int:
    """Verify manifest parity, script existence, and runner helpers without running all lints."""

    class SourceLintsTests(unittest.TestCase):
        def test_manifest_matches_command_table(self) -> None:
            entries = load_list(root / "tests" / "source_lints.txt")
            self.assertEqual(len(entries), len(set(entries)), "duplicate entry in tests/source_lints.txt")
            self.assertEqual(entries, sorted(entries), "tests/source_lints.txt must be sorted alphabetically")
            self.assertEqual(set(entries), set(SOURCE_LINTS.keys()), "tests/source_lints.txt and SOURCE_LINTS differ")
            self.assertEqual(list(SOURCE_LINTS.keys()), sorted(SOURCE_LINTS.keys()), "SOURCE_LINTS must be sorted")

        def test_manifest_subset_of_required_synthetic(self) -> None:
            lints = set(load_list(root / "tests" / "source_lints.txt"))
            required = set(load_list(root / "tests" / "required_synthetic.txt"))
            missing = sorted(lints - required)
            self.assertEqual(missing, [], f"missing from tests/required_synthetic.txt: {missing}")

        def test_scripts_exist(self) -> None:
            for name, args in SOURCE_LINTS.items():
                path = script_path_of(args, root)
                self.assertTrue(path.is_file(), f"{name}: script not found: {path}")

        def test_load_list_ignores_comments_and_trailing_tokens(self) -> None:
            with tempfile.TemporaryDirectory() as td:
                p = Path(td) / "list.txt"
                p.write_text("# header\n\n  alpha  # inline\nbeta slow\ngamma\n", encoding="utf-8")
                self.assertEqual(load_list(p), ["alpha", "beta", "gamma"])

        def test_format_command_and_worker_env(self) -> None:
            fake_root = Path("/repo")
            fake_work = Path("/tmp/w1")
            cmd = format_command(["-I", "{root}/tools/a.py", "{workdir}/out"], fake_root, fake_work, python_exe="py")
            self.assertEqual(cmd, ["py", "-B", "-I", f"{fake_root}/tools/a.py", f"{fake_work}/out"])
            for name, args in SOURCE_LINTS.items():
                self.assertNotIn("-B", args, f"{name}: -B is prepended uniformly by format_command")
            env = worker_env(
                fake_work,
                {"PATH": "/bin", "ALAMO_FOC_DATA": "/foc", "ALAMO_EAW_DATA": "/eaw", "ALAMO_Q2_TRACES": "/tr"},
            )
            self.assertEqual(env["TEMP"], str(fake_work))
            self.assertEqual(env["TMP"], str(fake_work))
            self.assertEqual(env["TMPDIR"], str(fake_work))
            self.assertEqual(env["VK_LOADER_DRIVERS_DISABLE"], "*")
            for key in ("ALAMO_FOC_DATA", "ALAMO_EAW_DATA", "ALAMO_Q2_TRACES"):
                self.assertNotIn(key, env)

    suite = unittest.defaultTestLoader.loadTestsFromTestCase(SourceLintsTests)
    return 0 if unittest.TextTestRunner().run(suite).wasSuccessful() else 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="verify manifest parity and runner helpers")
    parser.add_argument(
        "--jobs",
        "-j",
        type=int,
        default=os.cpu_count() or 4,
        help="number of parallel worker processes (default: CPU count)",
    )
    parser.add_argument("--root", type=Path, default=ROOT, help="repository root directory")
    args = parser.parse_args(argv)
    root = args.root.resolve()
    if args.selftest:
        return selftest(root)
    return run_all(root, args.jobs)


if __name__ == "__main__":
    sys.exit(main())
